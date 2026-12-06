package main

import (
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"time"

	"github.com/remcostoeten/remcorder/internal/control"
	"github.com/remcostoeten/remcorder/internal/recorder"
)

func main() {
	defaultSocket, err := control.DefaultSocketPath()
	if err != nil {
		exitError(err)
	}

	socketPath := flag.String("socket", defaultSocket, "path to the daemon Unix socket")
	asJSON := flag.Bool("json", false, "print the complete response as JSON")
	timeout := flag.Duration("timeout", 15*time.Second, "maximum time to wait for the daemon")
	delay := flag.Duration("delay", 0, "count down this long before the recording starts (configure, start or toggle)")
	openFile := flag.Bool("open", false, "open the recording with the default application once it stops")
	openDir := flag.Bool("open-dir", false, "open the recording's folder once it stops")
	capture := flag.String("capture", "", "capture source for configure, start or toggle (screen, portal, a monitor name, or region)")
	region := flag.String("region", "", "region as WxH+X+Y when -capture is region")
	fps := flag.Int("fps", 0, "maximum frame rate")
	audio := flag.String("audio", "", "audio sources joined by |; an empty value records no audio")
	application := flag.String("app", "", "record only this application's audio, added to the -audio sources")
	applicationExcept := flag.String("app-except", "", "record every application except this one, added to the -audio sources")
	codec := flag.String("codec", "", "video codec")
	quality := flag.String("quality", "", "recording quality")
	replaySeconds := flag.Int("replay-seconds", 0, "seconds instant replay keeps, for configure or replay-start")
	flag.Usage = func() {
		fmt.Fprintf(flag.CommandLine.Output(), "Usage: %s [options] <status|start|stop|discard|toggle|pause|resume|toggle-pause|prepare-selection|cancel-selection|configure|rename <new-name>|replay-start|replay-stop|save-replay|watch> [options]\n\n", os.Args[0])
		flag.PrintDefaults()
	}
	flag.Parse()

	action := control.ActionStatus
	var arguments []string
	if flag.NArg() >= 1 {
		action = control.Action(strings.ToLower(flag.Arg(0)))
		_ = flag.CommandLine.Parse(flag.Args()[1:])
		arguments = flag.Args()
	}
	if action == "watch" {
		action = control.ActionSubscribe
	}
	if !action.Valid() {
		exitError(fmt.Errorf("unknown command %q (expected status, start, stop, discard, toggle, pause, resume, toggle-pause, prepare-selection, cancel-selection, configure, rename, replay-start, replay-stop, save-replay, or watch)", action))
	}
	renameTarget := ""
	if action == control.ActionRename {
		if len(arguments) != 1 {
			exitError(errors.New("rename expects exactly one argument: the new file name or path"))
		}
		renameTarget = arguments[0]
	} else if len(arguments) > 0 {
		flag.Usage()
		os.Exit(2)
	}

	var options recorder.StartOptions
	replaySecondsSet := false
	applicationSet := false
	applicationExceptSet := false
	flag.Visit(func(set *flag.Flag) {
		switch set.Name {
		case "capture":
			options.Capture = *capture
		case "region":
			options.Region = *region
		case "fps":
			options.FPS = *fps
		case "audio":
			options.Audio = audio
		case "app":
			applicationSet = true
		case "app-except":
			applicationExceptSet = true
		case "codec":
			options.Codec = *codec
		case "quality":
			options.Quality = *quality
		case "delay":
			seconds := delay.Seconds()
			options.StartDelay = &seconds
		case "replay-seconds":
			replaySecondsSet = true
			options.ReplaySeconds = *replaySeconds
		}
	})
	if applicationSet && applicationExceptSet {
		exitError(errors.New("use -app or -app-except, not both"))
	}
	if applicationSet || applicationExceptSet {
		name := *application
		if applicationExceptSet {
			name = *applicationExcept
		}
		if strings.TrimSpace(name) == "" {
			exitError(errors.New("-app and -app-except need an application name"))
		}
		sources := recorder.ApplicationAudio(*audio, name, applicationExceptSet)
		options.Audio = &sources
	}
	if replaySecondsSet && action != control.ActionConfigure && action != control.ActionReplayStart {
		exitError(fmt.Errorf("-replay-seconds only applies to configure and replay-start, not %s", action))
	}
	if replaySecondsSet && (*replaySeconds < recorder.MinReplaySeconds || *replaySeconds > recorder.MaxReplaySeconds) {
		exitError(fmt.Errorf("-replay-seconds must be between %d and %d, got %d", recorder.MinReplaySeconds, recorder.MaxReplaySeconds, *replaySeconds))
	}
	if options != (recorder.StartOptions{}) && action != control.ActionConfigure &&
		action != control.ActionStart && action != control.ActionToggle && action != control.ActionReplayStart {
		exitError(fmt.Errorf("recording options only apply to configure, start, toggle and replay-start, not %s", action))
	}

	if action == control.ActionSubscribe {
		if err := watch(*socketPath, *timeout); err != nil {
			exitDaemonError(err, *socketPath)
		}
		return
	}

	response, err := control.Call(*socketPath, control.Request{Action: action, Options: options, Path: renameTarget}, *timeout)
	if err != nil {
		exitDaemonError(err, *socketPath)
	}

	if *asJSON {
		encoder := json.NewEncoder(os.Stdout)
		encoder.SetIndent("", "  ")
		if err := encoder.Encode(response); err != nil {
			exitError(err)
		}
	} else if action == control.ActionConfigure {
		printProfile(response)
	} else if action == control.ActionSaveReplay && response.OK {
		fmt.Printf("replay saved: %s\n", response.State.LastOutputFile)
	} else {
		printHuman(response)
	}

	finished := action == control.ActionStop || action == control.ActionToggle || action == control.ActionSaveReplay
	if finished && response.OK && !response.State.Recording && response.State.LastOutputFile != "" {
		if *openFile {
			openPath(response.State.LastOutputFile)
		}
		if *openDir {
			openPath(filepath.Dir(response.State.LastOutputFile))
		}
	}

	if !response.OK {
		os.Exit(1)
	}
}

func watch(socketPath string, timeout time.Duration) error {
	conn, err := net.DialTimeout("unix", socketPath, timeout)
	if err != nil {
		return err
	}
	defer conn.Close()
	if err := conn.SetWriteDeadline(time.Now().Add(timeout)); err != nil {
		return fmt.Errorf("set daemon deadline: %w", err)
	}
	if err := json.NewEncoder(conn).Encode(control.Request{Action: control.ActionSubscribe}); err != nil {
		return fmt.Errorf("send daemon subscription: %w", err)
	}
	_, err = io.Copy(os.Stdout, conn)
	return err
}

func openPath(path string) {
	if err := exec.Command("xdg-open", path).Start(); err != nil {
		fmt.Fprintln(os.Stderr, "remcorderctl: could not open", path+":", err)
	}
}

func printProfile(response control.Response) {
	if !response.OK {
		fmt.Fprintln(os.Stderr, "error:", response.Error)
		return
	}
	if response.Profile == nil || *response.Profile == (recorder.StartOptions{}) {
		fmt.Println("no saved profile; recordings use the daemon flags")
		return
	}
	encoder := json.NewEncoder(os.Stdout)
	encoder.SetIndent("", "  ")
	_ = encoder.Encode(response.Profile)
}

func printHuman(response control.Response) {
	if !response.OK {
		fmt.Fprintln(os.Stderr, "error:", response.Error)
		return
	}

	state := response.State
	if state.StartingAt != "" {
		fmt.Printf("starting in %s\n", (time.Duration(state.CountdownMS) * time.Millisecond).Round(time.Second))
		return
	}
	if state.Recording {
		if state.Paused {
			fmt.Printf("paused %s", formatDuration(state.DurationSeconds))
		} else {
			fmt.Printf("recording %s", formatDuration(state.DurationSeconds))
		}
		if state.OutputFile != "" {
			fmt.Printf(" → %s", state.OutputFile)
		}
		fmt.Println()
		return
	}

	idle := "idle"
	if state.Replay {
		idle = fmt.Sprintf("instant replay armed (last %ds)", state.ReplaySeconds)
	}
	if state.LastOutputFile != "" {
		fmt.Printf("%s (last recording: %s)\n", idle, state.LastOutputFile)
		return
	}
	fmt.Println(idle)
}

func formatDuration(seconds int64) string {
	duration := time.Duration(seconds) * time.Second
	hours := int(duration.Hours())
	minutes := int(duration.Minutes()) % 60
	secs := int(duration.Seconds()) % 60
	return fmt.Sprintf("%02d:%02d:%02d", hours, minutes, secs)
}

func exitError(err error) {
	fmt.Fprintln(os.Stderr, "remcorderctl:", err)
	os.Exit(1)
}

func exitDaemonError(err error, socketPath string) {
	if errors.Is(err, os.ErrNotExist) {
		exitError(fmt.Errorf("remcorder daemon is not running (socket %s is missing)", socketPath))
	}
	exitError(err)
}

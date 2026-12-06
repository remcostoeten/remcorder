package recorder

import (
	"context"
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/remcostoeten/remcorder/internal/clicks"
)

func TestRecordingLifecycleFinalizesOutput(t *testing.T) {
	tempDirectory := t.TempDir()
	binary := writeFakeRecorder(t, tempDirectory, `
output=""
for argument in "$@"; do output="$argument"; done
trap 'printf "finalized" > "$output"; exit 0' INT
trap ':' USR2
while true; do sleep 0.05; done
`)
	engine := testRecorder(tempDirectory, binary)

	started, err := engine.Start()
	if err != nil {
		t.Fatalf("Start() error = %v", err)
	}
	if !started.Recording || started.PID == 0 || started.OutputFile == "" {
		t.Fatalf("Start() state = %#v", started)
	}

	// Give the shell enough time to install its signal handler.
	time.Sleep(100 * time.Millisecond)
	paused, err := engine.Pause()
	if err != nil {
		t.Fatalf("Pause() error = %v", err)
	}
	if !paused.Recording || !paused.Paused {
		t.Fatalf("Pause() state = %#v", paused)
	}
	time.Sleep(50 * time.Millisecond)
	resumed, err := engine.Resume()
	if err != nil {
		t.Fatalf("Resume() error = %v", err)
	}
	if !resumed.Recording || resumed.Paused {
		t.Fatalf("Resume() state = %#v", resumed)
	}
	time.Sleep(50 * time.Millisecond)

	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	stopped, err := engine.Stop(ctx)
	if err != nil {
		t.Fatalf("Stop() error = %v", err)
	}
	if stopped.Recording {
		t.Fatalf("Stop() state = %#v, want idle", stopped)
	}
	if stopped.LastOutputFile != started.OutputFile {
		t.Fatalf("LastOutputFile = %q, want %q", stopped.LastOutputFile, started.OutputFile)
	}
	data, err := os.ReadFile(stopped.LastOutputFile)
	if err != nil {
		t.Fatalf("read finalized output: %v", err)
	}
	if string(data) != "finalized" {
		t.Fatalf("output = %q, want finalized", data)
	}
}

func TestDiscardRemovesOutput(t *testing.T) {
	tempDirectory := t.TempDir()
	binary := writeFakeRecorder(t, tempDirectory, `
output=""
for argument in "$@"; do output="$argument"; done
printf "partial" > "$output"
trap 'printf "finalized" > "$output"; exit 0' INT
while true; do sleep 0.05; done
`)
	engine := testRecorder(tempDirectory, binary)

	started, err := engine.Start()
	if err != nil {
		t.Fatalf("Start() error = %v", err)
	}
	time.Sleep(100 * time.Millisecond)

	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	discarded, err := engine.Discard(ctx)
	if err != nil {
		t.Fatalf("Discard() error = %v", err)
	}
	if discarded.Recording {
		t.Fatalf("Discard() state = %#v, want idle", discarded)
	}
	if discarded.LastOutputFile != "" {
		t.Fatalf("LastOutputFile = %q, want empty after discard", discarded.LastOutputFile)
	}
	if _, statErr := os.Stat(started.OutputFile); !os.IsNotExist(statErr) {
		t.Fatalf("output %q still exists after discard (stat err = %v)", started.OutputFile, statErr)
	}
}

func TestDurationExcludesPausedTime(t *testing.T) {
	now := time.Now()
	engine := &Recorder{
		cmd:       &exec.Cmd{Process: &os.Process{Pid: 123}},
		startedAt: now.Add(-10375 * time.Millisecond),
		paused:    true,
		pausedAt:  now.Add(-2 * time.Second),
		pausedFor: 3 * time.Second,
	}

	state := engine.stateLocked(now)
	if state.DurationSeconds != 5 {
		t.Fatalf("DurationSeconds = %d, want 5", state.DurationSeconds)
	}
	if state.ElapsedMS != 5375 {
		t.Fatalf("ElapsedMS = %d, want 5375", state.ElapsedMS)
	}
	if !state.Paused {
		t.Fatal("Paused = false, want true")
	}
}

func TestApplyStartOptions(t *testing.T) {
	audio := ""
	cursor := false
	base := Config{
		OutputDirectory: "/base",
		Capture:         "screen",
		FPS:             60,
		Audio:           "default_output",
		Codec:           "h264",
		Quality:         "very_high",
		Cursor:          true,
	}
	got := applyOptions(base, StartOptions{
		OutputDirectory: "/chosen",
		Capture:         "portal",
		FPS:             30,
		Audio:           &audio,
		Codec:           "hevc",
		Quality:         "high",
		Cursor:          &cursor,
	})

	if got.OutputDirectory != "/chosen" || got.Capture != "portal" || got.FPS != 30 {
		t.Fatalf("capture options not applied: %#v", got)
	}
	if got.Audio != "" || got.Codec != "hevc" || got.Quality != "high" || got.Cursor {
		t.Fatalf("encoding options not applied: %#v", got)
	}
}

func TestUnexpectedExitIsReported(t *testing.T) {
	tempDirectory := t.TempDir()
	binary := writeFakeRecorder(t, tempDirectory, `
echo "capture source unavailable" >&2
exit 7
`)
	engine := testRecorder(tempDirectory, binary)

	if _, err := engine.Start(); err != nil {
		t.Fatalf("Start() error = %v", err)
	}

	deadline := time.Now().Add(2 * time.Second)
	for engine.State().Recording && time.Now().Before(deadline) {
		time.Sleep(10 * time.Millisecond)
	}
	state := engine.State()
	if state.Recording {
		t.Fatal("recorder did not notice child exit")
	}
	if !strings.Contains(state.LastError, "capture source unavailable") {
		t.Fatalf("LastError = %q", state.LastError)
	}
}

func TestUnexpectedExitKeepsOnlyTheEndOfALongLog(t *testing.T) {
	tempDirectory := t.TempDir()
	binary := writeFakeRecorder(t, tempDirectory, `
count=0
while [ "$count" -lt 2000 ]; do echo "update fps: 60" >&2; count=$((count + 1)); done
echo "capture source unavailable" >&2
exit 7
`)
	engine := testRecorder(tempDirectory, binary)

	if _, err := engine.Start(); err != nil {
		t.Fatalf("Start() error = %v", err)
	}

	deadline := time.Now().Add(5 * time.Second)
	for engine.State().Recording && time.Now().Before(deadline) {
		time.Sleep(10 * time.Millisecond)
	}
	state := engine.State()
	if state.Recording {
		t.Fatal("recorder did not notice child exit")
	}
	if !strings.HasSuffix(state.LastError, "capture source unavailable") {
		t.Fatalf("LastError does not end with the failure: %q", state.LastError)
	}
	if len(state.LastError) > stderrTailLimit+200 {
		t.Fatalf("LastError is %d bytes, want at most %d", len(state.LastError), stderrTailLimit+200)
	}
	_, detail, _ := strings.Cut(state.LastError, "exit status 7: ")
	for _, line := range strings.Split(detail, "\n") {
		if line != "update fps: 60" && line != "capture source unavailable" {
			t.Fatalf("LastError holds a cut-off line: %q", line)
		}
	}
}

func testRecorder(outputDirectory, binary string) *Recorder {
	return &Recorder{
		config: Config{
			OutputDirectory: outputDirectory,
			Capture:         "screen",
			FPS:             60,
			Codec:           "h264",
			Quality:         "very_high",
			Cursor:          true,
		},
		binary: binary,
	}
}

func TestRegionCaptureForwardsTheRegionArgument(t *testing.T) {
	tempDirectory := t.TempDir()
	argumentsPath := filepath.Join(tempDirectory, "arguments")
	binary := writeFakeRecorder(t, tempDirectory, `
output=""
for argument in "$@"; do output="$argument"; done
printf '%s\n' "$@" > "`+argumentsPath+`"
trap 'printf "finalized" > "$output"; exit 0' INT
while true; do sleep 0.05; done
`)
	engine := testRecorder(tempDirectory, binary)

	if _, err := engine.StartWithOptions(StartOptions{Capture: "region", Region: "800x600+120+40"}); err != nil {
		t.Fatalf("StartWithOptions() error = %v", err)
	}
	// Give the shell enough time to install its signal handler.
	time.Sleep(150 * time.Millisecond)
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	if _, err := engine.Stop(ctx); err != nil {
		t.Fatalf("Stop() error = %v", err)
	}

	arguments, err := os.ReadFile(argumentsPath)
	if err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(string(arguments), "-region\n800x600+120+40\n") {
		t.Fatalf("arguments = %q, want -region 800x600+120+40", arguments)
	}
	if !strings.Contains(string(arguments), "-w\nregion\n") {
		t.Fatalf("arguments = %q, want -w region", arguments)
	}
	if !strings.Contains(string(arguments), "-v\nno\n") {
		t.Fatalf("arguments = %q, want -v no", arguments)
	}
}

func TestRegionCaptureRejectsAMissingOrMalformedRegion(t *testing.T) {
	tempDirectory := t.TempDir()
	binary := writeFakeRecorder(t, tempDirectory, "sleep 5\n")
	engine := testRecorder(tempDirectory, binary)

	for _, region := range []string{"", "not-a-region", "800x600", "800x600+120"} {
		if _, err := engine.StartWithOptions(StartOptions{Capture: "region", Region: region}); err == nil {
			t.Fatalf("StartWithOptions(region=%q) error = nil, want a validation error", region)
		}
	}
}

func writeFakeRecorder(t *testing.T, directory, body string) string {
	t.Helper()
	path := filepath.Join(directory, "fake-gpu-screen-recorder")
	script := "#!/bin/sh\n" + body
	if err := os.WriteFile(path, []byte(script), 0o700); err != nil {
		t.Fatal(err)
	}
	return path
}

func TestRenameMovesTheLastOutput(t *testing.T) {
	tempDirectory := t.TempDir()
	binary := writeFakeRecorder(t, tempDirectory, `
output=""
for argument in "$@"; do output="$argument"; done
trap 'printf "finalized" > "$output"; exit 0' INT
while true; do sleep 0.05; done
`)
	engine := testRecorder(tempDirectory, binary)

	if _, err := engine.Rename("nothing"); !errors.Is(err, ErrNothingToRename) {
		t.Fatalf("Rename() before any recording error = %v, want ErrNothingToRename", err)
	}

	started, err := engine.Start()
	if err != nil {
		t.Fatalf("Start() error = %v", err)
	}
	time.Sleep(100 * time.Millisecond)
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	if _, err := engine.Stop(ctx); err != nil {
		t.Fatalf("Stop() error = %v", err)
	}

	renamed, err := engine.Rename("demo clip")
	if err != nil {
		t.Fatalf("Rename() error = %v", err)
	}
	want := filepath.Join(filepath.Dir(started.OutputFile), "demo clip"+filepath.Ext(started.OutputFile))
	if renamed.LastOutputFile != want {
		t.Fatalf("LastOutputFile = %q, want %q", renamed.LastOutputFile, want)
	}
	if _, err := os.Stat(started.OutputFile); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("original file still present: %v", err)
	}
	data, err := os.ReadFile(want)
	if err != nil || string(data) != "finalized" {
		t.Fatalf("renamed file = %q, %v", data, err)
	}

	if err := os.WriteFile(filepath.Join(tempDirectory, "taken.mp4"), nil, 0o644); err != nil {
		t.Fatal(err)
	}
	if _, err := engine.Rename("taken.mp4"); err == nil {
		t.Fatal("Rename() onto an existing file succeeded, want error")
	}
	if _, err := engine.Rename("   "); err == nil {
		t.Fatal("Rename() with an empty name succeeded, want error")
	}
}

func TestRenameCarriesTheClickLog(t *testing.T) {
	tempDirectory := t.TempDir()
	binary := writeFakeRecorder(t, tempDirectory, `
output=""
for argument in "$@"; do output="$argument"; done
trap 'printf "finalized" > "$output"; exit 0' INT
while true; do sleep 0.05; done
`)
	engine := testRecorder(tempDirectory, binary)
	started, err := engine.Start()
	if err != nil {
		t.Fatalf("Start() error = %v", err)
	}
	time.Sleep(100 * time.Millisecond)
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	if _, err := engine.Stop(ctx); err != nil {
		t.Fatalf("Stop() error = %v", err)
	}
	if err := clicks.WriteSidecar(started.OutputFile, clicks.Sidecar{Capture: "screen"}); err != nil {
		t.Fatal(err)
	}

	renamed, err := engine.Rename("tutorial")
	if err != nil {
		t.Fatalf("Rename() error = %v", err)
	}
	if _, err := os.Stat(clicks.SidecarPath(started.OutputFile)); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("old click log still present: %v", err)
	}
	sidecar, err := clicks.ReadSidecar(renamed.LastOutputFile)
	if err != nil || sidecar.Capture != "screen" {
		t.Fatalf("ReadSidecar(%q) = %#v, %v", renamed.LastOutputFile, sidecar, err)
	}
}

func TestResolveCodecFallsBackToSupportedCodec(t *testing.T) {
	nvidia := map[string]bool{"h264": true, "hevc": true}
	if got := resolveCodec("vp9", nvidia); got != "h264" {
		t.Fatalf("resolveCodec(vp9) = %q, want h264", got)
	}
	if got := resolveCodec("hevc", nvidia); got != "hevc" {
		t.Fatalf("resolveCodec(hevc) = %q, want hevc", got)
	}
	if got := resolveCodec("vp9", nil); got != "vp9" {
		t.Fatalf("resolveCodec(vp9, unknown) = %q, want vp9", got)
	}
}

func TestCaptureArgumentsForwardApplicationAudio(t *testing.T) {
	tests := []struct {
		name  string
		audio string
		want  string
	}{
		{name: "one application", audio: "app:firefox", want: "app:firefox"},
		{name: "every application except one", audio: "app-inverse:discord", want: "app-inverse:discord"},
		{name: "an application with the microphone", audio: "default_input|app:firefox", want: "default_input|app:firefox"},
		{name: "spaces and empty sources are dropped", audio: " app:Brave | |default_input ", want: "app:Brave|default_input"},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			config := testRecorder(t.TempDir(), "/bin/false").config
			config.Audio = test.audio
			if err := validateConfig(config); err != nil {
				t.Fatalf("validateConfig() error = %v", err)
			}
			arguments := strings.Join(captureArguments(config), "\n") + "\n"
			if !strings.Contains(arguments, "-a\n"+test.want+"\n") {
				t.Fatalf("arguments = %q, want -a %q", arguments, test.want)
			}
		})
	}
}

func TestCaptureArgumentsSkipBlankAudio(t *testing.T) {
	config := testRecorder(t.TempDir(), "/bin/false").config
	config.Audio = " | "
	for _, argument := range captureArguments(config) {
		if argument == "-a" {
			t.Fatalf("blank audio %q produced an -a argument", config.Audio)
		}
	}
}

func TestApplicationAudioNeedsAName(t *testing.T) {
	for _, audio := range []string{"app:", "default_input|app-inverse: ", "app:firefox|app-inverse:discord"} {
		config := testRecorder(t.TempDir(), "/bin/false").config
		config.Audio = audio
		if err := validateConfig(config); err == nil {
			t.Fatalf("validateConfig() accepted %q", audio)
		}
	}
}

func TestApplicationAudioAddsTheSource(t *testing.T) {
	tests := []struct {
		audio       string
		application string
		except      bool
		want        string
	}{
		{audio: "", application: "firefox", want: "app:firefox"},
		{audio: "default_input", application: " mpv ", want: "default_input|app:mpv"},
		{audio: "default_input|", application: "discord", except: true, want: "default_input|app-inverse:discord"},
	}
	for _, test := range tests {
		if got := ApplicationAudio(test.audio, test.application, test.except); got != test.want {
			t.Fatalf("ApplicationAudio(%q, %q, %v) = %q, want %q", test.audio, test.application, test.except, got, test.want)
		}
	}
}

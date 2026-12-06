package recorder

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"net"
	"os"
	"os/signal"
	"path/filepath"
	"strings"
	"sync/atomic"
	"syscall"
	"testing"
	"time"
)

func replayRecorder(t *testing.T) (*Recorder, string) {
	t.Helper()
	tempDirectory := t.TempDir()
	runtimeDirectory, err := os.MkdirTemp("", "rc")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = os.RemoveAll(runtimeDirectory) })
	t.Setenv("XDG_RUNTIME_DIR", runtimeDirectory)
	t.Setenv("REMCORDER_FAKE_RECORDER", tempDirectory)
	binary := writeFakeRecorder(t, tempDirectory, `exec "`+os.Args[0]+`" -test.run='^TestFakeReplayRecorder$' -- "$@"
`)
	engine := testRecorder(filepath.Join(tempDirectory, "recordings"), binary)
	engine.replayIPCSupport = true
	engine.firstFrameSupport = true
	return engine, tempDirectory
}

func TestFakeReplayRecorder(t *testing.T) {
	directory := os.Getenv("REMCORDER_FAKE_RECORDER")
	if directory == "" {
		t.Skip("only runs as the fake gpu-screen-recorder")
	}
	arguments := flag.Args()
	mode, socket, output := "record", "", arguments[len(arguments)-1]
	for index, argument := range arguments[:len(arguments)-1] {
		switch argument {
		case "-r":
			mode = "replay"
		case "-ipc":
			socket = arguments[index+1]
		}
	}
	interrupts := make(chan os.Signal, 1)
	signal.Notify(interrupts, syscall.SIGINT)
	writeArguments := func() {
		_ = os.WriteFile(filepath.Join(directory, "arguments-"+mode), []byte(strings.Join(arguments, "\n")+"\n"), 0o644)
	}
	if mode == "record" {
		writeArguments()
		<-interrupts
		_ = os.WriteFile(output, []byte("finalized"), 0o644)
		os.Exit(0)
	}

	listener, err := net.Listen("unix", socket)
	if err != nil {
		os.Exit(4)
	}
	writeArguments()
	saveDelay, _ := time.ParseDuration(os.Getenv("REMCORDER_FAKE_SAVE_DELAY"))
	var saves atomic.Int32
	go func() {
		for {
			conn, err := listener.Accept()
			if err != nil {
				return
			}
			go func() {
				defer conn.Close()
				request, err := bufio.NewReader(conn).ReadString('\n')
				if err != nil || !strings.Contains(request, `"save-replay"`) {
					return
				}
				time.Sleep(saveDelay)
				path := filepath.Join(output, fmt.Sprintf("Replay_%d.mp4", saves.Add(1)))
				_ = os.WriteFile(path, []byte("replay"), 0o644)
				reply, _ := json.Marshal(map[string]any{"id": 1, "result": "ok", "data": path})
				_, _ = conn.Write(append(reply, '\n'))
			}()
		}
	}()
	<-interrupts
	_ = listener.Close()
	_ = os.WriteFile(filepath.Join(directory, "replay-stopped"), nil, 0o644)
	os.Exit(0)
}

func TestReplaySavesTheBufferAsTheLastRecording(t *testing.T) {
	engine, tempDirectory := replayRecorder(t)
	recordings := filepath.Join(tempDirectory, "recordings")
	if err := os.MkdirAll(recordings, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(recordings, "earlier.mp4"), []byte("earlier"), 0o644); err != nil {
		t.Fatal(err)
	}

	state, err := engine.StartReplay(StartOptions{ReplaySeconds: 60})
	if err != nil {
		t.Fatalf("StartReplay() error = %v", err)
	}
	if !state.Replay || state.ReplaySeconds != 60 || state.Recording {
		t.Fatalf("StartReplay() state = %#v", state)
	}
	if _, err := engine.StartReplay(StartOptions{}); !errors.Is(err, ErrReplayActive) {
		t.Fatalf("second StartReplay() error = %v, want ErrReplayActive", err)
	}
	time.Sleep(150 * time.Millisecond)

	arguments, err := os.ReadFile(filepath.Join(tempDirectory, "arguments-replay"))
	if err != nil {
		t.Fatalf("replay never started: %v", err)
	}
	if !strings.Contains(string(arguments), "-r\n60\n-ipc\n") || !strings.HasSuffix(string(arguments), "-o\n"+recordings+"\n") {
		t.Fatalf("replay arguments = %q", arguments)
	}

	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	saved, err := engine.SaveReplay(ctx)
	if err != nil {
		t.Fatalf("SaveReplay() error = %v", err)
	}
	if saved.LastOutputFile != filepath.Join(recordings, "Replay_1.mp4") {
		t.Fatalf("LastOutputFile = %q, want the saved replay", saved.LastOutputFile)
	}
	if !saved.Replay || saved.ReplaySaving || saved.ReplaySaves != 1 {
		t.Fatalf("SaveReplay() state = %#v, want the buffer still armed", saved)
	}

	second, err := engine.SaveReplay(ctx)
	if err != nil {
		t.Fatalf("second SaveReplay() error = %v", err)
	}
	if second.LastOutputFile != filepath.Join(recordings, "Replay_2.mp4") || second.ReplaySaves != 2 {
		t.Fatalf("second SaveReplay() state = %#v", second)
	}

	stopped, err := engine.StopReplay(ctx)
	if err != nil {
		t.Fatalf("StopReplay() error = %v", err)
	}
	if stopped.Replay {
		t.Fatalf("StopReplay() state = %#v, want the buffer off", stopped)
	}
	if _, err := engine.SaveReplay(ctx); !errors.Is(err, ErrReplayInactive) {
		t.Fatalf("SaveReplay() after stop error = %v, want ErrReplayInactive", err)
	}
	if _, err := engine.StopReplay(ctx); !errors.Is(err, ErrReplayInactive) {
		t.Fatalf("StopReplay() after stop error = %v, want ErrReplayInactive", err)
	}
}

func TestStartingARecordingStopsTheReplay(t *testing.T) {
	engine, tempDirectory := replayRecorder(t)
	if _, err := engine.StartReplay(StartOptions{}); err != nil {
		t.Fatalf("StartReplay() error = %v", err)
	}
	time.Sleep(150 * time.Millisecond)

	state, err := engine.Start()
	if err != nil {
		t.Fatalf("Start() error = %v", err)
	}
	if !state.Recording || state.Replay {
		t.Fatalf("Start() state = %#v, want recording without replay", state)
	}
	if _, err := os.Stat(filepath.Join(tempDirectory, "replay-stopped")); err != nil {
		t.Fatalf("the replay buffer was not stopped: %v", err)
	}
	if _, err := engine.StartReplay(StartOptions{}); !errors.Is(err, ErrAlreadyRecording) {
		t.Fatalf("StartReplay() while recording error = %v, want ErrAlreadyRecording", err)
	}

	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	time.Sleep(100 * time.Millisecond)
	if _, err := engine.Stop(ctx); err != nil {
		t.Fatalf("Stop() error = %v", err)
	}
}

func TestReplayUsesTheProfileLengthAndRejectsOutOfRange(t *testing.T) {
	engine, _ := replayRecorder(t)
	if _, _, err := engine.Configure(StartOptions{ReplaySeconds: 120}); err != nil {
		t.Fatalf("Configure() error = %v", err)
	}
	state, err := engine.StartReplay(StartOptions{})
	if err != nil {
		t.Fatalf("StartReplay() error = %v", err)
	}
	if state.ReplaySeconds != 120 {
		t.Fatalf("ReplaySeconds = %d, want the profile's 120", state.ReplaySeconds)
	}
	if _, err := engine.StopReplay(context.Background()); err != nil {
		t.Fatalf("StopReplay() error = %v", err)
	}

	for _, seconds := range []int{2, MaxReplaySeconds + 1} {
		if _, err := engine.StartReplay(StartOptions{ReplaySeconds: seconds}); err == nil {
			t.Fatalf("StartReplay() accepted %d seconds", seconds)
		}
	}
}

func TestReplayDefaultsToThirtySeconds(t *testing.T) {
	engine, _ := replayRecorder(t)
	state, err := engine.StartReplay(StartOptions{})
	if err != nil {
		t.Fatalf("StartReplay() error = %v", err)
	}
	if state.ReplaySeconds != DefaultReplaySeconds {
		t.Fatalf("ReplaySeconds = %d, want %d", state.ReplaySeconds, DefaultReplaySeconds)
	}
	if _, err := engine.StopReplay(context.Background()); err != nil {
		t.Fatalf("StopReplay() error = %v", err)
	}
}

func TestReplayThatExitsReportsTheError(t *testing.T) {
	tempDirectory := t.TempDir()
	binary := writeFakeRecorder(t, tempDirectory, `
echo "no capture backend" >&2
exit 3
`)
	engine := testRecorder(tempDirectory, binary)
	engine.replayIPCSupport = true
	if _, err := engine.StartReplay(StartOptions{}); err != nil {
		t.Fatalf("StartReplay() error = %v", err)
	}

	deadline := time.Now().Add(3 * time.Second)
	for engine.State().Replay {
		if time.Now().After(deadline) {
			t.Fatal("the replay buffer still shows as armed after its process exited")
		}
		time.Sleep(20 * time.Millisecond)
	}
	if state := engine.State(); !strings.Contains(state.LastError, "no capture backend") {
		t.Fatalf("LastError = %q, want the recorder's stderr", state.LastError)
	}
}

func TestAnInvalidStartKeepsTheReplayRunning(t *testing.T) {
	engine, _ := replayRecorder(t)
	if _, err := engine.StartReplay(StartOptions{}); err != nil {
		t.Fatalf("StartReplay() error = %v", err)
	}
	if _, err := engine.StartWithOptions(StartOptions{Capture: CaptureRegion}); err == nil {
		t.Fatal("StartWithOptions() accepted a region capture without a region")
	}
	if !engine.State().Replay {
		t.Fatal("a rejected start stopped the replay buffer")
	}
	if _, err := engine.StopReplay(context.Background()); err != nil {
		t.Fatalf("StopReplay() error = %v", err)
	}
}

func TestStoppingReplayWaitsForTheSaveInProgress(t *testing.T) {
	engine, tempDirectory := replayRecorder(t)
	t.Setenv("REMCORDER_FAKE_SAVE_DELAY", "400ms")
	if _, err := engine.StartReplay(StartOptions{}); err != nil {
		t.Fatalf("StartReplay() error = %v", err)
	}

	saved := make(chan error, 1)
	go func() {
		_, err := engine.SaveReplay(context.Background())
		saved <- err
	}()
	deadline := time.Now().Add(2 * time.Second)
	for !engine.State().ReplaySaving {
		if time.Now().After(deadline) {
			t.Fatal("the save never started")
		}
		time.Sleep(10 * time.Millisecond)
	}
	if _, err := engine.SaveReplay(context.Background()); !errors.Is(err, ErrReplaySaving) {
		t.Fatalf("concurrent SaveReplay() error = %v, want ErrReplaySaving", err)
	}

	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	stopped, err := engine.StopReplay(ctx)
	if err != nil {
		t.Fatalf("StopReplay() error = %v", err)
	}
	if err := <-saved; err != nil {
		t.Fatalf("SaveReplay() error = %v", err)
	}
	want := filepath.Join(tempDirectory, "recordings", "Replay_1.mp4")
	if stopped.Replay || stopped.ReplaySaves != 1 || stopped.LastOutputFile != want {
		t.Fatalf("StopReplay() state = %#v, want the interrupted save registered", stopped)
	}
}

func TestSlowReplaySaveIsRegisteredAfterTheRequestTimesOut(t *testing.T) {
	engine, tempDirectory := replayRecorder(t)
	t.Setenv("REMCORDER_FAKE_SAVE_DELAY", "500ms")
	if _, err := engine.StartReplay(StartOptions{}); err != nil {
		t.Fatalf("StartReplay() error = %v", err)
	}

	ctx, cancel := context.WithTimeout(context.Background(), 50*time.Millisecond)
	defer cancel()
	if _, err := engine.SaveReplay(ctx); !errors.Is(err, ErrReplayStillSaving) {
		t.Fatalf("SaveReplay() error = %v, want ErrReplayStillSaving", err)
	}

	deadline := time.Now().Add(3 * time.Second)
	for engine.State().ReplaySaves != 1 {
		if time.Now().After(deadline) {
			t.Fatal("the slow save was never registered")
		}
		time.Sleep(20 * time.Millisecond)
	}
	if state := engine.State(); state.LastOutputFile != filepath.Join(tempDirectory, "recordings", "Replay_1.mp4") || state.ReplaySaving {
		t.Fatalf("state after the slow save = %#v", state)
	}
	if _, err := engine.StopReplay(context.Background()); err != nil {
		t.Fatalf("StopReplay() error = %v", err)
	}
}

func TestPreparingASelectionStopsTheReplay(t *testing.T) {
	engine, tempDirectory := replayRecorder(t)
	if _, err := engine.StartReplay(StartOptions{}); err != nil {
		t.Fatalf("StartReplay() error = %v", err)
	}
	waitForFile(t, filepath.Join(tempDirectory, "arguments-replay"))

	state, err := engine.PrepareSelection()
	if err != nil {
		t.Fatalf("PrepareSelection() error = %v", err)
	}
	if state.Replay || !state.Selecting {
		t.Fatalf("PrepareSelection() state = %#v, want selecting without replay", state)
	}
	if _, err := os.Stat(filepath.Join(tempDirectory, "replay-stopped")); err != nil {
		t.Fatalf("the replay buffer was still running when the picker opened: %v", err)
	}
	if _, err := engine.CancelSelection(); err != nil {
		t.Fatalf("CancelSelection() error = %v", err)
	}
}

func TestReplayNeedsIPCSupport(t *testing.T) {
	engine := testRecorder(t.TempDir(), "gpu-screen-recorder")
	if _, err := engine.StartReplay(StartOptions{}); !errors.Is(err, ErrReplayUnsupported) {
		t.Fatalf("StartReplay() error = %v, want ErrReplayUnsupported", err)
	}
}

func TestReplayReplyNeedsTheSavedPath(t *testing.T) {
	path, err := parseReplayReply([]byte(`{"id":1,"result":"ok","data":"/videos/Replay.mp4"}`))
	if err != nil || path != "/videos/Replay.mp4" {
		t.Fatalf("parseReplayReply(ok) = %q, %v", path, err)
	}
	for _, reply := range []string{
		`{"id":1,"result":"error","data":"replay buffer is empty"}`,
		`{"id":1,"result":"ok"}`,
		`not json`,
	} {
		if _, err := parseReplayReply([]byte(reply)); err == nil {
			t.Fatalf("parseReplayReply(%s) accepted the reply", reply)
		}
	}
}

func TestStaleStatesAreNotPublishedAfterNewerOnes(t *testing.T) {
	engine := testRecorder(t.TempDir(), "gpu-screen-recorder")
	var published []State
	engine.SetStateListener(func(state State) { published = append(published, state) })

	engine.mu.Lock()
	engine.stateRevision = 1
	engine.publishedRevision = 5
	engine.unlockAndPublish()
	if len(published) != 1 {
		t.Fatalf("published %d states, want the stale one dropped", len(published))
	}

	engine.mu.Lock()
	engine.stateRevision = 5
	engine.unlockAndPublish()
	if len(published) != 2 {
		t.Fatalf("published %d states, want the newer one delivered", len(published))
	}
}

func waitForFile(t *testing.T, path string) {
	t.Helper()
	deadline := time.Now().Add(3 * time.Second)
	for {
		if _, err := os.Stat(path); err == nil {
			return
		}
		if time.Now().After(deadline) {
			t.Fatalf("%s never appeared", path)
		}
		time.Sleep(10 * time.Millisecond)
	}
}

func TestReplayRecordsTheProfileApplicationAudio(t *testing.T) {
	engine, tempDirectory := replayRecorder(t)
	application := "default_input|app-inverse:discord"
	if _, _, err := engine.Configure(StartOptions{Audio: &application}); err != nil {
		t.Fatalf("Configure() error = %v", err)
	}
	if _, err := engine.StartReplay(StartOptions{}); err != nil {
		t.Fatalf("StartReplay() error = %v", err)
	}
	argumentsPath := filepath.Join(tempDirectory, "arguments-replay")
	waitForFile(t, argumentsPath)
	if _, err := engine.StopReplay(context.Background()); err != nil {
		t.Fatalf("StopReplay() error = %v", err)
	}
	arguments, err := os.ReadFile(argumentsPath)
	if err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(string(arguments), "-a\n"+application+"\n") {
		t.Fatalf("replay arguments = %q, want -a %q", arguments, application)
	}
}

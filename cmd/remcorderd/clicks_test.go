package main

import (
	"errors"
	"os"
	"path/filepath"
	"sync"
	"testing"
	"time"

	"github.com/remcostoeten/remcorder/internal/clicks"
	"github.com/remcostoeten/remcorder/internal/recorder"
)

type fakePointer struct {
	mu       sync.Mutex
	source   string
	screens  map[string]clicks.Area
	order    []string
	started  chan clicks.Area
	stopped  chan struct{}
	startErr error
}

func newFakePointer(source string) *fakePointer {
	return &fakePointer{source: source, started: make(chan clicks.Area, 4), stopped: make(chan struct{}, 4)}
}

func (p *fakePointer) Start(fallback clicks.Area) (string, error) {
	p.started <- fallback
	if p.startErr != nil {
		return "", p.startErr
	}
	return p.source, nil
}

func (p *fakePointer) Stop() {
	p.stopped <- struct{}{}
}

func (p *fakePointer) Screens() (map[string]clicks.Area, []string) {
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.screens, p.order
}

func monitorList() []recorder.Monitor {
	return []recorder.Monitor{{Name: "DP-1", Width: 3840, Height: 2160}, {Name: "HDMI-A-1", Width: 1920, Height: 1080}}
}

func trackerFor(t *testing.T, pointer *fakePointer) *clickTracker {
	t.Helper()
	tracker := newClickTracker(pointer, monitorList, t.Logf)
	tracker.duration = func(string) (time.Duration, bool) { return 0, false }
	t.Cleanup(tracker.close)
	return tracker
}

func waitStarted(t *testing.T, pointer *fakePointer) clicks.Area {
	t.Helper()
	select {
	case area := <-pointer.started:
		return area
	case <-time.After(2 * time.Second):
		t.Fatal("pointer input never started")
		return clicks.Area{}
	}
}

func waitSource(t *testing.T, tracker *clickTracker, want string) {
	t.Helper()
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		tracker.mu.Lock()
		source := tracker.source
		tracker.mu.Unlock()
		if source == want {
			return
		}
		time.Sleep(5 * time.Millisecond)
	}
	t.Fatalf("source never became %q", want)
}

func recordingState(output string, elapsed time.Duration, observed time.Time, paused bool) recorder.State {
	return recorder.State{
		Recording:  true,
		Paused:     paused,
		OutputFile: output,
		ElapsedMS:  elapsed.Milliseconds(),
		ObservedAt: observed.Format(time.RFC3339Nano),
		Capture:    recorder.CaptureRegion,
		Region:     "800x600+100+50",
	}
}

func TestClickTrackerWritesRegionSidecarAcrossPause(t *testing.T) {
	pointer := newFakePointer(clicks.SourceKWin)
	tracker := trackerFor(t, pointer)
	output := filepath.Join(t.TempDir(), "clip.webm")
	start := time.Now()

	tracker.observe(recordingState(output, 0, start, false))
	if fallback := waitStarted(t, pointer); fallback != (clicks.Area{X: 100, Y: 50, Width: 800, Height: 600}) {
		t.Fatalf("fallback area = %#v", fallback)
	}
	waitSource(t, tracker, clicks.SourceKWin)
	tracker.add(clicks.Sample{At: start.Add(time.Second), Kind: clicks.KindPress, Button: "left", X: 300, Y: 250})
	tracker.observe(recordingState(output, 2*time.Second, start.Add(2*time.Second), true))
	tracker.add(clicks.Sample{At: start.Add(3 * time.Second), Kind: clicks.KindPress, Button: "left", X: 1, Y: 1})
	tracker.observe(recordingState(output, 2*time.Second, start.Add(5*time.Second), false))
	tracker.add(clicks.Sample{At: start.Add(6 * time.Second), Kind: clicks.KindPress, Button: "right", X: 400, Y: 300})
	tracker.observe(recorder.State{LastOutputFile: output, ObservedAt: start.Add(7 * time.Second).Format(time.RFC3339Nano)})

	sidecar, err := clicks.ReadSidecar(output)
	if err != nil {
		t.Fatal(err)
	}
	if sidecar.Source != clicks.SourceKWin || sidecar.Capture != recorder.CaptureRegion || sidecar.Area != (clicks.Area{X: 100, Y: 50, Width: 800, Height: 600}) {
		t.Fatalf("sidecar header = %#v", sidecar)
	}
	if len(sidecar.Events) != 2 || sidecar.Events[0].Seconds != 1 || sidecar.Events[1].Seconds != 3 || sidecar.Events[1].Button != "right" {
		t.Fatalf("sidecar events = %#v", sidecar.Events)
	}
}

func TestClickTrackerMapsTheAutomaticMonitorThroughKWin(t *testing.T) {
	pointer := newFakePointer(clicks.SourceKWin)
	pointer.screens = map[string]clicks.Area{"HDMI-A-1": {X: 0, Y: 0, Width: 1920, Height: 1080}, "DP-1": {X: 1920, Y: 0, Width: 2560, Height: 1440}}
	pointer.order = []string{"HDMI-A-1", "DP-1"}
	tracker := trackerFor(t, pointer)
	output := filepath.Join(t.TempDir(), "screen.mp4")
	state := recordingState(output, 0, time.Now(), false)
	state.Capture, state.Region = "screen", ""

	tracker.observe(state)
	if fallback := waitStarted(t, pointer); fallback != (clicks.Area{Width: 3840, Height: 2160}) {
		t.Fatalf("fallback area = %#v", fallback)
	}
	waitSource(t, tracker, clicks.SourceKWin)
	tracker.observe(recorder.State{LastOutputFile: output})

	sidecar, err := clicks.ReadSidecar(output)
	if err != nil {
		t.Fatal(err)
	}
	if sidecar.Area != (clicks.Area{X: 1920, Width: 2560, Height: 1440}) {
		t.Fatalf("area = %#v, want DP-1 from KWin", sidecar.Area)
	}
}

func TestClickTrackerSkipsPortalAndDiscardedRecordings(t *testing.T) {
	pointer := newFakePointer(clicks.SourceEvdev)
	tracker := trackerFor(t, pointer)
	directory := t.TempDir()

	portal := filepath.Join(directory, "window.webm")
	state := recordingState(portal, 0, time.Now(), false)
	state.Capture = recorder.CapturePortal
	tracker.observe(state)
	tracker.observe(recorder.State{LastOutputFile: portal})
	if _, err := os.Stat(clicks.SidecarPath(portal)); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("portal recording got a click log: %v", err)
	}

	discarded := filepath.Join(directory, "discarded.webm")
	tracker.observe(recordingState(discarded, 0, time.Now(), false))
	waitStarted(t, pointer)
	waitSource(t, tracker, clicks.SourceEvdev)
	tracker.observe(recorder.State{LastOutputFile: portal})
	if _, err := os.Stat(clicks.SidecarPath(discarded)); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("discarded recording got a click log: %v", err)
	}
}

func TestClickTrackerWritesTheSavedReplayWindow(t *testing.T) {
	pointer := newFakePointer(clicks.SourceEvdev)
	tracker := trackerFor(t, pointer)
	tracker.duration = func(string) (time.Duration, bool) { return 4 * time.Second, true }
	saved := filepath.Join(t.TempDir(), "Replay_2026-12-06.mp4")
	replay := recorder.State{Replay: true, ReplaySeconds: 30, Capture: "HDMI-A-1"}

	tracker.observe(replay)
	if fallback := waitStarted(t, pointer); fallback != (clicks.Area{Width: 1920, Height: 1080}) {
		t.Fatalf("fallback area = %#v", fallback)
	}
	waitSource(t, tracker, clicks.SourceEvdev)
	now := time.Now()
	tracker.add(clicks.Sample{At: now.Add(-10 * time.Second), Kind: clicks.KindPress, Button: "left", X: 1, Y: 1})
	tracker.add(clicks.Sample{At: now.Add(-time.Second), Kind: clicks.KindPress, Button: "left", X: 500, Y: 400})

	saving := replay
	saving.ReplaySaving = true
	tracker.observe(saving)
	done := replay
	done.ReplaySaves = 1
	done.LastOutputFile = saved
	tracker.observe(done)

	sidecar, err := clicks.ReadSidecar(saved)
	if err != nil {
		t.Fatal(err)
	}
	if sidecar.Source != clicks.SourceEvdev || len(sidecar.Events) != 1 || sidecar.Events[0].X != 500 {
		t.Fatalf("sidecar = %#v", sidecar)
	}
	if at := sidecar.Events[0].Seconds; at < 2.9 || at > 3.1 {
		t.Fatalf("event at %v, want about 3s into the 4s replay", at)
	}
}

func TestClickTrackerLimitsAnUnprobedReplayToWhatWasBuffered(t *testing.T) {
	pointer := newFakePointer(clicks.SourceEvdev)
	tracker := trackerFor(t, pointer)
	saved := filepath.Join(t.TempDir(), "Replay_2026-12-06.mp4")
	replay := recorder.State{Replay: true, ReplaySeconds: 30, Capture: "HDMI-A-1"}

	tracker.observe(replay)
	waitStarted(t, pointer)
	waitSource(t, tracker, clicks.SourceEvdev)
	tracker.add(clicks.Sample{At: time.Now(), Kind: clicks.KindPress, Button: "left", X: 500, Y: 400})

	saving := replay
	saving.ReplaySaving = true
	tracker.observe(saving)
	done := replay
	done.ReplaySaves = 1
	done.LastOutputFile = saved
	tracker.observe(done)

	sidecar, err := clicks.ReadSidecar(saved)
	if err != nil {
		t.Fatal(err)
	}
	if len(sidecar.Events) != 1 || sidecar.Events[0].Seconds > 1 {
		t.Fatalf("events = %#v, want one click near the start of a replay that buffered for under a second", sidecar.Events)
	}
}

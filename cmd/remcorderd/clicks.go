package main

import (
	"os/exec"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/remcostoeten/remcorder/internal/clicks"
	"github.com/remcostoeten/remcorder/internal/recorder"
)

const replayLogSlack = 5 * time.Second

type pointerInput interface {
	Start(fallback clicks.Area) (string, error)
	Stop()
	Screens() (map[string]clicks.Area, []string)
}

type captureTarget struct {
	capture  string
	region   string
	monitor  string
	fallback clicks.Area
}

type recordingClicks struct {
	output string
	target captureTarget
	log    clicks.Log
}

type replayClicks struct {
	target    captureTarget
	seconds   int
	log       *clicks.ReplayLog
	saves     int
	savedAt   time.Time
	startedAt time.Time
}

type clickTracker struct {
	input    pointerInput
	monitors func() []recorder.Monitor
	duration func(path string) (time.Duration, bool)
	logf     func(format string, args ...any)

	mu        sync.Mutex
	recording *recordingClicks
	replay    *replayClicks
	source    string
	skipped   string

	switchMu sync.Mutex
	desired  *captureTarget
	running  *captureTarget
	failed   *captureTarget
	signal   chan struct{}
	done     chan struct{}
	closed   bool
}

func newClickTracker(input pointerInput, monitors func() []recorder.Monitor, logf func(string, ...any)) *clickTracker {
	tracker := &clickTracker{
		input:    input,
		monitors: monitors,
		duration: probeDuration,
		logf:     logf,
		signal:   make(chan struct{}, 1),
		done:     make(chan struct{}),
	}
	go tracker.run()
	return tracker
}

func (t *clickTracker) add(sample clicks.Sample) {
	t.mu.Lock()
	recording, replay := t.recording, t.replay
	t.mu.Unlock()
	if recording != nil {
		recording.log.Add(sample)
	}
	if replay != nil {
		replay.log.Add(sample)
	}
}

func (t *clickTracker) observe(state recorder.State) {
	now := time.Now()
	observed, err := time.Parse(time.RFC3339Nano, state.ObservedAt)
	if err != nil {
		observed = now
	}

	t.mu.Lock()
	var target *captureTarget
	if state.Recording && state.OutputFile != "" {
		if t.recording == nil || t.recording.output != state.OutputFile {
			t.recording = nil
			if resolved, ok := t.resolveTarget(state.Capture, state.Region); ok {
				t.recording = &recordingClicks{output: state.OutputFile, target: resolved}
			}
		}
		if t.recording != nil {
			running := !state.Paused && !state.AwaitingFirstFrame
			t.recording.log.Sync(time.Duration(state.ElapsedMS)*time.Millisecond, observed, running)
			target = &t.recording.target
		}
	} else if t.recording != nil {
		finished := t.recording
		t.recording = nil
		if state.LastOutputFile == finished.output {
			t.writeLocked(finished.output, finished.target, finished.log.Events())
		}
	}

	if state.Replay {
		if t.replay == nil {
			if resolved, ok := t.resolveTarget(state.Capture, state.Region); ok {
				keep := time.Duration(state.ReplaySeconds)*time.Second + replayLogSlack
				t.replay = &replayClicks{target: resolved, seconds: state.ReplaySeconds, log: clicks.NewReplayLog(keep), saves: state.ReplaySaves, startedAt: now}
			}
		}
		if t.replay != nil {
			t.observeReplayLocked(state, now)
			target = &t.replay.target
		}
	} else {
		t.replay = nil
	}
	t.mu.Unlock()

	t.want(target)
}

func (t *clickTracker) observeReplayLocked(state recorder.State, now time.Time) {
	replay := t.replay
	switch {
	case state.ReplaySaves > replay.saves:
		replay.saves = state.ReplaySaves
		end := replay.savedAt
		if end.IsZero() {
			end = now
		}
		replay.savedAt = time.Time{}
		length := time.Duration(replay.seconds) * time.Second
		if probed, ok := t.duration(state.LastOutputFile); ok {
			length = probed
		} else if buffered := end.Sub(replay.startedAt); buffered > 0 && buffered < length {
			length = buffered
		}
		if state.LastOutputFile != "" {
			t.writeLocked(state.LastOutputFile, replay.target, replay.log.Window(end, length))
		}
	case state.ReplaySaving && replay.savedAt.IsZero():
		replay.savedAt = now
	case !state.ReplaySaving:
		replay.savedAt = time.Time{}
	}
}

func (t *clickTracker) resolveTarget(capture, region string) (captureTarget, bool) {
	target := captureTarget{capture: capture, region: region}
	switch capture {
	case recorder.CaptureRegion:
		area, err := clicks.ParseRegion(region)
		if err != nil {
			t.logf("click log skipped: %v", err)
			return target, false
		}
		target.fallback = area
		return target, true
	case recorder.CapturePortal:
		t.logSkip("click log skipped: portal window captures have no fixed position on screen to map clicks to")
		return target, false
	}
	monitors := t.monitors()
	for index, monitor := range monitors {
		if monitor.Name == capture || (capture == "screen" && index == 0) {
			target.monitor = monitor.Name
			target.fallback = clicks.Area{Width: float64(monitor.Width), Height: float64(monitor.Height)}
			return target, true
		}
	}
	t.logSkip("click log skipped: capture source " + strconv.Quote(capture) + " is not a monitor or region")
	return target, false
}

func (t *clickTracker) logSkip(message string) {
	if t.skipped == message {
		return
	}
	t.skipped = message
	t.logf("%s", message)
}

func (t *clickTracker) writeLocked(video string, target captureTarget, events []clicks.Event) {
	if t.source == "" {
		t.logf("click log skipped for %s: mouse input was unavailable", video)
		return
	}
	area, ok := t.areaFor(target)
	if !ok {
		t.logf("click log skipped for %s: KWin did not report monitor %s", video, target.monitor)
		return
	}
	sidecar := clicks.Sidecar{Source: t.source, Capture: target.capture, Area: area, Events: events}
	if err := clicks.WriteSidecar(video, sidecar); err != nil {
		t.logf("%v", err)
	}
}

func (t *clickTracker) areaFor(target captureTarget) (clicks.Area, bool) {
	if target.capture == recorder.CaptureRegion || t.source != clicks.SourceKWin {
		return target.fallback, target.fallback.Valid()
	}
	screens, order := t.input.Screens()
	if area, ok := screens[target.monitor]; ok {
		return area, true
	}
	if target.capture == "screen" && len(order) > 0 {
		return screens[order[0]], true
	}
	return clicks.Area{}, false
}

func (t *clickTracker) want(target *captureTarget) {
	t.switchMu.Lock()
	if t.closed {
		t.switchMu.Unlock()
		return
	}
	t.desired = target
	if target == nil {
		t.failed = nil
	}
	t.switchMu.Unlock()
	select {
	case t.signal <- struct{}{}:
	default:
	}
}

func (t *clickTracker) run() {
	defer close(t.done)
	for range t.signal {
		t.switchMu.Lock()
		desired, running, failed, closed := t.desired, t.running, t.failed, t.closed
		t.switchMu.Unlock()

		if closed || (running != nil && (desired == nil || *desired != *running)) {
			t.input.Stop()
			t.switchMu.Lock()
			t.running = nil
			t.switchMu.Unlock()
			running = nil
		}
		if closed {
			return
		}
		if desired == nil || running != nil || (failed != nil && *failed == *desired) {
			continue
		}
		source, err := t.input.Start(desired.fallback)
		t.mu.Lock()
		t.source = source
		t.mu.Unlock()
		target := *desired
		t.switchMu.Lock()
		if err != nil {
			t.failed = &target
		} else {
			t.running, t.failed = &target, nil
		}
		t.switchMu.Unlock()
		if err != nil {
			t.logf("click log unavailable: %v", err)
		} else {
			t.logf("click log reading the cursor from %s", source)
		}
	}
}

func (t *clickTracker) close() {
	t.switchMu.Lock()
	if t.closed {
		t.switchMu.Unlock()
		return
	}
	t.closed = true
	t.switchMu.Unlock()
	select {
	case t.signal <- struct{}{}:
	default:
	}
	<-t.done
}

func probeDuration(path string) (time.Duration, bool) {
	ffprobe, err := exec.LookPath("ffprobe")
	if err != nil || path == "" {
		return 0, false
	}
	output, err := exec.Command(ffprobe, "-v", "error", "-show_entries", "format=duration", "-of", "csv=p=0", path).Output()
	if err != nil {
		return 0, false
	}
	seconds, err := strconv.ParseFloat(strings.TrimSpace(string(output)), 64)
	if err != nil || seconds <= 0 {
		return 0, false
	}
	return time.Duration(seconds * float64(time.Second)), true
}

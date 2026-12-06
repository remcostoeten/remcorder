package recorder

import (
	"context"
	"errors"
	"os"
	"path/filepath"
	"testing"
	"time"
)

func countdownRecorder(t *testing.T) (*Recorder, string) {
	t.Helper()
	tempDirectory := t.TempDir()
	startedPath := filepath.Join(tempDirectory, "started")
	binary := writeFakeRecorder(t, tempDirectory, `
output=""
for argument in "$@"; do output="$argument"; done
: > "`+startedPath+`"
trap 'printf "finalized" > "$output"; exit 0' INT
while true; do sleep 0.05; done
`)
	return testRecorder(tempDirectory, binary), startedPath
}

func TestCountdownStartsTheRecordingAfterTheDelay(t *testing.T) {
	engine, startedPath := countdownRecorder(t)
	delay := 0.3

	state, err := engine.StartWithOptions(StartOptions{StartDelay: &delay})
	if err != nil {
		t.Fatalf("StartWithOptions() error = %v", err)
	}
	if state.Recording || state.StartingAt == "" || state.CountdownMS <= 0 || state.CountdownMS > 300 {
		t.Fatalf("countdown state = %#v", state)
	}
	if _, err := engine.StartWithOptions(StartOptions{}); !errors.Is(err, ErrCountingDown) {
		t.Fatalf("second start error = %v, want ErrCountingDown", err)
	}

	deadline := time.Now().Add(3 * time.Second)
	for !engine.State().Recording {
		if time.Now().After(deadline) {
			t.Fatal("the recording did not start after the countdown")
		}
		time.Sleep(20 * time.Millisecond)
	}
	if state := engine.State(); state.StartingAt != "" || state.CountdownMS != 0 {
		t.Fatalf("state still shows a countdown while recording: %#v", state)
	}
	time.Sleep(150 * time.Millisecond)
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	if _, err := engine.Stop(ctx); err != nil {
		t.Fatalf("Stop() error = %v", err)
	}
	if _, err := os.Stat(startedPath); err != nil {
		t.Fatalf("recorder never ran: %v", err)
	}
}

func TestStopAndDiscardCancelTheCountdown(t *testing.T) {
	tests := []struct {
		name   string
		cancel func(*Recorder, context.Context) (State, error)
	}{
		{name: "stop", cancel: (*Recorder).Stop},
		{name: "discard", cancel: (*Recorder).Discard},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			engine, startedPath := countdownRecorder(t)
			delay := 0.2
			if _, err := engine.StartWithOptions(StartOptions{StartDelay: &delay}); err != nil {
				t.Fatalf("StartWithOptions() error = %v", err)
			}
			state, err := test.cancel(engine, context.Background())
			if err != nil {
				t.Fatalf("cancel error = %v", err)
			}
			if state.Recording || state.StartingAt != "" {
				t.Fatalf("state after cancel = %#v", state)
			}
			time.Sleep(400 * time.Millisecond)
			if engine.State().Recording {
				t.Fatal("the recording started after the countdown was cancelled")
			}
			if _, err := os.Stat(startedPath); err == nil {
				t.Fatal("the recorder ran after the countdown was cancelled")
			}
		})
	}
}

func TestProfileStartDelayAppliesToKeyboundStarts(t *testing.T) {
	engine, _ := countdownRecorder(t)
	delay := 5.0
	if _, _, err := engine.Configure(StartOptions{StartDelay: &delay}); err != nil {
		t.Fatalf("Configure() error = %v", err)
	}
	state, err := engine.StartWithOptions(StartOptions{})
	if err != nil {
		t.Fatalf("StartWithOptions() error = %v", err)
	}
	if state.StartingAt == "" || state.CountdownMS < 4000 {
		t.Fatalf("state = %#v, want a five second countdown", state)
	}
	none := 0.0
	if _, _, err := engine.Configure(StartOptions{StartDelay: &none}); err != nil {
		t.Fatalf("Configure() error = %v", err)
	}
	if _, err := engine.Stop(context.Background()); err != nil {
		t.Fatalf("Stop() error = %v", err)
	}
	tooLong := 120.0
	if _, _, err := engine.Configure(StartOptions{StartDelay: &tooLong}); err == nil {
		t.Fatal("Configure() accepted a 120 second delay")
	}
}

package clicks

import (
	"errors"
	"os"
	"path/filepath"
	"reflect"
	"strings"
	"syscall"
	"testing"
	"time"
)

func TestSidecarPathReplacesTheExtension(t *testing.T) {
	if got := SidecarPath("/videos/2026-12-06_10-00-00.000.webm"); got != "/videos/2026-12-06_10-00-00.000.clicks.json" {
		t.Fatalf("SidecarPath() = %q", got)
	}
}

func TestSidecarRoundTripAndMove(t *testing.T) {
	directory := t.TempDir()
	video := filepath.Join(directory, "clip.mp4")
	written := Sidecar{
		Source:  SourceKWin,
		Capture: "region",
		Area:    Area{X: 10, Y: 20, Width: 800, Height: 600},
		Events:  []Event{{Seconds: 1.5, Kind: KindPress, Button: "left", X: 100, Y: 200}},
	}
	if err := WriteSidecar(video, written); err != nil {
		t.Fatal(err)
	}
	read, err := ReadSidecar(video)
	if err != nil {
		t.Fatal(err)
	}
	written.Version = SidecarVersion
	if !reflect.DeepEqual(read, written) {
		t.Fatalf("ReadSidecar() = %#v, want %#v", read, written)
	}

	moved := filepath.Join(directory, "renamed.mp4")
	if err := MoveSidecar(video, moved); err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(SidecarPath(video)); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("old sidecar still present: %v", err)
	}
	if _, err := ReadSidecar(moved); err != nil {
		t.Fatalf("moved sidecar missing: %v", err)
	}
	if err := MoveSidecar(filepath.Join(directory, "none.mp4"), filepath.Join(directory, "other.mp4")); err != nil {
		t.Fatalf("MoveSidecar() without a sidecar = %v, want nil", err)
	}
}

func TestParseRegion(t *testing.T) {
	area, err := ParseRegion("1280x720+-1920+40")
	if err != nil {
		t.Fatal(err)
	}
	if area != (Area{X: -1920, Y: 40, Width: 1280, Height: 720}) {
		t.Fatalf("ParseRegion() = %#v", area)
	}
	for _, region := range []string{"", "0x10+0+0", "10x10", "axb+1+2"} {
		if _, err := ParseRegion(region); err == nil {
			t.Fatalf("ParseRegion(%q) succeeded, want error", region)
		}
	}
}

func TestParseDeviceListFindsPointers(t *testing.T) {
	list := strings.Join([]string{
		`N: Name="Logitech USB Receiver"`,
		`H: Handlers=sysrq kbd leds event4`,
		`B: KEY=1000000000007 ff9f207ac14057ff febeffdfffefffff fffffffffffffffe`,
		``,
		`N: Name="Logitech USB Receiver Mouse"`,
		`H: Handlers=mouse0 event5`,
		`B: KEY=ffff0000 0 0 0 0`,
		`B: REL=1943`,
		``,
		`N: Name="SYNA Touchpad"`,
		`H: Handlers=mouse1 event6`,
		`B: KEY=e520 10000 0 0 0 0`,
		`B: ABS=2e0800000000003`,
		``,
	}, "\n")
	devices, err := parseDeviceList(strings.NewReader(list))
	if err != nil {
		t.Fatal(err)
	}
	want := []Device{
		{Name: "Logitech USB Receiver Mouse", Path: "/dev/input/event5", Relative: true},
		{Name: "SYNA Touchpad", Path: "/dev/input/event6", Relative: false},
	}
	if !reflect.DeepEqual(devices, want) {
		t.Fatalf("parseDeviceList() = %#v, want %#v", devices, want)
	}
}

func TestLogMapsWallClockToVideoTimeAcrossPauses(t *testing.T) {
	start := time.Date(2026, 12, 6, 10, 0, 0, 0, time.UTC)
	var log Log
	log.Add(Sample{At: start, Kind: KindPress, X: 1, Y: 1})

	log.Sync(0, start, true)
	log.Add(Sample{At: start.Add(1500 * time.Millisecond), Kind: KindPress, Button: "left", X: 10, Y: 20})

	log.Sync(2*time.Second, start.Add(2*time.Second), false)
	log.Add(Sample{At: start.Add(3 * time.Second), Kind: KindPress, Button: "left", X: 30, Y: 40})

	log.Sync(2*time.Second, start.Add(10*time.Second), true)
	log.Add(Sample{At: start.Add(10*time.Second + 250*time.Millisecond), Kind: KindMove, X: 50, Y: 60})

	want := []Event{
		{Seconds: 1.5, Kind: KindPress, Button: "left", X: 10, Y: 20},
		{Seconds: 2.25, Kind: KindMove, X: 50, Y: 60},
	}
	if got := log.Events(); !reflect.DeepEqual(got, want) {
		t.Fatalf("Events() = %#v, want %#v", got, want)
	}
}

func TestReplayLogKeepsTheSavedWindow(t *testing.T) {
	start := time.Date(2026, 12, 6, 10, 0, 0, 0, time.UTC)
	log := NewReplayLog(10 * time.Second)
	for second := range 30 {
		log.Add(Sample{At: start.Add(time.Duration(second) * time.Second), Kind: KindPress, Button: "left", X: float64(second)})
	}
	if len(log.samples) != 11 {
		t.Fatalf("kept %d samples, want 11", len(log.samples))
	}
	events := log.Window(start.Add(29*time.Second+500*time.Millisecond), 5*time.Second)
	if len(events) != 5 || events[0].X != 25 || events[0].Seconds != 0.5 || events[4].Seconds != 4.5 {
		t.Fatalf("Window() = %#v", events)
	}
}

func TestRelativeCursorStartsCenteredAndClamps(t *testing.T) {
	cursor := newRelativeCursor(Area{X: 100, Y: 100, Width: 200, Height: 100})
	if cursor.x != 200 || cursor.y != 150 {
		t.Fatalf("start = %v,%v, want 200,150", cursor.x, cursor.y)
	}
	cursor.move(500, -20)
	if cursor.x != 300 || cursor.y != 130 {
		t.Fatalf("after move = %v,%v, want 300,130", cursor.x, cursor.y)
	}
}

func TestMoveThrottleLimitsMoveSamples(t *testing.T) {
	var samples []Sample
	throttle := &moveThrottle{notify: func(sample Sample) { samples = append(samples, sample) }}
	start := time.Date(2026, 12, 6, 10, 0, 0, 0, time.UTC)
	throttle.offer(start, 1, 1)
	throttle.offer(start.Add(50*time.Millisecond), 2, 2)
	throttle.offer(start.Add(150*time.Millisecond), 2, 2)
	throttle.offer(start.Add(200*time.Millisecond), 1, 1)
	throttle.offer(start.Add(400*time.Millisecond), 1, 1)
	if len(samples) != 3 || samples[1].X != 2 || samples[2].X != 1 {
		t.Fatalf("samples = %#v, want three moves", samples)
	}
}

func TestParseKWinReports(t *testing.T) {
	x, y, err := parseCursor("1280 -4.5")
	if err != nil || x != 1280 || y != -4.5 {
		t.Fatalf("parseCursor() = %v, %v, %v", x, y, err)
	}
	if _, _, err := parseCursor("12"); err == nil {
		t.Fatal("parseCursor() with one value succeeded")
	}
	screens, order, err := parseScreens(`[{"name":"DP-1","x":0,"y":0,"width":1920,"height":1080},{"name":"HDMI-A-1","x":1920,"y":0,"width":1280,"height":720},{"name":"","x":0,"y":0,"width":1,"height":1}]`)
	if err != nil {
		t.Fatal(err)
	}
	if !reflect.DeepEqual(order, []string{"DP-1", "HDMI-A-1"}) || screens["HDMI-A-1"] != (Area{X: 1920, Width: 1280, Height: 720}) {
		t.Fatalf("parseScreens() = %#v, %#v", screens, order)
	}
}

func TestRunDropsADeviceThatWentAway(t *testing.T) {
	var pipe [2]int
	if err := syscall.Pipe2(pipe[:], syscall.O_NONBLOCK|syscall.O_CLOEXEC); err != nil {
		t.Fatal(err)
	}
	_ = syscall.Close(pipe[1])
	set := &deviceSet{descriptors: []int{pipe[0]}}
	input := NewInput(nil)
	stop := make(chan struct{})
	done := make(chan struct{})
	go input.run(set, nil, newRelativeCursor(Area{Width: 100, Height: 100}), &moveThrottle{}, stop, done)
	defer func() {
		close(stop)
		<-done
	}()

	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		if _, _, errno := syscall.Syscall(syscall.SYS_FCNTL, uintptr(pipe[0]), syscall.F_GETFD, 0); errno == syscall.EBADF {
			return
		}
		time.Sleep(5 * time.Millisecond)
	}
	t.Fatal("run kept polling a device that reached end of file")
}

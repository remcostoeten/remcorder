package clicks

import (
	"errors"
	"sync"
	"time"
)

const (
	moveInterval    = 100 * time.Millisecond
	duplicateWindow = 5 * time.Millisecond
)

var errNoPointerDevices = errors.New("no pointer devices found in /proc/bus/input/devices")

type Sample struct {
	At     time.Time
	Kind   string
	Button string
	X      float64
	Y      float64
}

type relativeCursor struct {
	area Area
	x, y float64
}

func newRelativeCursor(area Area) *relativeCursor {
	x, y := area.Center()
	return &relativeCursor{area: area, x: x, y: y}
}

func (cursor *relativeCursor) move(dx, dy float64) {
	cursor.x, cursor.y = cursor.area.Clamp(cursor.x+dx, cursor.y+dy)
}

type moveThrottle struct {
	mu     sync.Mutex
	last   time.Time
	lastX  float64
	lastY  float64
	sent   bool
	notify func(Sample)
}

func (throttle *moveThrottle) offer(at time.Time, x, y float64) {
	throttle.mu.Lock()
	if throttle.sent && (at.Sub(throttle.last) < moveInterval || (x == throttle.lastX && y == throttle.lastY)) {
		throttle.mu.Unlock()
		return
	}
	throttle.last, throttle.lastX, throttle.lastY, throttle.sent = at, x, y, true
	notify := throttle.notify
	throttle.mu.Unlock()
	if notify != nil {
		notify(Sample{At: at, Kind: KindMove, X: x, Y: y})
	}
}

type Input struct {
	publish func(Sample)

	mu      sync.Mutex
	stop    chan struct{}
	done    chan struct{}
	source  string
	kwin    *kwinCursor
	screens map[string]Area
	order   []string
}

func NewInput(publish func(Sample)) *Input {
	return &Input{publish: publish}
}

func (in *Input) Start(fallback Area) (string, error) {
	in.mu.Lock()
	defer in.mu.Unlock()
	if in.stop != nil {
		return in.source, nil
	}

	devices, err := DiscoverPointers()
	if err == nil && len(devices) == 0 {
		err = errNoPointerDevices
	}
	var set *deviceSet
	if err == nil {
		set, err = openDevices(devices)
	}
	if err != nil {
		return "", err
	}

	throttle := &moveThrottle{notify: in.publish}
	var relative *relativeCursor
	kwin, kwinErr := connectKWin(func(x, y float64) { throttle.offer(time.Now(), x, y) })
	if kwinErr == nil {
		in.source = SourceKWin
		in.kwin = kwin
		in.screens, in.order = kwin.object.screenAreas()
	} else {
		if !fallback.Valid() {
			set.close()
			return "", errors.Join(errors.New("no cursor position is available"), kwinErr)
		}
		in.source = SourceEvdev
		relative = newRelativeCursor(fallback)
	}

	stop := make(chan struct{})
	done := make(chan struct{})
	in.stop, in.done = stop, done
	go in.run(set, kwin, relative, throttle, stop, done)
	return in.source, nil
}

func (in *Input) Screens() (map[string]Area, []string) {
	in.mu.Lock()
	defer in.mu.Unlock()
	if in.kwin != nil {
		in.screens, in.order = in.kwin.object.screenAreas()
	}
	return in.screens, in.order
}

func (in *Input) Stop() {
	in.mu.Lock()
	stop, done, kwin := in.stop, in.done, in.kwin
	in.stop, in.done, in.kwin = nil, nil, nil
	in.mu.Unlock()
	if stop == nil {
		return
	}
	close(stop)
	<-done
	if kwin != nil {
		kwin.close()
	}
}

func (in *Input) run(set *deviceSet, kwin *kwinCursor, relative *relativeCursor, throttle *moveThrottle, stop <-chan struct{}, done chan<- struct{}) {
	defer close(done)
	defer set.close()
	buffer := make([]byte, readBufSize)

	var (
		lastButton uint16
		lastDevice = -1
		lastAt     time.Time
	)
	for {
		select {
		case <-stop:
			return
		default:
		}
		ready, err := set.selectReady()
		if err != nil {
			return
		}
		var gone []int
		for _, index := range ready {
			events, readErr := readEvents(set.descriptors[index], buffer)
			if readErr != nil {
				gone = append(gone, index)
				continue
			}
			for _, event := range events {
				now := time.Now()
				switch {
				case event.Type == evRel && relative != nil && (event.Code == relX || event.Code == relY):
					if event.Code == relX {
						relative.move(float64(event.Value), 0)
					} else {
						relative.move(0, float64(event.Value))
					}
					throttle.offer(now, relative.x, relative.y)
				case event.Type == evKey && event.Value == 1 && buttonName(event.Code) != "":
					duplicate := index != lastDevice && event.Code == lastButton && now.Sub(lastAt) < duplicateWindow
					lastButton, lastDevice, lastAt = event.Code, index, now
					if duplicate {
						continue
					}
					x, y, known := cursorPosition(kwin, relative)
					if known && in.publish != nil {
						in.publish(Sample{At: now, Kind: KindPress, Button: buttonName(event.Code), X: x, Y: y})
					}
				}
			}
		}
		if len(gone) > 0 {
			set.drop(gone)
			lastDevice = -1
		}
	}
}

func cursorPosition(kwin *kwinCursor, relative *relativeCursor) (float64, float64, bool) {
	if kwin != nil {
		return kwin.object.position()
	}
	if relative != nil {
		return relative.x, relative.y, true
	}
	return 0, 0, false
}

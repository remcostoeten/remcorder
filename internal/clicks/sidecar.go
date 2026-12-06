package clicks

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
)

const (
	SidecarVersion = 1
	sidecarSuffix  = ".clicks.json"

	KindPress = "press"
	KindMove  = "move"

	SourceKWin  = "kwin"
	SourceEvdev = "evdev"
)

var regionPattern = regexp.MustCompile(`^(\d+)x(\d+)\+(-?\d+)\+(-?\d+)$`)

type Area struct {
	X      float64 `json:"x"`
	Y      float64 `json:"y"`
	Width  float64 `json:"width"`
	Height float64 `json:"height"`
}

func (area Area) Valid() bool {
	return area.Width > 0 && area.Height > 0
}

func (area Area) Contains(x, y float64) bool {
	return x >= area.X && y >= area.Y && x <= area.X+area.Width && y <= area.Y+area.Height
}

func (area Area) Center() (float64, float64) {
	return area.X + area.Width/2, area.Y + area.Height/2
}

func (area Area) Clamp(x, y float64) (float64, float64) {
	return min(max(x, area.X), area.X+area.Width), min(max(y, area.Y), area.Y+area.Height)
}

type Event struct {
	Seconds float64 `json:"t"`
	Kind    string  `json:"kind"`
	Button  string  `json:"button,omitempty"`
	X       float64 `json:"x"`
	Y       float64 `json:"y"`
}

type Sidecar struct {
	Version int     `json:"version"`
	Source  string  `json:"source"`
	Capture string  `json:"capture"`
	Area    Area    `json:"area"`
	Events  []Event `json:"events"`
}

func SidecarPath(video string) string {
	return strings.TrimSuffix(video, filepath.Ext(video)) + sidecarSuffix
}

func WriteSidecar(video string, sidecar Sidecar) error {
	sidecar.Version = SidecarVersion
	if sidecar.Events == nil {
		sidecar.Events = []Event{}
	}
	data, err := json.Marshal(sidecar)
	if err != nil {
		return err
	}
	path := SidecarPath(video)
	temporary := path + ".tmp"
	if err := os.WriteFile(temporary, append(data, '\n'), 0o644); err != nil {
		return fmt.Errorf("write click log: %w", err)
	}
	if err := os.Rename(temporary, path); err != nil {
		_ = os.Remove(temporary)
		return fmt.Errorf("save click log: %w", err)
	}
	return nil
}

func ReadSidecar(video string) (Sidecar, error) {
	var sidecar Sidecar
	data, err := os.ReadFile(SidecarPath(video))
	if err != nil {
		return sidecar, err
	}
	if err := json.Unmarshal(data, &sidecar); err != nil {
		return sidecar, fmt.Errorf("parse click log: %w", err)
	}
	return sidecar, nil
}

func MoveSidecar(fromVideo, toVideo string) error {
	from, to := SidecarPath(fromVideo), SidecarPath(toVideo)
	if from == to {
		return nil
	}
	if err := os.Rename(from, to); err != nil && !errors.Is(err, os.ErrNotExist) {
		return fmt.Errorf("move click log: %w", err)
	}
	return nil
}

func RemoveSidecar(video string) {
	_ = os.Remove(SidecarPath(video))
}

func ParseRegion(region string) (Area, error) {
	match := regionPattern.FindStringSubmatch(strings.TrimSpace(region))
	if match == nil {
		return Area{}, fmt.Errorf("region must look like WxH+X+Y, got %q", region)
	}
	values := make([]float64, 4)
	for index := range values {
		value, err := strconv.Atoi(match[index+1])
		if err != nil {
			return Area{}, fmt.Errorf("parse region %q: %w", region, err)
		}
		values[index] = float64(value)
	}
	area := Area{X: values[2], Y: values[3], Width: values[0], Height: values[1]}
	if !area.Valid() {
		return Area{}, fmt.Errorf("region %q has no size", region)
	}
	return area, nil
}

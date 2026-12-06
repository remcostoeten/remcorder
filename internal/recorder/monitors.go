package recorder

import (
	"os/exec"
	"strconv"
	"strings"
)

type Monitor struct {
	Name   string
	Width  int
	Height int
}

func (r *Recorder) Monitors() []Monitor {
	output, err := exec.Command(r.binary, "--list-monitors").Output()
	if err != nil {
		return nil
	}
	return parseMonitors(string(output))
}

func parseMonitors(output string) []Monitor {
	var monitors []Monitor
	for _, line := range strings.Split(output, "\n") {
		name, size, found := strings.Cut(strings.TrimSpace(line), "|")
		if !found || name == "" {
			continue
		}
		widthText, heightText, found := strings.Cut(size, "x")
		if !found {
			continue
		}
		width, widthErr := strconv.Atoi(widthText)
		height, heightErr := strconv.Atoi(heightText)
		if widthErr != nil || heightErr != nil || width <= 0 || height <= 0 {
			continue
		}
		monitors = append(monitors, Monitor{Name: name, Width: width, Height: height})
	}
	return monitors
}

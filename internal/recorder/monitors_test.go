package recorder

import (
	"reflect"
	"testing"
)

func TestParseMonitorsReadsNamesAndSizes(t *testing.T) {
	monitors := parseMonitors("HDMI-A-2|2560x1440\nbroken line\nDP-1|1920x1080\nDP-2|0x0\n")
	want := []Monitor{{Name: "HDMI-A-2", Width: 2560, Height: 1440}, {Name: "DP-1", Width: 1920, Height: 1080}}
	if !reflect.DeepEqual(monitors, want) {
		t.Fatalf("parseMonitors() = %#v, want %#v", monitors, want)
	}
}

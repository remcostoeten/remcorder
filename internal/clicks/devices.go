package clicks

import (
	"bufio"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"time"
)

const (
	procInputDevices = "/proc/bus/input/devices"

	evKey = 1
	evRel = 2

	relX = 0
	relY = 1

	btnLeft   = 0x110
	btnRight  = 0x111
	btnMiddle = 0x112

	eventSize     = 24
	readBufSize   = eventSize * 64
	selectTimeout = 200 * time.Millisecond
)

var selectLimit = len(syscall.FdSet{}.Bits) * 64

var errNoPointers = errors.New("no readable pointer devices; add your user to the \"input\" group")

type Device struct {
	Name     string
	Path     string
	Relative bool
}

type rawEvent struct {
	Type  uint16
	Code  uint16
	Value int32
}

func DiscoverPointers() ([]Device, error) {
	file, err := os.Open(procInputDevices)
	if err != nil {
		return nil, fmt.Errorf("read input device list: %w", err)
	}
	defer file.Close()
	return parseDeviceList(file)
}

func parseDeviceList(reader io.Reader) ([]Device, error) {
	var (
		devices  []Device
		name     string
		node     string
		buttons  bool
		relative bool
	)
	flush := func() {
		if buttons && node != "" {
			devices = append(devices, Device{Name: name, Path: filepath.Join("/dev/input", node), Relative: relative})
		}
		name, node, buttons, relative = "", "", false, false
	}

	scanner := bufio.NewScanner(reader)
	for scanner.Scan() {
		line := strings.TrimSpace(scanner.Text())
		if line == "" {
			flush()
			continue
		}
		switch {
		case strings.HasPrefix(line, "N: Name="):
			name = strings.Trim(strings.TrimPrefix(line, "N: Name="), `"`)
		case strings.HasPrefix(line, "H: Handlers="):
			node = eventNode(strings.TrimPrefix(line, "H: Handlers="))
		case strings.HasPrefix(line, "B: KEY="):
			buttons = bitmapHas(parseBitmap(strings.TrimPrefix(line, "B: KEY=")), btnLeft)
		case strings.HasPrefix(line, "B: REL="):
			bitmap := parseBitmap(strings.TrimPrefix(line, "B: REL="))
			relative = bitmapHas(bitmap, relX) && bitmapHas(bitmap, relY)
		}
	}
	flush()
	if err := scanner.Err(); err != nil {
		return nil, fmt.Errorf("scan input device list: %w", err)
	}
	return devices, nil
}

func eventNode(handlers string) string {
	for _, handler := range strings.Fields(handlers) {
		if strings.HasPrefix(handler, "event") {
			return handler
		}
	}
	return ""
}

func parseBitmap(value string) []uint64 {
	words := strings.Fields(value)
	bitmap := make([]uint64, len(words))
	for index, word := range words {
		parsed, err := strconv.ParseUint(word, 16, 64)
		if err != nil {
			continue
		}
		bitmap[len(words)-1-index] = parsed
	}
	return bitmap
}

func bitmapHas(bitmap []uint64, bit int) bool {
	word := bit / 64
	if word >= len(bitmap) {
		return false
	}
	return bitmap[word]&(1<<uint(bit%64)) != 0
}

func buttonName(code uint16) string {
	switch code {
	case btnLeft:
		return "left"
	case btnRight:
		return "right"
	case btnMiddle:
		return "middle"
	default:
		return ""
	}
}

type deviceSet struct {
	descriptors []int
}

func openDevices(devices []Device) (*deviceSet, error) {
	set := &deviceSet{}
	for _, device := range devices {
		descriptor, err := syscall.Open(device.Path, syscall.O_RDONLY|syscall.O_NONBLOCK|syscall.O_CLOEXEC, 0)
		if err != nil {
			continue
		}
		if descriptor >= selectLimit {
			_ = syscall.Close(descriptor)
			continue
		}
		set.descriptors = append(set.descriptors, descriptor)
	}
	if len(set.descriptors) == 0 {
		return nil, errNoPointers
	}
	return set, nil
}

func (set *deviceSet) close() {
	for _, descriptor := range set.descriptors {
		_ = syscall.Close(descriptor)
	}
	set.descriptors = nil
}

func (set *deviceSet) drop(indexes []int) {
	if len(indexes) == 0 {
		return
	}
	gone := make(map[int]bool, len(indexes))
	for _, index := range indexes {
		gone[index] = true
	}
	kept := set.descriptors[:0]
	for index, descriptor := range set.descriptors {
		if gone[index] {
			_ = syscall.Close(descriptor)
			continue
		}
		kept = append(kept, descriptor)
	}
	set.descriptors = kept
}

func (set *deviceSet) selectReady() ([]int, error) {
	var (
		fdSet   syscall.FdSet
		highest int
	)
	for _, descriptor := range set.descriptors {
		fdSet.Bits[descriptor/64] |= int64(1) << uint(descriptor%64)
		highest = max(highest, descriptor)
	}
	timeout := syscall.Timeval{Usec: int64(selectTimeout / time.Microsecond)}
	count, err := syscall.Select(highest+1, &fdSet, nil, nil, &timeout)
	if err != nil {
		if errors.Is(err, syscall.EINTR) {
			return nil, nil
		}
		return nil, fmt.Errorf("wait for pointer events: %w", err)
	}
	if count <= 0 {
		return nil, nil
	}
	var ready []int
	for index, descriptor := range set.descriptors {
		if fdSet.Bits[descriptor/64]&(int64(1)<<uint(descriptor%64)) != 0 {
			ready = append(ready, index)
		}
	}
	return ready, nil
}

func readEvents(descriptor int, buffer []byte) ([]rawEvent, error) {
	read, err := syscall.Read(descriptor, buffer)
	if err != nil {
		if errors.Is(err, syscall.EAGAIN) || errors.Is(err, syscall.EINTR) {
			return nil, nil
		}
		return nil, err
	}
	if read == 0 {
		return nil, io.EOF
	}
	events := make([]rawEvent, 0, max(0, read)/eventSize)
	for offset := 0; offset+eventSize <= read; offset += eventSize {
		chunk := buffer[offset : offset+eventSize]
		events = append(events, rawEvent{
			Type:  binary.LittleEndian.Uint16(chunk[16:18]),
			Code:  binary.LittleEndian.Uint16(chunk[18:20]),
			Value: int32(binary.LittleEndian.Uint32(chunk[20:24])),
		})
	}
	return events, nil
}

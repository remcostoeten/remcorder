package clicks

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/godbus/dbus/v5"
)

const (
	kwinService       = "org.kde.KWin"
	kwinScripting     = "org.kde.kwin.Scripting"
	kwinScript        = "org.kde.kwin.Script"
	kwinPlugin        = "remcorder-cursor"
	cursorBusName     = "io.github.remcostoeten.Remcorder"
	cursorObjectPath  = "/io/github/remcostoeten/Remcorder/Cursor"
	cursorInterface   = "io.github.remcostoeten.Remcorder.Cursor"
	kwinReportTimeout = time.Second
	kwinCallTimeout   = 2 * time.Second
)

const kwinScriptSource = `const service = "` + cursorBusName + `";
const path = "` + cursorObjectPath + `";
const iface = "` + cursorInterface + `";
let last = 0;
function sendScreens() {
    const screens = workspace.screens.map((screen) => ({
        name: screen.name,
        x: screen.geometry.x,
        y: screen.geometry.y,
        width: screen.geometry.width,
        height: screen.geometry.height,
    }));
    callDBus(service, path, iface, "Screens", JSON.stringify(screens));
}
function sendCursor() {
    const now = Date.now();
    if (now - last < 8) {
        return;
    }
    last = now;
    const position = workspace.cursorPos;
    callDBus(service, path, iface, "Cursor", position.x + " " + position.y);
}
workspace.cursorPosChanged.connect(sendCursor);
workspace.screensChanged.connect(sendScreens);
sendScreens();
sendCursor();
`

type screenReport struct {
	Name   string  `json:"name"`
	X      float64 `json:"x"`
	Y      float64 `json:"y"`
	Width  float64 `json:"width"`
	Height float64 `json:"height"`
}

type cursorObject struct {
	mu       sync.Mutex
	x, y     float64
	known    bool
	screens  map[string]Area
	order    []string
	reported chan struct{}
	once     sync.Once
	onMove   func(x, y float64)
}

func (object *cursorObject) Cursor(position string) *dbus.Error {
	x, y, err := parseCursor(position)
	if err != nil {
		return dbus.MakeFailedError(err)
	}
	object.mu.Lock()
	object.x, object.y, object.known = x, y, true
	onMove := object.onMove
	object.mu.Unlock()
	if onMove != nil {
		onMove(x, y)
	}
	return nil
}

func (object *cursorObject) Screens(report string) *dbus.Error {
	screens, order, err := parseScreens(report)
	if err != nil {
		return dbus.MakeFailedError(err)
	}
	object.mu.Lock()
	object.screens, object.order = screens, order
	object.mu.Unlock()
	object.once.Do(func() { close(object.reported) })
	return nil
}

func (object *cursorObject) position() (float64, float64, bool) {
	object.mu.Lock()
	defer object.mu.Unlock()
	return object.x, object.y, object.known
}

func (object *cursorObject) screenAreas() (map[string]Area, []string) {
	object.mu.Lock()
	defer object.mu.Unlock()
	copied := make(map[string]Area, len(object.screens))
	for name, area := range object.screens {
		copied[name] = area
	}
	return copied, append([]string(nil), object.order...)
}

func parseCursor(position string) (float64, float64, error) {
	fields := strings.Fields(position)
	if len(fields) != 2 {
		return 0, 0, fmt.Errorf("cursor position %q is not \"x y\"", position)
	}
	x, err := strconv.ParseFloat(fields[0], 64)
	if err != nil {
		return 0, 0, fmt.Errorf("cursor x: %w", err)
	}
	y, err := strconv.ParseFloat(fields[1], 64)
	if err != nil {
		return 0, 0, fmt.Errorf("cursor y: %w", err)
	}
	return x, y, nil
}

func parseScreens(report string) (map[string]Area, []string, error) {
	var reports []screenReport
	if err := json.Unmarshal([]byte(report), &reports); err != nil {
		return nil, nil, fmt.Errorf("parse screens: %w", err)
	}
	screens := make(map[string]Area, len(reports))
	order := make([]string, 0, len(reports))
	for _, screen := range reports {
		area := Area{X: screen.X, Y: screen.Y, Width: screen.Width, Height: screen.Height}
		if screen.Name == "" || !area.Valid() {
			continue
		}
		screens[screen.Name] = area
		order = append(order, screen.Name)
	}
	return screens, order, nil
}

type kwinCursor struct {
	conn    *dbus.Conn
	object  *cursorObject
	script  string
	claimed bool
}

func connectKWin(onMove func(x, y float64)) (*kwinCursor, error) {
	conn, err := dbus.ConnectSessionBus()
	if err != nil {
		return nil, fmt.Errorf("connect to the session bus: %w", err)
	}
	cursor := &kwinCursor{
		conn:   conn,
		object: &cursorObject{reported: make(chan struct{}), onMove: onMove},
	}
	if err := cursor.start(); err != nil {
		cursor.close()
		return nil, err
	}
	select {
	case <-cursor.object.reported:
		return cursor, nil
	case <-time.After(kwinReportTimeout):
		cursor.close()
		return nil, errors.New("KWin did not report the cursor position")
	}
}

func (cursor *kwinCursor) start() error {
	reply, err := cursor.conn.RequestName(cursorBusName, dbus.NameFlagDoNotQueue)
	if err != nil {
		return fmt.Errorf("claim %s: %w", cursorBusName, err)
	}
	if reply != dbus.RequestNameReplyPrimaryOwner {
		return fmt.Errorf("%s is already owned by another process", cursorBusName)
	}
	cursor.claimed = true
	if err := cursor.conn.Export(cursor.object, cursorObjectPath, cursorInterface); err != nil {
		return fmt.Errorf("export cursor object: %w", err)
	}
	script, err := writeKWinScript()
	if err != nil {
		return err
	}
	cursor.script = script

	unloadScript(cursor.conn)
	scripting := cursor.conn.Object(kwinService, "/Scripting")
	var id int32
	if err := callKWin(scripting, kwinScripting+".loadScript", script, kwinPlugin).Store(&id); err != nil {
		return fmt.Errorf("load the KWin cursor script: %w", err)
	}
	if id < 0 {
		return errors.New("KWin refused the cursor script")
	}
	run := cursor.conn.Object(kwinService, dbus.ObjectPath(fmt.Sprintf("/Scripting/Script%d", id)))
	if err := callKWin(run, kwinScript+".run").Err; err != nil {
		return fmt.Errorf("run the KWin cursor script: %w", err)
	}
	return nil
}

func (cursor *kwinCursor) close() {
	if cursor.claimed {
		unloadScript(cursor.conn)
		_, _ = cursor.conn.ReleaseName(cursorBusName)
	}
	if cursor.script != "" {
		_ = os.Remove(cursor.script)
	}
	_ = cursor.conn.Close()
}

func UnloadLeftoverKWinScript() {
	conn, err := dbus.ConnectSessionBus()
	if err != nil {
		return
	}
	defer conn.Close()
	reply, err := conn.RequestName(cursorBusName, dbus.NameFlagDoNotQueue)
	if err != nil || reply != dbus.RequestNameReplyPrimaryOwner {
		return
	}
	defer conn.ReleaseName(cursorBusName)
	unloadScript(conn)
	_ = os.Remove(kwinScriptPath())
}

func unloadScript(conn *dbus.Conn) {
	_ = callKWin(conn.Object(kwinService, "/Scripting"), kwinScripting+".unloadScript", kwinPlugin).Err
}

func callKWin(object dbus.BusObject, method string, args ...any) *dbus.Call {
	ctx, cancel := context.WithTimeout(context.Background(), kwinCallTimeout)
	defer cancel()
	return object.CallWithContext(ctx, method, 0, args...)
}

func kwinScriptPath() string {
	directory := os.Getenv("XDG_RUNTIME_DIR")
	if directory == "" {
		directory = os.TempDir()
	}
	return filepath.Join(directory, "remcorder", "kwin-cursor.js")
}

func writeKWinScript() (string, error) {
	path := kwinScriptPath()
	if err := os.MkdirAll(filepath.Dir(path), 0o700); err != nil {
		return "", fmt.Errorf("create script directory: %w", err)
	}
	if err := os.WriteFile(path, []byte(kwinScriptSource), 0o600); err != nil {
		return "", fmt.Errorf("write the KWin cursor script: %w", err)
	}
	return path, nil
}

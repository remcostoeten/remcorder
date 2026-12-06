package main

import (
	"encoding/json"
	"io"
	"net"
	"sync"
	"time"

	"github.com/remcostoeten/remcorder/internal/control"
	"github.com/remcostoeten/remcorder/internal/keystrokes"
	"github.com/remcostoeten/remcorder/internal/recorder"
)

const (
	eventBufferSize   = 32
	eventWriteTimeout = 3 * time.Second
)

type eventHub struct {
	mu          sync.Mutex
	subscribers map[net.Conn]chan control.Event
	keys        keystrokes.Snapshot
	writers     sync.WaitGroup
}

func newEventHub() *eventHub {
	return &eventHub{
		subscribers: make(map[net.Conn]chan control.Event),
		keys:        keystrokes.Snapshot{Tokens: []keystrokes.Token{}},
	}
}

func (h *eventHub) subscribe(conn net.Conn, engine *recorder.Recorder) {
	if err := conn.SetDeadline(time.Time{}); err != nil {
		_ = conn.Close()
		return
	}

	h.mu.Lock()
	defer h.mu.Unlock()
	if h.subscribers == nil {
		_ = conn.Close()
		return
	}
	state, keys := engine.State(), h.keys
	events := make(chan control.Event, eventBufferSize)
	events <- control.Event{Type: "state", State: &state}
	events <- control.Event{Type: "keys", Keys: &keys}
	h.subscribers[conn] = events
	h.writers.Add(1)
	go h.stream(conn, events)
}

func (h *eventHub) stream(conn net.Conn, events <-chan control.Event) {
	defer h.writers.Done()

	disconnected := make(chan struct{})
	go func() {
		_, _ = io.Copy(io.Discard, conn)
		h.unsubscribe(conn)
		close(disconnected)
	}()
	defer func() {
		h.unsubscribe(conn)
		<-disconnected
	}()

	encoder := json.NewEncoder(conn)
	for event := range events {
		if err := conn.SetWriteDeadline(time.Now().Add(eventWriteTimeout)); err != nil {
			return
		}
		if err := encoder.Encode(event); err != nil {
			return
		}
	}
}

func (h *eventHub) publish(event control.Event) {
	h.mu.Lock()
	defer h.mu.Unlock()
	if event.Keys != nil {
		h.keys = *event.Keys
	}
	for conn, events := range h.subscribers {
		select {
		case events <- event:
		default:
			h.dropLocked(conn)
		}
	}
}

func (h *eventHub) unsubscribe(conn net.Conn) {
	h.mu.Lock()
	defer h.mu.Unlock()
	h.dropLocked(conn)
}

func (h *eventHub) dropLocked(conn net.Conn) {
	if events, ok := h.subscribers[conn]; ok {
		delete(h.subscribers, conn)
		close(events)
	}
	_ = conn.Close()
}

func (h *eventHub) close() {
	h.mu.Lock()
	subscribers := h.subscribers
	h.subscribers = nil
	for _, events := range subscribers {
		close(events)
	}
	h.mu.Unlock()

	timer := time.AfterFunc(eventWriteTimeout, func() {
		for conn := range subscribers {
			_ = conn.Close()
		}
	})
	defer timer.Stop()
	h.writers.Wait()
}

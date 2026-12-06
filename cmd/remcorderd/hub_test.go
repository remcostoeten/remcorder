package main

import (
	"bufio"
	"encoding/json"
	"errors"
	"io"
	"net"
	"reflect"
	"testing"
	"testing/synctest"
	"time"

	"github.com/remcostoeten/remcorder/internal/control"
	"github.com/remcostoeten/remcorder/internal/keystrokes"
	"github.com/remcostoeten/remcorder/internal/recorder"
)

func TestSubscribeReceivesSnapshotsAndChanges(t *testing.T) {
	keys := keystrokes.Snapshot{
		Tokens:      []keystrokes.Token{{Text: "Ctrl+A", Count: 1, ID: 1}},
		HoldSeconds: 2.5,
		Available:   true,
	}
	for _, test := range []struct {
		name    string
		initial keystrokes.Snapshot
		publish bool
	}{
		{name: "empty keys", initial: keystrokes.Snapshot{Tokens: []keystrokes.Token{}}},
		{name: "latest keys", initial: keys, publish: true},
	} {
		t.Run(test.name, func(t *testing.T) {
			synctest.Test(t, func(t *testing.T) {
				engine, hub := newSubscriptionTest(t)
				if test.publish {
					hub.publish(control.Event{Type: "keys", Keys: &test.initial})
				}
				time.Sleep(time.Second)
				_, reader := openSubscription(t, engine, hub)
				requireStateEvent(t, reader, engine.State())
				requireKeysEvent(t, reader, test.initial)

				time.Sleep(16 * time.Second)
				state := engine.SetKeystrokes(true, 3.5)
				requireStateEvent(t, reader, state)
				hub.publish(control.Event{Type: "keys", Keys: &keys})
				requireKeysEvent(t, reader, keys)
			})
		})
	}
}

func TestSubscribeBroadcastsToBothSubscribers(t *testing.T) {
	synctest.Test(t, func(t *testing.T) {
		engine, hub := newSubscriptionTest(t)
		_, first := openSubscription(t, engine, hub)
		_, second := openSubscription(t, engine, hub)
		for _, reader := range []*bufio.Reader{first, second} {
			requireStateEvent(t, reader, engine.State())
			requireKeysEvent(t, reader, keystrokes.Snapshot{Tokens: []keystrokes.Token{}})
		}

		state := engine.SetKeystrokes(true, 3.5)
		requireStateEvent(t, first, state)
		requireStateEvent(t, second, state)
	})
}

func TestSubscribeDropsSlowSubscriber(t *testing.T) {
	synctest.Test(t, func(t *testing.T) {
		engine, hub := newSubscriptionTest(t)
		_, slow := openSubscription(t, engine, hub)
		_, fast := openSubscription(t, engine, hub)
		requireStateEvent(t, fast, engine.State())
		requireKeysEvent(t, fast, keystrokes.Snapshot{Tokens: []keystrokes.Token{}})
		synctest.Wait()

		for index := 0; index <= eventBufferSize; index++ {
			state := engine.SetKeystrokes(true, float64(index+1))
			requireStateEvent(t, fast, state)
		}
		requireSubscriberCount(t, hub, 1)
		requireStreamClosed(t, slow)
	})
}

func TestSubscribeUnregistersDisconnectedClient(t *testing.T) {
	synctest.Test(t, func(t *testing.T) {
		engine, hub := newSubscriptionTest(t)
		conn, reader := openSubscription(t, engine, hub)
		requireStateEvent(t, reader, engine.State())
		requireKeysEvent(t, reader, keystrokes.Snapshot{Tokens: []keystrokes.Token{}})
		requireSubscriberCount(t, hub, 1)

		if err := conn.Close(); err != nil {
			t.Fatal(err)
		}
		synctest.Wait()
		requireSubscriberCount(t, hub, 0)
	})
}

func TestSubscribeWriteTimesOut(t *testing.T) {
	synctest.Test(t, func(t *testing.T) {
		engine, hub := newSubscriptionTest(t)
		_, reader := openSubscription(t, engine, hub)
		synctest.Wait()
		requireSubscriberCount(t, hub, 1)

		time.Sleep(eventWriteTimeout + time.Millisecond)
		synctest.Wait()
		requireSubscriberCount(t, hub, 0)
		requireStreamClosed(t, reader)
	})
}

func TestHubCloseDrainsAndClosesSubscribers(t *testing.T) {
	synctest.Test(t, func(t *testing.T) {
		engine, hub := newSubscriptionTest(t)
		_, first := openSubscription(t, engine, hub)
		_, second := openSubscription(t, engine, hub)
		_, stalled := openSubscription(t, engine, hub)
		for _, reader := range []*bufio.Reader{first, second} {
			requireStateEvent(t, reader, engine.State())
			requireKeysEvent(t, reader, keystrokes.Snapshot{Tokens: []keystrokes.Token{}})
		}
		synctest.Wait()

		stopped := recorder.State{LastOutputFile: "/recording.webm"}
		hub.publish(control.Event{Type: "state", State: &stopped})
		closed := make(chan struct{})
		go func() {
			hub.close()
			close(closed)
		}()
		for _, reader := range []*bufio.Reader{first, second} {
			requireStateEvent(t, reader, stopped)
			requireStreamClosed(t, reader)
		}
		<-closed
		requireStreamClosed(t, stalled)
		_, afterClose := openSubscription(t, engine, hub)
		requireStreamClosed(t, afterClose)
	})
}

func newSubscriptionTest(t *testing.T) (*recorder.Recorder, *eventHub) {
	t.Helper()
	hub := newEventHub()
	t.Cleanup(hub.close)
	engine := &recorder.Recorder{}
	engine.SetStateListener(func(state recorder.State) {
		hub.publish(control.Event{Type: "state", State: &state})
	})
	return engine, hub
}

func openSubscription(t *testing.T, engine *recorder.Recorder, hub *eventHub) (net.Conn, *bufio.Reader) {
	t.Helper()
	server, client := net.Pipe()
	t.Cleanup(func() { _ = client.Close() })
	go handle(server, engine, hub)
	if err := client.SetDeadline(time.Now().Add(30 * time.Second)); err != nil {
		t.Fatal(err)
	}
	if err := json.NewEncoder(client).Encode(control.Request{Action: control.ActionSubscribe}); err != nil {
		t.Fatalf("send subscribe: %v", err)
	}
	return client, bufio.NewReader(client)
}

func readEvent(t *testing.T, reader *bufio.Reader) control.Event {
	t.Helper()
	line, err := reader.ReadBytes('\n')
	if err != nil {
		t.Fatalf("read event line: %v", err)
	}
	var event control.Event
	if err := json.Unmarshal(line, &event); err != nil {
		t.Fatalf("decode event %q: %v", line, err)
	}
	return event
}

func requireStateEvent(t *testing.T, reader *bufio.Reader, want recorder.State) {
	t.Helper()
	event := readEvent(t, reader)
	if event.Type != "state" || event.State == nil || event.Keys != nil {
		t.Fatalf("event = %+v, want a state event", event)
	}
	if *event.State != want {
		t.Fatalf("state = %+v, want %+v", *event.State, want)
	}
}

func requireKeysEvent(t *testing.T, reader *bufio.Reader, want keystrokes.Snapshot) {
	t.Helper()
	event := readEvent(t, reader)
	if event.Type != "keys" || event.Keys == nil || event.State != nil {
		t.Fatalf("event = %+v, want a keys event", event)
	}
	if !reflect.DeepEqual(*event.Keys, want) {
		t.Fatalf("keys = %+v, want %+v", *event.Keys, want)
	}
}

func requireStreamClosed(t *testing.T, reader *bufio.Reader) {
	t.Helper()
	line, err := reader.ReadBytes('\n')
	if len(line) != 0 || !errors.Is(err, io.EOF) {
		t.Fatalf("read after close = %q, %v, want EOF", line, err)
	}
}

func requireSubscriberCount(t *testing.T, hub *eventHub, want int) {
	t.Helper()
	hub.mu.Lock()
	count := len(hub.subscribers)
	hub.mu.Unlock()
	if count != want {
		t.Fatalf("subscriber count = %d, want %d", count, want)
	}
}

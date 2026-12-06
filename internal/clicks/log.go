package clicks

import (
	"math"
	"sync"
	"time"
)

type Log struct {
	mu       sync.Mutex
	elapsed  time.Duration
	observed time.Time
	running  bool
	events   []Event
}

func (log *Log) Sync(elapsed time.Duration, observed time.Time, running bool) {
	log.mu.Lock()
	defer log.mu.Unlock()
	log.elapsed, log.observed, log.running = elapsed, observed, running
}

func (log *Log) Add(sample Sample) {
	log.mu.Lock()
	defer log.mu.Unlock()
	if !log.running || log.observed.IsZero() {
		return
	}
	at := log.elapsed + sample.At.Sub(log.observed)
	if at < 0 {
		return
	}
	log.events = append(log.events, eventAt(at, sample))
}

func (log *Log) Events() []Event {
	log.mu.Lock()
	defer log.mu.Unlock()
	return append([]Event(nil), log.events...)
}

type ReplayLog struct {
	mu      sync.Mutex
	keep    time.Duration
	samples []Sample
}

func NewReplayLog(keep time.Duration) *ReplayLog {
	return &ReplayLog{keep: keep}
}

func (log *ReplayLog) Add(sample Sample) {
	log.mu.Lock()
	defer log.mu.Unlock()
	log.samples = append(log.samples, sample)
	cutoff := sample.At.Add(-log.keep)
	drop := 0
	for drop < len(log.samples) && log.samples[drop].At.Before(cutoff) {
		drop++
	}
	if drop > 0 {
		log.samples = append(log.samples[:0], log.samples[drop:]...)
	}
}

func (log *ReplayLog) Window(end time.Time, length time.Duration) []Event {
	log.mu.Lock()
	defer log.mu.Unlock()
	start := end.Add(-length)
	events := []Event{}
	for _, sample := range log.samples {
		if sample.At.Before(start) || sample.At.After(end) {
			continue
		}
		events = append(events, eventAt(sample.At.Sub(start), sample))
	}
	return events
}

func eventAt(at time.Duration, sample Sample) Event {
	return Event{
		Seconds: math.Round(at.Seconds()*1000) / 1000,
		Kind:    sample.Kind,
		Button:  sample.Button,
		X:       sample.X,
		Y:       sample.Y,
	}
}

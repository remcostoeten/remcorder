package recorder

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"time"
)

const (
	DefaultReplaySeconds = 30
	MinReplaySeconds     = 5
	MaxReplaySeconds     = 600
)

const (
	replayPollInterval = 100 * time.Millisecond
	replaySocketWait   = 5 * time.Second
	replayStopTimeout  = 10 * time.Second
)

var (
	ErrReplayActive      = errors.New("instant replay is already running")
	ErrReplayInactive    = errors.New("instant replay is not running")
	ErrReplaySaving      = errors.New("a replay is already being saved")
	ErrReplayStillSaving = errors.New("the replay is still being saved and will show up when it is done")
	ErrReplayUnsupported = errors.New("instant replay needs a gpu-screen-recorder build with the -ipc option")
	errReplayStopped     = errors.New("instant replay stopped before the replay was saved")
)

type replayBuffer struct {
	cmd       *exec.Cmd
	done      chan struct{}
	socket    string
	seconds   int
	capture   string
	region    string
	stderr    *tailBuffer
	stopping  bool
	signalled bool
	save      *replaySave
}

type replaySave struct {
	done chan struct{}
	err  error
}

type replayReply struct {
	Result string `json:"result"`
	Data   string `json:"data"`
}

func (r *Recorder) StartReplay(options StartOptions) (State, error) {
	r.mu.Lock()
	switch {
	case r.replay != nil:
		return r.unlockWithState(ErrReplayActive)
	case r.cmd != nil:
		return r.unlockWithState(ErrAlreadyRecording)
	case r.countdown != nil:
		return r.unlockWithState(ErrCountingDown)
	case r.selectCmd != nil:
		return r.unlockWithState(ErrAlreadySelecting)
	case !r.replayIPCSupport:
		return r.unlockWithState(ErrReplayUnsupported)
	}

	config := applyOptions(applyOptions(r.config, r.profile), options)
	config.StartDelay = 0
	if err := validateConfig(config); err != nil {
		return r.unlockWithState(err)
	}
	if config.ReplaySeconds == 0 {
		config.ReplaySeconds = DefaultReplaySeconds
	}
	if err := os.MkdirAll(config.OutputDirectory, 0o755); err != nil {
		return r.unlockWithState(fmt.Errorf("create output directory: %w", err))
	}
	socket := replaySocketPath()
	if err := os.MkdirAll(filepath.Dir(socket), 0o700); err != nil {
		return r.unlockWithState(fmt.Errorf("create replay socket directory: %w", err))
	}
	_ = os.Remove(socket)
	config.Codec = resolveCodec(config.Codec, r.videoCodecs)
	container := containerFor(config.Codec)

	args := append(captureArguments(config),
		"-r", strconv.Itoa(config.ReplaySeconds),
		"-ipc", socket,
		"-c", container,
		"-o", config.OutputDirectory)
	stderr := &tailBuffer{}
	cmd := exec.Command(r.binary, args...)
	cmd.Stdout = os.Stdout
	cmd.Stderr = stderr
	cmd.SysProcAttr = &syscall.SysProcAttr{Setpgid: true}
	if err := cmd.Start(); err != nil {
		r.lastError = err.Error()
		return r.unlockWithState(fmt.Errorf("start gpu-screen-recorder: %w", err))
	}

	buffer := &replayBuffer{
		cmd:     cmd,
		done:    make(chan struct{}),
		socket:  socket,
		seconds: config.ReplaySeconds,
		capture: config.Capture,
		region:  captureRegion(config),
		stderr:  stderr,
	}
	r.replay = buffer
	r.lastError = ""
	go r.waitReplay(buffer)
	return r.unlockAndPublish(), nil
}

func (r *Recorder) StopReplay(ctx context.Context) (State, error) {
	r.mu.Lock()
	buffer := r.replay
	if buffer == nil {
		return r.unlockWithState(ErrReplayInactive)
	}
	buffer.stopping = true
	save := buffer.save
	r.mu.Unlock()

	if save != nil {
		select {
		case <-save.done:
		case <-buffer.done:
		case <-ctx.Done():
			_ = signalProcessGroup(buffer.cmd.Process.Pid, syscall.SIGKILL)
			return r.State(), fmt.Errorf("timed out waiting for the replay save before stopping: %w", ctx.Err())
		}
	}

	r.mu.Lock()
	if !buffer.signalled {
		buffer.signalled = true
		err := signalProcessGroup(buffer.cmd.Process.Pid, syscall.SIGINT)
		if err != nil && !errors.Is(err, syscall.ESRCH) {
			buffer.signalled = false
			buffer.stopping = false
			return r.unlockWithState(fmt.Errorf("stop replay: %w", err))
		}
	}
	r.mu.Unlock()

	select {
	case <-buffer.done:
		return r.State(), nil
	case <-ctx.Done():
		_ = signalProcessGroup(buffer.cmd.Process.Pid, syscall.SIGKILL)
		return r.State(), fmt.Errorf("timed out stopping replay: %w", ctx.Err())
	}
}

func (r *Recorder) SaveReplay(ctx context.Context) (State, error) {
	r.mu.Lock()
	buffer := r.replay
	if buffer == nil || buffer.stopping {
		return r.unlockWithState(ErrReplayInactive)
	}
	if buffer.save != nil {
		return r.unlockWithState(ErrReplaySaving)
	}
	save := &replaySave{done: make(chan struct{})}
	buffer.save = save
	r.unlockAndPublish()

	go r.finishReplaySave(buffer, save)

	select {
	case <-save.done:
		return r.State(), save.err
	case <-ctx.Done():
		return r.State(), fmt.Errorf("%w: %w", ErrReplayStillSaving, ctx.Err())
	}
}

func (r *Recorder) finishReplaySave(buffer *replayBuffer, save *replaySave) {
	path, err := requestReplaySave(buffer)

	r.mu.Lock()
	buffer.save = nil
	if err == nil {
		r.lastOutput = path
		r.replaySaves++
		r.lastError = ""
	}
	save.err = err
	close(save.done)
	r.unlockAndPublish()
}

func requestReplaySave(buffer *replayBuffer) (string, error) {
	conn, err := dialReplay(buffer)
	if err != nil {
		return "", err
	}
	defer conn.Close()

	if _, err := conn.Write([]byte(`{"id":1,"name":"save-replay"}` + "\n")); err != nil {
		return "", fmt.Errorf("save replay: %w", err)
	}
	line, err := bufio.NewReader(conn).ReadBytes('\n')
	if err != nil {
		return "", fmt.Errorf("%w: %w", errReplayStopped, err)
	}
	return parseReplayReply(line)
}

func parseReplayReply(line []byte) (string, error) {
	var reply replayReply
	if err := json.Unmarshal(line, &reply); err != nil {
		return "", fmt.Errorf("read the replay save reply: %w", err)
	}
	if reply.Result != "ok" {
		return "", fmt.Errorf("save replay: %s", reply.Data)
	}
	if strings.TrimSpace(reply.Data) == "" {
		return "", errors.New("gpu-screen-recorder did not report the saved replay file")
	}
	return reply.Data, nil
}

func dialReplay(buffer *replayBuffer) (net.Conn, error) {
	deadline := time.Now().Add(replaySocketWait)
	for {
		conn, err := net.Dial("unix", buffer.socket)
		if err == nil {
			return conn, nil
		}
		if time.Now().After(deadline) {
			return nil, fmt.Errorf("connect to instant replay: %w", err)
		}
		select {
		case <-buffer.done:
			return nil, errReplayStopped
		case <-time.After(replayPollInterval):
		}
	}
}

func (r *Recorder) stopReplayForRecording() error {
	r.mu.Lock()
	active := r.replay != nil
	r.mu.Unlock()
	if !active {
		return nil
	}
	ctx, cancel := context.WithTimeout(context.Background(), replayStopTimeout)
	defer cancel()
	if _, err := r.StopReplay(ctx); err != nil && !errors.Is(err, ErrReplayInactive) {
		return err
	}
	return nil
}

func (r *Recorder) waitReplay(buffer *replayBuffer) {
	err := buffer.cmd.Wait()
	_ = os.Remove(buffer.socket)

	r.mu.Lock()
	if r.replay != buffer {
		r.mu.Unlock()
		close(buffer.done)
		return
	}
	r.replay = nil
	if err != nil && !buffer.stopping {
		detail := strings.TrimSpace(buffer.stderr.String())
		if detail != "" {
			r.lastError = fmt.Sprintf("instant replay stopped: %v: %s", err, detail)
		} else {
			r.lastError = fmt.Sprintf("instant replay stopped: %v", err)
		}
	}
	r.unlockAndPublish()
	close(buffer.done)
}

func replaySocketPath() string {
	return filepath.Join(filepath.Dir(portalTokenPath()), fmt.Sprintf("replay-%d.sock", os.Getpid()))
}

func (r *Recorder) unlockWithState(err error) (State, error) {
	state := r.stateLocked(time.Now())
	r.mu.Unlock()
	return state, err
}

func (r *Recorder) unlockAndPublish() State {
	r.stateRevision++
	revision := r.stateRevision
	state := r.stateLocked(time.Now())
	listener := r.stateListener
	r.mu.Unlock()

	r.publishMu.Lock()
	defer r.publishMu.Unlock()
	if revision > r.publishedRevision {
		r.publishedRevision = revision
		notify(listener, state)
	}
	return state
}

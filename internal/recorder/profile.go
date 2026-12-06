package recorder

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"reflect"
	"time"
)

func DefaultProfilePath() (string, error) {
	directory, err := os.UserConfigDir()
	if err != nil {
		return "", fmt.Errorf("find config directory: %w", err)
	}
	return filepath.Join(directory, "remcorder", "profile.json"), nil
}

func (r *Recorder) LoadProfile(path string) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.profilePath = path
	r.profile = StartOptions{}

	data, err := os.ReadFile(path)
	if errors.Is(err, os.ErrNotExist) {
		return nil
	}
	if err != nil {
		return fmt.Errorf("read profile: %w", err)
	}
	var profile StartOptions
	if err := json.Unmarshal(data, &profile); err != nil {
		return fmt.Errorf("parse profile %s: %w", path, err)
	}
	if err := validateConfig(applyOptions(r.config, profile)); err != nil {
		return fmt.Errorf("profile %s: %w", path, err)
	}
	r.profile = profile
	return nil
}

func (r *Recorder) Configure(options StartOptions) (StartOptions, State, error) {
	r.mu.Lock()
	defer r.mu.Unlock()

	merged := mergeOptions(r.profile, options)
	if err := validateConfig(applyOptions(r.config, merged)); err != nil {
		return r.profile, r.stateLocked(time.Now()), err
	}
	if !reflect.DeepEqual(merged, r.profile) && r.profilePath != "" {
		if err := writeProfile(r.profilePath, merged); err != nil {
			return r.profile, r.stateLocked(time.Now()), err
		}
	}
	r.profile = merged
	return merged, r.stateLocked(time.Now()), nil
}

func (r *Recorder) Profile() StartOptions {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.profile
}

func mergeOptions(base, update StartOptions) StartOptions {
	if update.OutputDirectory != "" {
		base.OutputDirectory = update.OutputDirectory
	}
	if update.Capture != "" {
		base.Capture = update.Capture
	}
	if update.Region != "" {
		base.Region = update.Region
	}
	if update.FPS != 0 {
		base.FPS = update.FPS
	}
	if update.Audio != nil {
		base.Audio = update.Audio
	}
	if update.Codec != "" {
		base.Codec = update.Codec
	}
	if update.Quality != "" {
		base.Quality = update.Quality
	}
	if update.Cursor != nil {
		base.Cursor = update.Cursor
	}
	if update.RestorePortalSession != nil {
		base.RestorePortalSession = update.RestorePortalSession
	}
	if update.Keystrokes != nil {
		base.Keystrokes = update.Keystrokes
	}
	if update.KeystrokeHold != nil && *update.KeystrokeHold > 0 {
		base.KeystrokeHold = update.KeystrokeHold
	}
	if update.StartDelay != nil {
		base.StartDelay = update.StartDelay
	}
	if update.ReplaySeconds != 0 {
		base.ReplaySeconds = update.ReplaySeconds
	}
	return base
}

func writeProfile(path string, profile StartOptions) error {
	if err := os.MkdirAll(filepath.Dir(path), 0o700); err != nil {
		return fmt.Errorf("create profile directory: %w", err)
	}
	data, err := json.MarshalIndent(profile, "", "  ")
	if err != nil {
		return err
	}
	temporary := path + ".tmp"
	if err := os.WriteFile(temporary, append(data, '\n'), 0o600); err != nil {
		return fmt.Errorf("save profile: %w", err)
	}
	if err := os.Rename(temporary, path); err != nil {
		_ = os.Remove(temporary)
		return fmt.Errorf("save profile: %w", err)
	}
	return nil
}

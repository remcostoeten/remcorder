package recorder

import (
	"context"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func TestProfileOverridesDaemonFlagsAndStartOptionsOverrideProfile(t *testing.T) {
	tempDirectory := t.TempDir()
	argumentsPath := filepath.Join(tempDirectory, "arguments")
	binary := writeFakeRecorder(t, tempDirectory, `
output=""
for argument in "$@"; do output="$argument"; done
printf '%s\n' "$@" > "`+argumentsPath+`"
trap 'printf "finalized" > "$output"; exit 0' INT
while true; do sleep 0.05; done
`)
	engine := testRecorder(tempDirectory, binary)
	if err := engine.LoadProfile(filepath.Join(tempDirectory, "profile.json")); err != nil {
		t.Fatalf("LoadProfile() error = %v", err)
	}
	microphone := "default_output|default_input"
	if _, _, err := engine.Configure(StartOptions{Capture: "region", Region: "800x600+10+20", FPS: 30, Audio: &microphone}); err != nil {
		t.Fatalf("Configure() error = %v", err)
	}

	tests := []struct {
		name    string
		options StartOptions
		want    []string
	}{
		{
			name:    "a start without options uses the profile",
			options: StartOptions{},
			want:    []string{"-w\nregion\n", "-region\n800x600+10+20\n", "-f\n30\n", "-a\ndefault_output|default_input\n", "-q\nvery_high\n"},
		},
		{
			name:    "options on a start win for that recording",
			options: StartOptions{Capture: "screen", FPS: 60},
			want:    []string{"-w\nscreen\n", "-f\n60\n", "-a\ndefault_output|default_input\n"},
		},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			if _, err := engine.StartWithOptions(test.options); err != nil {
				t.Fatalf("StartWithOptions() error = %v", err)
			}
			time.Sleep(150 * time.Millisecond)
			ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
			defer cancel()
			if _, err := engine.Stop(ctx); err != nil {
				t.Fatalf("Stop() error = %v", err)
			}
			arguments, err := os.ReadFile(argumentsPath)
			if err != nil {
				t.Fatal(err)
			}
			for _, want := range test.want {
				if !strings.Contains(string(arguments), want) {
					t.Fatalf("arguments = %q, want %q", arguments, want)
				}
			}
		})
	}
	if profile := engine.Profile(); profile.Capture != "region" || profile.FPS != 30 {
		t.Fatalf("a start with options changed the profile: %#v", profile)
	}
}

func TestConfigureMergesAndPersists(t *testing.T) {
	tempDirectory := t.TempDir()
	path := filepath.Join(tempDirectory, "nested", "profile.json")
	engine := testRecorder(tempDirectory, "/bin/false")
	if err := engine.LoadProfile(path); err != nil {
		t.Fatalf("LoadProfile() error = %v", err)
	}

	noAudio := ""
	if _, _, err := engine.Configure(StartOptions{Capture: "portal", FPS: 30, Audio: &noAudio}); err != nil {
		t.Fatalf("Configure() error = %v", err)
	}
	merged, _, err := engine.Configure(StartOptions{Quality: "ultra"})
	if err != nil {
		t.Fatalf("Configure() error = %v", err)
	}
	if merged.Capture != "portal" || merged.FPS != 30 || merged.Quality != "ultra" || merged.Audio == nil || *merged.Audio != "" {
		t.Fatalf("merged profile = %#v", merged)
	}

	info, err := os.Stat(path)
	if err != nil {
		t.Fatalf("profile was not saved: %v", err)
	}
	if info.Mode().Perm() != 0o600 {
		t.Fatalf("profile mode = %v, want 0600", info.Mode().Perm())
	}

	reloaded := testRecorder(tempDirectory, "/bin/false")
	if err := reloaded.LoadProfile(path); err != nil {
		t.Fatalf("LoadProfile() error = %v", err)
	}
	profile := reloaded.Profile()
	if profile.Capture != "portal" || profile.FPS != 30 || profile.Quality != "ultra" || profile.Audio == nil || *profile.Audio != "" {
		t.Fatalf("reloaded profile = %#v", profile)
	}
}

func TestConfigureRejectsAnInvalidProfile(t *testing.T) {
	tempDirectory := t.TempDir()
	path := filepath.Join(tempDirectory, "profile.json")
	engine := testRecorder(tempDirectory, "/bin/false")
	if err := engine.LoadProfile(path); err != nil {
		t.Fatalf("LoadProfile() error = %v", err)
	}
	if _, _, err := engine.Configure(StartOptions{FPS: 30}); err != nil {
		t.Fatalf("Configure() error = %v", err)
	}

	tests := []struct {
		name    string
		options StartOptions
	}{
		{name: "region capture without a region", options: StartOptions{Capture: "region"}},
		{name: "malformed region", options: StartOptions{Capture: "region", Region: "800x600"}},
		{name: "frame rate out of range", options: StartOptions{FPS: 5000}},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			if _, _, err := engine.Configure(test.options); err == nil {
				t.Fatal("Configure() error = nil, want a validation error")
			}
			if profile := engine.Profile(); profile.Capture != "" || profile.FPS != 30 {
				t.Fatalf("a rejected update changed the profile: %#v", profile)
			}
		})
	}
}

func TestLoadProfileHandlesMissingAndCorruptFiles(t *testing.T) {
	tests := []struct {
		name    string
		content string
		wantErr bool
	}{
		{name: "missing file", content: "", wantErr: false},
		{name: "corrupt json", content: "{not json", wantErr: true},
		{name: "invalid settings", content: `{"capture":"region","region":"nope"}`, wantErr: true},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			tempDirectory := t.TempDir()
			path := filepath.Join(tempDirectory, "profile.json")
			if test.content != "" {
				if err := os.WriteFile(path, []byte(test.content), 0o600); err != nil {
					t.Fatal(err)
				}
			}
			engine := testRecorder(tempDirectory, "/bin/false")
			err := engine.LoadProfile(path)
			if (err != nil) != test.wantErr {
				t.Fatalf("LoadProfile() error = %v, wantErr %v", err, test.wantErr)
			}
			if profile := engine.Profile(); profile != (StartOptions{}) {
				t.Fatalf("profile = %#v, want empty", profile)
			}
			if _, _, err := engine.Configure(StartOptions{FPS: 24}); err != nil {
				t.Fatalf("Configure() after load error = %v", err)
			}
			if _, err := os.Stat(path); err != nil {
				t.Fatalf("Configure() did not save to the loaded path: %v", err)
			}
		})
	}
}

func TestConfigurePersistsApplicationAudio(t *testing.T) {
	tempDirectory := t.TempDir()
	path := filepath.Join(tempDirectory, "profile.json")
	engine := testRecorder(tempDirectory, "/bin/false")
	if err := engine.LoadProfile(path); err != nil {
		t.Fatalf("LoadProfile() error = %v", err)
	}

	application := "default_input|app:firefox"
	if _, _, err := engine.Configure(StartOptions{Audio: &application}); err != nil {
		t.Fatalf("Configure() error = %v", err)
	}
	if _, _, err := engine.Configure(StartOptions{FPS: 30}); err != nil {
		t.Fatalf("Configure() error = %v", err)
	}
	missingName := "app:"
	if _, _, err := engine.Configure(StartOptions{Audio: &missingName}); err == nil {
		t.Fatal("Configure() accepted an application source without a name")
	}

	reloaded := testRecorder(tempDirectory, "/bin/false")
	if err := reloaded.LoadProfile(path); err != nil {
		t.Fatalf("LoadProfile() error = %v", err)
	}
	profile := reloaded.Profile()
	if profile.Audio == nil || *profile.Audio != application || profile.FPS != 30 {
		t.Fatalf("reloaded profile = %#v, want audio %q", profile, application)
	}

	except := "app-inverse:discord"
	merged, _, err := reloaded.Configure(StartOptions{Audio: &except})
	if err != nil {
		t.Fatalf("Configure() error = %v", err)
	}
	if merged.Audio == nil || *merged.Audio != except || merged.FPS != 30 {
		t.Fatalf("merged profile = %#v, want audio %q", merged, except)
	}
}

func TestLoadProfileRejectsApplicationAudioWithoutAName(t *testing.T) {
	tempDirectory := t.TempDir()
	path := filepath.Join(tempDirectory, "profile.json")
	if err := os.WriteFile(path, []byte(`{"audio":"app-inverse:"}`), 0o600); err != nil {
		t.Fatal(err)
	}
	engine := testRecorder(tempDirectory, "/bin/false")
	if err := engine.LoadProfile(path); err == nil {
		t.Fatal("LoadProfile() accepted an application source without a name")
	}
}

<p align="center">
  <img src="docs/assets/readme-banner.png" width="960" alt="Remcorder, screen recording for Linux" />
</p>

<p align="center">
  <a href="https://github.com/remcostoeten/remcorder/releases">Downloads</a> |
  <a href="docs/usage.md">User guide</a> |
  <a href="https://github.com/remcostoeten/remcorder/issues">Report a bug</a>
</p>

Remcorder is a screen recorder for Linux with a small Qt window, a tray icon and a command line client for keyboard shortcuts. It records through gpu-screen-recorder and saves files on your machine.

Recording runs in a background service, so closing the window doesn't stop it. The app, the tray and the command line all control the same recording.

<p align="center">
  <img src="docs/assets/app.png" width="480" alt="Remcorder window with capture mode, audio controls, quality settings, and the record button" />
</p>

## Features

- Record a monitor, a region or a window through the desktop portal.
- Capture desktop audio and your microphone, with a live input meter and gain control.
- Pause and resume from the app, the tray, the recording pill or a keyboard shortcut.
- Keep the last 15 to 120 seconds in memory with instant replay and save them when something happens.
- Show keystrokes, draw on screen or add a floating webcam bubble.
- Trim a video into a separate copy. Drop a file on the window, choose **Edit video**, or use **Open with** in your file manager.
- Lower the volume of the copy or mute it. The waveform shows under the preview.
- Set the frame rate, codec, quality, a start delay and sound cues.

Some overlays need compositor support or input permissions. Read the [compatibility notes](#compatibility) before you turn them on.

## Usage

Choose a monitor, **Region** or portal capture in the app, set the desktop audio and microphone inputs, and press the record button. Stop from the floating pill or the tray, then open, rename or trim the saved file.

Files go to `Recordings` inside your XDG Videos directory by default. A trim export creates a new file and keeps the original.

To start the app in the tray, run `remcorder --tray`. From a source checkout, `make tray` installs it and sets up tray autostart.

## Install

Packages are published on the [releases page](https://github.com/remcostoeten/remcorder/releases).

### Arch Linux

Download the `.pkg.tar.zst`, then run this in the directory that holds it:

```sh
sudo pacman -U ./remcorder-*.pkg.tar.zst
systemctl --user enable --now remcorder.service
remcorder
```

The package includes the app, the daemon, the command line client and a desktop entry. Install `ffmpeg` for trimming and `libpulse` for the microphone controls. If no package exists for the version you want, build from source.

### From source

You need a C++20 compiler, CMake, Go (the version is in [go.mod](go.mod)), Qt 6.8 or newer, and the `gpu-screen-recorder` executable on your `PATH`.

The prerequisite script supports Arch, Debian 13+, Ubuntu 25.04+, Fedora, openSUSE and their derivatives. It lists what it will install, asks before it uses `sudo`, then checks every tool and version. Pass `--yes` to skip the prompts or `--check` to only check. To install the packages yourself, start from [the package list](scripts/packages.conf).

```sh
git clone https://github.com/remcostoeten/remcorder.git
cd remcorder
./scripts/pre-reqs.sh
make install
systemctl --user enable --now remcorder.service
remcorder
```

`make install` runs the project checks and installs to `~/.local`. If your shell doesn't have `~/.local/bin` in `PATH`, add it.

On Fedora the script offers a COPR for `gpu-screen-recorder`. On Debian and Ubuntu you need to [build it yourself](https://git.dec05eba.com/gpu-screen-recorder/about/). Remcorder needs the command line executable, not only the Flatpak app.

## Keyboard shortcuts and scripts

On KDE Plasma, Hyprland and other desktops with the global shortcuts portal, open **Recording → Shortcuts** in the app and press **Set up shortcuts**. Your desktop asks which keys to use, Meta+Shift+R, Meta+Shift+P and Meta+Alt+R (save instant replay) by default. They work while the app runs, also from the tray, so turn on **Start at login** there as well.

Without the portal, bind these commands in your desktop or compositor settings:

```sh
remcorderctl toggle
remcorderctl toggle-pause
remcorderctl save-replay
```

In Hyprland, for example:

```ini
bind = SUPER SHIFT, R, exec, remcorderctl toggle
bind = SUPER SHIFT, P, exec, remcorderctl toggle-pause
bind = SUPER ALT, R, exec, remcorderctl save-replay
```

A shortcut records with the settings you chose in the app: capture source, region, audio, quality and keystrokes. The app saves them in the daemon whenever you change one.

Other commands:

```sh
remcorderctl --delay 3s start
remcorderctl --open-dir stop
remcorderctl --json status
remcorderctl configure -fps 30 -quality high
remcorderctl replay-start -replay-seconds 60
remcorderctl replay-stop
remcorderctl watch
remcorder --trim /path/to/video.mp4
```

Options go before the command. The [user guide](docs/usage.md) covers every command, the overlays, audio and daemon settings.

## Compatibility

Remcorder targets Linux with a systemd user session. Capture and codec support depend on your GPU, drivers, desktop session and `gpu-screen-recorder`.

| Feature | Requirements and limits |
| --- | --- |
| Portal capture | A working desktop screencast portal |
| Overlays on Wayland | LayerShellQt and a compositor with layer-shell support. GNOME falls back to ordinary windows. |
| Keystrokes and annotation pen | Read access to keyboard devices under `/dev/input`. See the [setup instructions](docs/usage.md#keystroke-overlay). |
| Keystroke labels | Labels assume a US keyboard layout |
| Click highlights | KDE Plasma's KWin mouse click effect |
| Trim export and waveform | `ffmpeg`. Motion blur is experimental. |
| Microphone controls | `pactl`, through PipeWire's PulseAudio compatibility layer or PulseAudio |

The keystroke overlay shows input from any application, including passwords. Pause or stop recording before you type anything private. The annotation pen also monitors input while it's enabled in the running app.

The native app has its own recording overlays. Enable `remcorder-overlay.service` only if you want the standalone overlay for command line use. Running both can show duplicates.

## Development

Development needs the toolchain listed under [From source](#from-source).

```sh
make check # Go tests, go vet, the Qt build and tests, and QML lint
```

See [CONTRIBUTING.md](CONTRIBUTING.md) for the source layout and development setup, and [docs/releasing.md](docs/releasing.md) for releases and artwork.

<br/>

xxx,<br/>
[Remco Stoeten](https://remcostoeten.com)<br/>
<small>MIT</small>

<sub>PS: [gpu-screen-recorder](https://git.dec05eba.com/gpu-screen-recorder/about/) does the capture.</sub>

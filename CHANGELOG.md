# Changelog

## Unreleased

### Added

- Instant replay keeps the last 15 to 120 seconds in memory and saves them on demand from the app, the tray, a global shortcut or `remcorderctl save-replay`. Starting a normal recording stops the replay buffer. Needs a gpu-screen-recorder build with `-ipc`. ([#2](https://github.com/remcostoeten/remcorder/issues/2))
- Copying a recording puts the file itself on the clipboard, so it pastes into chat apps and file managers. A new setting copies every recording when it is saved, and the Library and tray can copy any recent recording. ([#3](https://github.com/remcostoeten/remcorder/issues/3))
- The editor splits a video at the playhead and removes or speeds up (2x, 4x, 8x) any segment, with keyboard shortcuts. Exports join the kept segments with the audio, motion blur, GIF and size options applied. ([#6](https://github.com/remcostoeten/remcorder/issues/6))
- The editor exports GIFs and videos that fit under 10, 25 or 50 MB, and shows the estimated size before exporting. ([#4](https://github.com/remcostoeten/remcorder/issues/4))
- **Mute** on the saved recording card and in the Library removes the audio track from the recording in place, without re-encoding. ([#8](https://github.com/remcostoeten/remcorder/issues/8))
- **Sound → Audio** can record a single app, or every app except one, instead of all desktop audio. It lists the apps playing audio, and the choice is saved for keybound recordings and instant replay. `remcorderctl` takes `-app` and `-app-except`. ([#5](https://github.com/remcostoeten/remcorder/issues/5))
- Auto-zoom on clicks. The daemon logs clicks and cursor positions next to monitor and region recordings, the editor turns them into zooms you can move, remove or set to 1.5x, 2x or 3x, and exports render them with the cuts, speed changes, motion blur, GIF and size options. On KDE Plasma the cursor position comes from KWin; elsewhere it is estimated from mouse movement. ([#7](https://github.com/remcostoeten/remcorder/issues/7))
- **Recording → Shortcuts** sets up global shortcuts through the desktop portal on KDE Plasma, Hyprland and other desktops that support it.
- Keybound recordings use the capture source, region, audio, quality and keystroke settings chosen in the app.
- The daemon runs the start countdown, so shortcuts count down too, and pressing the shortcut again cancels it.
- `remcorderctl watch` streams daemon state and keystrokes.

### Changed

- Recordings default to VP9 in WebM.
- Each entry under **Recent recordings** in the tray is a submenu with Open and Copy to clipboard.
- The app talks to the daemon asynchronously, so a slow daemon no longer freezes the window.

### Fixed

- The tray autostart entry uses an absolute path.
- Crash errors are shorter, and `REMCORDER_SOCKET` is honored everywhere.

## 0.3.0 (2026-09-26)

- Standalone video editor that opens any video, with audio volume and mute for the exported copy.
- Experimental motion blur with a preview at the playhead.
- Microphone input meter, listen-back and gain control.

## 0.2.0 (2026-09-07)

- Screen annotations, a keystroke overlay and a floating webcam bubble.
- Release tooling and an Arch Linux package.

## 0.1.0 (2026-08-22)

- Region capture, trim preview, start delay and sound cues.
- Remcorder icon set, tray icons and window branding.
- Neutral near-black theme.

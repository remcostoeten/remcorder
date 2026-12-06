# Using Remcorder

Launch **Remcorder** from the desktop application menu, or run `remcorder`. The
graphical application can start the background service automatically, and
settings are saved with Qt's standard per-user storage.

## Live in the system tray

```sh
make tray
```

That builds, installs, writes `~/.config/autostart/remcorder-tray.desktop`, and
relaunches Remcorder straight into the tray with no window. The tray menu starts,
pauses, stops, and opens recordings; clicking the icon opens the window, and
closing the window returns it to the tray instead of quitting.

```sh
make tray-off   # remove the autostart entry and stop the tray instance
remcorder --tray
```

`--tray` is ignored when the desktop has no tray, or when `--trim` is passed, so
the app never starts invisible with no way to reach it.

## Start delay and sound cues

**Capture → Start delay** (Off / 3s / 5s / 10s) holds the recording back so you
can bring the right window forward first. During the countdown the hero card
shows the seconds left and the record button turns into a cancel button; `Esc`,
the tray's stop entry, and clicking the button all abort it.

The daemon runs the countdown, so a keybound `remcorderctl toggle` counts down
too, and pressing the shortcut again during the countdown cancels it.

**Capture → Sound cues** plays a synthesized two-note ping when a recording
starts, a falling pair when it stops, and a tick per countdown second. The tones
are generated in memory and played through the default output device, so they do
not depend on the system bell being enabled. Toggling the setting on plays a
sample ping.

## Instant replay

Instant replay keeps the last few seconds of your screen in memory, so you can
save something that already happened, like a bug that showed up once. Turn it on
under **Recording → Instant replay** or from the tray, and pick 15, 30, 60 or
120 seconds. It uses the same capture source, audio and quality as a recording.

While it runs, the tray icon shows a red dot and the window shows **Save last
30s**. Save from there, the tray, the global shortcut or `remcorderctl
save-replay`. The file lands in the recordings folder and shows in the
**Recording saved** card like any other recording. The buffer keeps running
after a save.

Replay and a normal recording do not run at the same time. Starting a recording
stops the replay buffer without saving it; turn replay on again when the
recording is done. Picking a portal source for a recording stops it too. The
buffer lives in RAM, so longer lengths at high quality use more memory.

Instant replay needs a gpu-screen-recorder build with the `-ipc` option, which
reports the saved file once it is complete.

## Screen annotations

The native app's **Annotation pen** works while Remcorder is open, including in
the tray. **Double-tap left Shift within 350ms** to enter drawing mode, then drag
with the left mouse button to draw. The recording pill stays clickable while
drawing; everything else receives no pointer input. Double-tap left Shift again
to return pointer input to the desktop; the drawings remain visible and click
through.

Pick a **Pen color** in Overlay settings, or in drawing mode **double
right-click within 350ms** to open the color palette. Choose a swatch, or
**scroll up/down** while the palette is open to increase/decrease the width
(1–40px). Leaving drawing mode closes the palette.
Shift used with typing does not count; other keyboard keys leave drawing mode.

Set **Drawings stay (seconds)** in Overlay settings, or **Visible for** in the
palette, from 1 to 300 seconds (default 5). Each stroke's timer starts when you
finish drawing it. It then erases along its own path, from start to end, over
250ms. **Fade drawings without path motion** uses a gentle whole-stroke fade
instead. Color, width, duration, and preferences persist between launches;
changes apply to new strokes.

This uses the same `/dev/input` keyboard permissions described under keystrokes
below. Missing access is reported beside the pen switch. On Wayland, desktop
stacking requires a compositor supporting layer-shell and a LayerShellQt build.
Annotations are desktop overlays: monitor/region recordings include them, while
portal capture of a single application window may exclude them. The standalone
daemon/overlay launcher does not provide the pen; keep the native app running.

## Microphone

Turning **Sound → Microphone** on reveals a live input meter with peak hold, a
**Listen** button that plays the microphone through the default output, and a
**Gain** slider.

Listen-back is disabled while recording, and switches itself off when a recording
starts, because desktop-audio capture would otherwise record the loopback. Use
headphones while listening.

The gain slider is not monitor-only: it sets the PipeWire source volume through
`pactl`, so it changes what is recorded, and stays applied system-wide until
changed again. The monitor stream is only open while the window is visible and
the microphone is enabled.

## Application audio

**Sound → Audio** records all desktop audio by default. To keep notification
sounds, music or calls out of a recording, open the Audio menu and pick:

- **One app** records only the app you choose, like a browser or a game.
- **All but one** records every app except the one you choose, like a chat app.

The list shows the apps playing audio right now. Opening the menu refreshes it,
and **Refresh** looks again. Start playback first if an app is missing. A saved
app stays selected when it is quiet, marked **not playing**, and is recorded
once it plays. The microphone is still added when it is on. Until you pick an
app, all desktop audio is recorded.

The choice is saved in the daemon profile, so keybound recordings and instant
replay use it too. It uses gpu-screen-recorder's `app:` and `app-inverse:`
sources, which need PipeWire. `gpu-screen-recorder --list-application-audio`
prints the same list.

## After a recording

When a recording stops, the main window shows a **Recording saved** card with a
thumbnail, the file name, resolution, length, and size. Click the name (or the
pencil) to rename the file in place — the extension is kept, and a name that is
already taken is refused inline. **Open** plays the file, **Show in folder**
selects it in your file manager (through `org.freedesktop.FileManager1`, falling
back to opening the folder), **Trim** opens the editor, and the copy button puts
the recording itself on the clipboard. The card stays for the last recording
until you dismiss it or start a new one; the Library and the tray menu also
offer **Show in folder** per recording.

### Copy to the clipboard

The copy button places the file on the clipboard as a file, not as text, so
Slack, Discord, Teams, a GitHub comment or a file manager paste the video
itself. Apps that only accept text paste the path instead. The Library has the
same button on every recording, and the tray menu offers **Copy last recording**
and **Copy to clipboard** under each entry in **Recent recordings**.

Turn on **Recording → Copy when saved** to copy every new recording as soon as
it is saved.

### Mute a recording

The speaker button on the card, and on each recording in the Library, removes
the audio track from the file. The video is copied as is, without re-encoding,
so it takes a moment even for long recordings. The original file is replaced,
because the point is that the audio no longer exists: ffmpeg writes a hidden
copy next to it, which then replaces the original in one step. If ffmpeg is
missing or fails, an error appears on the card and the original stays
untouched. The card shows the new size and **No audio** afterwards, and the
button is disabled for files without an audio track. Muting needs `ffmpeg` and
`ffprobe`.

## Trimming

After a recording is saved, choose **Trim**. The editor works on any video, not
only your recordings. Open one by:

- dropping a video file on the main window, the Library, or the editor itself,
- choosing **Edit video** in the main window, **Edit a video…** in the Library,
  or **Open…** in the editor header,
- picking **Open with → Remcorder** in your file manager.

The editor provides a video preview, the audio waveform, and a range slider.
Click or drag on the waveform to seek; the selected range is highlighted.
Export always creates a new file and never modifies the source. It is saved next
to the source, or in your recordings folder when the source folder is not
writable. Progress and completion show in both the main window and the tray,
and closing the window is safe because the export continues in the tray.

Under the range slider, the segment strip splits the video into parts you can
cut or speed up. **Split** (or S) splits the segment under the playhead.
Click a segment, or Tab to the strip and use Left and Right, to select it.
**Remove** (or Delete) cuts the selected segment from the copy, and pressing it
again restores it. **Speed** (or 1, 2, 4 and 8) plays the selected segment at
1x, 2x, 4x or 8x, which suits waiting on builds or page loads. Preview playback
skips removed segments and plays sped-up ones at their speed. The start and end
handles still trim the outer range; segments outside it are dimmed and ignored.
The duration under the slider and the size estimate account for removed and
sped-up segments. Export joins the kept segments in one FFmpeg pass with the
audio, motion blur and format choices below applied; sped-up audio keeps its
pitch.

### Auto-zoom

While a monitor or region recording runs, including instant replay, the daemon
logs mouse button presses and the cursor position (ten samples a second) to a
click log next to the video, `<name>.clicks.json`. Times are seconds into the
video with paused stretches left out, and the log stores the captured area so
positions map to video pixels. Renaming a recording from the app moves its
click log along, and muting keeps it, since the file stays in place.

When the opened video has a click log, the **Auto-zoom** card is on and a row of
zooms appears under the segment strip. Each zoom eases in just before a click,
stays in while further clicks land nearby within a few seconds, and eases back
out 1.5 seconds after the last one. A blue frame on the preview shows the part
of the screen the copy keeps at the playhead.

Click a zoom, or Tab to the row and use Left and Right, to select it and jump
to it. Drag it, or press Shift with Left or Right, to move it. With a zoom
selected, pick **1.5x**, **2x** or **3x**, **Start here** to move it to the
playhead, or **Remove** (or Delete while the row has focus). Escape clears the
selection and **Reset** rebuilds every zoom from the click log. Turning the
card off exports without zooming.

Export renders the zoom at the source resolution before cutting and speeding up
segments, so zooms stay on the frames they belong to, and it combines with
motion blur, GIF and Fit size.

Limits:

- Clicks are read from `/dev/input`, so they need the `input` group described
  under [Keystroke overlay](#keystroke-overlay). Touchpad taps are tap-to-click
  gestures that the touchpad never reports as a button, so only physical
  touchpad clicks count.
- On KDE Plasma the daemon loads a small KWin script for the length of the
  recording that reports the true cursor position over D-Bus, without extra
  permissions. Elsewhere the position is estimated by adding up raw mouse
  movement from the middle of the capture. That ignores pointer acceleration
  and cannot see touchpads or tablets, so zooms can land off target; the editor
  says so, and you can move or remove them.
- Portal window captures get no click log, because the window has no fixed
  place on screen to map clicks to.
- With several monitors and the **Primary display** capture, the daemon maps
  clicks to the first monitor gpu-screen-recorder lists. Pick a monitor by name
  for an exact match.
- A saved replay's click log covers the saved file's length as measured with
  `ffprobe`, or the replay length when `ffprobe` is missing.

The **Audio** card lowers the volume of the copy (0 to 100%) or mutes it, which
drops the audio track entirely. The preview plays at the same volume once you
press Play, and the waveform scales to match. Files without audio show
**No audio track** and the card is disabled.

The editor also carries the experimental **Motion blur** toggle, which blends
successive frames as the copy is encoded. It is frame blending, not true motion
blur: scrolling and window drags look smoother, content that does not move stays
sharp, and very fast motion shows as a few ghost copies rather than a streak.
Subtle, Smooth, and Strong blend roughly 30, 50, and 85 ms of footage, so the
look is the same at any frame rate (2, 3, and 5 frames at 60 fps). Recordings
are resampled to a constant frame rate first so idle gaps are not blended.

**Preview at playhead** renders two seconds from the playhead with the chosen
strength, using hardware decoding when available. **Split** shows the original
on the left and the blurred result on the right; **Blurred** shows the whole
frame. Changing the strength re-renders the preview. Blur is a per-export
choice rather than a persistent setting, so nothing is processed unless you ask
for it. The result is named
`recording-trim.mp4`, or `recording-trim-blur.mp4` when blur is on.

The **Export as** card picks the output format. The estimated size of the
result shows next to the title and updates as you move the range.

- **Video** is the normal export described above.
- **GIF** builds a palette from the selected range and applies it in one pass.
  Choose a width of 480 px, 720 px, or the original width (never upscaled) and
  10, 15, or 24 fps. GIFs have no sound, so the Audio card is disabled. Motion
  blur still applies before the conversion. The GIF size estimate is rough
  because it depends on how much of the screen moves.
- **Fit size** targets 10, 25, or 50 MB for chat apps and issue trackers with an
  upload cap. The video bitrate comes from the selected range's length minus
  128 kbps of audio, with a 6% safety margin, and the copy is encoded twice with
  libx264 so it lands under the limit. Progress covers both passes. Ranges too
  long to reach a watchable bitrate show a warning and cannot be exported; pick
  a shorter range or a larger limit.

A GIF is named `recording-trim.gif` and a size-limited copy
`recording-trim-25mb.mp4`, with `-blur` added after `-trim` when blur is on.

You can also open the editor directly:

```sh
remcorder --trim /path/to/video.mp4
```

## CLI

```sh
remcorderctl start
remcorderctl status
remcorderctl pause
remcorderctl resume
remcorderctl toggle-pause
remcorderctl stop
remcorderctl discard                  # stop and delete the file instead of keeping it
remcorderctl toggle
remcorderctl rename "demo take"       # rename the last recording; the extension is kept
remcorderctl --json status
remcorderctl watch
remcorderctl --delay 3s start
remcorderctl --open stop              # open the recording when it stops
remcorderctl --open-dir stop          # open the recording's folder when it stops
remcorderctl configure                # show the saved recording profile
remcorderctl configure -capture portal -fps 30
remcorderctl start -capture screen    # one recording only; the profile is unchanged
remcorderctl replay-start             # keep the last 30 seconds in memory
remcorderctl replay-start -replay-seconds 60
remcorderctl save-replay              # save the buffer to the recordings folder
remcorderctl --open save-replay       # save it and open the file
remcorderctl replay-stop              # stop the buffer without saving
```

`configure` changes the saved recording profile that `start` and `toggle` use
when they get no options of their own. The app saves your choices there whenever
you change a setting, so a keybound `toggle` records the same capture source,
region, audio, quality and keystroke setting as the record button. It accepts
`-capture`, `-region`, `-fps`, `-audio`, `-app`, `-app-except`, `-codec` and
`-quality`; `-audio ""` turns audio off. `-app firefox` records only Firefox and
`-app-except discord` records every app except Discord. Both add to the
`-audio` sources given on the same command and replace the audio otherwise, so
`-audio default_input -app firefox` records Firefox and the microphone. The same flags on `start` or `toggle` apply to that one
recording. The profile lives in `~/.config/remcorder/profile.json`.

`--delay` counts down before the recording starts, so you can switch windows
first. Like the other recording flags it works on `start` and `toggle` for one
recording, or on `configure` to save it. `stop` or `toggle` during the countdown
cancels it. `--open`/`--open-dir` only fire on
`stop`/`toggle` calls that actually end a recording, and use `xdg-open` to launch
the file or folder in your default application.

`replay-start` takes the same recording options as `start`, plus
`-replay-seconds` (5 to 600). `configure -replay-seconds 60` saves the length in
the profile.

`remcorderctl watch` prints newline-delimited JSON. The first two lines give the current recorder state and latest keystroke snapshot. The command then prints changes until you interrupt it or the daemon closes the connection. See the [daemon control protocol](../STACK.txt) for the event format.

## Global shortcuts

**Recording → Shortcuts → Set up shortcuts** registers three shortcuts through
the desktop's global shortcuts portal: start or stop recording, pause or resume,
and save instant replay. The desktop shows a dialog to pick the keys, with
Meta+Shift+R, Meta+Shift+P and Meta+Alt+R suggested. If you set up shortcuts
before instant replay existed, restart the app to get the third
one. Afterwards the app lists the keys it got; **Change keys** opens the
desktop's shortcut settings and **Turn off** removes them. The shortcuts act
like the record and pause buttons, countdown and portal picker included.

Portal shortcuts only fire while the app runs, so keep it in the tray. **Start
at login** writes `~/.config/autostart/remcorder-tray.desktop`, the same file
`make tray` installs.

Without the portal, bind `remcorderctl toggle` to a compositor shortcut. For
example, in Hyprland:

```ini
bind = SUPER SHIFT, R, exec, remcorderctl toggle
bind = SUPER SHIFT, P, exec, remcorderctl toggle-pause
bind = SUPER ALT, R, exec, remcorderctl save-replay
```

## Daemon options

To use portal selection by default from the CLI, put the following in
`~/.config/remcorder/daemon.env` (create the directory if needed):

```ini
REMCORDER_DAEMON_ARGS=-capture portal
```

Restart with `systemctl --user restart remcorder.service`. These flags are the
starting point. The saved recording profile overrides them, and options sent
with a single start override both. Once the app has run, its settings are in
the profile, so change them in the app or with `remcorderctl configure` rather
than here. Delete `~/.config/remcorder/profile.json` to go back to the flags.
Available daemon options:

```text
-capture screen|portal|region|DP-1
-region 1280x720+320+180
-fps 60
-audio default_output
-codec vp9|vp8|h264|hevc|av1
-quality medium|high|very_high|ultra
-output-dir /path/to/recordings
-cursor=true|false
-keystrokes=true|false
-keystroke-hold 2.5
-keystroke-limit 12
```

Run `gpu-screen-recorder --list-monitors`,
`gpu-screen-recorder --list-audio-devices` and
`gpu-screen-recorder --list-application-audio` to discover exact source names.
`-audio` also takes `app:<name>` and `app-inverse:<name>`, joined with `|`.

## Keystroke overlay

For terminal and editor tutorials, the daemon can publish the keys you press so
they stack side by side and fade out once you stop typing.

In the app, flip **Show keystrokes** in the settings panel, the keyboard button
on the recording pill, or the tray menu — it also works mid-recording. The row
clears and starts again from the left once it has faded; **Keys fade after**
picks the hold time (1s to 10s). **Placement** chooses where the chips live:

- **Above pill** — a strip attached to the recording pill; the strip itself lets
  clicks through, only the pill takes input.
- **Floating** — a separate strip with a small keyboard handle that you can drag
  anywhere on screen, independent of the pill.

Everything is sent to the daemon per recording, so no restart is needed.

`remcorderctl start` and keybound toggles follow the app's setting through the
saved recording profile. Without a profile the daemon's own flags set the
default:

```sh
mkdir -p ~/.config/remcorder
${EDITOR:-vi} ~/.config/remcorder/daemon.env
systemctl --user restart remcorder.service
```

Set `REMCORDER_DAEMON_ARGS=-keystrokes` in that file, or add `-keystrokes` to
its existing arguments before restarting the service.

`-keystroke-hold` sets how many seconds the row stays up after the last press,
and `-keystroke-limit` caps how many keys sit side by side before the oldest
scroll off. The standalone `remcorder-overlay.service` renders the same snapshot
for sessions without the app; running it alongside the app shows two copies.

Modifiers fold into the key they belong to, so a chord reads as one chip
(`Ctrl+D`), and a held key collapses into a repeat count (`j ×7`) rather than a
row of duplicates. Shift is folded into the glyph itself, so vim commands read
back the way you typed them: `:wq`, not `Shift+; w q`.

**How it reads the keyboard.** Wayland gives no client access to keys it is not
focused for, so the daemon reads the evdev devices under `/dev/input` directly.
That needs membership of the `input` group:

```sh
sudo usermod -aG input "$USER"   # log out and back in
```

Without it the daemon logs `keystroke overlay unavailable` and records normally.
Because it reads the devices rather than the focused window, it also keeps
working while a fullscreen application holds an input grab.

For the keystroke overlay, keys are only read while a recording is actually running — the devices are
opened on start and closed on stop or pause — and they are never written
anywhere except the runtime snapshot the overlay polls. Note that this means
every keystroke typed into *any* application is shown while recording, including
passwords, so stop the recording before typing one.

The annotation pen also reads input while the native app is running when enabled.

Labels assume a US layout. evdev reports physical key positions, so on AZERTY or
Dvorak the chips show the key you pressed rather than the character it produced.

If a remapper such as `keyd` is active, the overlay shows the remapped keys,
which is what the applications on screen actually receive.

**Always on top.** Wayland compositors ignore the "stay on top" hint a client
asks for, so the recording pill, the floating keystroke strip and the standalone
overlay are created as `wlr-layer-shell` overlay surfaces instead (via
LayerShellQt, a Plasma library that also works on Hyprland, Sway, niri and other
wlroots compositors). The compositor keeps them above every other window,
fullscreen ones included, and they never take keyboard focus. The pill starts
centred above the bottom edge and the strip just above it; drag either one to
move it. On X11 the ordinary window flags already keep them on top. GNOME's
Mutter does not support layer-shell, so there the windows fall back to plain
floating windows that other windows can cover.

The shipped KWin rules in
`~/.local/share/remcorder/kwin/remcorder-overlay.kwinrule`
(or `/usr/share/remcorder/kwin/remcorder-overlay.kwinrule` for the Arch package) are only a fallback
for sessions where layer-shell is unavailable; import them via *System Settings
→ Window Management → Window Rules → Import* if you need them.

## Region capture

Pick **Region** under Capture and drag a rectangle; the overlay dims every
display, follows the drag across monitors, and shows the live pixel size. Esc or
right-click cancels. The chosen rectangle is stored as `WxH+X+Y` and reused
until you reselect, so a keybound `remcorderctl toggle` keeps recording the same
area. `-region` is only honoured when the capture source is `region`, and the
daemon refuses to start a region recording without one.

Coordinates follow the session: Wayland compositors are addressed in logical
coordinates (like `slurp`), X11 in device pixels (like `slop`).

## Webcam bubble and click highlights

Enable **Webcam bubble** under **Overlays** to show your camera above the desktop.
Choose its shape, size, corner, and whether to mirror the picture. Drag it to
reposition it. Monitor capture includes the bubble; region capture includes it
only when it sits inside the selected area. A portal recording of an application
window may leave it out.

**Highlight clicks** uses KWin's mouse click effect while recording. It requires
KDE Plasma; it is not a general click highlighter for every compositor.

[Back to the README](../README.md)

# Tello-Deck

Transform your Steam Deck into a controller for the DJI Tello drone.

This project incorporates:
* GTK-3 for the GUI.
* GStreamer framework and plug-ins for video and data streaming.
* SDL2 for Steam Input-compatible controller discovery and hot-plugging.
* ffmpeg for recording and saving video.

Special thanks to Suphi and his project (https://gitlab.com/Suphi/Tello) for providing the foundation for this app.

## Controls

- <kbd>☰</kbd>: Hold for one second to take off, tap to land
- <kbd>⧉</kbd>: Start/Stop Recording
- <kbd>Ⓐ</kbd>: Toggle Speed Mode
- <kbd>Ⓑ</kbd>: Camera Mode
- <kbd>Ⓧ</kbd>: Save Return Position
- <kbd>Ⓨ</kbd>: Toggle Return Mode
- <kbd>L1</kbd>: Open or close the menu
- D-pad: Pick and change menu items
- <kbd>F11</kbd>: Toggle Fullscreen
![](ScreenShot.jpg)

On a keyboard, hold or tap <kbd>Space</kbd> to take off or land, and use
<kbd>Tab</kbd> and the arrow keys for the menu.

## Overlay

All flight information is drawn over the live video: horizon, heading, speed,
height, battery, signal and recording time. Heading is measured from the
direction the drone faced at takeoff, because the drone has no compass. The house
marker shows the direction of the saved return position.

The menu sets the camera view, speed, recording, text size, and full or minimal
instruments. "Save flights to" opens the window for the recording folder and the
overlay font. The sticks and buttons keep working while the menu is open.
Settings are saved automatically. Recordings default to the user's Videos folder.

## Video analysis

Video analysis features appear as switches at the end of the menu. Each one is off
until you turn it on, and uses no memory or processing time while it is off. They run
beside the video, so a slow one never delays the video or the controls.

### Distance

Shows the estimated distance to the object under the crosshair, such as "≈ 2.5 m".
The drone has one camera and no distance sensor, so a neural network guesses the
distance from the picture. **Do not rely on it to avoid collisions.** Nothing is
shown at the edge of an object or beyond 10 m. It is trained on indoor scenes. On 53
indoor photos with known distances of 1 to 7 m, half the estimates were within 9%, one
in ten was more than 25% off, and the worst was 50% off. It has not been measured on
video from a real drone yet.

The feature needs two model files, which are not part of this repository:
`depth-anything-v2-metric-indoor-small.ncnn.param` and `.ncnn.bin`. Put them in
`~/.local/share/tello-deck/models`, or for the Flatpak in
`~/.var/app/io.github.mrzinger.TelloDeck/data/tello-deck/models`. To make them
yourself, run `tools/export_depth_model.py` on a computer with Python.

Test the speed on your device, and the error on photos or recordings where you
measured the distance to the object in the middle of the picture:

```bash
tello --test-distance
tello --test-distance ~/Videos/chair.jpg=2 ~/Videos/flight.mp4@12.5=3.4
```

The first example measures speed only. In the second, the object in `chair.jpg` is
2 m away, and the one 12.5 seconds into `flight.mp4` is 3.4 m away. Use pictures from
the drone's own camera, because other lenses give other results. With at least three
measurements, add `--save` to correct the app's estimates by the typical error.
Add `--cpu` to test without the graphics chip.

With the Flatpak, use `flatpak run io.github.mrzinger.TelloDeck --test-distance`,
and keep the files in the Videos folder, which is the only one the app can read.

A native build includes this feature when [ncnn](https://github.com/Tencent/ncnn) is
installed. The Flatpak always includes it.

## Recording and replaying flights

Each recording saves two files with the same name: the video (`.mp4`) and a
flight log (`.tellorec`) holding the video and data packets exchanged with the
drone, with their timing. The log is about as large as the video. To save only
the video, turn off "Save flight data with each video" in Settings.

Replay a flight log without a drone:

```bash
tello --replay ~/Videos/tello1700000000.000000000.tellorec
```

With the Flatpak, use
`flatpak run io.github.mrzinger.TelloDeck --replay FILE`. A replay runs the
flight through the same data and video code as a live flight, and never sends
anything to a drone.

## Installation
```bash
make install
```
tello is installed into `/usr/local` by default. This can be changed by setting
`PREFIX`.
```bash 
make PREFIX=/usr install
```

## Development container

Open the repository in its devcontainer and let the post-create step finish.
The container is based on the Freedesktop 24.08 SDK used by the Flatpak
manifest, and it installs the matching Platform and SDK into a persistent named
volume.

Build the application directly against the SDK:

```bash
make
```

Build the complete Flatpak in Flatpak's SDK sandbox:

```bash
make flatpak
```

To install and run the development build:

```bash
make flatpak-install
make flatpak-run
```

## Flatpak on SteamOS

Flatpak is the recommended installation method on SteamOS. The Flatpak contains
the application, SDL2, FFmpeg, and ncnn, while GTK, GStreamer, Cairo, Pango, HarfBuzz and
GDK-Pixbuf are supplied by the pinned GNOME runtime. It does not require
disabling SteamOS read-only mode or installing these libraries with `pacman`.

Build and install it from the repository in Desktop Mode:

```bash
flatpak-builder --user --install --force-clean \
  --install-deps-from=flathub build-dir io.github.mrzinger.TelloDeck.yml
flatpak run io.github.mrzinger.TelloDeck
```

The first command installs the required GNOME runtime automatically. Tello Deck
needs network access for the drone's UDP connection, device access for SDL
controller input, and access to the Videos directory for recordings. It uses
native Wayland when available and falls back to XWayland.

After installation, add the **Tello Deck** application to Steam as a non-Steam
game to launch it from Gaming Mode.

### Removal
```bash
make uninstall
```

### Running in Gaming Mode
To run in Gaming Mode, navigate to /usr/local/bin/ (or installation directory) in Dolphin, right-click the tello executable, and select "Add to Steam".

## Building on SteamDeck
### Disable read-only mode
By default SteamDeck's root file system is read-only so after you create root credentials you have to disable it:
```bash
sudo steamos-readonly disable
```
or
```bash
sudo btrfs property set -ts / ro false
```
### Installing development tools
Install `gcc`, `pkg-config`, and SDL2:
```bash
sudo pacman -S gcc pkg-config sdl2
```

### Install dependencies and libraries
Install essential libraries and dependencies for development:
Install `linux-headers`
```bash
sudo pacman -S glibc linux-api-headers
```
Install `gstreamer` and the `plug-ins`
```bash
sudo pacman -S gstreamer gst-plugins-base gst-plugins-base-libs gst-plugins-good gst-libav
```
Install libs needed for overlays
```bash
sudo pacman -S cairo pango harfbuzz gdk-pixbuf2 
```
Install GTK 3 and its accessibility libraries
```bash
sudo pacman -S gtk3 at-spi2-core
```
### For further development
To support network management capabilities and be able to automatically join Tello's Wi-fi network we will need `libnm` and `glib2`
```bash
sudo pacman -S libnm glib2
```

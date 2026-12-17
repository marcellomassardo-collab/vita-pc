# Vita on the PC

A small Windows program that shows and drives a PS Vita over the USB cable: live screen and sound, play it from the
keyboard, a gamepad or the mouse (as the touch screen), take photos, record videos, send and fetch files, turn the
Vita's screen off and on, restart it.

The screen window is made for playing from the PC: a frame is drawn the moment it arrives, with no queue. "Always on top" keeps
it in front of the other windows.

## What runs on the Vita: two plugins

Both are forks with the USB changes this program needs. Install both.

1. **vitacompanion, `usb` branch**: https://github.com/marcellomassardo-collab/vitacompanion/tree/usb
   - User plugin (`vitacompanion.suprx`, under `*main` in `ux0:tai/config.txt` or `ur0:tai/config.txt`).
   - Adds a USB serial port (CDC) next to the usual network one. It carries commands, files and buttons. The
     `usb video` command loads vitastream.
   - It shares that port with vitastream (the `usb: share the port with vitastream` commit).
2. **vitastream, `serial` branch**: https://github.com/marcellomassardo-collab/vitastream/tree/serial
   - Kernel plugin (`vitastream.skprx` in `ur0:tai/`). It makes the Vita a USB webcam and microphone (UVC + audio).
     This program reads them as `vitastream` devices.
   - The `serial` branch adds the serial port that other plugins (vitacompanion) use on the same cable.
   - Settings in `ur0:tai/vitastream.cfg` (made on first start).

Vita: HENkaku/Enso with taiHEN. Tested on 3.65 Enso.

## What the PC needs

- Windows 10 or 11.
- Python 3.8 or later, with `numpy` and `opencv-python` (`pip install numpy opencv-python`). tkinter comes with Python.
- **ffmpeg and ffplay** on the PATH (video capture, recording, sound).
- A USB cable to the Vita. Windows sees the serial port and the camera without extra drivers.
- For the screen window, `vista.exe`: run `vista/build.bat` once (Visual Studio 2022 with the C++ tools). Without it the
  program falls back to ffmpeg and a plain OpenCV window, which is slower.
- Optional: an NVIDIA RTX card, for RTX Video Super Resolution and RTX Video HDR (HDR on in Windows for that screen).
- Optional: a gamepad. Xbox-type pads (XInput) and the **DualSense** / DualSense Edge are read natively, over USB or
  Bluetooth, with the Windows driver alone (no Steam or DS4Windows needed).

## Files

- `vita.pyw`: the window with the buttons (double-click it, or make a desktop shortcut).
- `schermo.py`: the screen window, sound, recording and the controls.
- `vista/vista.cpp`: the viewer. It reads the Vita's camera (DirectShow), draws with Direct3D 11 and passes the same
  frames to `schermo.py` for photos and recordings. `vista.exe 960 544 "PS Vita" --capture=vitastream --stats` runs it alone.
  It keeps no queue: a picture is on screen well under a frame after it arrives. At 960x544 it uses vitastream's light
  format when the plugin has it (800x544 in the camera's list: full sharpness, colour with half the rows, about 10 ms
  less delay); `--plain` asks for the full one. «V-Sync» (on by default) shows whole
  pictures only and lets nothing queue; turn it off for a variable refresh screen.
  `--monitor=N` (or the `VITA_SCREEN` variable for the whole program) picks the screen.
- PSP pictures reach the PC as 480x272 doubled by the Vita. The viewer notices and puts them back to 480x272, so super
  resolution enlarges the real picture and not the doubled pixels.
- `dualsense.py`: reads the DualSense straight from Windows HID (buttons, sticks, touchpad). `python dualsense.py`
  prints what it reads, to check the pad.
- `vcusb.py`: talks to vitacompanion over USB. It's the copy from the fork's `tools/` folder (MIT,
  devnoname120 and contributors). `VCUSB_DIR` can point to another copy.

Photos and videos go into the `captures` folder beside the program.

## Controls in the screen window

| Vita | Keyboard | Xbox pad | DualSense |
|---|---|---|---|
| D-pad | arrows | d-pad | d-pad |
| Cross / Circle / Square / Triangle | X / C / S / D | A / B / X / Y | the same |
| L / R | Q / E | LB / RB | L1 / R1 |
| L2 / R2 (games that know a pad) | 1 / 3 | LT / RT | L2 / R2 |
| Start / Select | Enter / Backspace | Start / Back | Options / Create |
| PS | P | (Windows doesn't pass it) | PS |
| Sticks | | both sticks | both sticks |
| Front touch | mouse (click and drag) | | touchpad |

## License

MIT (see LICENSE). `vcusb.py` keeps its own MIT license from vitacompanion.

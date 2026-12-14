# Vita on the PC

A small Windows program that shows and drives a PS Vita over the USB cable: live screen and sound, play it from the
keyboard, a gamepad or the mouse (as the touch screen), take photos, record videos, send and fetch files, turn the
Vita's screen off and on, restart it.

The interface is in Italian.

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
- Optional: **mpv** for the "RTX" view (RTX Video Super Resolution and HDR on NVIDIA cards). Put it on the PATH or set
  the `MPV` environment variable to `mpv.exe`; an `input.conf` in `portable_config` beside it is used.
- Optional: a gamepad. Xbox-type pads (XInput) and the **DualSense** / DualSense Edge are read natively, over USB or
  Bluetooth, with the Windows driver alone (no Steam or DS4Windows needed).

## Files

- `vita.pyw`: the window with the buttons (double-click it, or make a desktop shortcut).
- `schermo.py`: the screen window, sound, recording and the controls.
- `dualsense.py`: reads the DualSense straight from Windows HID (buttons, sticks, touchpad). `python dualsense.py`
  prints what it reads, to check the pad.
- `vcusb.py`: talks to vitacompanion over USB. It's the copy from the fork's `tools/` folder (MIT,
  devnoname120 and contributors). `VCUSB_DIR` can point to another copy.

Photos and videos go into the `catture` folder beside the program.

## Controls in the screen window

| Vita | Keyboard | Xbox pad | DualSense |
|---|---|---|---|
| D-pad | arrows | d-pad | d-pad |
| Cross / Circle / Square / Triangle | X / C / S / D | A / B / X / Y | the same |
| L / R | Q / E | LB / RB | L1 / R1 |
| Start / Select | Enter / Backspace | Start / Back | Options / Create |
| PS | P | (Windows doesn't pass it) | PS |
| Sticks | | both sticks | both sticks |
| Front touch | mouse (click and drag) | | touchpad |

## License

MIT (see LICENSE). `vcusb.py` keeps its own MIT license from vitacompanion.

# Vita Screen

Vita Screen: play your PS Vita on the computer's screen over the USB cable, at 60 frames per second and the console's full
resolution: live picture and sound, buttons from the keyboard, a gamepad or the mouse (as the touch screen), two
players, photos, recordings, files in both directions. On Windows with an NVIDIA RTX card the picture is enlarged with
RTX Video Super Resolution and shown in HDR.

**Download:** [Windows](https://github.com/marcellomassardo-collab/vita-pc/releases/latest/download/VitaScreen.exe) · [Linux](https://github.com/marcellomassardo-collab/vita-pc/releases/latest/download/VitaScreen-linux-x86_64.AppImage) · [Mac](https://github.com/marcellomassardo-collab/vita-pc/releases/latest/download/VitaScreen-macos.dmg)

The packages in the [latest release](https://github.com/marcellomassardo-collab/vita-pc/releases/latest) also have the Vita plugins.

- **Windows**: open `VitaScreen.exe`. If Windows warns about an unknown program: More info, Run anyway.
- **Linux** (x86-64): make the AppImage executable (`chmod +x`) and open it. Your user must be in the groups `dialout` and `video`.
- **Mac** (Intel and Apple silicon): open the dmg and drag Vita Screen to Applications. Apple has not signed it: if the Mac refuses to
  open it, allow it in System Settings, Privacy & Security, Open Anyway.

One program, nothing to install. It speaks English; `--lang=it` for Italian.

| | Picture and sound | Buttons and files | RTX sharpness and HDR | State |
|---|---|---|---|---|
| Windows 10/11 | yes | yes | NVIDIA RTX cards | used every day |
| macOS 11+ | yes | yes | no | it builds; not tried with a Vita yet |
| Linux | yes | yes | no | it builds; not tried with a Vita yet |

A picture is drawn the moment it arrives, about a millisecond later, with no queue.
If the Vita restarts or loses its cable, the window waits for it and goes on by itself.

## On the Vita: two plugins

The Vita needs HENkaku/Enso with taiHEN (tested on 3.65 Enso). Both plugins are in the release:

1. **vitacompanion** ([`schermo` branch](https://github.com/marcellomassardo-collab/vitacompanion/tree/schermo)):
   `vitacompanion.suprx` under `*main` and `vitacompanion_kernel.skprx` under `*KERNEL` in `ur0:tai/config.txt`.
   Commands, buttons and files over the cable.
2. **vitastream** ([`serial` branch](https://github.com/marcellomassardo-collab/vitastream/tree/serial)):
   `vitastream.skprx` in `ur0:tai/`. Picture and sound: the Vita becomes a USB camera with a microphone. The program
   starts it by itself.

## On the computer

- **Windows**: unpack and open `VitaScreen.exe`. No drivers.
- **macOS**: open `VitaScreen.app`; the system asks for the camera and the microphone, which are the Vita. The program is not
  signed by Apple: the first time, right-click it and choose Open.
- **Linux**: run `./VitaScreen`. Your user must be in the groups `dialout` (or `uucp`) and `video`.
- **ffmpeg** is needed only to record videos.

Photos and videos go to `captures` beside the program on Windows, to `Vita` in your pictures elsewhere. Files dropped on
the program go to the Vita.

## Controls

| Vita | Keyboard | Xbox pad | DualSense |
|---|---|---|---|
| D-pad | arrows | d-pad | d-pad |
| Cross / Circle / Square / Triangle | X / C / S / D | A / B / X / Y | the same |
| L / R | Q / E | LB / RB | L1 / R1 |
| L2 / R2 (games that know a pad) | 1 / 3 | LT / RT | L2 / R2 |
| Start / Select | Enter / Backspace | Start / Back | Options / Create |
| PS | P | Xbox button | PS |
| Sticks | | both sticks | both sticks |
| Front touch | mouse (click and drag) | | touchpad |

The pads reach the Vita while one of the program's windows is the one in use: a game played on the PC does not drive
the Vita too.

In the screen window: F11 full screen, F2 photo, F3 record, Esc closes. With «2 players» the first pad is player 1 and
the second is player 2 (an Xbox pad comes before a DualSense).

The windows open on the main screen the first time, then where you left them.

Options from the command line: `--show` opens the screen at once, `--top`, `--monitor=N` (Windows), `--lang=it|en`,
`--stats` prints the frame rate and the delay.

## Build

CMake 3.16 and a C++17 compiler; [SDL3](https://github.com/libsdl-org/SDL) and
[Dear ImGui](https://github.com/ocornut/imgui) are downloaded and built into the program.

    cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
    cmake --build build --config Release

On Linux install SDL's [build dependencies](https://wiki.libsdl.org/SDL3/README-linux) first.

- `src/main.cpp`: the panel. `src/usb.cpp`: the line to vitacompanion. `src/controls.cpp`: keyboard, mouse and pads.
- `src/camera_*.cpp`: the picture (DirectShow, Video4Linux, SDL). `src/viewer_win.cpp`: Direct3D 11 with RTX;
  `src/viewer_sdl.cpp`: the other systems. `src/sound.cpp`, `src/recorder.cpp`.
- PSP pictures arrive as 480x272 doubled by the Vita: the program notices and starts from the real picture. RTX does nothing
  under about 640x352, so smaller pictures (PSP, PlayStation, Saturn) reach it blended to two or three times their size.
- The Neo Geo collections (Metal Slug 3) draw square blocks: the arcade's own 304x224 dots are recovered first.
- Many Vita games draw smaller than the screen (720x408, 720x448...) and enlarge the picture themselves: with RTX on, the
  program recognises the size, undoes that enlargement and starts from the pixels the game drew.

The earlier Python version is in the tag `v1.1.1`.

## License

MIT (see LICENSE). SDL3 is under the zlib license, Dear ImGui under MIT.

---

With the help of [Claude Code](https://claude.com/claude-code) (Claude Opus) :)

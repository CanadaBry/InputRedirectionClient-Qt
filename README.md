# InputRedirectionClient-Qt

Input redirection client for the 3DS: routes gamepad input from your PC to one
or more consoles over the local network. Built for Luma3DS's built-in Input
Redirection feature.

## Features

- **Gamepad input via SDL3** — every connected controller is combined into a
  single input stream.
- **Multiple 3DS targets** — keep a persistent list of consoles; add or remove
  entries and use a per-target checkbox to include or exclude a console
  without deleting it.
- **Button remapping** — any logical button can be remapped from the BUTTON
  CONFIG dialog.
- **Touch support** — a virtual touch screen, plus the option to bind a gamepad
  button to a fixed touch position for touch-only controls.
- **Inversion options** — Y axis, A<->B and X<->Y (persisted).
- **Interface buttons** — HOME, POWER and long-press POWER.

## Building

Requirements:

- Qt 6 (Core, Gui, Widgets, Network)
- SDL3 development files
- A C++17 compiler, plus qmake6

For example, on Arch-based distributions:

    sudo pacman -S qt6-base sdl3
    qmake6
    make

The binary is `./InputRedirectionClient-Qt`.

## Supported platforms

- **Linux** — tested. Gamepads are read through SDL3's evdev backend. If your
  gamepad is not recognized, add yourself to the `input` group.
- **macOS** — expected to work (SDL3's IOKit/GCController backends) but
  untested.
- **Windows** — expected to work (Qt 6 and SDL3 both support Windows; the
  code is portable) but untested.

## Settings

Settings are stored per user via QSettings (org `TuxSH`, app
`InputRedirectionClient-Qt`; on Linux
`~/.config/TuxSH/InputRedirectionClient-Qt.conf`).

## Credits

- **TuxSH** — original author of InputRedirectionClient-Qt
  (<https://github.com/TuxSH/InputRedirectionClient-Qt>).

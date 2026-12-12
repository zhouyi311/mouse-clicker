# Auto Clicker

A tiny Windows auto-clicker with a tray icon. Plain Win32 C++, no dependencies, single exe.

- **Mouse group**: left / right / middle / side 1 / side 2 button, wheel up / wheel down.
- **Keyboard group**: any single key (click the button, then press the key).
- Each group has its own enable checkbox, hotkey and interval (ms). Press the hotkey once to start, again to stop.
- Closing or minimizing the window hides it to the tray; use the tray menu to exit.
- "Get Administrator Rights" relaunches the app elevated, which is needed to click into apps running as administrator.
- Settings are saved to `mouse_clicker.ini` next to the exe.

## Build

Requires Visual Studio (C++ workload). Run `build.bat`; the output is `build\mouse_clicker.exe`.
Edit `assets/icon.svg` and run `python tools/make_icon.py` to regenerate `assets/app.ico` (needs Pillow and Edge/Chrome).

## Notes

Some games and anti-cheat systems block synthetic input, and using this tool there may get an account banned. Use at your own risk.

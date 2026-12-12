# Auto Clicker

A Windows auto-clicker that is almost embarrassingly small.

![icon](assets/icon.svg)

## Why it's tiny

| | |
|---|---|
| **Download size** | ~215 KB, one `.exe` |
| **Memory** | ~2.4 MB private memory (Task Manager shows ~17 MB working set, mostly shared system pages) |
| **Idle CPU** | under 1% of a single core while doing nothing |
| **Dependencies** | none. Static CRT, links only against Windows' own DLLs. No .NET, no VC++ redistributable, no Electron, no Python |
| **Install** | none. Double-click and go. Delete the file to uninstall |
| **Source** | one C++ file, about 500 lines of plain Win32 |
| **Network / telemetry** | no telemetry, no background traffic. It only goes online when you press **Check Update** (one request, nothing sent about you) |

Numbers measured on Windows 11 with the release build; yours will vary a little.

## Features

- **Mouse group**: left / right / middle / side 1 / side 2 button, wheel up / wheel down.
- **Keyboard group**: any single key (click the button, then press the key).
- Each group has its own enable checkbox, hotkey and interval (ms). Press the hotkey once to start, again to stop. Both groups can run at the same time.
- **Start/stop beeps**: a quick rising "1-2" when a group starts, a falling "2-1" when it stops (the keyboard group is one octave higher, so you can tell them apart by ear). Untick **Sound** to mute.
- Closing or minimizing the window hides it to the tray; use the tray menu to exit.
- "Get Administrator Rights" relaunches the app elevated, which is needed to click into apps running as administrator.
- **Check Update** looks for a newer release and offers to open the download page. **Website** opens [ez2run.com](https://ez2run.com).
- Settings are saved to `mouse_clicker.ini` next to the exe.

## Build

Requires Visual Studio (C++ workload). Run `build.bat`; the output is `build\mouse_clicker.exe`.
The version number lives in `src/version.h` (used by both the code and the exe metadata).
Edit `assets/icon.svg` and run `python tools/make_icon.py` to regenerate `assets/app.ico` (needs Pillow and Edge/Chrome).

## Notes

Some games and anti-cheat systems block synthetic input, and using this tool there may get an account banned. Use at your own risk.

## License

[MIT](LICENSE)

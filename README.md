# Auto Clicker

A Windows auto-clicker that is almost embarrassingly small.

![icon](assets/icon.svg)

## Why it's tiny

| | |
|---|---|
| **Download size** | ~245 KB, one `.exe` |
| **Memory** | ~2.4 MB private memory (Task Manager shows ~17 MB working set, mostly shared system pages) |
| **Idle CPU** | under 1% of a single core while doing nothing |
| **Dependencies** | none. Static CRT, links only against Windows' own DLLs. No .NET, no VC++ redistributable, no Electron, no Python |
| **Install** | none. Double-click and go. To uninstall, press **Remove settings...** and delete the exe |
| **Source** | one C++ file, about 800 lines of plain Win32 |
| **Network / telemetry** | no telemetry, no background traffic. It only goes online when you press **Check Update** (one request, nothing sent about you) |

Numbers measured on Windows 11 with the release build; yours will vary a little.

## Features

- **Mouse group**: left / right / middle / side 1 / side 2 button, wheel up / wheel down.
- **Keyboard group**: any single key (click the button, then press the key), sent as a standard key or as a hardware **Scan code** (pick in the dropdown; try Scan code if a program ignores the standard mode).
- Each group has its own **Enable** checkbox (on the title line), **Start/Stop Key** and interval (ms). By default one key toggles; set a different Stop key to have separate start and stop keys. Both groups can run at the same time. The state (Running / Ready / Disabled) is shown in color next to the title, and the tray icon flashes magenta while anything is running.
- **Start/stop beeps**, played as one smooth sound: the mouse group is a quick rising "1-2" on start and a falling "2-1" on stop; the keyboard group is one octave higher and has three notes ("1-2-3" / "3-2-1"), so you can tell them apart by ear. Untick **Sound** to mute.
- Closing or minimizing the window hides it to the tray (Enter / Esc / OK do the same); use the tray menu to exit. Only one instance runs at a time: starting it again brings the first one forward.
- **Re-run as Admin** relaunches the app elevated, which is needed to click into apps running as administrator.
- **Check Update** looks for a newer release and shows the result on the button itself ("Up to date", "Download 1.x.x", ...). Clicking "Download" opens the release page. **About** has the version and links to [ez2run.com](https://ez2run.com) and GitHub.
- **Settings** are saved to `mouse_clicker.ini` in `%APPDATA%\AutoClicker`. Tick **Keep settings next to the exe** to make the app fully portable (an ini next to the exe is always used when present). **Remove settings...** deletes the settings file(s) and exits.

## Build

Requires Visual Studio (C++ workload). Run `build.bat`; the output is `build\mouse_clicker.exe`.
The version number lives in `src/version.h` (used by both the code and the exe metadata).
Edit `assets/icon.svg` and run `python tools/make_icon.py` to regenerate `assets/app.ico` (needs Pillow and Edge/Chrome).

## Notes

Some games and anti-cheat systems block synthetic input, and using this tool there may get an account banned. Use at your own risk.

## License

[MIT](LICENSE)

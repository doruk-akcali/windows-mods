# windows-mods

Small tools and tweaks for Windows 11 and the Claude desktop app. Larger projects have their own repos: [cmdtab fork](https://github.com/doruk-akcali/cmdtab) (macOS-style Alt+Tab with Dock zoom, slide and liquid glass) and [ShotPeek](https://github.com/doruk-akcali/shotpeek) (macOS-style screenshot preview).

| Folder | What it is |
|---|---|
| [`crab-eta/`](crab-eta) | Claude Code mod: during long tasks, a Claude crab at the bottom-right of the screen shows the minutes left; its colour follows the 5-hour usage and the flag in its claw the weekly usage |
| [`claude-game-mode/`](claude-game-mode) | Ctrl+Alt+G shrinks the Claude app's CPU and RAM use (below-normal priority, efficiency mode, RAM cap) without closing it, so remote chats stay connected while gaming. The app itself runs at full speed whenever its window is on screen, so switching to it stays instant |
| [`cursor-resizer/`](cursor-resizer) | Redraws a Windows cursor pack (`.cur` / `.ani`) smaller, keeping every frame sharp and the click point exact — used to make the [apple_cursor](https://github.com/ful1e5/apple_cursor) macOS pointers 85% size |
| [`net-fallback/`](net-fallback) | Keeps the laptop online: when the internet is gone for ~10 s it joins the phone's hotspot, and goes back to Wi-Fi when that works again. Only acts on battery or away from home |
| [`scripts/`](scripts) | `lockout-report.ps1`: saves the last 24 h of failed sign-ins and account lockouts from the Security log (admin terminal). `monthly-cleanup.ps1`: monthly clear-out of temporary data, run by Task Scheduler |

## crab-eta

A Claude Code plugin. Load it by adding its folder to `CLAUDE_CODE_PLUGIN_DIRS` in the `env` block of `~/.claude/settings.json`. It registers an `eta` tool Claude calls with its estimate; `hooks/register.ts` writes the state, `popup/crab-popup.ps1` draws the crab. `/crab-test 5` shows it for 20 seconds.

## claude-game-mode

```
C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe /nologo /target:winexe /optimize /out:ClaudeGameMode.exe ClaudeGameMode.cs
ClaudeGameMode.exe listen     # stay in the background, toggle on Ctrl+Alt+G
ClaudeGameMode.exe on|off|toggle
```

While on, the **chat processes** (`claude-code\...\claude.exe` and everything they start) are limited all the time, and the **app processes** (`WindowsApps\...\Claude.exe`: main, renderers, GPU, utility) only while no Claude window is visible (minimised or closed to the tray). Opening the window gives the app full speed within a second; minimising limits it again. The listener follows Claude's window through minimise / restore / show / hide / focus events, and catches new Claude processes every 3 s. The on/off state is the marker file `gamemode.on` next to the exe.

## cursor-resizer

Runs in Windows PowerShell 5.1 (System.Drawing). The scale (0.85) is set in `curscale.ps1`.

```
powershell.exe -File curscale.ps1 CurScale.cs <input-folder> <output-folder> <preview.png>
```

Then point Settings → Mouse pointer (or `HKCU\Control Panel\Cursors`) at the output folder. Cursor packs keep their own licence (apple_cursor is GPL-3.0), so this repo ships the tool, not the cursors.

## monthly-cleanup

`scripts/monthly-cleanup.ps1` clears data that is only ever temporary, and logs what it freed to `cleanup.log` next to itself:

| Folder | Rule |
|---|---|
| `%TEMP%` | items untouched for 7+ days (newer ones may be in use) |
| `%LOCALAPPDATA%\CrashDumps` | dumps older than 7 days |
| Spotify streaming cache | only while Spotify is closed |
| Brave / Chrome / Edge `Cache`, `Code Cache`, `GPUCache` | only while that browser is closed; history, logins and cookies are untouched |
| Recycle Bin | items deleted more than 30 days ago |

GPU shader caches, `hiberfil.sys`, `pagefile.sys` and Downloads are left alone on purpose.

```
powershell.exe -File scripts\monthly-cleanup.ps1 -WhatIf          # dry run: shows what would go
powershell.exe -File scripts\install-monthly-cleanup.ps1           # task "Monthly Cleanup": 1st of each month, 13:00
```

The task runs as the current user, catches up after a missed run (laptop off or asleep), and starts PowerShell through `conhost --headless` so no console window flashes.

## net-fallback

```
gcc -std=c99 -Os -Wall -municode -mwindows -s -o net-fallback.exe net-fallback.c -lwinhttp -lwlanapi -lole32 -loleaut32 -lgdi32
net-fallback.exe            # stay in the background
net-fallback.exe --status   # write status.txt: internet, power, networks, whether it would switch now
net-fallback.exe --exit     # stop the running copy
net-fallback.exe --dry --down   # pretend the internet is gone, log what it would do, change nothing
```

Settings are in `net-fallback.ini` next to the exe, saved as UTF-16 (the names are Wi-Fi profile names):

```
[net-fallback]
Hotspot=My iPhone
Home=My home Wi-Fi
```

Every 5 s it fetches a tiny page from two hosts. Two misses in a row count as "no internet"; a sign-in page (café, hotel) does not. It then joins the hotspot **if the laptop is on battery or not at home**. A plugged-in laptop doesn't move, so "at home" means the last network it was on since start or wake was the home one. While on the hotspot it steps off after 3 min (then 6, 12, up to 30) to let Windows rejoin a known Wi-Fi; if that has internet it stays, otherwise it goes back to the hotspot. A hotspot you joined by hand is left alone. Everything is logged to `net-fallback.log`.

Set the hotspot profile to metered, manual and "connect even if not broadcasting", so only this tool joins it and a phone that stopped advertising is still found:

```
netsh wlan set profileparameter name="My iPhone" cost=Fixed connectionmode=manual nonBroadcast=yes
```

It reads network names from the Network List rather than the Wi-Fi API, so it works with Windows Location turned off.

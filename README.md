# DayForce

Force clear **midday** or **midnight** lighting on WoW **3.3.5a (build 12340)** with a hotkey. Uses the client’s own DayNight light-blend so the sky looks correct (not a fake color stamp).

Works with:

- A **stock / pure 3.3.5a WotLK** client (build 12340)
- A **St0ny AIO–patched** client (Project Reforged / LuxVelum / Lexara, etc.)

**Prebuilt DLLs are included** — no compile required for normal install.

## Hotkey

**Ctrl+Alt+F8** cycles:

`OFF` → `DAY` (12:00) → `NIGHT` (00:00) → `OFF`

## Disclaimer

DayForce injects into the client (`version.dll` + memory hooks). **Anti-cheat or server-side checks may detect it.** Using it can get you warned or banned depending on the realm. **Ask your server / private-server staff whether client mods like this are allowed before you use it.** You are responsible for following that server’s rules.

`Luxvelum.dll` / `LuxVelum_real.dll` in this repo are third-party (LuxVelum 1.2.0); DayForce only chain-loads them when present.

## Requirements

- `Wow.exe` **build 12340**, image base `0x400000`, PE timestamp `0x4C2452FE`
- Back up your WoW folder before installing

## Included files

| File | What it is |
|------|------------|
| `version.dll` | DayForce (drop-in) |
| `LuxVelum_real.dll` | Bridge — LuxVelum 1.2.0 loader (optional) |
| `Luxvelum.dll` | LuxVelum 1.2.0 fog/water payload (optional) |

## Install — DayForce only

1. Close WoW.
2. Copy **`version.dll`** from this repo next to `Wow.exe`.
3. Launch. Check `DayForce.log` for `DayForce armed`.

You may see `FATAL: could not load LuxVelum_real.dll` — expected if you skipped LuxVelum. Day/night still works.

## Install — DayForce + LuxVelum 1.2.0

You need **both** `LuxVelum_real.dll` and `Luxvelum.dll`.  
`LuxVelum_real.dll` is the LuxVelum 1.2.0 loader, renamed so DayForce can occupy `version.dll`. Without the bridge, DayForce still works but LuxVelum effects will not load. The loader imports `Luxvelum.dll` by that exact name.

1. Close WoW.
2. If you already have a LuxVelum `version.dll` in the WoW folder, remove or rename it (DayForce replaces that slot).
3. Copy from this repo into the WoW folder, next to `Wow.exe`:
   - `version.dll` (DayForce)
   - `LuxVelum_real.dll` (1.2.0 loader)
   - `Luxvelum.dll` (1.2.0 payload)
4. From the LuxVelum 1.2.0 `Luxvelum-Win32.zip` (not bundled in this repo), also copy:
   - `WTF\Luxvelum.ini` — leave this file out of the copy if you want to keep an existing ini
   - `Data\Luxvelum\fogdata.bin`
   - `Data\Luxvelum\fogdata-without-darker-nights.bin`
   - `Data\Luxvelum\waterdata.bin`
   - `Data\Luxvelum\zones.ini`

Load order:

```
Wow.exe → version.dll (DayForce) → LuxVelum_real.dll (bridge) → Luxvelum.dll
```

LuxVelum writes `Logs\Luxvelum.log`.

## Build from source (optional)

```bat
cmake -S . -B build -G "Visual Studio 18 2026" -A Win32
cmake --build build --config Release
```

Output: `build\Release\version.dll` (Win32). Any Win32 MSVC generator works (e.g. `"Visual Studio 17 2022" -A Win32`).

## What it does

1. Freezes day-fraction + clock to 12:00 or 00:00 (clears storm weight).
2. Hooks the stock DayNight light-blend so it rebuilds sky/lights from that time.
3. Blocks the known day-fraction store when it targets the day object (stops flicker).

Does **not** replace Lexara or other St0ny DLL loads.

## Uninstall

**With LuxVelum:** delete DayForce `version.dll`. To restore stock LuxVelum 1.2.0 loading, put the original 1.2.0 loader back as `version.dll` (or use whatever load method your St0ny patch uses).

**Without LuxVelum:** delete `version.dll`.

## Troubleshooting

| Symptom | Check |
|---------|--------|
| Hotkey does nothing | `DayForce.log` — need `Image verified OK` and `DayForce armed` |
| `Image base/timestamp mismatch` | Wrong client build; need 12340 @ base `0x400000` |
| LuxVelum effects gone | Confirm `LuxVelum_real.dll` + `Luxvelum.dll` are next to `Wow.exe`, and DayForce is `version.dll`. Check `Logs\Luxvelum.log` |
| Game won’t start with LuxVelum | `FATAL: could not load LuxVelum_real.dll` — bridge file missing or misnamed |
| Flicker / wrong sky | Need a build that logs `pre-set time, then stock blend` |

Log file: `DayForce.log` next to `Wow.exe`.

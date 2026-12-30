# PumpkinCamera

A first-person camera mod for **Pumpkin Days** (Pumpkin Online), made for [PumpkinLoader](https://github.com/surgamingoninsulin/PumpkinLoader).

Press **V** to switch to first person. W/S walk, and the mouse turns the camera while you walk or hold the right mouse button. When you stand still the mouse cursor shows.

| | |
|---|---|
| Mod version | 0.1.6 |
| PumpkinLoader | 0.7.0 or newer |
| Pumpkin Days | 1.0.6 |

## Install

**Easy:** open `PumpkinLoader.exe` → **GET MODS** → pick **PumpkinCamera** → install.

**By hand:** download the zip from [Releases](../../releases) and unpack it into
`<game>\PumpkinOnline\Binaries\Win64\PumpkinLoader\Mods\PumpkinCamera\`
(the folder must hold `PumpkinCamera.dll`, `mod.json` and `camera.ini`).

## Controls

| Key | Action |
|---|---|
| **V** | First person on/off |
| **W / S** | Walk forward / back (the mouse turns the camera while walking) |
| **Right mouse button** | Hold to look around while standing still |
| **Left Alt** | Hold to show the mouse cursor in first person |
| A / D | Do nothing in first person (set `DisableTurnKeys=0` to turn with them again) |

Console commands (PumpkinLoader console): `fp` toggles first person, `fpinfo` logs camera positions to help tune `EyeHeight`.

## Settings: `camera.ini`

The `[Keys]` values are Windows virtual-key codes. Set a key to `0` to disable it.

| Setting | Default | What it does |
|---|---|---|
| `MouseSensitivity` | 0.15 | Degrees per pixel of mouse movement |
| `InvertY` | 0 | 1 = invert vertical look |
| `EyeHeight` | 0 | 0 = automatic; otherwise units above the capsule centre |
| `ForwardOffset` | 12 | Moves the camera forward so you don't see inside the head |
| `FieldOfView` | 90 | Field of view in first person |
| `LookWhileMoving` | 1 | 1 = the mouse turns the camera while W/S is held |
| `DisableTurnKeys` | 1 | 1 = A/D are off in first person |

## Build from source

You need CMake 3.20+, Visual Studio (MSVC x64) and a copy of [PumpkinLoader](https://github.com/surgamingoninsulin/PumpkinLoader) for the headers.

```bat
cmake -B build -A x64
cmake --build build --config Release
```

On every push to `main` GitHub Actions builds the mod. When the `Version` in `mod.json` has no release yet, it also publishes one.

## License

GPL-3.0, see [LICENSE](LICENSE). Fan-made; not affiliated with the Pumpkin Days developers.

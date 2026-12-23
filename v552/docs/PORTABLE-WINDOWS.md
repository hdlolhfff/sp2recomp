# Splatoon 2 Recompiled v1.0.6 — Windows x64

This PC build v1.0.6 requires USA game v5.5.2. It remains experimental. Gameplay still has performance and
rendering limitations; a steady 60 FPS is not established.

The local v1.0.6 performance update enables the tested renderer cache defaults
and faster large-buffer uploads through normal Play. The manual same-build
comparison on the test PC recorded about 8% higher FPS in comparable stage
samples; results vary by scene and hardware. Existing graphics choices and
prepared shaders are preserved. This update remains experimental.

The local helper also enables conservative bounds for upload-cache invalidation
scans. Streaming copies retain the 64 KiB threshold after gameplay comparisons;
the experimental page-based uniform tracking is not included.

Normal Play now reuses a uniform buffer when a CPU update leaves the affected
bytes unchanged. To compare with the earlier behavior, pass
`--revalidate-uploads=0` to the helper. This leaves streaming copies enabled.

Normal Play also skips unnecessary command list scans when leaving a stage.
To compare with the original cleanup behavior, pass `--kept-storage-pages=0`
to the helper. Existing saves and shader preparation records remain compatible.

Stage exits also reuse already unbound image allocations within the existing
128 MiB idle cache. To use the earlier image cleanup behavior, pass
`--image-retirement=0` to the helper. Prepared shaders remain compatible.

## Tested PC

The development build has been tested on this PC. These are the test machine's
specifications, not established minimum requirements or a guarantee of 60 FPS.

**Gameplay on AMD Radeon GPUs has not been tested.** The tested rendering device
is the NVIDIA GPU below. The AMD CPU and integrated Radeon in this PC do not
establish AMD GPU compatibility.

| Component | Tested hardware / software |
| --- | --- |
| CPU | AMD Ryzen 5 5600H, 6 cores / 12 threads |
| Dedicated GPU | NVIDIA GeForce RTX 3060 Laptop GPU, 6 GB VRAM |
| Integrated GPU | AMD Radeon Graphics |
| System RAM | 16 GiB installed (about 15.4 GiB usable) |
| Operating system | Windows 10 IoT Enterprise LTSC, build 19044, x64 |
| NVIDIA driver | 617.42 |

Dynamic resolution and ultrawide default off. Gameplay performance varies by
scene; a steady 60 FPS has not been established. Hardware queried on 2026-12-03.

The local v1.0.6 build adds an optional **Performance** graphics preset and bounded
renderer timing capture. Timing recording is enabled by default; close normally
to save `recompdata/logs/performance-frames.csv`. See
[heavy-stage profiling](RENDERER-PERFORMANCE.md) for settings and limitations.

Prepared shaders are consolidated once into an indexed, memory-mapped cache to
reduce repeated HDD file opens during pre-title loading. The cancellable first
pass can take several minutes and needs extra disk space (about 2 GiB for the
development cache). Later launches reuse its small completion receipt. See
[indexed shader storage](INDEXED-SHADER-CACHE.md).

## RecompLauncher version compatibility

For lower-resolution rendering, **Display → Internal rendering** now offers an
experimental game-native 720p handheld profile. Native docked remains the default.
Pair 720p with FSR 1 for a larger output display. Gameplay/FPS verification is
pending; see [720p and DLSS research](TEMPORAL-UPSCALING.md).

The manifest requires **RecompLauncher 0.95.0-beta.1 or newer** and asks for
Switch key files per game. Update older launchers before adding this build.
Key prompts remain conditional: a NUP or merged folder needs none unless an
encrypted DLC is selected. No keys are supplied or imported by this change.

In **Add-ons**, select the USA v5.5.2 update when using an encrypted base XCI/NSP.
Leave that row empty for a NUP or merged folder, which must already include the
update. The update row is optional in the UI; the setup program still verifies
the resulting game version.

Reopen the game's page after updating the files. Choose **Game Settings → General
→ Game language** before Play. **Game Settings → Memory** offers the experimental
Low memory preset and a configurable free-RAM floor. See RECOMPLAUNCHER.md for
thresholds and testing limits. The original standalone launcher is unchanged.

## Keyboard and mouse bindings

Open **Game Settings** in RecompLauncher and scroll to **Controls**. Press a key
chip to rebind an action, use **+** to add another key, or clear a chip to remove
it. Up to four keyboard keys or mouse buttons can be assigned to each action.
Clearing every chip unbinds the action. **Reset to Default** restores the defaults.
F1 opens PC settings, F3 toggles the performance overlay, and F11 switches
fullscreen. If an older binding uses F1, reassign that action in RecompLauncher.
Mouse-wheel bindings are not supported by this runtime.

Bindings are saved in `recompdata/controls.json` and loaded on every start; they
are translated into the runtime's `NX_BIND_*` settings. The separate
`sp2recomp-helper.exe` handles setup and Play. The original
`sp2recomp-Launcher.exe` is kept intact with its own preferences.

When no portable input file exists, setup migrates input mappings from this
edition's `recompdata/launcher/settings.xml`, if present. It does not import the
standalone launcher's AppData preferences. Missing actions in an existing JSON
file use the defaults displayed in RecompLauncher. Invalid or reserved bindings
report an error instead of silently resetting the player's file.

## How to play with RecompLauncher

1. Unzip this folder. In RecompLauncher's Developer tools, use **Add a build** and
   select the folder containing `recomplauncher.json`.
2. Choose your own USA Splatoon 2 copy: a `.nup` containing the v5.5.2 update, a
   merged folder containing `exefs/main`, `exefs/sdk` and `romfs`, or your base
   `.xci`/`.nsp` plus the v5.5.2 update `.nsp`.
3. For encrypted archives, pick your console's `prod.keys` and `title.keys`.
   Bundled common tickets are read automatically, so `title.keys` does not need
   an entry for content with a matching common ticket. RecompLauncher beta.70
   still requires that file to be selected. Personalized tickets and archives
   without usable tickets need a matching exported `title.keys` entry.
   A NUP or extracted folder needs no keys. Optional encrypted DLC needs keys
   even when the game itself is a NUP. No keys or game content are supplied.
4. Press **Set Up**, then **Play**. Optional DLC included in a NUP is imported too.

Requires Windows 10 or newer, a Vulkan 1.3 capable driver, .NET Framework 4.8,
and the supplied shader compiler bundle. Its private .NET 10 runtime is included;
players do not need a separate .NET 10 installation. Install the OS prerequisites
yourself; the game does not download or install them. Leave at least 5 GiB of RAM
free before starting. The existing guard stops the game above 10 GiB private
commit or below 2 GiB free system RAM.

Dynamic resolution and ultrawide start **off**. Change them in RecompLauncher's
settings. Big Picture starts fullscreen unless Window mode overrides it.
WASD moves, F confirms, Space jumps, Shift swims, and left mouse shoots.
Mouse aim uses raw Windows mouse movement when available. The normal player
camera accepts direct rotation; other camera paths use the original input mode.
Press **F1** (or **Ctrl+F3**) for **Mouse** and **Display** settings. The panel
releases the pointer and blocks game input. Click **Close** or press **F1** or
**Esc** to return. The Mouse tab has a sensitivity slider and separate toggles for
horizontal and vertical aim inversion. Changes are saved in `recompdata/pc-settings.ini`.
Button prompts in message text and the shared HUD icon font use your primary PC
bindings. For example, firing shows **LMB**, swimming shows **Shift**, and the
plaza menu badge shows the key bound to **X**. Relaunch after changing bindings in
RecompLauncher to refresh those labels. Set `NX_PC_PROMPTS=0` before launching
to use controller prompts.
Switch Pro buttons, sticks and gyro are available through SDL3.

Everything made by this integration stays in `recompdata`: saves in `saves`,
logs in `logs`, caches in `cache`, and your retained extraction in `game`.
After setup the original copy and keys are not needed to play or rebuild the
module images. To change game/DLC selections, use **Set Up Again**.

Play runs shader preparation first when needed, using a separate compiler-only
process with a progress window. Gameplay starts after that process exits.
Cancel or a fatal preparation error prevents game launch. Completed preparation
is reused through a quick completion record on ordinary Play;
partial preparation keeps asynchronous first-use fallback and retries next time.
Run **Prepare Shaders.cmd** in the release folder to prepare without gameplay.
The ZIP includes this tool, not a prebuilt shader cache. Shader preparation
cannot cover every runtime shader or GPU-specific pipeline state.

The separate `sp2recomp-helper.exe` opens its own branded window without
arguments. It keeps separate preferences under `recompdata/launcher` and does not
replace or import settings from `sp2recomp-Launcher.exe`. Its builder is
`tools/windows/build-recomplauncher.ps1`. Its **Import
files** page can export base/update/DLC files with native hactool to a fresh
folder. This export does not replace an installed game or create a full legacy
installation. Existing standalone installations keep their original paths.

Linux, Proton, Steam Deck and macOS are untested. This package contains only a
Windows build. Do not treat it as a native Linux release.

## Status and source

See [status and known issues](https://github.com/bangmcpe3321/sp2recomp/blob/main/docs/STATUS.md),
[release notes](https://github.com/bangmcpe3321/sp2recomp/blob/main/docs/releases/v1.0.3.md)
and the [source repository](https://github.com/bangmcpe3321/sp2recomp).

Shader preparation in v1.0.3 groups up to 16 stages per compiler process to
reduce repeated compiler startup. Every stage is still validated separately.
Existing valid shader caches remain usable. This improves preparation time;
it does not establish higher gameplay FPS or remove GPU pipeline compilation.

Temporary startup captures are closed before translation without forcing a
physical-disk flush for each input. They can be regenerated from game assets;
validation and atomic cache publication still apply. Runtime first-use captures
keep their existing flush behavior.

The launch progress window stays open while checking assets, preparing shaders,
verifying the cache and waiting for the game window. It shows elapsed time and
cache-file counts. Cancel stops startup; manual shader preparation never starts
gameplay. A large cache on an HDD can still take time to check. The launcher
uses a quick index record on normal Play; manual Verify / Repair performs the full file check.

## Normal Play and manual Verify / Repair

Normal portable Play checks a small completion record and the saved index's
file stamp, rather than opening every shader file. An existing completed index
is adopted once after a bounded structure check. The renderer retains its
validation when shaders are loaded. Shader compatibility has its own identity,
generated from shader-related source files when building the launcher. Replacing
the game executable for mouse/input changes does not invalidate shaders.
Known setup/content, shader/compiler or index changes trigger preparation again;
shader/compiler changes preserve the old cache under `cache/shader-history`
before preparing and validating compatible outputs. Canceled or partial
preparation is not marked complete. Direct edits to individual game assets are
not detected by this quick path: run manual verification after those edits.

For a full check, close the game and run **Verify Repair.cmd** in the installed
folder. RecompLauncher also offers **Open Verify / Repair** under Game Settings;
this opens the maintenance folder containing the same shortcut. The supported
launcher action API opens folders rather than executing arbitrary commands.

Manual verification runs the shipped SPIR-V validator over cached shaders,
preserves invalid entries under `recompdata/cache/shader-repair`, and rebuilds
missing or damaged stages discoverable in game/DLC assets. It never starts the
game. Cancel stops owned compiler work. Saves and game inputs are not changed.
`Prepare Shaders.cmd` remains available for an explicit asset/precompile pass.

The helper CLI is `--verify-shaders --data=<portable-data-folder>`. Normal Play
does not perform the full integrity scan. See the
[manual verification record](https://github.com/bangmcpe3321/sp2recomp/blob/main/docs/releases/v1.0.3-manual-verify.json)
for test scope. Cold HDD launch time and gameplay FPS have not been measured.

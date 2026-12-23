# USA game v5.5.2 source

This is the current Windows runtime/recompiler and release-tool snapshot. PC
release **v1.0.3** uses USA game **v5.5.2**. Generated game code and player inputs
are excluded. Earlier game 1.0.0 sources/tools elsewhere in the repository are
separate and are not selected by this package.

## Build the separate launcher

On Windows x64 with .NET Framework 4.8:

```powershell
.\v552\tools\windows\build-recomplauncher.ps1
```

It writes `v552/build/windows-recomplauncher/sp2recomp-RecompLauncher.exe`.
This does not build or replace the legacy standalone launcher.

## Build the game runtime

Use Python 3, LLVM-MinGW at `~/llvm-mingw`, and Vulkan-Headers at
`~/vkheaders`. On Windows, set `SP2_CXX` to the LLVM-MinGW compiler executable
and `SP2_VULKAN_INCLUDE` to the Vulkan-Headers include directory. These
variables also override the default locations in Linux/WSL.
The commands below generate code only from your own merged USA
v5.5.2 ExeFS. Keep its `main` and `sdk` files outside version control.

```sh
cd v552
python3 -m venv .venv
. .venv/bin/activate
python -m pip install -r requirements.txt
export SP2_V552_EXEFS=/path/to/your/merged/exefs
export SP2_V552_DATA=/path/to/your/private
python generate.py
python build.py --jobs 2
```

Generation verifies the supported main build ID and segment hashes. The result
is `sp2-v552.exe`; generated C++ goes to `gen`, objects to `obj-win`, and logs to
`logs`. The v1.0.3 native executable rebuilds the shader compiler, warm-up scheduler, progress UI and Windows platform objects
and links them with the remaining verified development objects. This is an
incremental build, not a fresh generation of all game code.

## Package a portable release

`tools/windows/package-release.ps1` takes a release version plus explicit paths
to the game executable, SDL3, native zstd/hactool, module manifest, shader
translator and third-party notices. These dependencies are not downloaded by
the packager. For the argument list, run `Get-Help` on that script.

It builds the separate launcher, stages only redistributable programs/notices,
and writes `sp2recomp-v1.0.3-Windows-x64.zip` plus a SHA-256 file. It refuses an
existing output directory and excludes game inputs and player data.

## Input regression checks

```powershell
.\v552\tools\tests\windows\test-portable-controls.ps1 -Launcher .\v552\build\windows-recomplauncher\sp2recomp-RecompLauncher.exe
```

The checks use a synthetic environment-capture child; they do not launch the
game. See [player instructions](docs/PORTABLE-WINDOWS.md),
[integration details](docs/RECOMPLAUNCHER.md) and
[current status](../docs/STATUS.md). Upstream runtime/recompiler attribution is
preserved in [LICENSE-Wonder-MIT](LICENSE-Wonder-MIT).

## Shader batching checks

Startup preparation defaults to 16 stages per translator process. The native
test override `NX_SHADER_BATCH_SIZE` accepts 1–32; invalid values use 16. Batches
are also split at 16 MiB of captured input. Normal gameplay's asynchronous
single-stage compiler is unchanged. Failed stages retry individually, and every
published result retains SPIR-V validation, reflection checks and no-overwrite
atomic publication.

The regression sources in `tools/tests/windows/` include a standalone scheduler,
native compiler checks and a cold-cache benchmark. They use isolated fixture
directories; they do not modify player caches or launch gameplay. See the
[batching validation](../docs/releases/v1.0.3-batching.json) for measured scope.

Temporary startup captures are closed before translation without forcing a
physical-disk flush for each input. They can be regenerated from game assets;
validation and atomic cache publication still apply. Runtime first-use captures
keep their existing flush behavior.

The portable launch window and cache checker are covered by
`tools/tests/windows/PreparationCacheTests.cs`, `CacheCheckBenchmark.cs` and
`test-shader-startup.py`. Set `SP2_LAUNCH_PROGRESS=0` for console-only automation;
normal Play displays the window until the game window appears. See
[startup validation](../docs/releases/v1.0.3-launch-progress.json).

## Normal Play and manual Verify / Repair

Normal portable Play checks a small completion record and the saved index's
file stamp, rather than opening every shader file. An existing completed index
is adopted once after a bounded structure check. The renderer retains its
validation when shaders are loaded. Shader compatibility is separate from the
native executable, so mouse/input updates keep completed preparation. Known
setup/content, shader/compiler or index changes trigger preparation again;
shader/compiler changes preserve the old cache under `cache/shader-history`
before preparing compatible outputs. Canceled or partial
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

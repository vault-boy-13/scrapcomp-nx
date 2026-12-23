# Build Scrapcomp NX for Nintendo Switch

> [!WARNING]
> **Experimental development build.** Missing game shaders are compiled by the Switch by default. Some first encounters can pause briefly while shaders compile; other loading pauses can have different causes. A successful build or an early gameplay test does not establish campaign playability.

This guide builds the game target from a clean source checkout and your own lawfully obtained **original Xbox** copy of Scrapland. Windows is the build host; the target is **Nintendo Switch (first generation), ARM64**, with deko3d as the default renderer. This is a source build, not a download of the game or a ready-to-play release.

## 1. Install the external tools

Use native 64-bit Windows and PowerShell. These are versions used in validation, not claims about minimum versions or every newer version. See [the dependency inventory](DEPENDENCIES.md) and [the lock](../config/dependencies.lock.json).

| Tool | Install or verify |
|---|---|
| [Git for Windows](https://gitforwindows.org/), [RTK](https://github.com/rtk-ai/rtk), [Python for Windows](https://www.python.org/downloads/windows/) | Put Git, RTK and Windows curl.exe on PATH. Use native **x64** CPython 3.12 (tested 3.12.10), with the Windows Python launcher, venv and pip. Git 2.51.0.windows.1 and RTK 0.44.2 were used. Python packages are pinned in [the requirements lock](../config/python-requirements.lock.txt); use PyPI or a matching local wheel cache. |
| [Visual Studio Build Tools](https://visualstudio.microsoft.com/downloads/) | Install **Desktop development with C++**, the x64 MSVC compiler, a Windows SDK and CMake tools for Windows (includes Ninja). The project locates Build Tools via vswhere. Build Tools 18 / MSVC 14.51.36231 were used. These are used by the workspace bootstrap checks and optional Windows diagnostics. |
| [devkitPro](https://devkitpro.org/wiki/Getting_Started) | Install the Windows distribution with MSYS2 and the Switch packages listed below. Use its shell for pacman, not for the native Python commands further down. |
| [FFmpeg CLI for Windows](https://ffmpeg.org/download.html) | Put ffmpeg.exe on PATH for the NRO icon conversion (tested 9.0.2). This CLI is separate from the optional Switch FFmpeg libraries. |

In the devkitPro shell, install the Switch packages if they are missing:

```sh
pacman -S --needed devkitA64 libnx switch-tools switch-cmake deko3d uam switch-mesa switch-sdl2
```

The tested toolchain included devkitA64 r30-1 (GCC 16.1.0), libnx 4.12.0-1, switch-tools 1.13.1-1, switch-cmake 1.5.2-1, deko3d 0.5.0-1, uam 1.1.0-2, switch-mesa 20.1.0-5 and switch-sdl2 2.28.5-4. The command above installs versions available in the configured package repositories; it does not pin them. Use matching package versions for the documented baseline, especially if a hash guard rejects a tool. RTK must also be on PATH as seen by devkitPro Bash.

The scripts default to the devkitPro Windows install location. For a different SDK location, set the `devkitpro` field in the ignored `config/workspace.local.json` to **your** SDK directory (JSON accepts forward slashes). No author-specific path is needed.

## 2. Check out the source and supply your own disc files

Use a revision that contains this guide and the committed `third_party/` trees. A clone of an earlier revision will not have the same build flow. Run the following in PowerShell, from a parent directory where you want the checkout:

```powershell
git clone https://github.com/vault-boy-13/scrapcomp-nx.git
Set-Location scrapcomp-nx
git rev-parse HEAD
```

| What | Where | Publish? |
|---|---|---|
| Integration code, build scripts, configuration and patches | In this repository | Subject to the [project and upstream notices](../THIRD_PARTY_NOTICES.md) |
| Pinned upstream source subsets and licence texts | `third_party/` | Keep provenance and licence texts; do not substitute another source tree |
| Disc files | `original/` | No |
| SDKs and tools | Installed separately; no proprietary Xbox SDK is required or included | Not included here |
| Prepared runtime, generated C, binaries, symbols, shader/DSP caches and logs | `.deps/`, `runtime/xboxrecomp/`, `generated/`, `build/`, `artifacts/`, `runs/` | Keep local |

Copy the contents of your Xbox game disc into `original/`, keeping the directory layout. Do not copy a PC installation or a different Xbox executable. These three files are needed for the NRO build; running the game requires the **rest of the disc contents** too, including its language, music and video assets.

```text
original/
  Default.xbe
  Data.packed
  UDATA/454c0001/TitleImage.xbx
  ... remaining disc files at their original relative paths
```

Only the XBE with this exact SHA-256 is supported:

`14ecbbcf23613a916a5b3c8c45eb3448aee7693763a6dd1c70a3cb5493aefb3c`

```powershell
$expected = (Get-Content config/scrapland/image.json -Raw | ConvertFrom-Json).sha256
$actual = (Get-FileHash original/Default.xbe -Algorithm SHA256).Hash
if ($actual -ne $expected) { throw "Unsupported Default.xbe: SHA-256 $actual" }
```

[image.json](../config/scrapland/image.json) also pins title ID `0x454C0001` and the selected code sections. The title ID alone does not identify a compatible revision. Do not bypass the SHA-256 check.

## 3. Prepare, analyze, generate and build

From the repository root in PowerShell, run each command in order. **Stop if any command fails** before proceeding. Use the same checkout for all steps. Do not seed a clean build with another checkout's prepared runtime, generated C, or build cache.

```powershell
py -3.12 -m venv .venv
rtk proxy powershell -NoProfile -ExecutionPolicy Bypass -File tools/bootstrap.ps1
rtk proxy .\.venv\Scripts\python.exe -B -X utf8 tools/workspace.py analyze
rtk proxy .\.venv\Scripts\python.exe -B -X utf8 tools/workspace.py generate
```

- **Bootstrap** installs Python requirements, runs `prepare` and records a `doctor` report under `reports/workspace-environment.json`. `prepare` checks the five local source trees, 79 project patches and Python lock against their hashes. It applies the runtime/HLE patches in temporary directories, checks the resulting tree before installing it and verifies the local DSP subset. An existing modified prepared tree is rejected rather than overwritten. It does not clone donor repositories or read `references/`.
- **Analyze** checks the XBE, then writes discovery, disassembly, function classification and ABI results under `generated/14ecbbcf23613a91/analysis/`. The standalone Windows symbol-scan and probe are separate checks, not prerequisites for this command.
- **Generate** checks seeds and recovery metadata, writes local C and a `codegen-manifest.json` with input and file hashes. Successful lifting is not proof every function is correct. The game build prepares verified Switch C and strict handlers that stop if execution reaches an unresolved target.

For a first NRO build, switch off the optional optimizations that need extra inputs. This avoids requiring a DSP recording or a private cache to compile/link the NRO:

```powershell
$env:SCRAP_SWITCH_RUNTIME_UAM = 'ON'
$env:SCRAP_GP_AOT = 'OFF'
$env:SCRAP_SWITCH_NATIVE_XMV = 'OFF'
$env:SCRAP_SWITCH_TRACE_XPP = '0'
rtk proxy .\.venv\Scripts\python.exe -B -u -X utf8 tools/workspace.py build-game-switch
```

The wrapper validates the generated inputs, prepares the Switch DSP sources, builds UAM for ARM64, configures CMake/Ninja and links/packages the NRO. The first UAM build downloads a SHA-256-verified source archive, Windows Flex/Bison and pinned Python wheels. It does not launch a game, use a donor checkout or read a private shader archive. See `build/uam-runtime/logs/` and `build/logs/switch-game-uam-build.log`. The host `uam.exe` still builds a few bundled, fixed-purpose renderer shaders automatically; it does not generate a library of draw-specific game shaders. Python is a host build dependency, not a Switch runtime dependency. CMake configure, native Windows compilation, Switch link, and actually running on Switch are distinct milestones. The earlier hardware-tested December build used the **optional** GP AOT and native XMV settings ON; the minimal configuration above is for building without those inputs, not a claim of runtime or audiovisual parity.

### Optional: reproduce the better-tested audio/video configuration

- For native XMV, install `switch-ffmpeg switch-dav1d switch-bzip2 switch-zlib` with devkitPro pacman (tested 7.1-5, 1.5.0-1, 1.0.8-1 and 1.3.1-1), then set `$env:SCRAP_SWITCH_NATIVE_XMV = 'ON'`.
- For GP AOT, generate the input from your own local DSP capture, then set `$env:SCRAP_GP_AOT = 'ON'`. The supplied Windows capture route expects Orbit to load; check the resulting `gp-replay-report.json` and stop if it does not verify. Do not copy a capture from another user's workspace.

```powershell
rtk proxy .\.venv\Scripts\python.exe -B -X utf8 tools/workspace.py build-game-host
rtk proxy .\.venv\Scripts\python.exe -B -X utf8 tools/game_host.py gp-replay-orbit
# Replace the placeholder with your verified run's actual file:
rtk proxy .\.venv\Scripts\python.exe -B -X utf8 tools/generate_gp_aot.py --replay "runs/host/<run-id>/gp-replay.bin"
```

This creates `.deps/xemu-dsp-switch/gp_aot_blocks.inc`. The Windows game build can fetch the pinned SDL2 development archive from its official source. After preparing these inputs and setting the options, rerun `build-game-switch`. If you ran the optional Windows prewarm and retained a verified GP replay, you can reuse that local replay instead of capturing again.

## 4. Verify the artifact, then prepare the SD files

`build/switch-game-uam/` contains `scrapcomp_switch.nro`, matching `.elf` and `.map`, and `manifest.json`. An exact archived copy and build log live under the manifest's `artifact_directory`. Keep the matching ELF and map for a crash report; do not deploy them.

```powershell
$dir = 'build/switch-game-uam'
$m = Get-Content "$dir/manifest.json" -Raw | ConvertFrom-Json
foreach ($item in $m.outputs.PSObject.Properties) {
    $file = Join-Path $dir $item.Name
    if ((Get-FileHash $file -Algorithm SHA256).Hash -ne $item.Value) {
        throw "Artifact hash mismatch: $file"
    }
}
$m | Select-Object created_utc, xbe_sha256, settings, artifact_directory
```

Check the displayed XBE hash and settings against this run. Record `git rev-parse HEAD` separately: the manifest identifies inputs and output bytes, not a Git commit by itself. After changing inputs, rerun the wrapper and recheck a fresh manifest rather than relying on an old NRO's timestamp.

### Install and run without a shader library

Copy `build/switch-game-uam/scrapcomp_switch.nro` to `/switch/scrapcomp-nx/` on your SD card. Copy your complete `original/` disc tree into `/switch/scrapcomp-nx/game/` (so that `game/Default.xbe` exists). Open the NRO in application mode. For an update leave `game/`, `saves/` and your settings intact. Do not copy ELF, map, PC captures or other players' caches to the SD card.

On a first encounter with a shader, the renderer may pause briefly to compile it and save the result. Revisiting the same view in that session can reuse RAM; after reopening, the compatible on-disk stages are reused. A separate earlier no-seed build reached the menu, early Orbit and one teleport on Switch Lite. The current clean-build NRO was not run on hardware; those results do not guarantee other scenes or setups. The in-game FPS counter is off by default for new profiles. Existing saved settings and the external Status Monitor overlay are unchanged.

If you need to reset the generated shader cache, **close the game first** and remove only `/switch/scrapcomp-nx/cache/deko-v1/`. The next run rebuilds it as needed. Do not delete the whole installation, `saves/` or `game/`. Incompatible cache fingerprints use separate folders automatically. A rejected file can be recompiled; failed writes can leave the result available only in the current session.

### Record a diagnostic session on Switch

Hold **L + R + Minus** to open the graphics panel. Press **Up** from the first row to select **ЗАПИСЬ НА SD** (Record to SD). Press **A** to start recording; the panel and the in-game **REC SD** indicator show the remaining time. Leave the panel with **B** while recording, or return to the row and press **A** to stop. **X** on that row saves a short **СОХРАНИТЬ ОТЧЁТ** (Save report) snapshot without starting full recording. Recording is not a graphics preset and starts off after relaunch.

- Normal play does not refresh `stdout.log` or `stderr.log`. Game saves, explicitly saved settings and the automatic shader cache still work. A controlled failure can write the latest 16 KiB of RAM context to `diag/crash.log`; a native exception is reported by the system instead.
- Full recording keeps the latest session at `diag/recording.log` and samples deko3d into `diag/deko-profile.csv` in 10-second windows. It stops after 120 seconds, at the 512 KiB text limit, on manual stop, or on game exit. A new session replaces the previous text report. The game flushes batches about every two seconds; forced HOME close or power loss can leave a partial report without a final marker. A capture shorter than ten seconds has no complete CSV sample. **X** saves `diag/report.log` separately.
- Developers can explicitly start recording at boot with `RECOMP_SD_DIAGNOSTICS=1` in `diagnostics.env`. `RECOMP_DEKO_PROFILE=1` or the explicit audio metrics option also start the same bounded session. Ordinary menu recording does not enable periodic GPU image dumps. `RECOMP_DEKO_DUMP` is a separate developer option; UAM source and image captures have a separate per-process bulk budget (up to 32 files and 32 MiB). UAM shader state can be captured during an opt-in session or through explicit UAM diagnostic options.
- The shader cache is not a log. Existing stages remain readable. New stages are not written when the card would have less than 128 MiB free, the bounded cache scan fails, or the cache reaches its 128 MiB or 4096-entry ceiling (accounted conservatively). No existing usable stages are evicted. The renderer can keep using compiled stages in RAM if a write is skipped.

### Optional: prewarm locally or use the legacy mode

Seed libraries are optional. If present, the renderer can reuse local SDK2 (`deko-shaders.bin`), SDU1 (`deko-shaders-usage.bin`) or SDO1 (`deko-fragments-no-alpha.bin`). Standard runtime mode still compiles missing stages. To troubleshoot older or invalid seeds, close the game and move **only those optional files** outside the installation before relaunching with runtime UAM enabled.

To generate your own legacy seed, supply a local NVPC capture. The default SDK2 output is `build/switch-game/deko-shaders.bin` even for a UAM-enabled NRO. Run `tools/build_deko_shaders.py --help` for optional library formats.

```powershell
rtk proxy .\.venv\Scripts\python.exe -B -X utf8 tools/build_deko_shaders.py "runs/<your-capture>.nvpc"
```

If you want an automatic **optional** early-game capture, run the converter with `--capture` on an interactive Windows desktop with OpenGL and the complete Xbox disc tree. This starts the recompiled Xbox game with a fresh local save (not a PC edition) and only builds variants encountered on that route. It does not certify coverage. Runtime UAM does not need this step.

To disable runtime compilation for a diagnostic comparison, add `RECOMP_DEKO_UAM=0` to `/switch/scrapcomp-nx/diagnostics.env` and supply a valid local SDK2 or SDU1 library. That mode stops on uncovered variants; remove the line to return to the default. Developers can also build without linking UAM with `$env:SCRAP_SWITCH_RUNTIME_UAM = 'OFF'` (outputs in `build/switch-game/`); remove that environment override to return to the default build. The separate on-screen compile notice is disabled by default. In the tested Sphaira application-mode session, the compositor would not create the second layer. Shader compilation still completed. No working indicator is claimed.

## 5. Troubleshooting

| Symptom | Check first |
|---|---|
| `rtk`, `py`, `ffmpeg` or Ninja not found | Verify PATH in the relevant Windows/MSYS2 shell; use native Python and install the listed Build Tools/devkitPro components. |
| `Local source mismatch`, patch hash mismatch or different prepared tree | Check the revision and checkout filters; Git must preserve LF as specified by the repository. Use a fresh checkout for comparison. Do not change locks to accept unexplained differences or overwrite a prepared tree with local work. |
| XBE mismatch, seed/CFG/hash guard or stale codegen manifest | Recheck the disc revision; rerun `analyze` and `generate` in the same checkout after a source/config change. Do not edit generated C by hand to silence a guard. |
| CMake cannot find Switch libraries or the icon | Check devkitPro packages and SDK location; check the three required disc files and the FFmpeg CLI. Inspect the first actual error in `build/logs/switch-game-uam-build.log`. |
| GP AOT include missing, or FFmpeg link failure | Use the first-build settings, or generate GP AOT locally and install the optional native XMV packages. |
| Missing `CMakeFiles/rules.ninja` after configure, or stale host build | Run `chcp 65001` in PowerShell, then `rtk proxy .\.venv\Scripts\python.exe -B -X utf8 tools/workspace.py build-game-host`. Check `build/logs/game-host-configure.log` and rerun `--capture` after a successful build. |
| Shader capture fails | Check the printed run's `host.log`, frame dumps and `gp-replay-report.json` if present. Verify OpenGL, the complete disc tree and scripted input progression. A stop, timeout or failed replay is not a successful capture. |
| UAM download or ARM64 compilation fails | Use Windows x64 Python 3.12 and the listed SDK. Check network access to GitHub and PyPI, PATH for curl.exe, and `build/uam-runtime/logs/`. A SHA-256 mismatch is an error, not a reason to bypass the pin. |
| `cannot open deko3d shader library` | Check whether runtime UAM was disabled or a UAM-free NRO was installed. If using the UAM build, remove `RECOMP_DEKO_UAM=0` from diagnostics and move invalid optional seed files aside while the game is closed. |
| Runtime shader failure or in-game stop | Preserve `diag/crash.log` for a controlled stop, or the system crash report for an exception, plus the matching build manifest/ELF. If recording was enabled, preserve `diag/recording.log` and any shader captures in `diag/deko-uam/`. A reached unresolved function is a bug, not an instruction to replace it with a no-op. |

See [hardware test scope](STATUS.md), [dependency and validation evidence](DEPENDENCIES.md), and [third-party notices](../THIRD_PARTY_NOTICES.md). Built NROs and generated game material are for local testing; this guide does not establish redistribution permission.

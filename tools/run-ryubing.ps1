param(
    [ValidateSet('runtime_probe', 'deko_probe', 'gl_probe', 'deko_game_frame', 'deko_nv2a_draw', 'scrapcomp_switch')][string]$Probe = 'runtime_probe',
    [ValidateRange(0, 3600)][int]$Seconds = 0,
    [switch]$Capture,
    [switch]$ShowWindow,
    [string]$GuestDiagnostics,
    [string]$FrameInput,
    [string]$DrawInput,
    [string]$DekoShaders
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$python = Join-Path $root '.venv\Scripts\python.exe'
if ($Capture -and $Seconds) { throw 'Timed capture termination is not supported; use an interactive capture session' }
$emu = Join-Path $root 'emu\Ryubing\Ryujinx.exe'
$profileRoot = Join-Path $root '.cache\ryubing-workspace'
$running = Get-CimInstance Win32_Process -Filter "Name = 'Ryujinx.exe'" | Where-Object {
    $_.ExecutablePath -eq $emu -and $_.CommandLine -like "*$profileRoot*"
}
if ($running) { throw 'The isolated Ryubing profile is in use' }
$game = $Probe -eq 'scrapcomp_switch'
$frameReplay = $Probe -eq 'deko_game_frame'
$drawReplay = $Probe -eq 'deko_nv2a_draw'
if ($GuestDiagnostics -and -not $game) { throw 'GuestDiagnostics requires scrapcomp_switch' }
if ($DekoShaders -and -not $game) { throw 'DekoShaders requires scrapcomp_switch' }
if ($frameReplay -ne [bool]$FrameInput) { throw 'deko_game_frame requires -FrameInput with a captured 720x540 ARGB frame' }
if ($drawReplay -ne [bool]$DrawInput) { throw 'deko_nv2a_draw requires the directory produced by prepare_deko_replay.py' }
if ($game) {
    $backend = 'deko3d'
    $runtimeUam = $env:SCRAP_SWITCH_RUNTIME_UAM -cne 'OFF'
    if ($GuestDiagnostics) {
        foreach ($line in (Get-Content -LiteralPath $GuestDiagnostics)) {
            if ($line -cmatch '^RECOMP_GPU_BACKEND=(.*)$') { $backend = $Matches[1] }
            if ($line -ceq 'RECOMP_DEKO_UAM=0') { $runtimeUam = $false }
        }
    }
    $deko = $backend -ceq 'deko3d'
    if (-not $deko -and $backend -cne 'opengl') { throw "Unknown GPU backend: $backend" }
    if (-not $deko -and $DekoShaders) { throw '-DekoShaders requires the deko3d backend' }
    if ($deko -and -not $runtimeUam -and -not $DekoShaders) {
        $DekoShaders = Join-Path $root 'build\switch-game\deko-shaders.bin'
    }
    if ($DekoShaders -and -not (Test-Path -LiteralPath $DekoShaders -PathType Leaf)) {
        throw "Shader library missing at $DekoShaders. Build it with tools/build_deko_shaders.py or pass -DekoShaders."
    }
}
$prepare = if ($game) { 'stage-game-emu' } else { 'emu-prepare' }
& rtk proxy $python -B (Join-Path $PSScriptRoot 'workspace.py') $prepare
if ($LASTEXITCODE) { throw 'Emulator preparation failed' }
$sdDirectory = if ($game) { 'scrapcomp-nx' } else { 'scrapland-workspace' }
$appPath = Join-Path $profileRoot "sdcard\switch\$sdDirectory"
$nro = Join-Path $appPath "$Probe.nro"
$runId = (Get-Date -Format 'yyyyMMdd-HHmmss-fff') + '-' + $Probe
$runPath = Join-Path $root "runs\ryubing\$runId"
$null = New-Item -ItemType Directory -Path $runPath -Force
if ($frameReplay) {
    $frame = Get-Item -LiteralPath $FrameInput
    if ($frame.Length -ne (720 * 540 * 4)) { throw 'Frame input must be a 720x540 ARGB capture' }
    $replayInput = Join-Path $appPath 'pvideo-119.argb'
    Copy-Item -LiteralPath $frame.FullName -Destination $replayInput
}
if ($drawReplay) {
    $drawInputs = [ordered]@{}
    $packagePath = Join-Path $DrawInput 'manifest.json'
    $package = if (Test-Path -LiteralPath $packagePath) {
        Get-Content -Raw -LiteralPath $packagePath | ConvertFrom-Json
    }
    foreach ($name in 'nv2a-replay.bin', 'nv2a-replay.vert.dksh', 'nv2a-replay.frag.dksh') {
        $file = Join-Path $DrawInput $name
        $staged = Join-Path $appPath $name
        Copy-Item -LiteralPath $file -Destination $staged
        $drawInputs[$name] = (Get-FileHash -LiteralPath $staged -Algorithm SHA256).Hash
        if ($package -and $drawInputs[$name] -ne $package.files.$name) {
            throw "Staged draw input differs from its manifest: $name"
        }
    }
    if ($package) { Copy-Item -LiteralPath $packagePath -Destination (Join-Path $runPath 'draw-inputs.json') }
}
if ($game) {
    $guestConfig = Join-Path $appPath 'diagnostics.env'
    $guestOutput = Join-Path $appPath 'diag'
    $null = New-Item -ItemType Directory -Path $guestOutput -Force
    if ($GuestDiagnostics) {
        Copy-Item -LiteralPath $GuestDiagnostics -Destination $guestConfig
    } else {
        [IO.File]::WriteAllText($guestConfig, '')
    }
    Copy-Item -LiteralPath $guestConfig -Destination (Join-Path $runPath 'guest-diagnostics.env')
    $shaderHashes = [ordered]@{}
    if ($deko) {
        if ($DekoShaders) {
            $shaderPath = Join-Path $appPath 'deko-shaders.bin'
            Copy-Item -LiteralPath $DekoShaders -Destination $shaderPath
            Copy-Item -LiteralPath $shaderPath -Destination (Join-Path $runPath 'deko-shaders.bin')
        }
        # Existing optional seed files in this developer profile are not
        # removed. Record any that the staged NRO could open.
        foreach ($name in 'deko-shaders.bin', 'deko-shaders-usage.bin', 'deko-fragments-no-alpha.bin') {
            $path = Join-Path $appPath $name
            if (Test-Path -LiteralPath $path -PathType Leaf) {
                $shaderHashes[$name] = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash
            }
        }
    }
}
$arguments = @('--root-data-dir', ('"{0}"' -f $profileRoot), ('"{0}"' -f $nro))
$exe = $emu
if ($Capture) {
    $exe = Join-Path $root '.deps\RenderDoc_1.47_64\renderdoccmd.exe'
    $arguments = @('capture', '--opt-api-validation', '--opt-hook-children', '-d',
        ('"{0}"' -f (Split-Path -Parent $emu)), '-c', ('"{0}"' -f (Join-Path $runPath 'frame')),
        ('"{0}"' -f $emu)) + $arguments
    # Scope the portable Vulkan layer to this launcher process and its children.
    # No system/user registry registration is needed for this explicit layer path.
    $env:VK_LAYER_PATH = Join-Path $root '.deps\RenderDoc_1.47_64'
    $env:VK_INSTANCE_LAYERS = 'VK_LAYER_RENDERDOC_Capture'
    $env:ENABLE_VULKAN_RENDERDOC_CAPTURE = '1'
}
$windowStyle = if ($ShowWindow) { 'Normal' } else { 'Hidden' }
$launched = [datetime]::UtcNow
$process = Start-Process -FilePath $exe -ArgumentList $arguments -WorkingDirectory (Split-Path -Parent $emu) `
    -WindowStyle $windowStyle -PassThru -RedirectStandardOutput (Join-Path $runPath 'stdout.log') `
    -RedirectStandardError (Join-Path $runPath 'stderr.log')
if ($Seconds -and -not $process.HasExited) {
    $processStarted = $process.StartTime
    $null = $process.Handle
}
$manifest = [ordered]@{
    purpose = if ($game) { 'Scrapland game NRO' } else { 'Workspace NRO probe' }
    target = $Probe; process_id = $process.Id
    nro_sha256 = (Get-FileHash -LiteralPath $nro -Algorithm SHA256).Hash
    emulator_sha256 = (Get-FileHash -LiteralPath $emu -Algorithm SHA256).Hash
    launcher_sha256 = (Get-FileHash -LiteralPath $PSCommandPath -Algorithm SHA256).Hash
    emulator_config_sha256 = (Get-FileHash -LiteralPath (Join-Path $profileRoot 'Config.json') -Algorithm SHA256).Hash
    profile_root = $profileRoot; capture_requested = [bool]$Capture; capture_validated = $false
}
$manifest['launched_utc'] = $launched.ToString('o')
if ($frameReplay) {
    $manifest['frame_sha256'] = (Get-FileHash -LiteralPath $replayInput -Algorithm SHA256).Hash
    $manifest['elf_sha256'] = (Get-FileHash -LiteralPath (Join-Path $appPath "$Probe.elf") -Algorithm SHA256).Hash
}
if ($drawReplay) {
    $manifest['draw_inputs'] = $drawInputs
    $manifest['elf_sha256'] = (Get-FileHash -LiteralPath (Join-Path $appPath "$Probe.elf") -Algorithm SHA256).Hash
}
if ($game) {
    $inputManifest = Join-Path $appPath 'manifest.json'
    Copy-Item -LiteralPath $inputManifest -Destination (Join-Path $runPath 'game-inputs.json')
    $manifest['game_inputs_sha256'] = (Get-FileHash -LiteralPath $inputManifest -Algorithm SHA256).Hash
    $manifest['guest_diagnostics_sha256'] = (Get-FileHash -LiteralPath $guestConfig -Algorithm SHA256).Hash
    $manifest['guest_log_directory'] = $appPath
    $manifest['gpu_backend'] = $backend
    if ($deko) {
        $manifest['deko_libraries_sha256'] = $shaderHashes
        if ($shaderHashes.Contains('deko-shaders.bin')) {
            $manifest['deko_library_sha256'] = $shaderHashes['deko-shaders.bin']
        }
    }
}
$manifest | ConvertTo-Json | Set-Content -Encoding UTF8 -LiteralPath (Join-Path $runPath 'manifest.json')
Write-Output "Launched $Probe; PID $($process.Id); logs: $runPath"
if ($Seconds) {
    $exited = $process.WaitForExit($Seconds * 1000)
    if (-not $exited) {
        $null = $process.CloseMainWindow()
        if (-not $process.WaitForExit(5000)) {
            $owned = Get-Process -Id $process.Id -ErrorAction SilentlyContinue
            if ($owned -and $owned.StartTime -eq $processStarted) {
                Stop-Process -InputObject $owned -Force
            }
            $null = $process.WaitForExit(5000)
        }
    }
    $manifest['emulator_exited_before_deadline'] = $exited
    $manifest['emulator_exit_code'] = if ($process.HasExited) { $process.ExitCode }
    if ($game) {
        $emulatorLogs = Join-Path (Split-Path -Parent $emu) 'Logs'
        $fullLog = Get-ChildItem -LiteralPath $emulatorLogs -Filter 'Ryujinx_*.log' -File -ErrorAction SilentlyContinue |
            Where-Object { $_.CreationTimeUtc -ge $launched } |
            Sort-Object CreationTimeUtc -Descending | Select-Object -First 1
        if ($fullLog) {
            Copy-Item -LiteralPath $fullLog.FullName -Destination (Join-Path $runPath 'ryubing-full.log')
        }
        foreach ($name in 'stdout.log', 'stderr.log') {
            $guestLog = Get-Item -LiteralPath (Join-Path $appPath $name) -ErrorAction SilentlyContinue
            if ($guestLog -and $guestLog.LastWriteTimeUtc -ge $launched) {
                Copy-Item -LiteralPath $guestLog.FullName -Destination (Join-Path $runPath "guest-$name")
            }
        }
        $diagnostics = Get-ChildItem -LiteralPath $guestOutput -File |
            Where-Object { $_.LastWriteTimeUtc -ge $launched }
        if ($diagnostics) {
            $destination = New-Item -ItemType Directory -Path (Join-Path $runPath 'diag')
            foreach ($file in $diagnostics) {
                Copy-Item -LiteralPath $file.FullName -Destination $destination.FullName
            }
        }
    }
    if ($frameReplay -or $drawReplay) {
        $outputs = if ($frameReplay) { 'deko-game-frame.log', 'deko-game-frame.argb' } else { 'nv2a-replay.log', 'nv2a-replay.argb' }
        foreach ($name in $outputs) {
            $output = Get-Item -LiteralPath (Join-Path $appPath $name) -ErrorAction SilentlyContinue
            if ($output -and $output.LastWriteTimeUtc -ge $launched) {
                Copy-Item -LiteralPath $output.FullName -Destination (Join-Path $runPath $name)
            }
        }
    }
    $manifest | ConvertTo-Json | Set-Content -Encoding UTF8 -LiteralPath (Join-Path $runPath 'manifest.json')
}

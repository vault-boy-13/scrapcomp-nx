param([switch]$WithRenderDoc)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Push-Location $root
try {
    $basePython = Join-Path $env:LOCALAPPDATA 'Programs\Python\Python312\python.exe'
    $python = Join-Path $root '.venv\Scripts\python.exe'
    if (-not (Test-Path -LiteralPath $python)) {
        & rtk proxy $basePython -m venv (Join-Path $root '.venv')
        if ($LASTEXITCODE) { throw 'Python venv creation failed' }
    }
    & rtk proxy $python -m pip install --disable-pip-version-check -r config/python-requirements.lock.txt
    if ($LASTEXITCODE) { throw 'Python dependency installation failed' }
    & rtk proxy $python tools/workspace.py prepare
    if ($LASTEXITCODE) { throw 'Source preparation failed' }
    if ($WithRenderDoc) {
        & rtk proxy $python tools/fetch_renderdoc.py
        if ($LASTEXITCODE) { throw 'RenderDoc download failed' }
    }
    & rtk proxy $python tools/workspace.py doctor
    if ($LASTEXITCODE) { throw 'Workspace doctor failed' }
}
finally { Pop-Location }

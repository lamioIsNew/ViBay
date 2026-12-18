param(
    [Parameter(Mandatory = $true)]
    [string]$RunnerRoot
)

$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent $PSScriptRoot
$bin = Join-Path $RunnerRoot "bin"
if (-not (Test-Path $bin)) {
    throw "Runner bin directory not found: $bin"
}

# New VISE (0.8.0+) installs beside the runner exe (bin\scripts, bin\plugins).
# Older larp frontier bundles used bin\vise\scripts. Support both.
$vise = $bin
if (-not (Test-Path (Join-Path $bin "scripts\lib"))) {
    $legacy = Join-Path $bin "vise"
    if (Test-Path (Join-Path $legacy "scripts")) {
        $vise = $legacy
    }
}
$scripts = Join-Path $vise "scripts"
$plugins = Join-Path $vise "plugins"
if (-not (Test-Path (Join-Path $scripts "lib"))) {
    throw "VISE scripts directory not found under $vise. Install VISE 0.8.0+ into the runner first."
}

New-Item -ItemType Directory -Force -Path (Join-Path $scripts "lib"), (Join-Path $scripts "vibay"), (Join-Path $scripts "vibay\shots") | Out-Null

# Pure VISE Luau mod: no custom .asi plugin and no external executable.
if (Test-Path $plugins) {
    Remove-Item (Join-Path $plugins "morefun.asi") -Force -ErrorAction SilentlyContinue
}
$oldVibay = Join-Path $vise "viBay"
if (Test-Path (Join-Path $oldVibay "viBay.exe")) {
    Remove-Item $oldVibay -Recurse -Force
}

Copy-Item (Join-Path $repo "scripts\morefun.luau") (Join-Path $scripts "morefun.luau") -Force
Copy-Item (Join-Path $repo "scripts\lib\mf_*.luau") (Join-Path $scripts "lib") -Force
Copy-Item (Join-Path $repo "viBay\icon.png") (Join-Path $scripts "vibay\icon.png") -Force
Copy-Item (Join-Path $repo "viBay\screenshots\*.png") (Join-Path $scripts "vibay\shots") -Force

Write-Host "MoreFun (VISE 0.8.0 Luau phone app) installed into $vise"
Write-Host "  scripts: $scripts"
Write-Host "  assets : $(Join-Path $scripts 'vibay') (icon + 18 in-game screenshots)"
Write-Host ""
Write-Host "Start the game through the runner (VISE 0.8.0+, enable_overlay = true)."
Write-Host "Open the in-game phone (Up), select the viBay tile, press ENTER/A to open."
Write-Host "Inside viBay: UP/DOWN select, ENTER/A buy, LEFT/RIGHT category, BACKSPACE/B exit."

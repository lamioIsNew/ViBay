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

# VISE 0.8.0+ installs beside the runner exe (bin\scripts, bin\plugins).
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

# Remove rejected prototype artifacts (old overlay plugin / external exe).
if (Test-Path $plugins) {
    Remove-Item (Join-Path $plugins "morefun.asi") -Force -ErrorAction SilentlyContinue
}
$oldVibay = Join-Path $vise "viBay"
if (Test-Path (Join-Path $oldVibay "viBay.exe")) {
    Remove-Item $oldVibay -Recurse -Force
}

# Luau mod files and assets.
Copy-Item (Join-Path $repo "scripts\morefun.luau") (Join-Path $scripts "morefun.luau") -Force
Copy-Item (Join-Path $repo "scripts\lib\mf_*.luau") (Join-Path $scripts "lib") -Force
Copy-Item (Join-Path $repo "viBay\icon.png") (Join-Path $scripts "vibay\icon.png") -Force
Copy-Item (Join-Path $repo "viBay\screenshots\*.png") (Join-Path $scripts "vibay\shots") -Force
if (Test-Path (Join-Path $repo "viBay\ui_catalog.tsv")) {
    Copy-Item (Join-Path $repo "viBay\ui_catalog.tsv") (Join-Path $scripts "vibay\ui_catalog.tsv") -Force
}

# PhoneKit native hotfix plugin (renders the real viBay UI inside the game's phone render target).
$pluginSrc = Join-Path $repo "native\phonekit\phonekit.asi"
if (Test-Path $plugins) {
    if (Test-Path $pluginSrc) {
        Copy-Item $pluginSrc (Join-Path $plugins "phonekit.asi") -Force
    } else {
        Write-Warning "PhoneKit plugin not built: native\phonekit\phonekit.asi not found. Build it with native\phonekit\build.cmd first."
    }
}

Write-Host "viBay (Luau mod + PhoneKit native hotfix) installed into $vise"
Write-Host "  scripts: $scripts"
Write-Host "  assets : $(Join-Path $scripts 'vibay') (icon, 18 in-game screenshots, ui_catalog.tsv)"
Write-Host "  plugin : $(Join-Path $plugins 'phonekit.asi')"
Write-Host ""
Write-Host "Start the game through the runner (VISE 0.8.0+)."
Write-Host "Open the in-game phone, select the viBay tile and open it."
Write-Host "Inside viBay: UP/DOWN move, LEFT/RIGHT switch, ENTER select/buy, BACKSPACE/B back."

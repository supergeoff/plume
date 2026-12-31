# Construit Plume pour Windows (64 bits) et produit un installateur unique :
#   Plume-<version>-windows-x64.msi
param(
    [string]$Version = "",
    [string]$OutDir = "",
    [switch]$SkipBuild
)
$ErrorActionPreference = "Stop"

$Root = Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $Root
$env:BLOOD_TOOLCHAIN_AUTO = "1"

if ([string]::IsNullOrEmpty($Version)) {
    $Version = $env:PLUME_APP_VERSION
}
if ([string]::IsNullOrEmpty($Version)) {
    $Version = "4.0.3"
}
$Version = $Version.TrimStart("v")

if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path $Root "release"
}
if (-not (Test-Path -LiteralPath $OutDir)) {
    New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
}
$OutDir = (Resolve-Path -LiteralPath $OutDir).Path

$appExe = Join-Path $Root "build\plume.exe"
if (-not $SkipBuild) {
    Write-Host "== compilation Blood (release) =="
    $bloodCmd = Get-Command blood.exe -ErrorAction SilentlyContinue
    if ($null -eq $bloodCmd) {
        $bloodCmd = Get-Command blood -ErrorAction SilentlyContinue
    }
    if ($null -eq $bloodCmd) {
        throw "blood introuvable dans PATH"
    }
    $target = Join-Path $Root "build\plume"
    & $bloodCmd.Source build app.main --release -o $target
    if ($LASTEXITCODE -ne 0) {
        throw "Échec de la compilation Blood (code $LASTEXITCODE)"
    }
    if (-not (Test-Path -LiteralPath $appExe)) {
        $fallback = Join-Path $Root "build\plume"
        if (Test-Path -LiteralPath $fallback) {
            Copy-Item -LiteralPath $fallback -Destination $appExe -Force
        }
    }
    if (-not (Test-Path -LiteralPath $appExe)) {
        throw "Plume.exe introuvable après compilation ($appExe)"
    }

    Write-Host "== helper natif Windows =="
    & (Join-Path $PSScriptRoot "build-native-win.ps1") -OutDir (Join-Path $Root "build")
}
if (-not (Test-Path -LiteralPath $appExe)) {
    throw "Plume.exe introuvable ($appExe)"
}
$nativeExe = Join-Path $Root "build\plume-native.exe"
if (-not (Test-Path -LiteralPath $nativeExe)) {
    throw "plume-native.exe introuvable ($nativeExe)"
}

# Dossier de travail hors de $OutDir : seul l'installateur est livré.
$stage = Join-Path $Root "build\windows-stage"
if (Test-Path -LiteralPath $stage) {
    Remove-Item -LiteralPath $stage -Recurse -Force
}
New-Item -ItemType Directory -Path $stage -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $stage "resources\fonts") -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $stage "resources\icones") -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $stage "resources\stack-ui") -Force | Out-Null

Copy-Item -LiteralPath $appExe -Destination (Join-Path $stage "Plume.exe") -Force
Copy-Item -LiteralPath $nativeExe -Destination (Join-Path $stage "plume-native.exe") -Force

foreach ($font in @("Figtree-Regular.ttf", "Figtree-Medium.ttf", "Figtree-SemiBold.ttf", "OFL.txt")) {
    Copy-Item -LiteralPath (Join-Path $Root "design\plume-fonts\$font") `
        -Destination (Join-Path $stage "resources\fonts\$font") -Force
}
Copy-Item -LiteralPath (Join-Path $Root "design\stack-ui\tokens.json") `
    -Destination (Join-Path $stage "resources\stack-ui\tokens.json") -Force
Copy-Item -LiteralPath (Join-Path $Root "VERSION") `
    -Destination (Join-Path $stage "resources\stack-ui\VERSION") -Force
Copy-Item -LiteralPath (Join-Path $Root "assets\essai-deux-voix.flac") `
    -Destination (Join-Path $stage "resources\essai-deux-voix.flac") -Force
foreach ($icon in @("plume-clair.ico", "plume-sombre.ico", "plume-barre-des-menus.svg")) {
    Copy-Item -LiteralPath (Join-Path $Root "icones\$icon") `
        -Destination (Join-Path $stage "resources\icones\$icon") -Force
}

$msi = Join-Path $OutDir "Plume-$Version-windows-x64.msi"
if (Test-Path -LiteralPath $msi) {
    Remove-Item -LiteralPath $msi -Force
}
& (Join-Path $PSScriptRoot "build-msi.ps1") -Version $Version -Stage $stage -Output $msi

Write-Host "== installateur Windows prêt =="
Write-Host "installateur : $msi"

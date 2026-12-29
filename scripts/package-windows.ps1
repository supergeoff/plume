# Construit et empaquette Plume pour Windows (64 bits) dans un dossier portable :
#   Plume-<version>-windows-x64/
#     Plume.exe, plume-native.exe, resources/, install.ps1, uninstall.ps1, LISEZ-MOI.txt
# puis crée Plume-<version>-windows-x64.zip et SHA256SUMS.txt.
param(
    [string]$Version = "",
    [string]$OutDir = "",
    [switch]$SkipBuild
)
$ErrorActionPreference = "Continue"

$Root = Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $Root
$env:BLOOD_TOOLCHAIN_AUTO = "1"

if ([string]::IsNullOrEmpty($Version)) {
    $Version = $env:PLUME_APP_VERSION
}
if ([string]::IsNullOrEmpty($Version)) {
    $Version = "2.0.0"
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

$stageName = "Plume-$Version-windows-x64"
$stage = Join-Path $OutDir $stageName
if (Test-Path -LiteralPath $stage) {
    Remove-Item -LiteralPath $stage -Recurse -Force
}
New-Item -ItemType Directory -Path $stage -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $stage "resources\stack-ui\fonts") -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $stage "resources\icones") -Force | Out-Null

Copy-Item -LiteralPath $appExe -Destination (Join-Path $stage "Plume.exe") -Force
Copy-Item -LiteralPath $nativeExe -Destination (Join-Path $stage "plume-native.exe") -Force

Copy-Item -LiteralPath (Join-Path $Root "design\stack-ui\fonts\Figtree-Variable.ttf") `
    -Destination (Join-Path $stage "resources\stack-ui\fonts\Figtree-Variable.ttf") -Force
Copy-Item -LiteralPath (Join-Path $Root "design\stack-ui\fonts\OFL.txt") `
    -Destination (Join-Path $stage "resources\stack-ui\fonts\OFL.txt") -Force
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

# Scripts et notice d'installation avec la version remplacée.
$templates = Join-Path $Root "packaging\windows"
foreach ($name in @("install.ps1", "uninstall.ps1", "LISEZ-MOI.txt")) {
    $src = Join-Path $templates $name
    $dst = Join-Path $stage $name
    $content = Get-Content -LiteralPath $src -Raw -Encoding UTF8
    $content = $content.Replace("__VERSION__", $Version)
    $utf8Bom = New-Object System.Text.UTF8Encoding($true)
    [System.IO.File]::WriteAllText($dst, $content, $utf8Bom)
}

$zip = Join-Path $OutDir "$stageName.zip"
if (Test-Path -LiteralPath $zip) {
    Remove-Item -LiteralPath $zip -Force
}
Compress-Archive -Path $stage -DestinationPath $zip -CompressionLevel Optimal
if (-not (Test-Path -LiteralPath $zip)) {
    throw "Archive Windows absente après compression ($zip)"
}

$hash = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant()
$sums = Join-Path $OutDir "SHA256SUMS.txt"
"$hash  $(Split-Path -Leaf $zip)" | Set-Content -LiteralPath $sums -Encoding ASCII

Write-Host "== paquet Windows prêt =="
Write-Host "dossier : $stage"
Write-Host "archive : $zip"
Write-Host "somme   : $sums"

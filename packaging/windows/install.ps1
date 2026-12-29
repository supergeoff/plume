# Installation portable de Plume pour l'utilisateur courant (sans droits administrateur).
# Copie l'application dans %LOCALAPPDATA%\Programs\Plume, puis crée les raccourcis
# du menu Démarrer et du bureau.
param(
    [string]$InstallDir = "",
    [switch]$NoLaunch,
    [switch]$NoDesktopShortcut
)
$ErrorActionPreference = "Stop"

$Source = Split-Path -Parent $MyInvocation.MyCommand.Path
if ([string]::IsNullOrEmpty($InstallDir)) {
    $local = $env:LOCALAPPDATA
    if ([string]::IsNullOrEmpty($local)) {
        $local = Join-Path $env:USERPROFILE "AppData\Local"
    }
    $InstallDir = Join-Path $local "Programs\Plume"
}

$srcFull = (Resolve-Path -LiteralPath $Source).Path
if (-not (Test-Path -LiteralPath $InstallDir)) {
    New-Item -ItemType Directory -Path $InstallDir -Force | Out-Null
}
$dstFull = (Resolve-Path -LiteralPath $InstallDir).Path

if ($srcFull -ne $dstFull) {
    Copy-Item -Path (Join-Path $srcFull "*") -Destination $dstFull -Recurse -Force
}

# Retire la marque de fichier téléchargé (SmartScreen) sur les exécutables copiés.
Get-ChildItem -LiteralPath $dstFull -Recurse -File -ErrorAction SilentlyContinue |
    Unblock-File -ErrorAction SilentlyContinue

$exe = Join-Path $dstFull "Plume.exe"
if (-not (Test-Path -LiteralPath $exe)) {
    throw "Plume.exe introuvable dans $dstFull"
}
$icon = Join-Path $dstFull "resources\icones\plume-clair.ico"
if (-not (Test-Path -LiteralPath $icon)) {
    $icon = $exe
}

$shell = New-Object -ComObject WScript.Shell
function New-PlumeShortcut([string]$LinkPath) {
    $parent = Split-Path -Parent $LinkPath
    if (-not (Test-Path -LiteralPath $parent)) {
        New-Item -ItemType Directory -Path $parent -Force | Out-Null
    }
    $sc = $shell.CreateShortcut($LinkPath)
    $sc.TargetPath = $exe
    $sc.WorkingDirectory = $dstFull
    $sc.IconLocation = "$icon,0"
    $sc.Description = "Plume, dictée et réunions"
    $sc.Save()
}

$startMenu = [Environment]::GetFolderPath("Programs")
if (-not [string]::IsNullOrEmpty($startMenu)) {
    New-PlumeShortcut (Join-Path $startMenu "Plume.lnk")
}
if (-not $NoDesktopShortcut) {
    $desktop = [Environment]::GetFolderPath("Desktop")
    if (-not [string]::IsNullOrEmpty($desktop)) {
        New-PlumeShortcut (Join-Path $desktop "Plume.lnk")
    }
}

Write-Host "Plume __VERSION__ installé dans $dstFull"
Write-Host "Raccourcis créés dans le menu Démarrer et sur le bureau."

if (-not $NoLaunch) {
    Start-Process -FilePath $exe -WorkingDirectory $dstFull
}

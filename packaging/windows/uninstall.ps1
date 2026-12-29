# Désinstalle Plume pour l'utilisateur courant : raccourcis, dossier d'installation
# et, sur demande seulement, les données dans %APPDATA%\Plume.
param(
    [string]$InstallDir = "",
    [switch]$RemoveData
)
$ErrorActionPreference = "Stop"

$local = $env:LOCALAPPDATA
if ([string]::IsNullOrEmpty($local)) {
    $local = Join-Path $env:USERPROFILE "AppData\Local"
}
if ([string]::IsNullOrEmpty($InstallDir)) {
    $InstallDir = Join-Path $local "Programs\Plume"
}

$removedLinks = 0
foreach ($folder in @([Environment]::GetFolderPath("Programs"), [Environment]::GetFolderPath("Desktop"))) {
    if (-not [string]::IsNullOrEmpty($folder)) {
        $link = Join-Path $folder "Plume.lnk"
        if (Test-Path -LiteralPath $link) {
            Remove-Item -LiteralPath $link -Force
            $removedLinks++
        }
    }
}

$runKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run"
if (Test-Path -LiteralPath $runKey) {
    Remove-ItemProperty -Path $runKey -Name "Plume" -ErrorAction SilentlyContinue
}

if (Test-Path -LiteralPath $InstallDir) {
    $resolved = (Resolve-Path -LiteralPath $InstallDir).Path
    $selfDir = (Resolve-Path -LiteralPath (Split-Path -Parent $MyInvocation.MyCommand.Path)).Path
    if ($resolved -eq $selfDir) {
        # Le script est dans le dossier à supprimer : planifie la suppression après sa sortie.
        $cmd = "ping -n 2 127.0.0.1 >nul & rmdir /s /q `"$resolved`""
        Start-Process -FilePath "cmd.exe" -ArgumentList @("/c", $cmd) -WindowStyle Hidden
    } else {
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}

if ($RemoveData) {
    $data = Join-Path $env:APPDATA "Plume"
    if (Test-Path -LiteralPath $data) {
        Remove-Item -LiteralPath $data -Recurse -Force
    }
}

Write-Host "Plume désinstallé ($removedLinks raccourci(s) supprimé(s))."
if (-not $RemoveData) {
    Write-Host "Les données ($env:APPDATA\Plume) sont conservées. Relancez avec -RemoveData pour les supprimer."
}

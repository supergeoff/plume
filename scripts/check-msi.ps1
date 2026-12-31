# Installe, met à jour puis désinstalle le vrai MSI. Réservé à la CI : agit sur le compte courant.
param(
    [Parameter(Mandatory = $true)][string]$Msi,
    [Parameter(Mandatory = $true)][string]$Stage
)
$ErrorActionPreference = "Stop"
if ($env:CI -ne "true") { throw "à lancer seulement dans la CI : ce script désinstalle Plume" }

$app = Join-Path $env:LOCALAPPDATA "Programs\Plume"
$links = @("Programs", "Desktop") | ForEach-Object { Join-Path ([Environment]::GetFolderPath($_)) "Plume.lnk" }
$run = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run"
$data = Join-Path $env:APPDATA "Plume\temoin.txt"
$temp = if ($env:RUNNER_TEMP) { $env:RUNNER_TEMP } else { $env:TEMP }

function Check([bool]$Ok, [string]$What) {
    if (-not $Ok) { throw "ECHEC : $What" }
    Write-Host "ok    $What"
}
function Msiexec([string]$Verb, [string]$Target) {
    $log = Join-Path $temp ("msi-" + [guid]::NewGuid().ToString("N") + ".log")
    $p = Start-Process msiexec.exe -ArgumentList @($Verb, "`"$Target`"", "/qn", "/norestart", "/l*v", "`"$log`"") -Wait -PassThru
    if ($p.ExitCode -ne 0) {
        Get-Content -LiteralPath $log -Tail 150 | Write-Host
        throw "ECHEC : msiexec $Verb a rendu $($p.ExitCode)"
    }
}
function Entries {
    @(Get-ItemProperty "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\*" -ErrorAction SilentlyContinue |
        Where-Object { $_.PSObject.Properties["DisplayName"] -and $_.DisplayName -eq "Plume" })
}

$next = Join-Path $temp "plume-suivante.msi"
& (Join-Path $PSScriptRoot "build-msi.ps1") -Version "99.0.0" -Stage $Stage -Output $next

# Ancienne installation portable et données existantes.
New-Item -ItemType Directory -Path $app, (Split-Path -Parent $data) -Force | Out-Null
"ancien" | Set-Content -LiteralPath (Join-Path $app "Plume.exe")
"ancien" | Set-Content -LiteralPath (Join-Path $app "uninstall.ps1")
"garde" | Set-Content -LiteralPath $data

Msiexec "/i" $Msi
$want = (Get-FileHash (Join-Path $Stage "Plume.exe")).Hash
Check ((Get-FileHash (Join-Path $app "Plume.exe")).Hash -eq $want) "l'ancienne installation est remplacée"
Check (-not (Test-Path (Join-Path $app "uninstall.ps1"))) "les anciens scripts sont retirés"
$missing = @(Get-ChildItem $Stage -Recurse -File | Where-Object {
    -not (Test-Path -LiteralPath (Join-Path $app $_.FullName.Substring($Stage.Length).TrimStart("\"))) })
Check ($missing.Count -eq 0) "tous les fichiers sont installés"
Check (@($links | Where-Object { Test-Path $_ }).Count -eq 2) "raccourcis du menu Démarrer et du bureau"
Check ((Entries).Count -eq 1) "Plume figure dans les applications installées"

if (-not (Test-Path $run)) { New-Item -Path $run -Force | Out-Null }
Set-ItemProperty -Path $run -Name "Plume" -Value "essai"
# Le helper attend sur stdin : il tient son fichier ouvert comme le vrai Plume.
$psi = New-Object System.Diagnostics.ProcessStartInfo (Join-Path $app "plume-native.exe")
$psi.UseShellExecute = $false
$psi.RedirectStandardInput = $true
$busy = [System.Diagnostics.Process]::Start($psi)
Start-Sleep -Seconds 1
Check (-not $busy.HasExited) "un composant de Plume tourne avant la mise à jour"
Msiexec "/i" $next
Check ($busy.HasExited) "la mise à jour ferme Plume"
$found = Entries
Check ($found.Count -eq 1 -and $found[0].DisplayVersion -eq "99.0.0") "la nouvelle version remplace l'ancienne"
Check ($null -ne (Get-ItemProperty $run -Name "Plume" -ErrorAction SilentlyContinue)) "le lancement au démarrage survit à la mise à jour"

Msiexec "/x" $next
Check (-not (Test-Path $app)) "le dossier de Plume est supprimé"
Check (@($links | Where-Object { Test-Path $_ }).Count -eq 0) "les raccourcis sont supprimés"
Check ((Entries).Count -eq 0) "Plume a quitté les applications installées"
Check ($null -eq (Get-ItemProperty $run -Name "Plume" -ErrorAction SilentlyContinue)) "le lancement au démarrage est retiré"
Check (Test-Path $data) "les données sont conservées"
Remove-Item -LiteralPath $data -Force
Write-Host "ok: installation, mise à jour et désinstallation du MSI"
exit 0

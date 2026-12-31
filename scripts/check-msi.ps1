# Installe, met à jour puis désinstalle le vrai MSI. Réservé à la CI : agit sur le compte courant.
param(
    [Parameter(Mandatory = $true)][string]$Msi,
    [Parameter(Mandatory = $true)][string]$Stage
)
$Version = if ((Split-Path -Leaf $Msi) -match '^Plume-(\d+\.\d+\.\d+)') { $Matches[1] } else { throw "nom de MSI inattendu" }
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
# Les trois emplacements lus par « Applications installées » de Windows.
$uninstall = @(
    "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall",
    "HKLM:\Software\Microsoft\Windows\CurrentVersion\Uninstall",
    "HKLM:\Software\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall")
function Entries {
    foreach ($root in $uninstall) {
        foreach ($key in @(Get-ChildItem -LiteralPath $root -ErrorAction SilentlyContinue)) {
            if ($key.GetValue("DisplayName") -eq "Plume") {
                [pscustomobject]@{ Key = $key.Name; Version = $key.GetValue("DisplayVersion"); Hidden = $key.GetValue("SystemComponent") }
            }
        }
    }
}
function CheckEntry([string]$Version, [string]$What) {
    $found = @(Entries)
    $found | Format-List | Out-String | Write-Host
    if ($found.Count -ne 1) {
        Get-ChildItem -LiteralPath $temp -Filter "msi-*.log" | Sort-Object LastWriteTime | Select-Object -Last 1 |
            Get-Content | Select-String "ALLUSERS|MSIINSTALLPERUSER|ARP|RegisterProduct|Uninstall" | Out-String | Write-Host
    }
    Check ($found.Count -eq 1 -and $found[0].Version -eq $Version -and $found[0].Hidden -ne 1) $What
}

$next = Join-Path $temp "plume-suivante.msi"
& (Join-Path $PSScriptRoot "build-msi.ps1") -Version "99.0.0" -Stage $Stage -Output $next

# Le paquet ne doit demander aucun droit administrateur : bit 8 du résumé, et pas de ALLUSERS.
$installer = New-Object -ComObject WindowsInstaller.Installer
$flags = $installer.SummaryInformation($Msi).Property(15)
Check (($flags -band 8) -eq 8) "le MSI n'annonce aucun besoin de droits administrateur (résumé : $flags)"
$db = $installer.OpenDatabase($Msi, 0)
$view = $db.OpenView("SELECT ``Value`` FROM ``Property`` WHERE ``Property`` = 'ALLUSERS'")
$view.Execute()
$record = $view.Fetch()
$allUsers = if ($null -eq $record) { "" } else { $record.StringData(1) }
Check ($allUsers -eq "") "le MSI est réservé à l'utilisateur courant (ALLUSERS : '$allUsers')"
$view.Close()
foreach ($o in @($record, $view, $db, $installer)) {
    if ($null -ne $o) { [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($o) }
}

# La CI est administratrice : « runas /trustlevel » retire ces droits, comme sur un poste normal.
function LimitedMsiexec([string]$Verb) {
    $id = [guid]::NewGuid().ToString("N")
    $bat = Join-Path $temp "limite-$id.cmd"
    $done = Join-Path $temp "limite-$id.txt"
    $log = Join-Path $temp "msi-$id.log"
    @("@echo off",
      "whoami /groups | findstr S-1-5-32-544 > `"$done.droits`"",
      "msiexec.exe $Verb `"$Msi`" /qn /norestart /l*v `"$log`"",
      "> `"$done`" echo %ERRORLEVEL%") | Set-Content -LiteralPath $bat -Encoding ascii
    & runas.exe /trustlevel:0x20000 "cmd.exe /c $bat"
    for ($i = 0; $i -lt 90 -and -not (Test-Path -LiteralPath $done); $i++) { Start-Sleep -Seconds 1 }
    if (-not (Test-Path -LiteralPath $done)) { throw "ECHEC : msiexec $Verb sans droits n'a pas fini" }
    Start-Sleep -Milliseconds 300
    Get-Content -LiteralPath "$done.droits" | Write-Host
    $code = (Get-Content -LiteralPath $done -Raw).Trim()
    if ($code -ne "0") {
        Get-Content -LiteralPath $log -Tail 120 -ErrorAction SilentlyContinue | Write-Host
        throw "ECHEC : msiexec $Verb sans droits a rendu $code"
    }
}
# La CI est un Windows Server, qui réserve par défaut les MSI aux administrateurs. Valeur de Windows 10 et 11 :
$policy = "HKLM:\SOFTWARE\Policies\Microsoft\Windows\Installer"
if (-not (Test-Path $policy)) { New-Item -Path $policy -Force | Out-Null }
Set-ItemProperty -Path $policy -Name "DisableMSI" -Value 0 -Type DWord
LimitedMsiexec "/i"
CheckEntry $Version "installation sans droits administrateur"
Check (Test-Path (Join-Path $app "Plume.exe")) "Plume est dans le dossier de l'utilisateur"
LimitedMsiexec "/x"
Check (@(Entries).Count -eq 0 -and -not (Test-Path $app)) "désinstallation sans droits administrateur"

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
CheckEntry $Version "Plume figure dans les applications installées"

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
CheckEntry "99.0.0" "la nouvelle version remplace l'ancienne"
Check ($null -ne (Get-ItemProperty $run -Name "Plume" -ErrorAction SilentlyContinue)) "le lancement au démarrage survit à la mise à jour"

Msiexec "/x" $next
Check (-not (Test-Path $app)) "le dossier de Plume est supprimé"
Check (@($links | Where-Object { Test-Path $_ }).Count -eq 0) "les raccourcis sont supprimés"
Check (@(Entries).Count -eq 0) "Plume a quitté les applications installées"
Check ($null -eq (Get-ItemProperty $run -Name "Plume" -ErrorAction SilentlyContinue)) "le lancement au démarrage est retiré"
Check (Test-Path $data) "les données sont conservées"
Remove-Item -LiteralPath $data -Force
Write-Host "ok: installation, mise à jour et désinstallation du MSI"
exit 0

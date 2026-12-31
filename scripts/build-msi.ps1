# Construit un MSI à partir d'un dossier de fichiers livrés. Installe WiX 5.0.2 dans build\wix s'il manque.
param(
    [Parameter(Mandatory = $true)][string]$Version,
    [Parameter(Mandatory = $true)][string]$Stage,
    [Parameter(Mandatory = $true)][string]$Output
)
$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
$WixVersion = "5.0.2"
$wixDir = Join-Path $Root "build\wix"
$wix = Join-Path $wixDir "wix.exe"
if (-not (Test-Path -LiteralPath $wix)) {
    & dotnet tool install wix --version $WixVersion --tool-path $wixDir
    if ($LASTEXITCODE -ne 0) { throw "installation de WiX impossible" }
}
& $wix extension add -g "WixToolset.Util.wixext/$WixVersion"
if ($LASTEXITCODE -ne 0) { throw "extension WiX introuvable" }

# Windows Installer n'accepte que x.y.z : « 4.0.4-dev » devient 4.0.4.
$numeric = $Version.TrimStart("v") -replace '-.*$', ''
& $wix build (Join-Path $Root "packaging\windows\plume.wxs") -arch x64 -pdbtype none `
    -ext "WixToolset.Util.wixext/$WixVersion" `
    -d "Version=$numeric" -d "Stage=$Stage" -d "Icon=$(Join-Path $Root 'icones\plume-clair.ico')" `
    -o $Output
if ($LASTEXITCODE -ne 0) { throw "construction du MSI impossible" }
if (-not (Test-Path -LiteralPath $Output)) { throw "MSI absent ($Output)" }

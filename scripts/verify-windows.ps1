# Vérifications Blood sous Windows : check, lint, tests et faux serveur.
# Le build release et l'empaquetage sont faits par scripts/package-windows.ps1.
$ErrorActionPreference = "Continue"

$Root = Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $Root
$env:BLOOD_TOOLCHAIN_AUTO = "1"

function Invoke-Step {
    param(
        [string]$Label,
        [scriptblock]$Block
    )
    Write-Host "== $Label =="
    & $Block
    if ($LASTEXITCODE -ne 0) {
        throw "$Label : code de sortie $LASTEXITCODE"
    }
}

Invoke-Step "blood check" { blood check --all-errors }
Invoke-Step "blood lint" { blood lint }

Write-Host "== blood test =="
$testLog = Join-Path $env:TEMP ("plume-test-" + [guid]::NewGuid().ToString("N") + ".txt")
& blood test --skip-tag verify 2>&1 | Tee-Object -FilePath $testLog
$testCode = $LASTEXITCODE
$testText = Get-Content -LiteralPath $testLog -Raw
Remove-Item -LiteralPath $testLog -Force -ErrorAction SilentlyContinue
if ($testCode -ne 0) {
    throw "blood test : code de sortie $testCode"
}
if ($testText -notmatch "passed=[1-9][0-9]*") {
    throw "ECHEC : aucun test exécuté"
}
if ($testText -match "failed=[1-9]|skipped=[1-9]|refused=[1-9]") {
    throw "ECHEC : des tests ont échoué, été ignorés ou refusés"
}

Write-Host "== faux serveur =="
python tools/test_fake_server.py
if ($LASTEXITCODE -ne 0) {
    throw "faux serveur : code de sortie $LASTEXITCODE"
}

Write-Host "== vérifications Windows terminées =="

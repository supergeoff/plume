# Compile le helper natif Windows de Plume (native/win/*.c) vers build\plume-native.exe.
# Prérequis : clang (LLVM >= 16), lld-link ou link.exe et le SDK Windows (environnement MSVC).
param(
    [string]$OutDir = "",
    [string]$Clang = ""
)
$ErrorActionPreference = "Continue"

$Root = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path $Root "build"
}
if (-not (Test-Path -LiteralPath $OutDir)) {
    New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
}

if ([string]::IsNullOrEmpty($Clang)) {
    $cmd = Get-Command clang.exe -ErrorAction SilentlyContinue
    if ($null -eq $cmd) {
        $cmd = Get-Command clang -ErrorAction SilentlyContinue
    }
    if ($null -eq $cmd) {
        $candidates = @(
            "C:\Program Files\LLVM\bin\clang.exe",
            "C:\Program Files (x86)\LLVM\bin\clang.exe"
        )
        foreach ($c in $candidates) {
            if (Test-Path -LiteralPath $c) {
                $Clang = $c
                break
            }
        }
    } else {
        $Clang = $cmd.Source
    }
}
if ([string]::IsNullOrEmpty($Clang)) {
    throw "clang introuvable : installez LLVM ou passez -Clang chemin\clang.exe"
}

$srcDir = Join-Path $Root "native\win"
$sources = @(Get-ChildItem -LiteralPath $srcDir -Filter "*.c" | Sort-Object Name | ForEach-Object { $_.FullName })
if ($sources.Count -eq 0) {
    throw "Aucune source dans $srcDir"
}
$out = Join-Path $OutDir "plume-native.exe"
if (Test-Path -LiteralPath $out) {
    Remove-Item -LiteralPath $out -Force
}

$libs = @(
    "user32", "gdi32", "shell32", "ole32", "oleaut32", "uuid", "advapi32",
    "winhttp", "winmm", "mmdevapi", "powrprof", "mfplat", "mfreadwrite", "mfuuid", "propsys", "shlwapi"
)
$clangArgs = @(
    "--target=x86_64-pc-windows-msvc",
    "-std=c17", "-O2", "-Wall", "-Wextra", "-Wno-unused-parameter",
    "-DWIN32_LEAN_AND_MEAN", "-DNOMINMAX", "-DUNICODE", "-D_UNICODE",
    "-o", $out
)
$clangArgs += $sources
# Sous-système graphique sans fenêtre de console : le helper communique par pipes stdin/stdout.
$clangArgs += @("-Wl,/SUBSYSTEM:WINDOWS", "-Wl,/ENTRY:mainCRTStartup")
foreach ($lib in $libs) {
    $clangArgs += "-l$lib"
}

& $Clang @clangArgs
if ($LASTEXITCODE -ne 0) {
    throw "Échec de la compilation du helper natif Windows (code $LASTEXITCODE)"
}
if (-not (Test-Path -LiteralPath $out)) {
    throw "plume-native.exe absent après compilation"
}
Write-Host "built $out"

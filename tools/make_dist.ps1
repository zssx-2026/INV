# Assemble the distributable payload in dist\ from build outputs.
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File tools\make_dist.ps1 [-Clean]
param([switch]$Clean)
$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
Set-Location $Root
$Dist = Join-Path $Root "dist"
if ($Clean -and (Test-Path $Dist)) { Remove-Item $Dist -Recurse -Force }
New-Item -ItemType Directory -Force -Path $Dist | Out-Null

$Version = (Get-Content (Join-Path $Root "VERSION") -Raw).Trim()
$Payload = @(
  @{ Src = "shell\target\release\inv.exe";        Dst = "vanade.exe" },
  @{ Src = "shell\target\release\inv.exe";        Dst = "update.exe" },
  @{ Src = "shell\target\release\inv.exe";        Dst = "vanade.dll" },
  @{ Src = "build\cmake\vanadium.dll";              Dst = "core\vanadium.dll" },
  @{ Src = "java\out\vanadium-report.jar";         Dst = "java\vanadium-report.jar" }
)
# Rebuild the tree payloads from scratch: Copy-Item -Recurse into an existing
# directory nests the source inside it (java\runtime\runtime), so clear the
# whole java/docs trees BEFORE any file copy (otherwise the jar copied by the
# payload loop above gets wiped by this cleanup).
foreach ($dir in @("java", "docs")) {
  $dst = Join-Path $Dist $dir
  if (Test-Path $dst) { Remove-Item -Recurse -Force $dst }
}
$fail = 0
foreach ($p in $Payload) {
  $src = Join-Path $Root $p.Src
  if (-not (Test-Path $src)) { Write-Output ("MISSING " + $p.Src); $fail++; continue }
  $dst = Join-Path $Dist $p.Dst
  New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dst) | Out-Null
  Copy-Item -Force $src $dst
}
if (Test-Path (Join-Path $Root "java\runtime")) {
  Copy-Item -Recurse -Force (Join-Path $Root "java\runtime") (Join-Path $Dist "java\runtime")
} else { Write-Output "MISSING java\runtime"; $fail++ }
if (Test-Path (Join-Path $Root "docs")) {
  Copy-Item -Recurse -Force (Join-Path $Root "docs") (Join-Path $Dist "docs")
} else { Write-Output "MISSING docs"; $fail++ }
# inv serve 页面样式覆盖（web\pages\style.css）与示例数据目录
foreach ($sub in @("web\pages", "data")) {
  $srcSub = Join-Path $Root $sub
  if (Test-Path $srcSub) {
    $dstSub = Join-Path $Dist $sub
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dstSub) | Out-Null
    Copy-Item -Recurse -Force $srcSub (Split-Path -Parent $dstSub)
  }
}
# MinGW runtime DLL: vanadium.dll imports libwinpthread-1.dll. Windows only
# resolves a DLL's own imports from the loader search path, NOT from the
# importing DLL's directory, so this file must sit next to vanade.exe (or in a
# directory on PATH). Without it every install dies with
# "[error] Vanadium kernel not found." because LoadLibraryW returns 126.
$cxx = $env:VD_CXX
if (-not $cxx) {
  $cache = Join-Path $Root "build\cmake\CMakeCache.txt"
  if (Test-Path $cache) {
    $line = Select-String -LiteralPath $cache -Pattern '^CMAKE_CXX_COMPILER:FILEPATH=' | Select-Object -First 1
    if ($line) { $cxx = ($line.Line -split '=', 2)[1] }
  }
}
$pthread = Join-Path $Dist "libwinpthread-1.dll"
if ($cxx -and (Test-Path $cxx)) {
  $cand = Join-Path (Split-Path -Parent $cxx) "libwinpthread-1.dll"
  if (Test-Path $cand) { Copy-Item -Force $cand $pthread }
}
if (-not (Test-Path $pthread)) { Write-Output "MISSING libwinpthread-1.dll"; $fail++ }
else { Write-Output ("RUNTIME libwinpthread-1.dll " + (Get-Item $pthread).Length + " " + (Get-FileHash -Algorithm SHA256 $pthread).Hash.ToLower()) }

Set-Content -Path (Join-Path $Dist "VERSION") -Value $Version -NoNewline

# Product icon (referenced by installer Icon/UniconIcon).
Copy-Item -Force (Join-Path $Root "shell\assets\inv.ico") (Join-Path $Dist "inv.ico")

Write-Output ("DIST_VERSION=" + $Version)

# Completeness gate: the payload must contain the jar AND the runtime, or the
# portable build silently loses the Java sidecar.
$required = @("inv.exe", "vanadium.dll", "VERSION", "inv.ico", "libwinpthread-1.dll", "java\vanadium-report.jar", "java\runtime\bin\java.exe")
foreach ($rel in $required) {
  if (-not (Test-Path (Join-Path $Dist $rel))) { Write-Output ("MISSING dist\" + $rel); $fail++ }
}
$dll = Join-Path $Dist "vanadium.dll"
if (Test-Path $dll) {
  Write-Output ("DLL vanadium.dll " + (Get-Item $dll).Length + " " + (Get-FileHash -Algorithm SHA256 $dll).Hash.ToLower())
}

# Portable archive: everything needed to run inv from a folder (no installer).
$Zip = Join-Path $Dist "inv-win64.zip"
if (Test-Path $Zip) { Remove-Item -Force $Zip }
$Staging = Join-Path $env:TEMP ("inv-zip-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force -Path $Staging | Out-Null
foreach ($item in @("vanade.exe", "vanade.dll", "update.exe", "libwinpthread-1.dll", "core\vanadium.dll", "VERSION")) {
  $dstItem = Join-Path $Staging $item
  New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dstItem) | Out-Null
  Copy-Item -Force (Join-Path $Dist $item) $dstItem
}
foreach ($dir in @("java", "docs", "web\pages", "data")) {
  if (Test-Path (Join-Path $Dist $dir)) {
    Copy-Item -Recurse -Force (Join-Path $Dist $dir) (Join-Path $Staging $dir)
  }
}
Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::CreateFromDirectory($Staging, $Zip, [System.IO.Compression.CompressionLevel]::Optimal, $false)
Remove-Item -Recurse -Force $Staging
$zipHash = (Get-FileHash -Algorithm SHA256 $Zip).Hash.ToLower()
$zipSize = (Get-Item $Zip).Length
Write-Output ("ZIP inv-win64.zip " + $zipSize + " " + $zipHash)

Get-ChildItem $Dist -Recurse -File | Where-Object { $_.Name -notlike "*.dll" -or $true } |
  Sort-Object FullName | ForEach-Object {
    $rel = $_.FullName.Substring($Dist.Length + 1)
    $h = (Get-FileHash -Algorithm SHA256 $_.FullName).Hash.ToLower()
    Write-Output ("PAYLOAD " + $rel + " " + $_.Length + " " + $h)
  }
if ($fail -gt 0) { Write-Output ("DIST_RESULT=FAIL missing=" + $fail); exit 4 }
Write-Output "DIST_RESULT=PASS"

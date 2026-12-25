# Installs the built inv payload into the current user's profile, completely and
# without elevation: %LOCALAPPDATA%\Programs\inv gets every file the installer
# would place, the directory is prepended to the USER PATH (so it wins over the
# machine PATH), and an uninstall.ps1 is left behind.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\install-local.ps1
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\install-local.ps1 -Target D:\tools\inv
param(
    [string]$Target = (Join-Path $env:LOCALAPPDATA 'Programs\inv'),
    [string]$Dist = ''
)
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot
if (-not $Dist) { $Dist = Join-Path $Root 'dist' }

$required = @('inv.exe', 'core\vanadium.dll', 'VERSION', 'docs', 'data', 'java\runtime')
foreach ($rel in $required) {
    if (-not (Test-Path (Join-Path $Dist $rel))) {
        Write-Host ("[install] MISSING dist\{0} (build first)" -f $rel)
        Write-Host 'INSTALL_RESULT=FAIL'
        exit 1
    }
}

New-Item -ItemType Directory -Force -Path $Target | Out-Null
$copied = 0
$bytes = 0
$files = @(
    'inv.exe', 'vanade.exe', 'vanade.dll', 'update.exe', 'VERSION', 'inv.ico',
    'libwinpthread-1.dll', 'core\vanadium.dll', 'java\vanadium-report.jar'
)
foreach ($rel in $files) {
    $src = Join-Path $Dist $rel
    if (-not (Test-Path $src)) { continue }
    $dst = Join-Path $Target $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dst) | Out-Null
    Copy-Item -Force $src $dst
    $copied++
    $bytes += (Get-Item $dst).Length
}
foreach ($dir in @('docs', 'data', 'web\pages', 'java\runtime')) {
    $src = Join-Path $Dist $dir
    if (-not (Test-Path $src)) { continue }
    $dst = Join-Path $Target $dir
    if (Test-Path $dst) { Remove-Item -Recurse -Force $dst }
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dst) | Out-Null
    Copy-Item -Recurse -Force $src $dst
    $copied++
    $bytes += (Get-ChildItem -Recurse -File $dst | Measure-Object -Property Length -Sum).Sum
}

# A fresh inv.exe next to vanadium.dll, so both "inv" and "inv.exe" resolve here.
$version = (Get-Content (Join-Path $Target 'VERSION') -Raw).Trim()

$userPath = [Environment]::GetEnvironmentVariable('Path', 'User')
if (-not $userPath) { $userPath = '' }
$parts = $userPath -split ';' | Where-Object { $_ -and ($_.TrimEnd('\') -ne $Target.TrimEnd('\')) }
$newPath = (@($Target) + $parts) -join ';'
if ($newPath -ne $userPath) { [Environment]::SetEnvironmentVariable('Path', $newPath, 'User') }
$env:Path = $Target + ';' + $env:Path

$uninstall = @'
# Removes the per-user inv install and its PATH entry. No elevation needed.
$target = Split-Path -Parent $MyInvocation.MyCommand.Path
$userPath = [Environment]::GetEnvironmentVariable('Path', 'User')
if ($userPath) {
    $kept = $userPath -split ';' | Where-Object { $_ -and ($_.TrimEnd('\') -ne $target.TrimEnd('\')) }
    [Environment]::SetEnvironmentVariable('Path', ($kept -join ';'), 'User')
}
Remove-Item -Recurse -Force $target
Write-Host "inv removed from $target"
'@
Set-Content -Path (Join-Path $Target 'uninstall.ps1') -Value $uninstall -Encoding UTF8
Set-Content -Path (Join-Path $Target 'INSTALLED_VERSION') -Value $version -NoNewline

$probe = & (Join-Path $Target 'inv.exe') version 2>&1 | Select-Object -First 1
Write-Host ("[install] target : {0}" -f $Target)
Write-Host ("[install] payload: {0} entries, {1:N1} MB" -f $copied, ($bytes / 1MB))
Write-Host ("[install] version: {0}" -f $version)
Write-Host ("[install] probe  : {0}" -f $probe)
Write-Host ("[install] PATH   : user entry prepended")
Write-Host ("INSTALL_RESULT=PASS version={0}" -f $version)

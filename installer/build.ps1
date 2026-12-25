#requires -Version 5.1
<#
  Builds dist\inv-setup-<version>.exe from the payload in -SrcDir with NSIS 3.12.
  Pure CLI, no GUI, no popups.

  Usage:
    powershell -NoProfile -ExecutionPolicy Bypass -File installer\build.ps1
    powershell -NoProfile -ExecutionPolicy Bypass -File installer\build.ps1 -DryRun
    powershell -NoProfile -ExecutionPolicy Bypass -File installer\build.ps1 -SrcDir D:\build\payload -OutDir D:\build\out
#>
[CmdletBinding()]
param(
  [string]$Version,
  [string]$SrcDir,
  [string]$OutDir,
  [string]$Makensis,
  [switch]$DryRun,
  [string]$LogDir
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $SrcDir) { $SrcDir = Join-Path $root 'dist' }
if (-not $OutDir) {
  if ($DryRun) {
    # never leave a payload-less artifact in dist: dry runs go to a scratch directory
    $OutDir = Join-Path $env:TEMP ('inv-dryrun-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
  } else {
    $OutDir = $SrcDir
  }
}
if (-not $LogDir) { $LogDir = Join-Path $root 'reports' }
$nsi = Join-Path $PSScriptRoot 'inv.nsi'

function Write-Log([string]$level, [string]$msg) {
  $line = '[' + (Get-Date -Format 'HH:mm:ss') + '] [' + $level + '] ' + $msg
  Write-Host $line
  Add-Content -LiteralPath $script:logFile -Value $line -Encoding UTF8
}

New-Item -ItemType Directory -Path $LogDir -Force | Out-Null
$script:logFile = Join-Path $LogDir ('build-installer-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '.log')
Write-Log INFO ('repo      : ' + $root)
Write-Log INFO ('payload   : ' + $SrcDir)
Write-Log INFO ('output    : ' + $OutDir)
Write-Log INFO ('script    : ' + $nsi)

if (-not (Test-Path -LiteralPath $nsi)) { Write-Log FAIL ('missing script ' + $nsi); Write-Host 'BUILD_RESULT=FAIL'; exit 2 }

if (-not $Version) {
  $vf = Join-Path $root 'VERSION'
  if (Test-Path -LiteralPath $vf) {
    $Version = (Get-Content -LiteralPath $vf -TotalCount 1).Trim()
  }
}
if (-not $Version) { $Version = '0.1.0' }
if ($Version -notmatch '^\d+\.\d+\.\d+(-[A-Za-z0-9.]+)?$') {
    Write-Log FAIL ('version must be MAJOR.MINOR.PATCH[-suffix], got "' + $Version + '"')
  Write-Host 'BUILD_RESULT=FAIL'
  exit 2
}
Write-Log INFO ('version   : ' + $Version)

# The payload carries its own VERSION file; keep it in step with this build so an
# installed copy reports the release it came from, not the template default.
$distVersion = Join-Path $SrcDir 'VERSION'
if (Test-Path -LiteralPath $distVersion) {
  Set-Content -LiteralPath $distVersion -Value $Version -NoNewline
}

if (-not $Makensis) {
  $candidates = @(
    'C:\Program Files (x86)\NSIS\makensis.exe',
    'C:\Program Files\NSIS\makensis.exe'
  )
  foreach ($c in $candidates) { if (Test-Path -LiteralPath $c) { $Makensis = $c; break } }
}
if (-not $Makensis -or -not (Test-Path -LiteralPath $Makensis)) {
  Write-Log FAIL 'makensis.exe not found; pass -Makensis <path>'
  Write-Host 'BUILD_RESULT=FAIL'
  exit 2
}
Write-Log INFO ('makensis  : ' + $Makensis)

if (-not $DryRun) {
  # The data payload is a copy of the repository data directory. Recreate it when a
# clean workspace left it missing or empty, so a fresh checkout can be packaged.
$repoData = Join-Path $root 'data'
$distData = Join-Path $SrcDir 'data'
$dataFiles = @()
if (Test-Path -LiteralPath $distData) { $dataFiles = @(Get-ChildItem -LiteralPath $distData -Force -ErrorAction SilentlyContinue) }
if ($dataFiles.Count -eq 0 -and (Test-Path -LiteralPath $repoData)) {
  Copy-Item -LiteralPath $repoData -Destination $distData -Recurse -Force
  Write-Log INFO 'seeded payload data from the repository data directory'
}

$payload = @(
    @{ Path = (Join-Path $SrcDir 'inv.exe');                   Kind = 'file' },
    @{ Path = (Join-Path $SrcDir 'vanadium.dll');              Kind = 'file' },
    @{ Path = (Join-Path $SrcDir 'java\vanadium-report.jar');  Kind = 'file' },
    @{ Path = (Join-Path $SrcDir 'java\runtime');              Kind = 'dir'  },
    @{ Path = (Join-Path $SrcDir 'docs');                      Kind = 'dir'  }
  )
  $missing = @()
  foreach ($item in $payload) {
    if ($item.Kind -eq 'file') {
      if (-not (Test-Path -LiteralPath $item.Path -PathType Leaf)) { $missing += $item.Path }
    } else {
      if (-not (Test-Path -LiteralPath $item.Path -PathType Container)) { $missing += ($item.Path + '\') }
    }
  }
  if ($missing.Count -gt 0) {
    foreach ($m in $missing) { Write-Log FAIL ('missing payload ' + $m) }
    Write-Log INFO 'build the application first; no artifact was produced'
    Write-Host 'BUILD_RESULT=FAIL'
    exit 4
  }
  Write-Log INFO 'payload complete'
}
# ---- payload hash manifest (post-install verification) ----
# Writes installer payload_verify.nsh: one PVF call per payload file,
# re-hashed by inv.nsi with certutil after the copy; any mismatch fails
# the install with exit 5. DRYRUN builds skip it (payload artifact).
if (-not $DryRun) {
  $q = [string][char]34
  # Mirror installer/inv.nsi exactly: only files that BundleFile/BundleTree
  # actually install. inv.exe is created at install time (a copy of vanade.exe)
  # and uninstall.exe is generated, so neither is a payload entry; root
  # vanadium.dll is never installed (the kernel lives at core\vanadium.dll).
  $payloadFiles = @(
    "vanade.exe",
    "vanade.dll",
    "update.exe",
    "VERSION",
    "libwinpthread-1.dll",
    "java\vanadium-report.jar"
  )
  $subs = @("java\runtime", "docs", "web\pages", "data", "core")
  foreach ($sub in $subs) {
    $base = Join-Path $SrcDir $sub
    if (-not (Test-Path -LiteralPath $base -PathType Container)) { continue }
    $want = $sub + [string][char]92
    foreach ($x in @(Get-ChildItem -LiteralPath $base -Recurse -File)) {
      $payloadFiles += ($want + $x.FullName.Substring($base.Length + 1))
    }
  }
  $calls = @(
    "; Generated by build.ps1: one PVF call per payload file.",
    "; Each path is re-hashed by inv.nsi with certutil after the copy."
  )
  $idx = 0
  foreach ($rel in $payloadFiles) {
    $h = (Get-FileHash -LiteralPath (Join-Path $SrcDir $rel) -Algorithm SHA256).Hash.ToLowerInvariant()
    $id = "PF" + $idx
    $idx++
    $calls += ("!insertmacro PVF " + $id + " " + $q + $rel + $q + " " + $q + $h + $q)
  }
  $callsPath = Join-Path $PSScriptRoot "payload_verify.nsh"
  [System.IO.File]::WriteAllLines($callsPath, $calls, (New-Object System.Text.UTF8Encoding($false)))
  Write-Log INFO ("payload manifest: " + $payloadFiles.Count + " files -> " + $callsPath)
}

$q = [string][char]34
$switches = "/V2 /DINV_FORCE_CURRENT_USER"
if ($DryRun) { $switches += " /DDRYRUN" }
# Each path gets its own quote pair: the argument line is passed verbatim, and
# an unquoted spaced path splits into extra arguments (makensis then reports
# Can not open script "File"). The output macro is /DOVERRIDE_OUT_DIR.
$argLine = $switches + " /DAPP_VERSION=" + $Version + " /DSRC_DIR=" + $q + $SrcDir + $q + " /DOVERRIDE_OUT_DIR=" + $q + $OutDir + $q + " " + $q + $nsi + $q
$setupName = "inv-setup-" + $Version + ".exe"
$expected = Join-Path $OutDir $setupName

Write-Log INFO ("makensis " + $argLine)
$mkLog = Join-Path $LogDir ("makensis-" + (Get-Date -Format "yyyyMMdd-HHmmss") + ".log")
$proc = Start-Process -FilePath $Makensis -ArgumentList $argLine -PassThru -Wait -NoNewWindow -RedirectStandardOutput $mkLog
$code = $proc.ExitCode
Write-Log INFO ("makensis exit=" + $code)
if ($code -ne 0) {
  Write-Log FAIL "makensis failed; tail of compiler output:"
  Get-Content -LiteralPath $mkLog -Tail 25 | ForEach-Object { Write-Log FAIL ("  " + $_) }
  Write-Host "BUILD_RESULT=FAIL"
  exit 1
}

if (-not (Test-Path -LiteralPath $expected)) {
  Write-Log FAIL ("expected artifact not produced: " + $expected)
  Write-Host "BUILD_RESULT=FAIL"
  exit 1
}

$fi = Get-Item -LiteralPath $expected
$sha = (Get-FileHash -LiteralPath $expected -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Log INFO ("artifact  : " + $fi.FullName)
Write-Log INFO ("size      : " + $fi.Length + " bytes")
Write-Log INFO ("sha256    : " + $sha)
Write-Log INFO ("compiler  : " + $mkLog)
Write-Host ("BUILD_RESULT=PASS version=" + $Version + " size=" + $fi.Length + " sha256=" + $sha)
exit 0

# Pushes the current HEAD to every remote with retries, using tokens that live
# in the environment — never a login prompt:
#
#   %gittoken_zssx-2026_1%               GitHub token for zssx-2026/INV + Vanadium
#   %gittoken-infinity-studio-craft_1%   GitHub token for infinity-studio-craft repos
#   %gitee_zssx-1%                       Gitee token for zssx2026/Vanadium
#
# A token is read from the process environment first and from the user's
# registry (HKCU\Environment) when the process copy is stale or empty, which is
# what happens after a variable is set in another session.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\push-all.ps1
param(
    [int]$Attempts = 5,
    [int]$DelaySeconds = 15
)
$ErrorActionPreference = 'Continue'
$Root = Split-Path -Parent $PSScriptRoot
Push-Location $Root
try {
    function Get-EnvToken([string]$Name) {
        $value = [Environment]::GetEnvironmentVariable($Name)
        if (-not $value) {
            try {
                $entry = (Get-ItemProperty 'HKCU:\Environment' -ErrorAction SilentlyContinue).$Name
                if ($entry) { $value = [string]$entry }
            } catch { }
        }
        return $value
    }

    $zssx = Get-EnvToken 'gittoken_zssx-2026_1'
    $infinity = Get-EnvToken 'gittoken-infinity-studio-craft_1'
    $gitee = Get-EnvToken 'gitee_zssx-1'
    foreach ($pair in @(@('gittoken_zssx-2026_1', $zssx), @('gittoken-infinity-studio-craft_1', $infinity), @('gitee_zssx-1', $gitee))) {
        if ($pair[1]) { Write-Host ("[push] token {0}: {1} chars" -f $pair[0], $pair[1].Length) }
        else { Write-Host ("[push] token {0}: not set (skipped)" -f $pair[0]) }
    }

    $failures = 0
    $targets = @()
    if ($zssx) {
        $targets += @{ Name = 'INV'; Url = "https://x-access-token:$zssx@github.com/zssx-2026/INV.git" }
        $targets += @{ Name = 'Vanadium'; Url = "https://x-access-token:$zssx@github.com/zssx-2026/Vanadium.git" }
    }
    if ($gitee) {
        $targets += @{ Name = 'Gitee'; Url = "https://zssx2026:$gitee@gitee.com/zssx2026/Vanadium.git" }
    }

    foreach ($t in $targets) {
        $ok = $false
        for ($i = 1; $i -le $Attempts; $i++) {
            $out = & git push $t.Url 'HEAD:main' 2>&1 | Out-String
            $rc = $LASTEXITCODE
            $shown = ($out -replace [regex]::Escape($zssx), '***' -replace [regex]::Escape($infinity), '***' -replace [regex]::Escape($gitee), '***').Trim()
            $last = ($shown -split "`n" | Where-Object { $_.Trim() } | Select-Object -Last 1)
            Write-Host ("[push] {0} try {1} (exit {2}): {3}" -f $t.Name, $i, $rc, $last)
            if ($rc -eq 0) { $ok = $true; break }
            Start-Sleep -Seconds $DelaySeconds
        }
        if (-not $ok) { $failures++ }
    }
    if ($failures -gt 0) {
        Write-Host ("PUSH_RESULT=FAIL failures={0}" -f $failures)
        exit 1
    }
    Write-Host 'PUSH_RESULT=PASS'
} finally {
    Pop-Location
}

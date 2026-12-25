# Pushes the current HEAD to every remote with retries, using the tokens that
# already live in the environment (never prompting for a login):
#
#   $env:gittoken_zssx-2026_1  - GitHub token for zssx-2026/INV + Vanadium
#   $env:gitee_zssx-1          - Gitee token for zssx2026/Vanadium
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\push-all.ps1
#
# A missing token is reported once and that remote is skipped: nothing here
# opens a credential dialog or asks the person for anything.
param(
    [int]$Attempts = 5,
    [int]$DelaySeconds = 15
)
$ErrorActionPreference = 'Continue'
$Root = Split-Path -Parent $PSScriptRoot
Push-Location $Root
try {
    $gh = [Environment]::GetEnvironmentVariable('gittoken_zssx-2026_1')
    $gitee = [Environment]::GetEnvironmentVariable('gitee_zssx-1')
    if (-not $gh) { Write-Host '[push] gittoken_zssx-2026_1 is not set; skipping GitHub' }
    if (-not $gitee) { Write-Host '[push] gitee_zssx-1 is not set; skipping Gitee' }

    $failures = 0
    $targets = @()
    if ($gh) {
        $targets += @{ Name = 'INV'; Url = "https://x-access-token:$gh@github.com/zssx-2026/INV.git" }
        $targets += @{ Name = 'Vanadium'; Url = "https://x-access-token:$gh@github.com/zssx-2026/Vanadium.git" }
    }
    if ($gitee) {
        $targets += @{ Name = 'Gitee'; Url = "https://zssx2026:$gitee@gitee.com/zssx2026/Vanadium.git" }
    }

    foreach ($t in $targets) {
        $ok = $false
        for ($i = 1; $i -le $Attempts; $i++) {
            $out = & git push $t.Url 'HEAD:main' 2>&1 | Out-String
            $rc = $LASTEXITCODE
            $shown = ($out -replace [regex]::Escape($gh), '***' -replace [regex]::Escape($gitee), '***').Trim()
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

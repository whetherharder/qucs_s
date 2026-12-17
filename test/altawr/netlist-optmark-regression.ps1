# netlist-optmark-regression.ps1 - the regression of the AltAWR Opt-marking
# netlist defect: the standard Qucs-S netlister (`qucs-s -n`) must never
# write the fork-native "Opt"/"OptL"/"OptD" marking properties into a
# qucsator netlist, and qucsator must simulate the fixtures' netlists.
#
#   defect (before the fix): L:L1 _net0 _net1 L="15.53 nH" I="" Opt="#8n 15.53n 30n"
#           -> qucsator: "syntax error, unrecognized character: `#'"
#
# Usage (console; no GUI is started - qucs-s runs its headless -n mode):
#   powershell -File netlist-optmark-regression.ps1 -QucsS <build>\qucs-s.exe `
#       [-Qucsator qucsator_rf.exe] [-OutDir <evidence dir>]
# Fixtures are taken from the directory of this script (test/altawr).
# Exit code 0 = every fixture passed; the evidence (netlists, datasets,
# logs, exit codes) lands in -OutDir (default: a temporary directory).
param(
    [Parameter(Mandatory=$true)][string]$QucsS,
    [string]$Qucsator = 'C:\Program Files\Qucs-S AltAWR\bin\qucsator_rf.exe',
    [string]$OutDir = (Join-Path ([IO.Path]::GetTempPath()) ('altawr-netlist-regression-' + [Guid]::NewGuid().ToString('N').Substring(0, 8))),
    [string[]]$Fixtures = @('lpf_runopt.sch', 'msub_mlin_lopt.sch', 'coax_lopt.sch', 'coax_qwt_opt.sch', 'lpf_lumped_ideal.sch')
)
$ErrorActionPreference = 'Continue'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$report = @()
$failures = 0

function Run-Hidden([string]$exe, [string[]]$arguments, [string]$workDir, [string]$stem) {
    $argText = ($arguments | ForEach-Object { if ($_ -match '\s') { '"' + $_ + '"' } else { $_ } }) -join ' '
    $p = Start-Process -FilePath $exe -ArgumentList $argText -WorkingDirectory $workDir -WindowStyle Hidden -PassThru -RedirectStandardOutput "$stem.out.log" -RedirectStandardError "$stem.err.log"
    $null = $p.Handle
    while (-not $p.WaitForExit(10000)) { }
    return $p.ExitCode
}

foreach ($fixture in $Fixtures) {
    $source = Join-Path $here $fixture
    $stem = [IO.Path]::GetFileNameWithoutExtension($fixture)
    $sch = Join-Path $OutDir ($stem + '.sch')
    $net = Join-Path $OutDir ($stem + '.net')
    $dat = Join-Path $OutDir ($stem + '.dat')
    Copy-Item $source $sch -Force
    Remove-Item $net, $dat -Force -ErrorAction SilentlyContinue
    $netExit = Run-Hidden $QucsS @('-n', '-i', $sch, '-o', $net) $OutDir (Join-Path $OutDir ($stem + '.netlist'))
    $leak = @()
    $netlistExitOk = ($netExit -eq 0) -and (Test-Path -LiteralPath $net)
    if ($netlistExitOk) {
        $leak = @(Select-String -Path $net -Pattern '\bOpt[A-Za-z0-9_]*="' | ForEach-Object { $_.Line.Trim() })
    }
    $simExit = -1
    $points = 0
    $hasS = $false
    if ($netlistExitOk -and $leak.Count -eq 0) {
        $simExit = Run-Hidden $Qucsator @('-i', $net, '-o', $dat) $OutDir (Join-Path $OutDir ($stem + '.qucsator'))
        if (Test-Path -LiteralPath $dat) {
            $text = Get-Content -LiteralPath $dat -Raw
            $hasS = $text.Contains('<dep S[1,1] frequency>')
            $m = [regex]::Match($text, '<indep frequency (\d+)>')
            if ($m.Success) { $points = [int]$m.Groups[1].Value }
        }
    }
    $ok = ($netlistExitOk -and $leak.Count -eq 0 -and $simExit -eq 0 -and $hasS -and $points -ge 2)
    if (-not $ok) { $failures += 1 }
    $report += [pscustomobject]@{
        fixture = $fixture; netlistExit = $netExit; optLeak = ($leak -join ' | ')
        qucsatorExit = $simExit; datasetPoints = $points; hasS11 = $hasS; result = $(if ($ok) { 'PASS' } else { 'FAIL' })
    }
}
$report | Format-Table -AutoSize | Out-String -Width 200 | Set-Content -LiteralPath (Join-Path $OutDir 'regression.txt') -Encoding UTF8
$report | Format-Table -AutoSize | Out-String -Width 200 | Write-Host
"exit code: $failures failing fixture(s)" | Add-Content -LiteralPath (Join-Path $OutDir 'regression.txt') -Encoding UTF8
exit ([int]($failures -gt 0))

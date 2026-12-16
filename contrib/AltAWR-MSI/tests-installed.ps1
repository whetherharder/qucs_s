# tests-installed.ps1 — the install-gated functional test suite of the
# Qucs-S AltAWR MSI on Windows.
#
# POLICY (user directive, 16.12.2026): «все тесты новых версий на win только
# после установки через пакет» — Windows functional validation runs ONLY
# against the product INSTALLED from the MSI (C:\Program Files\Qucs-S
# AltAWR\), never against the build tree (C:\Work\AltAwr\msi-build\build*)
# or the bundle prefix (qucs-suite\). The rule
# «Windows testing = build MSI -> install -> test installed»
# is codified in README.md §5. Run verify-install.ps1 first (its step 8
# reinstalls and leaves the product installed), then this suite.
#
# Suite (what the installed product can prove headlessly; the runopt
# headless suite altawr_runopt_test is a build-tree ctest binary the MSI
# does not ship, so the Run-dialog coverage stays with the VM agent's
# interactive pass against the INSTALLED qucs-s.exe):
#   1. worker protocol probe — the INSTALLED altawr-worker.exe: GREETING
#      frame decode (protocol v1 + the v1.1 capability extension), the
#      bare connect+close liveness contract (parallel architecture §5.2),
#      a fresh GREETING after it — the probe_worker.py semantics from the
#      altawr core (tools/reference_circuits/probe_worker.py)
#   2. qucsator_rf smoke — the INSTALLED simulator on the S7-style baseline
#      netlist (netlist content generated here; the binary under test is
#      the installed one)
#   3. ngspice smoke — the INSTALLED ngspice_con.exe in batch mode
#   4. GUI smoke — the INSTALLED qucs-s.exe starts with a main window
#      (visual checks = VM agent screenshots against the installed copy)
#
# Usage (after verify-install.ps1; product must be installed):
#   powershell -ExecutionPolicy Bypass -File contrib\AltAWR-MSI\tests-installed.ps1 *> msi-evidence\tests-installed.log
param(
    [string]$InstallDir = "$env:ProgramFiles\Qucs-S AltAWR",
    [int]$ProbePort = 15801,
    [int]$GuiHoldSeconds = 10
)
$ErrorActionPreference = "Continue"
$Log = "C:\Work\AltAwr\msi-build\out\tests-installed.log"
$WorkDir = "C:\Work\AltAwr\msi-build\out\tests-installed-work"
$Failures = New-Object System.Collections.Generic.List[string]

function Ok($msg) { Write-Host "[tests-installed] PASS: $msg" }
function Fail($msg) {
    Write-Host "[tests-installed] FAIL: $msg"
    $Failures.Add($msg) | Out-Null
}
function Check($cond, $pass, $fail) {
    if ($cond) { Ok $pass } else { Fail $fail }
}
function Read-Exact([System.Net.Sockets.NetworkStream]$s, [int]$n) {
    $buf = New-Object byte[] $n
    $got = 0
    while ($got -lt $n) {
        $r = $s.Read($buf, $got, $n - $got)
        if ($r -le 0) { throw "connection closed after $got of $n bytes" }
        $got += $r
    }
    return $buf
}
# GREETING frame (altawr remote protocol): [u32 len][u8 type=1] payload =
# u32 protocol_version, string engine_version (u64 len + utf8), string
# worker_label (u64 len + utf8), u32 freq_threads, then the v1.1 capability
# extension u32 capability_flags + u32 max_batch (a v1 worker ends after
# freq_threads).
function Read-Greeting([System.Net.Sockets.NetworkStream]$s) {
    $hdr = Read-Exact $s 5
    $len = [BitConverter]::ToUInt32($hdr, 0)
    $type = $hdr[4]
    if ($type -ne 1) { throw "frame type $type, expected GREETING(1)" }
    $p = Read-Exact $s ([int]$len)
    $off = 0
    $pv = [BitConverter]::ToUInt32($p, $off); $off += 4
    $el = [int][BitConverter]::ToUInt64($p, $off); $off += 8
    $engine = [Text.Encoding]::UTF8.GetString($p, $off, $el); $off += $el
    $wl = [int][BitConverter]::ToUInt64($p, $off); $off += 8
    $label = [Text.Encoding]::UTF8.GetString($p, $off, $wl); $off += $wl
    $ft = [BitConverter]::ToUInt32($p, $off); $off += 4
    $cap = 0; $maxBatch = 0
    if ($p.Length - $off -ge 8) {
        $cap = [BitConverter]::ToUInt32($p, $off); $off += 4
        $maxBatch = [BitConverter]::ToUInt32($p, $off)
    }
    return @{ protocol_version = $pv; engine_version = $engine;
              worker_label = $label; freq_threads = $ft;
              capability_flags = $cap; max_batch = $maxBatch }
}

New-Item -ItemType Directory -Force -Path (Split-Path $Log) | Out-Null
Start-Transcript -Path $Log -Force | Out-Null

try {
    # ---- 0. the install gate — this suite is meaningless without it
    Write-Host "[tests-installed] 0. install gate"
    $installed = Test-Path "$InstallDir\bin\qucs-s.exe"
    Check $installed "product installed at $InstallDir" `
        "product NOT installed at $InstallDir — Windows testing = build MSI -> install -> test installed; run verify-install.ps1 first and never point this suite at the build tree"
    if (-not $installed) { throw "install gate failed: $InstallDir\bin\qucs-s.exe missing" }
    New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null

    # ---- 1. worker protocol probe (the INSTALLED binary)
    Write-Host "[tests-installed] 1. worker protocol probe on port $ProbePort"
    try {
        $worker = Start-Process "$InstallDir\bin\altawr-worker.exe" `
            -ArgumentList "--listen-port", "$ProbePort" -PassThru -WindowStyle Hidden
        Start-Sleep -Seconds 2
        $cli = New-Object System.Net.Sockets.TcpClient("127.0.0.1", $ProbePort)
        $stream = $cli.GetStream()
        $stream.ReadTimeout = 5000
        $g = Read-Greeting $stream
        $cli.Close()
        Check ($g.protocol_version -eq 1) `
            "greeting protocol v1 (engine=$($g.engine_version), label=$($g.worker_label), freq_threads=$($g.freq_threads), caps=$($g.capability_flags), max_batch=$($g.max_batch))" `
            "unexpected greeting protocol version $($g.protocol_version)"
        # liveness contract: a bare connect+close (no session) must NOT end
        # the daemon — the frozen section 5.2 contract
        $bare = New-Object System.Net.Sockets.TcpClient("127.0.0.1", $ProbePort)
        $bare.Close()
        Start-Sleep -Seconds 2
        Check (-not $worker.HasExited) "daemon survived the bare probe" "daemon DIED after the bare probe"
        # a fresh session still greets normally (the control can proceed)
        $cli2 = New-Object System.Net.Sockets.TcpClient("127.0.0.1", $ProbePort)
        $stream2 = $cli2.GetStream()
        $stream2.ReadTimeout = 5000
        $g2 = Read-Greeting $stream2
        $cli2.Close()
        Check ($g2.protocol_version -eq 1) "fresh greeting after the bare probe" "no greeting after the bare probe"
    } catch {
        Fail "worker protocol probe failed: $_"
    } finally {
        if ($worker -and -not $worker.HasExited) { $worker.Kill() }
        if ($worker) { $worker.WaitForExit(5000) | Out-Null }
    }

    # ---- 2. qucsator_rf smoke (the INSTALLED simulator)
    Write-Host "[tests-installed] 2. qucsator_rf netlist smoke"
    $net = Join-Path $WorkDir "installed-smoke.net"
    $dat = Join-Path $WorkDir "installed-smoke.dat"
@"
# AltAWR qucsator baseline netlist (slice S7); generated from the canonical circuit - do not edit
R:R1 _n0 _n1 R="10 Ohm"
L:L1 _n1 _n2 L="1e-08 H"
C:C1 _n2 gnd C="5e-12 F"
Pac:P1 _n0 gnd Num="1" Z="50 Ohm" P="0 dBm" f="1 GHz" Temp="26.85"
Pac:P2 _n2 gnd Num="2" Z="50 Ohm" P="0 dBm" f="1 GHz" Temp="26.85"
.SP:SP1 Type="lin" Start="1e+08 Hz" Stop="1e+09 Hz" Points="10"
"@ | Set-Content -Path $net -Encoding ascii
    Remove-Item $dat -Force -ErrorAction SilentlyContinue
    $qLog = Join-Path $WorkDir "qucsator-smoke.log"
    & "$InstallDir\bin\qucsator_rf.exe" -i $net -o $dat 2>&1 | Out-File $qLog -Encoding utf8
    $qExit = $LASTEXITCODE
    Check ($qExit -eq 0) "qucsator_rf exit 0" "qucsator_rf exit $qExit (see $WorkDir\qucsator-smoke.log)"
    $datOk = (Test-Path $dat) -and ((Get-Item $dat).Length -gt 0)
    Check $datOk "S-parameter dataset written" "no dataset output from qucsator_rf"

    # ---- 3. ngspice smoke (the INSTALLED simulator)
    Write-Host "[tests-installed] 3. ngspice batch smoke"
    $sp = Join-Path $WorkDir "installed-smoke.sp"
@"
* ALTAWR installed ngspice smoke — RC divider
V1 in 0 DC 1
R1 in out 1k
C1 out 0 1u
.op
.end
"@ | Set-Content -Path $sp -Encoding ascii
    $ngExe = "$InstallDir\bin\ngspice_con.exe"
    if (-not (Test-Path $ngExe)) { $ngExe = "$InstallDir\bin\ngspice.exe" }
    $nLog = Join-Path $WorkDir "ngspice-smoke.log"
    & $ngExe -b $sp 2>&1 | Out-File $nLog -Encoding utf8
    $nExit = $LASTEXITCODE
    Check ($nExit -eq 0) "ngspice batch exit 0" "ngspice exit $nExit (see $WorkDir\ngspice-smoke.log)"

    # ---- 4. GUI smoke (the INSTALLED qucs-s.exe; visuals = agent screenshots)
    Write-Host "[tests-installed] 4. qucs-s GUI smoke"
    $gui = Start-Process "$InstallDir\bin\qucs-s.exe" -PassThru
    Start-Sleep -Seconds 10
    $title = ""
    try {
        $proc = Get-Process -Id $gui.Id -ErrorAction Stop
        $title = $proc.MainWindowTitle
    } catch {}
    Check (-not $gui.HasExited) "qucs-s process alive" "qucs-s exited during startup"
    Check ($title -ne $null -and $title -ne "") "main window: '$title'" "no main window title"
    if (-not $gui.HasExited) {
        Start-Sleep -Seconds $GuiHoldSeconds
        $gui.Kill(); $gui.WaitForExit(10000) | Out-Null
    }
} finally {
    Stop-Transcript | Out-Null
}

if ($Failures.Count -gt 0) {
    Write-Host "`n[tests-installed] RESULT: FAIL ($($Failures.Count) failures)"
    exit 1
}
Write-Host "`n[tests-installed] RESULT: PASS (worker protocol probe, qucsator_rf netlist, ngspice batch, GUI start — all against $InstallDir)"
exit 0

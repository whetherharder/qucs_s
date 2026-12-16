# verify-install.ps1 — automated install/uninstall verification of the
# Qucs-S AltAWR MSI on altawr-win-dev (quiet mode; the interactive wizard
# pass and GUI screenshots are driven by the VM agent's desktop tools).
#
# Matrix:
#   1. quiet install (msiexec /i /qn)          -> exit 0
#   2. payload on disk: qucs-s.exe, altawr-worker.exe, Qt6Core.dll,
#      qucsator_rf.exe, ngspice, share/qucs-s data, misc
#   3. Add/Remove Programs entry (registry uninstall key)
#   4. Start menu shortcuts (per-machine: ProgramData ... Qucs-S AltAWR)
#   5. worker bare probe: launch the INSTALLED altawr-worker.exe, TCP
#      connect + protocol greeting read, bare connect+close must not kill
#      the daemon (the section 5.2 liveness contract), then stop it
#   6. qucs-s.exe headless-ish start: process starts and creates a main
#      window (title check via Get-Process); agent does visual screenshots
#   7. quiet uninstall (msiexec /x)            -> exit 0, no leftovers
#   8. reinstall (msiexec /i /qn)              -> exit 0 (upgrade path)
#
# Step 8 leaves the product INSTALLED on purpose: the functional validation
# continues in tests-installed.ps1 (worker protocol probe, qucsator_rf +
# ngspice smoke, GUI smoke) — the install-gated suite, always against
# C:\Program Files\Qucs-S AltAWR\, never against the build tree.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File verify-install.ps1 -MsiPath <path.msi>
#   powershell -ExecutionPolicy Bypass -File tests-installed.ps1 *> msi-evidence\tests-installed.log
param(
    [Parameter(Mandatory = $true)][string]$MsiPath,
    [string]$InstallDir = "$env:ProgramFiles\Qucs-S AltAWR",
    # how long the installed qucs-s stays up for the agent's screenshots
    # (the desktop tools capture it while this script is waiting)
    [int]$GuiHoldSeconds = 60
)
$ErrorActionPreference = "Continue"
$Log = "C:\Work\AltAwr\msi-build\out\verify-install.log"
$Failures = New-Object System.Collections.Generic.List[string]
$ProbePort = 15799

function Ok($msg) { Write-Host "[verify] PASS: $msg" }
function Fail($msg) {
    Write-Host "[verify] FAIL: $msg"
    $Failures.Add($msg) | Out-Null
}
function Check($cond, $pass, $fail) {
    if ($cond) { Ok $pass } else { Fail $fail }
}

Start-Transcript -Path $Log -Force | Out-Null

try {
    if (-not (Test-Path $MsiPath)) { throw "MSI not found: $MsiPath" }

    # ---- 1. quiet install
    Write-Host "[verify] 1. quiet install"
    $p = Start-Process msiexec.exe -ArgumentList "/i", "`"$MsiPath`"", "/qn", "/norestart", "/lwe", "C:\Work\AltAwr\msi-build\out\install.log" -Wait -PassThru
    Check ($p.ExitCode -eq 0) "install exit 0" "install exit $($p.ExitCode) (see install.log)"

    # ---- 2. payload
    Write-Host "[verify] 2. payload on disk"
    foreach ($f in @("bin\qucs-s.exe", "bin\altawr-worker.exe", "bin\Qt6Core.dll",
                     "bin\qucsator_rf.exe", "bin\ngspice_con.exe",
                     "share\qucs-s\library\Transistors.lib", "misc\qucs.ico")) {
        Check (Test-Path (Join-Path $InstallDir $f)) "present: $f" "missing: $f"
    }
    # ngspice exe name is ngspice_con.exe or ngspice.exe depending on the build
    if (-not (Test-Path "$InstallDir\bin\ngspice_con.exe") -and
        -not (Test-Path "$InstallDir\bin\ngspice.exe")) {
        Fail "ngspice executable missing from bin/"
    } elseif (Test-Path "$InstallDir\bin\ngspice_con.exe") { Ok "ngspice_con.exe present" }

    # ---- 3. ARP entry
    Write-Host "[verify] 3. Add/Remove Programs registry"
    $arp = Get-ChildItem "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall" -ErrorAction SilentlyContinue |
        ForEach-Object { Get-ItemProperty $_.PSPath } |
        Where-Object { $_.DisplayName -like "Qucs-S AltAWR*" }
    Check ($null -ne $arp) "uninstall entry: $($arp.DisplayName) $($arp.DisplayVersion)" "no uninstall registry entry"

    # ---- 4. Start menu
    Write-Host "[verify] 4. Start menu shortcuts"
    $menu = "$env:ProgramData\Microsoft\Windows\Start Menu\Programs\Qucs-S AltAWR"
    Check (Test-Path "$menu\Qucs-S Simulator.lnk") "Qucs-S Simulator.lnk" "Qucs-S Simulator.lnk missing"
    Check (Test-Path "$menu\AltAWR Worker.lnk") "AltAWR Worker.lnk" "AltAWR Worker.lnk missing"

    # ---- 5. worker bare probe (the INSTALLED binary)
    Write-Host "[verify] 5. worker bare probe on port $ProbePort"
    $worker = Start-Process "$InstallDir\bin\altawr-worker.exe" `
        -ArgumentList "--listen-port", "$ProbePort" -PassThru -WindowStyle Hidden
    Start-Sleep -Seconds 2
    try {
        $cli = New-Object System.Net.Sockets.TcpClient("127.0.0.1", $ProbePort)
        $stream = $cli.GetStream()
        $stream.ReadTimeout = 5000
        $buf = New-Object byte[] 64
        $n = 0
        try { $n = $stream.Read($buf, 0, 64) } catch {}
        Check ($n -ge 9) "greeting frame read ($n bytes)" "greeting too short ($n bytes)"
        $cli.Close()  # bare probe: close without a session
        Start-Sleep -Seconds 2
        Check (-not $worker.HasExited) "daemon survived the bare probe" "daemon DIED after bare probe"
    } catch {
        Fail "worker probe failed: $_"
    } finally {
        if (-not $worker.HasExited) { $worker.Kill() }
        $worker.WaitForExit(5000) | Out-Null
    }

    # ---- 6. GUI starts (process + window); visual check = agent screenshots
    Write-Host "[verify] 6. qucs-s GUI start"
    $gui = Start-Process "$InstallDir\bin\qucs-s.exe" -PassThru
    Start-Sleep -Seconds 10
    $alive = -not $gui.HasExited
    $title = ""
    try {
        $proc = Get-Process -Id $gui.Id -ErrorAction Stop
        $title = $proc.MainWindowTitle
    } catch {}
    Check $alive "qucs-s process alive" "qucs-s exited during startup"
    Check ($title -ne $null -and $title -ne "") "main window title: '$title'" "no main window title"
    Write-Host "[verify]    (holding qucs-s open ${GuiHoldSeconds}s for the agent screenshot; killing after)"
    if (-not $gui.HasExited) {
        Start-Sleep -Seconds $GuiHoldSeconds
        $gui.Kill(); $gui.WaitForExit(10000) | Out-Null
    }

    # ---- 7. quiet uninstall, leftovers
    Write-Host "[verify] 7. quiet uninstall"
    $p = Start-Process msiexec.exe -ArgumentList "/x", "`"$MsiPath`"", "/qn", "/norestart" -Wait -PassThru
    Check ($p.ExitCode -eq 0) "uninstall exit 0" "uninstall exit $($p.ExitCode)"
    Start-Sleep -Seconds 2
    Check (-not (Test-Path $InstallDir)) "install dir removed" "LEFTOVER install dir: $InstallDir"
    Check (-not (Test-Path $menu)) "start menu folder removed" "LEFTOVER start menu: $menu"
    $arpAfter = Get-ChildItem "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall" -ErrorAction SilentlyContinue |
        ForEach-Object { Get-ItemProperty $_.PSPath } |
        Where-Object { $_.DisplayName -like "Qucs-S AltAWR*" }
    Check ($null -eq $arpAfter) "uninstall registry entry removed" "LEFTOVER uninstall entry"

    # ---- 8. reinstall
    Write-Host "[verify] 8. reinstall"
    $p = Start-Process msiexec.exe -ArgumentList "/i", "`"$MsiPath`"", "/qn", "/norestart" -Wait -PassThru
    Check ($p.ExitCode -eq 0) "reinstall exit 0" "reinstall exit $($p.ExitCode)"
    # leave INSTALLED for the interactive/visual pass and the worker end-point probe
    Check (Test-Path "$InstallDir\bin\qucs-s.exe") "reinstall payload present" "reinstall payload missing"
} finally {
    Stop-Transcript | Out-Null
}

if ($Failures.Count -gt 0) {
    Write-Host "`n[verify] RESULT: FAIL ($($Failures.Count) failures)"
    exit 1
}
Write-Host "`n[verify] RESULT: PASS (install, payload, ARP, shortcuts, worker probe, GUI start, uninstall clean, reinstall)"
exit 0

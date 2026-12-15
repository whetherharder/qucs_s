#!/usr/bin/env bash
# GUI smoke of the run-monitor slice under Xvfb (the gui-smoke image
# precedent): Run dialog with the parallel/monitoring sections, monitoring
# ON -> live plot window visible mid-run and remaining as the results view,
# monitoring OFF -> no live window. Screenshots land in $OUT.
set -uo pipefail

INSTALL=${INSTALL:-/out/install}
FIXTURE=${FIXTURE:-/work/lpf_runopt.sch}
OUT=${OUT:-/work/artifacts}
mkdir -p "$OUT"

export DISPLAY=:99
Xvfb :99 -screen 0 1600x1200x24 &
XVFB_PID=$!
sleep 1
export QT_QPA_PLATFORM=xcb
export HOME=/work/home
mkdir -p "$HOME"
# Deterministic fresh state per phase: the caller wipes $HOME between runs.

qucs-s "$FIXTURE" > "$OUT/qucs-s.stdout.log" 2> "$OUT/qucs-s.stderr.log" &
APP_PID=$!
sleep 6

# Window inventory helper.
windows() { xdotool search --onlyvisible --name "" getwindowname %@ 2>/dev/null; }

echo "--- initial windows:"
windows

# Open the Run dialog: File menu -> keyboard search "Run" -> Enter.
xdotool key --clearmodifiers alt+f
sleep 1
import -window root "$OUT/10_file_menu.png"
xdotool type --delay 60 "Run"
sleep 1
import -window root "$OUT/11_file_menu_run_highlighted.png"
xdotool key Return
sleep 2

import -window root "$OUT/12_run_dialog_monitor_off.png"
echo "--- dialog open:"
windows

# Phase ends here for the OFF phase (the caller drives the rest).
if [ "${PHASE:-on}" = "off" ]; then
  # Run with the defaults (monitoring off): Enter = Run.
  xdotool key Return
  sleep 1
  import -window root "$OUT/13_run_progress_monitoring_off.png"
  echo "--- during run (monitoring off):"
  windows > "$OUT/windows_during_run_off.txt"
  cat "$OUT/windows_during_run_off.txt"
  # Wait for the run to finish (progress dialog closes; results dialog or
  # none). The plain flow opens the results dialog.
  for i in $(seq 1 60); do
    sleep 1
    if windows | grep -q "AltAWR optimization results"; then break; fi
  done
  sleep 1
  import -window root "$OUT/14_after_run_monitoring_off.png"
  echo "--- after run (monitoring off):"
  windows
  kill $APP_PID 2>/dev/null
  kill $XVFB_PID 2>/dev/null
  echo "PHASE_OFF_DONE"
  exit 0
fi

# ON phase: enable "Watch the optimization live" (the first checkbox of the
# Live monitoring group, the lowest group above the Run buttons), then run.
# The caller supplies MONITOR_X/MONITOR_Y (the checkbox coordinates on the
# 1600x1200 root image).
xdotool mousemove "${MONITOR_X:?}" "${MONITOR_Y:?}" click 1
sleep 1
xdotool key Return
sleep 1

# Mid-run: the live monitor window must exist next to the progress dialog.
live_seen=0
for i in $(seq 1 30); do
  import -window root "$OUT/15_run_live_midrun.png"
  if windows | grep -q "AltAWR live monitoring"; then
    live_seen=1
    import -window root "$OUT/15_run_live_midrun.png"
    break
  fi
  sleep 1
done
echo "live_seen=$live_seen"
echo "--- during run (monitoring on):"
windows | tee "$OUT/windows_during_run_on.txt"

# Wait for the final results view (the live window becomes it).
for i in $(seq 1 90); do
  sleep 1
  if windows | grep -q "AltAWR optimization results"; then break; fi
done
sleep 2
import -window root "$OUT/16_final_results_view.png"
echo "--- after run (monitoring on):"
windows | tee "$OUT/windows_after_run_on.txt"

kill $APP_PID 2>/dev/null
kill $XVFB_PID 2>/dev/null
echo "PHASE_ON_DONE live_seen=$live_seen"

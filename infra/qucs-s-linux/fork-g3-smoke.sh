#!/usr/bin/env bash
# G3 visual smoke under Xvfb: AWR-parity screenshots of the fork GUI.
# Phase "sch": open lpf_vis.sch (two Cartesian diagrams on the schematic),
#   F2 simulate, screenshot the main window — white canvas, subtle grid,
#   in-plot legends, minimal tick labels.
# Phase "run": open lpf_runopt.sch with the prefilled optsetup (monitoring
#   on), run to completion, screenshot the final results view + goal
#   panels (dB tick labels without the decimal padding).
set -uo pipefail

INSTALL=${INSTALL:-/out/install}
WORK=${WORK:-/work}
OUT=${OUT:-/work/artifacts}
mkdir -p "$OUT"

export DISPLAY=:99
Xvfb :99 -screen 0 1440x1200x24 &
XVFB_PID=$!
sleep 1
export QT_QPA_PLATFORM=xcb
export HOME=/work/home
mkdir -p "$HOME"

export PATH="$INSTALL/bin:$PATH"
# The build-local pagmo/nlopt runtime libs live in the install tree.
export LD_LIBRARY_PATH="$INSTALL/lib:${LD_LIBRARY_PATH:-}"

wait_win() { # wait_win <title-regex> <timeout-seconds>
  for _ in $(seq 1 "${2:-90}"); do
    xdotool search --name "$1" >/dev/null 2>&1 && return 0
    sleep 1
  done
  return 1
}
wait_win_gone() {
  for _ in $(seq 1 "${2:-60}"); do
    xdotool search --name "$1" >/dev/null 2>&1 || return 0
    sleep 1
  done
  return 1
}
shot() { import -window root "$1"; }
# There is no window manager under bare Xvfb, so windowactivate fails;
# XSetInputFocus (windowfocus) is what actually routes the keyboard here.
focus_win() { # focus_win <title-regex>
  local id
  id=$(xdotool search --name "$1" 2>/dev/null | tail -1)
  [ -n "$id" ] && xdotool windowfocus "$id"
  sleep 1
}
# The fresh-profile startup: the app shows the "Set simulator" information
# dialog when Ngspice is found. Wait for it, dismiss it, wait for the main
# window to be mapped and idle.
startup() {
  wait_win "qucs-s" 120 || { echo "NO_MAIN_WINDOW"; return 1; }
  sleep 8 # let the window paint (fresh fontconfig caches are slow)
  if wait_win "Set simulator" 30; then
    focus_win "Set simulator"
    xdotool key --clearmodifiers Return
    wait_win_gone "Set simulator" 30
  fi
  focus_win "qucs-s"
  sleep 2
}

if [ "${PHASE:-sch}" = "sch" ]; then
  qucs-s "$WORK/lpf_vis.sch" > "$OUT/qucs-s-sch.stdout.log" 2> "$OUT/qucs-s-sch.stderr.log" &
  APP_PID=$!
  startup
  shot "$OUT/10-main-window-vis.png"

  # F2 = Simulate: runs the SP analysis, writes the dataset, the diagrams
  # load it and draw with the legends.
  focus_win "qucs-s"
  xdotool key --clearmodifiers F2
  for _ in $(seq 1 120); do
    [ -f "$WORK/lpf_vis.dat" ] && ! pgrep -f ngspice >/dev/null 2>&1 && break
    sleep 1
  done
  sleep 4
  shot "$OUT/20-schematic-diagrams.png"
  echo "--- windows after simulate:"
  xdotool search --onlyvisible --name "" getwindowname %@ 2>/dev/null
  # Scroll the schematic viewport to bring the diagrams fully into view.
  xdotool mousemove 800 600 click 1
  sleep 1
  xdotool key --clearmodifiers Page_Down
  sleep 1
  xdotool key --clearmodifiers Page_Down
  sleep 2
  shot "$OUT/21-schematic-diagrams-scrolled.png"
  kill $APP_PID 2>/dev/null
  kill $XVFB_PID 2>/dev/null
  echo "PHASE_SCH_DONE"
  ls -la "$WORK"
  exit 0
fi

# ---- run phase ----
qucs-s "$WORK/lpf_runopt.sch" > "$OUT/qucs-s-run.stdout.log" 2> "$OUT/qucs-s-run.stderr.log" &
APP_PID=$!
startup
shot "$OUT/10-main-window.png"

# Open the Run dialog: File menu -> keyboard search "Run" -> Enter.
focus_win "qucs-s"
xdotool key --clearmodifiers alt+f
sleep 1
xdotool type --delay 60 "Run"
sleep 1
xdotool key Return
sleep 3
shot "$OUT/30-run-dialog-prefilled.png"

# Run with the prefilled settings (monitoring ON per the optsetup): Enter.
focus_win "Run AltAWR optimization"
xdotool key --clearmodifiers Return
sleep 2

# Mid-run: the live monitor window.
live_seen=0
for _ in $(seq 1 30); do
  if xdotool search --name "AltAWR live monitoring" >/dev/null 2>&1; then
    live_seen=1; break
  fi
  sleep 1
done
sleep 3
shot "$OUT/40-live-midrun.png"
echo "live_seen=$live_seen"

# Wait for the final results view.
final_seen=0
for _ in $(seq 1 600); do
  if xdotool search --name "AltAWR optimization results" >/dev/null 2>&1; then
    final_seen=1; break
  fi
  sleep 1
done
sleep 3
shot "$OUT/60-live-final-top.png"
if [ "$final_seen" = 1 ]; then
  focus_win "AltAWR optimization results"
  xdotool mousemove 900 600 click 1
  sleep 1
  for _ in 1 2 3; do xdotool click 5; done   # wheel up to the top first
  sleep 1
  xdotool key --clearmodifiers Page_Down
  sleep 2
  shot "$OUT/61-live-final-results.png"
  xdotool key --clearmodifiers Page_Down
  sleep 2
  shot "$OUT/62-live-final-goal-panels.png"
  xdotool key --clearmodifiers Page_Down
  sleep 2
  shot "$OUT/63-live-final-bottom.png"
fi
echo "final_seen=$final_seen"

# Show-last flow: close the results window, reopen via File menu.
focus_win "AltAWR optimization results"
xdotool key --clearmodifiers alt+F4
sleep 2
focus_win "qucs-s"
xdotool key --clearmodifiers alt+f
sleep 1
xdotool type --delay 60 "Show last"
sleep 1
xdotool key Return
sleep 4
shot "$OUT/71-show-last-dialog.png"
echo "--- windows at end:"
xdotool search --onlyvisible --name "" getwindowname %@ 2>/dev/null

kill $APP_PID 2>/dev/null
kill $XVFB_PID 2>/dev/null
echo "PHASE_RUN_DONE"
exit 0

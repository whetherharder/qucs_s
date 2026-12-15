#!/usr/bin/env bash
# G3 visual smoke, sch-only pass 2: the fixture ships with a prewritten
# dataset (lpf_vis.dat loads on open, schematic.cpp), so the diagrams draw
# with traces without any simulation (SP needs qucsator, absent here).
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
export LD_LIBRARY_PATH="$INSTALL/lib:${LD_LIBRARY_PATH:-}"

wait_win() {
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
focus_win() {
  local id
  id=$(xdotool search --name "$1" 2>/dev/null | tail -1)
  [ -n "$id" ] && xdotool windowfocus "$id"
  sleep 1
}

qucs-s "$WORK/lpf_vis.sch" > "$OUT/qucs-s-sch.stdout.log" 2> "$OUT/qucs-s-sch.stderr.log" &
APP_PID=$!
wait_win "qucs-s" 120 || { echo "NO_MAIN_WINDOW"; exit 1; }
sleep 8
if wait_win "Set simulator" 30; then
  focus_win "Set simulator"
  xdotool key --clearmodifiers Return
  wait_win_gone "Set simulator" 30
fi
focus_win "qucs-s"
sleep 4

# The diagrams loaded the prewritten dataset at open; screenshot the state
# with traces, legends, minimal tick labels and the white canvas.
shot "$OUT/20-schematic-diagrams.png"
echo "--- windows:"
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
echo "PHASE_SCH2_DONE"
exit 0

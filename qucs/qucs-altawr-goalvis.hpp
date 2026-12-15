/***************************************************************************
                           qucs-altawr-goalvis.hpp
                              ---------------------
    begin                : Mon Dec 15 2026
    copyright            : (C) 2026 by the Qucs-S AltAWR bridge authors
 ***************************************************************************/

/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 ***************************************************************************/

// Pure QtCore mapping of the AltAWR optimization goals onto the visual
// elements of the AltAWR plot panels (the GUI slice G1: goals visible on
// the plots). GUI-free on purpose (exercised headless by altawr_runopt_test);
// the live window (qucs-altawr-monitordialog) and the results view
// (qucs-altawr-resultview) consume it to draw each goal's target line and
// the goal's measured curve next to it.
//
// The goal->visual design (single source of truth for both windows):
//
//   kind -> panel routing. One panel per goal measurement family; the goal
//   target line draws on the panel of its own family, and the goal's
//   measured curve (the best-so-far S in the live window, the before/after
//   S in the results view) plots next to it on the same panel:
//     |S(i,j)|             -> "|S|" panel       (linear axis)
//     DB(|S(i,j)|)         -> "|S|, dB" panel   (log axis, dB tick labels)
//     VSWR(i)              -> "VSWR" panel      (linear axis)
//     DB(VSWR(i))          -> "VSWR, dB" panel  (log axis, dB tick labels)
//     Ang(S(i,j))          -> "Ang, rad" panel  (linear axis)
//   The two dB panels reuse the diagram layer's own dB convention (the
//   results view's idiom): the dataset carries the LINEAR magnitude and the
//   axis renders 20*log10 with Axis::dbUnits tick labels — so a dB goal
//   target of -40 dB spells into the dataset as 10^(-40/20) = 0.01.
//
//   rule -> line style (the certified scheme, shared by every window):
//     equal        -> GRAPHSTYLE_SOLID    (the response must sit ON the line)
//     less_than    -> GRAPHSTYLE_DASH     (upper bound: stay below the line)
//     greater_than -> GRAPHSTYLE_DASH_DOT (lower bound: stay above the line)
//
//   color -> the fixed goal palette (altawrGoalColor), indexed by the
//   goal's position in the run's goal list; distinct from the S-parameter
//   curve colors. The legend chip, the target line and the goal's measured
//   curve share the color (the target line is the thicker one).
//
//   legend label -> "G1: DB(|S(2,1)|) < -40 dB (weight 2)" — one-based goal
//   number, the canonical AWR measurement spelling, the rule glyph, the
//   target with its unit suffix (dB-flagged kinds get " dB", the angle
//   family " rad") and the weight.
//
// Target lines are two-point graphs of their own dataset (one <indep
// goalfreqK 2> block with the goal window's endpoints plus one <dep
// goal.K.target goalfreqK> block), so a flat goal draws a horizontal line
// and a sloped goal (target -> target_stop over the goal window; the
// visualization-level capability — the dialog cannot create sloped goals
// yet, the e2e core's goal config is flat-target-only) draws the sloped
// segment. The measured curve of a goal on its panel: the complex S(i,j)
// itself for the magnitude families (the axis renders the magnitude), the
// clamped AWR VSWR of |S(i,i)| for the VSWR families (mirroring the core's
// vswrFromMagnitude exactly) and std::arg for the angle family.

#ifndef QUCS_ALTAWR_GOALVIS_HPP
#define QUCS_ALTAWR_GOALVIS_HPP

#include "qucs-altawr-runopt.hpp"

#include <QList>
#include <QString>

#include <complex>

// The plot panel a goal routes to (the five measurement families).
enum class AltawrGoalPanelKind {
  SMagnitudeLinear, // "|S|"      (linear axis)
  SMagnitudeDb,     // "|S|, dB"  (log axis + Axis::dbUnits)
  VswrLinear,       // "VSWR"     (linear axis)
  VswrDb,           // "VSWR, dB" (log axis + Axis::dbUnits)
  Angle,            // "Ang, rad" (linear axis)
};

// The panel of one goal (the kind + dB checkbox routing above).
AltawrGoalPanelKind altawrGoalPanelKind(const AltawrRunoptGoal& goal);

// The panel's y-axis label ("|S|", "|S|, dB", "VSWR", "VSWR, dB", "Ang, rad").
QString altawrGoalPanelLabel(AltawrGoalPanelKind kind);

// True when the panel renders on the diagram layer's log axis with dB tick
// labels (the dataset carries linear magnitudes then).
bool altawrGoalPanelIsDb(AltawrGoalPanelKind kind);

// The Graph line style of a goal's target line (the rule scheme above;
// returns one of the GRAPHSTYLE_* constants of diagrams/graph.h).
int altawrGoalRuleStyle(AltawrRunoptRule rule);

// The fixed goal palette (six distinct colors, wrapping; the goal's legend
// chip, target line and measured curve share the color).
int altawrGoalColor(int goalIndex);

// The legend label of one goal: "G1: DB(|S(2,1)|) < -40 dB (weight 2)".
QString altawrGoalLegendLabel(const AltawrRunoptGoal& goal, int goalIndex);

// The canonical AWR measurement spelling of a goal row ("|S(2,1)|",
// "DB(|S(2,1)|)", "VSWR(1)", "DB(VSWR(1))", "Ang(S(1,2))") — the same
// spelling the e2e summary's goal report carries.
QString altawrGoalMeasurementSpelling(const AltawrRunoptGoal& goal);

// The dataset variable names of one goal's target line inside its panel
// dataset: the two-point independent variable "goalfreqK" and the dependent
// variable "goal.K.target" (K = one-based goal number).
QString altawrGoalIndepVariable(int goalIndex);
QString altawrGoalTargetVariable(int goalIndex);

// The dataset value of a goal target on its panel: dB-flagged panels spell
// the target as the linear magnitude 10^(target/20) (the log-axis dB
// convention), every other panel takes the base-unit target verbatim.
double altawrGoalTargetDatasetValue(const AltawrRunoptGoal& goal,
                                    double target);

// The two endpoints of a goal's target line in dataset units: a flat goal
// carries target at both window ends, a sloped goal target at the window
// start and target_stop at the window stop (degenerate sloped goals with
// target_stop == target are horizontal, exactly like the objective layer's
// degenerate-slope rule). x1/x2 are the goal window endpoints (the run
// grid; every goal window covers the whole run grid).
struct AltawrGoalTargetLine {
  double x1 = 0.0;
  double y1 = 0.0; // dataset value at x1
  double x2 = 0.0;
  double y2 = 0.0; // dataset value at x2
};
AltawrGoalTargetLine altawrGoalTargetLine(const AltawrRunoptGoal& goal,
                                          double gridStartHz,
                                          double gridStopHz);

// The dataset value of the goal's measured curve at one S sample: |S(i,j)|
// for the magnitude families, the clamped AWR VSWR of |S(i,i)| for the
// VSWR families (the column port is ignored exactly like AWR ignores the
// second VSWR argument) and std::arg in radians for the angle family. The
// value feeds the dataset directly (dB panels carry the linear magnitude;
// the axis renders the dB).
double altawrGoalPanelMeasurement(const AltawrRunoptGoal& goal,
                                  const std::complex<double>& s);

// True when the goal's measured curve can be plotted from two-port S
// curves (the fork plots the two-port grid only): the goal's ports sit
// within 1..2 (VSWR goals read the row port only).
bool altawrGoalHasPlottableSample(const AltawrRunoptGoal& goal);

// The S-matrix sample a goal reads: S(row,column), except the VSWR
// families which read S(row,row) (the column port is ignored). Valid only
// when altawrGoalHasPlottableSample holds.
std::complex<double> altawrGoalSample(const AltawrRunoptGoal& goal,
                                      const std::complex<double>& s11,
                                      const std::complex<double>& s21,
                                      const std::complex<double>& s12,
                                      const std::complex<double>& s22);

// The dataset variable of the goal's measured curve on its panel
// ("S[i,j]<suffix>" for the magnitude families, "vswrK<suffix>" for the
// VSWR families, "ang[i,j]<suffix>" for the angle family).
QString altawrGoalCurveVariable(const AltawrRunoptGoal& goal,
                                const QString& variableSuffix);

// The zero-based indices of the goals routed to one panel, in goal order.
QList<int> altawrGoalIndicesForPanel(AltawrGoalPanelKind kind,
                                     const QList<AltawrRunoptGoal>& goals);

// True when at least one goal routes to the panel.
bool altawrPanelHasGoals(AltawrGoalPanelKind kind,
                         const QList<AltawrRunoptGoal>& goals);

// One evaluated S-curve set a panel plots next to the goal lines (the live
// window passes the best-so-far curves with the ".live" suffix; the results
// view passes the two stages with ".opt_before"/".opt_after").
struct AltawrGoalPanelStage {
  const AltawrRunoptSCurves* curves = nullptr; // null = no curve data yet
  QString variableSuffix;                      // ".live" / ".opt_before" / ...
};

// The target-line blocks of the goals routed to one panel (one <indep
// goalfreqK 3> + <dep goal.K.target goalfreqK> pair per routed goal,
// dataset-unit targets, K = the goal's one-based position in the run's
// goal list). The line is spelled over three collinear points of the goal
// window (start, middle, stop — the window midpoint interpolates the
// targets exactly for both the flat and the sloped case, and a dB panel's
// log axis renders the geometric middle exactly between the two endpoint
// dB positions): the diagram layer's line pipeline carries a marker
// heuristic that collapses any two-point line graph, so the third,
// collinear point keeps the segment drawable. Appended onto panel datasets
// that already carry the frequency grid and measured curves (the results
// view's main |S| panel keeps its legacy dataset layout and adds exactly
// these blocks). Fails fast with a named *error when a routed goal carries
// a non-finite target.
bool altawrGoalTargetBlocksText(AltawrGoalPanelKind kind,
                                const QList<AltawrRunoptGoal>& goals,
                                double gridStartHz, double gridStopHz,
                                QString* blocks, QString* error);

// Builds the Qucs dataset text of one goal panel: the frequency grid of
// the first stage carrying curves (or the two-point run grid when no stage
// has curves — the goal lines still draw), one <dep> block per routed
// goal's measured curve per stage (deduplicated by variable name; goals
// without a plottable two-port sample contribute no measured curve) and
// the two-point target-line blocks of every routed goal. Byte-stable like
// every AltAWR dataset builder. Fails fast with a named *error when a
// routed goal is invalid (non-finite target), a curve grid is not strictly
// ascending or carries non-finite values, the S curves are not two-port,
// or the stage grids disagree.
bool altawrGoalPanelDatasetText(AltawrGoalPanelKind kind,
                                const QList<AltawrRunoptGoal>& goals,
                                double gridStartHz, double gridStopHz,
                                const QList<AltawrGoalPanelStage>& stages,
                                QString* text, QString* error);

#endif // QUCS_ALTAWR_GOALVIS_HPP

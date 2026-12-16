/***************************************************************************
                           qucs-altawr-chartpanels.hpp
                              ---------------------
    begin                : Tue Dec 16 2026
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

// The shared series/axes plumbing of the two AltAWR Qt Charts widgets (the
// results view and the live monitor): the value transforms (the dB-panel
// convention), the rule->pen mapping, the series fill with the non-finite
// skip, the goal-panel series renderer (measured curves + G1 target lines
// from the certified qucs-altawr-goalvis routing) and the titled axes with
// the deterministic padded ranges. Single source of truth for both widgets
// — a parity property, not a convenience (both renderers must plot the same
// numbers the native panels plot).

#ifndef QUCS_ALTAWR_CHARTPANELS_HPP
#define QUCS_ALTAWR_CHARTPANELS_HPP

#include "qucs-altawr-goalvis.hpp"

#include <QtCharts/QChart>
#include <QtCharts/QXYSeries>
#include <QPen>

#include <functional>

QT_BEGIN_NAMESPACE
class QLineSeries;
class QValueAxis;
class QAbstractSeries;
QT_END_NAMESPACE

// The x unit of every chart panel: gigahertz (the native panel's raw-Hz
// axis renders engineering-notation ticks; the library's per-axis label
// format renders compact GHz numbers instead — the documented per-axis
// formatting capability).
double altawrChartFreqGHz(double frequencyHz);

// The chart y value of one goal-panel sample: dB-flagged panels spell the
// dataset's linear magnitude as its dB value (the exact visual equivalent
// of the native log-axis-with-dB-ticks convention), every other panel takes
// the dataset value verbatim. Non-finite dataset values (the |S| == 0
// convention is negative infinity) produce NaN.
double altawrGoalPanelChartValue(AltawrGoalPanelKind kind,
                                 double datasetValue);

// The Qt pen style of one goal rule (the certified scheme: solid = equal,
// dash = less_than, dash-dot = greater_than).
Qt::PenStyle altawrGoalRulePenStyle(AltawrRunoptRule rule);

// Appends the finite (x, y) pairs of one curve to the series: pointAt
// fills the coordinates of one sample (a void callable); samples with a
// non-finite coordinate are skipped (the |S| == 0 dB convention).
template <typename PointFn>
void altawrChartFillSeries(QXYSeries* series, int pointCount, PointFn pointAt)
{
  for(int index = 0; index < pointCount; ++index) {
    double x = 0.0;
    double y = 0.0;
    pointAt(index, &x, &y);
    if(!std::isfinite(x) || !std::isfinite(y)) {
      continue;
    }
    series->append(x, y);
  }
}

// Removes every series and axis of the chart (the axes are deleted — a
// rebuild must not accumulate stale axis objects parented to the chart).
void altawrChartClear(QChart* chart);

// The range accumulator of one panel: feed it every (x, y) the panel plots
// (the helpers skip non-finite ys). Then altawrChartAttachAxes turns the
// accumulated range into the titled axes.
struct AltawrChartRange {
  bool first = true;
  double minX = 0.0;
  double maxX = 0.0;
  double minY = 0.0;
  double maxY = 0.0;

  void accumulate(double x, double y);
};

// Attaches the titled x (frequency, GHz) and y value axes with the padded
// ranges of the accumulator and binds them to every current series.
// Returns the y axis (for range tweaks).
QValueAxis* altawrChartAttachAxes(QChart* chart, const QString& yTitle,
                                  const AltawrChartRange& range);

// The padded (lo, hi) axis range of the accumulator's y extremes (the
// public form the Objective panel's log/linear axis choice reuses).
void altawrChartPadRange(const AltawrChartRange& range, double* lo,
                         double* hi);

// The padded (lo, hi) axis range of one accumulated min/max pair (the
// generic form; an empty accumulator pads to (0, 1)).
void altawrChartPadMinMax(double minimum, double maximum, double* lo,
                          double* hi);

// Fills the routed goals' series of one goal-panel chart (the certified
// qucs-altawr-goalvis mapping: the goal's measured curve rides the goal's
// color, thin, before solid / after dashed; the two-point target line is
// the thick one, styled by the rule). No axes — attach them afterwards
// (the ranges accumulate over the same walks the caller performs, or via
// altawrChartAccumulatePanelRange below). Returns the target series in
// goal order (the monitor's per-goal final-cost rename walks them).
QList<QLineSeries*> altawrChartFillGoalPanel(
    QChart* chart, AltawrGoalPanelKind kind,
    const QList<AltawrRunoptGoal>& goals, double gridStartHz,
    double gridStopHz, const QList<AltawrGoalPanelStage>& stages,
    bool markersVisible);

// Accumulates the ranges of everything the goal-panel renderer would plot
// for the given inputs (call before/without filling; the axes then fit the
// content exactly — including the target lines when no curve data exists).
AltawrChartRange altawrChartAccumulatePanelRange(
    AltawrGoalPanelKind kind, const QList<AltawrRunoptGoal>& goals,
    double gridStartHz, double gridStopHz,
    const QList<AltawrGoalPanelStage>& stages);

// The stacked goal-panel kinds of the results view, in the native panel
// order.
extern const AltawrGoalPanelKind AltawrResultGoalPanelPlan[3];

#endif // QUCS_ALTAWR_CHARTPANELS_HPP

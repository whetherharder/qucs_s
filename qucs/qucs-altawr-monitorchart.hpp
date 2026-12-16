/***************************************************************************
                           qucs-altawr-monitorchart.hpp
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

// The Qt-Charts-based live plot host of the AltAWR optimization monitor
// (the W-F platform slice): the SAME widget surface the native
// AltawrMonitorPlotWidget serves (AltawrMonitorPlotBase), rendered with the
// adopted Qt Charts platform. Feature parity with the native panel, mapped
// onto the library's tested feature set:
//
//   - the Objective panel: the best-so-far cost curve (dark red solid
//     QLineSeries) and the candidate scatter (blue circle QScatterSeries)
//     over the committed evaluation index; the y axis is the library's
//     QLogValueAxis whenever every plotted cost is positive — the exact
//     native rule — and the titled QValueAxis linear fallback otherwise
//     ("Objective: cost (linear)", the documented fallback semantics).
//   - the goal panels: the native panel plan (the legacy all-four |S|.live
//     view when the S toggle is on or a linear goal routes there, then one
//     panel per measurement family with routed goals — a goal's kind is
//     always among the plotted panels, with or without curve data), the
//     per-parameter curve colors, the goal palette, the rule pen styles —
//     through the shared renderer of qucs-altawr-chartpanels.
//   - legend: the library's QLegend per chart (replaces the Objective
//     panel's G3 chip legend on these panels); the per-goal final costs
//     arrive through setGoalFinalCost, which folds them into the goal
//     target series' legend labels.
//   - markers: QXYSeries::setPointsVisible, OFF by default (the G3
//     default), exposed through AltawrResultPlotBase's results-side
//     counterpart as a monitor-specific toggle.
//   - NEW (library capabilities): rubber-band zoom + wheel/Alt-drag pan +
//     double-click reset (AltawrChartView), chart titles, per-axis titles
//     and label formats.
//
// applySnapshot rebuilds the plots whole from the snapshot — the exact
// native cadence (the accumulator publishes on every K-th committed
// evaluation and at the completion flush; the curves are rebuilt whole from
// the accumulated history, nothing is dropped).

#ifndef QUCS_ALTAWR_MONITORCHART_HPP
#define QUCS_ALTAWR_MONITORCHART_HPP

#include "qucs-altawr-chartview.hpp"
#include "qucs-altawr-monitor.hpp"
#include "qucs-altawr-plotwidgets.hpp"

#include <QList>

QT_BEGIN_NAMESPACE
class QChart;
class QLineSeries;
QT_END_NAMESPACE

// The Qt Charts live monitor plot: the Objective panel plus the goal
// panels, each an AltawrChartView over its own QChart.
class AltawrMonitorChartWidget : public AltawrMonitorPlotBase {
  Q_OBJECT
 public:
  explicit AltawrMonitorChartWidget(const AltawrMonitorSetup& setup,
                                    const QList<AltawrRunoptGoal>& goals,
                                    double gridStartHz, double gridStopHz,
                                    QWidget* parent = nullptr);

  void applySnapshot(const AltawrMonitorSnapshot& snapshot) override;
  bool hasBuiltInLegend() const override { return true; }
  void setGoalFinalCost(int goalIndex, double cost) override;
  void setMarkersVisible(bool visible);

 private:
  struct GoalChart {
    AltawrGoalPanelKind kind;
    bool legacyLinear = false; // the all-four |S|.live view
    QChart* chart = nullptr;
  };

  // Rebuilds the Objective panel's series and axes from the snapshot.
  void rebuildObjectiveChart(const AltawrMonitorSnapshot& snapshot);
  // Rebuilds one goal panel's series and axes from the snapshot.
  void rebuildGoalChart(GoalChart& panel,
                        const AltawrMonitorSnapshot& snapshot);
  // Re-asserts the markers visibility on every series of one chart.
  void applyMarkerVisibility(QChart* chart);

 public:
  // The headless-test surface (altawr_qtcharts_test): the library objects
  // behind the panels, asserted directly.
  QChart* objectiveChartForTest() const { return objectiveChart; }
  QList<GoalChart> goalChartsForTest() const { return goalCharts_; }

  AltawrMonitorSetup setup_;
  QList<AltawrRunoptGoal> goals_;
  double gridStartHz_ = 0.0;
  double gridStopHz_ = 0.0;
  bool markersVisible_ = false;
  QChart* objectiveChart = nullptr;
  QList<GoalChart> goalCharts_; // in panel order, kind-routed
  QList<QLineSeries*> targetSeries_; // the goal target series of every
                                     // panel, in build order (the
                                     // final-cost legend rename)
  QList<int> targetGoalIndices_;     // the matching goal index per entry
};

#endif // QUCS_ALTAWR_MONITORCHART_HPP

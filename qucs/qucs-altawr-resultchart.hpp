/***************************************************************************
                           qucs-altawr-resultchart.hpp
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

// The Qt-Charts-based plot host of the "AltAWR optimization results" view
// (the W-F platform slice): the SAME widget surface the native
// AltawrResultPlotWidget serves (AltawrResultPlotBase), rendered with the
// adopted Qt Charts platform. Feature parity with the native panel, mapped
// onto the library's tested feature set:
//
//   - dB default + linear toggle: the dB display plots 20*log10(|S|) values
//     on the library's linear QValueAxis ("|S|, dB") — the exact visual
//     equivalent of the native log-axis-with-dB-ticks convention (log of
//     the linear magnitude IS the linear dB axis); the linear display plots
//     |S| on a QValueAxis.
//   - initial solid / optimized dashed: QPen styles per stage, one color per
//     S-parameter (the certified palette).
//   - per-trace point markers: QXYSeries::setPointsVisible, OFF by default
//     (the G3 default on the AltAWR panels), toggled by setMarkersVisible.
//   - legend: the library's QLegend at the bottom, entry names = the chip
//     legend labels of the native dialog (replaces them on this panel).
//   - G1 goal target lines: two-point QLineSeries overlays on the mode's
//     panel (dB goals in the dB display, linear in the linear display) and
//     on the VSWR/VSWR-dB/Angle goal panels, colored by the goal palette and
//     styled by the rule (solid/dash/dash-dot, the certified scheme).
//   - NEW (library capabilities): rubber-band zoom + wheel/Alt-drag pan +
//     double-click reset (AltawrChartView), chart titles, per-axis titles
//     and label formats.
//
// The pure qucs-altawr-resultplot/qucs-altawr-goalvis logic is the single
// source of truth: the curves, the dB conversion, the goal routing, the
// target-line coordinates and the legend labels all come from it, and the
// named-error contract of setCurves/setGoals is validated through the very
// same pure builders the native widget uses (only the dataset text is
// discarded — the chart consumes the structs directly).

#ifndef QUCS_ALTAWR_RESULTCHART_HPP
#define QUCS_ALTAWR_RESULTCHART_HPP

#include "qucs-altawr-chartview.hpp"
#include "qucs-altawr-plotwidgets.hpp"

#include <QList>

QT_BEGIN_NAMESPACE
class QChart;
QT_END_NAMESPACE

// The Qt Charts results plot: the main before/after |S| panel plus one
// stacked panel per goal measurement family among the run's goals (the G1
// rule), each an AltawrChartView over its own QChart.
class AltawrResultChartWidget : public AltawrResultPlotBase {
  Q_OBJECT
 public:
  explicit AltawrResultChartWidget(QWidget* parent = nullptr);

  bool setCurves(const AltawrRunoptSCurves& before,
                 const AltawrRunoptSCurves& after, QString* error) override;
  bool setGoals(const QList<AltawrRunoptGoal>& goals, double gridStartHz,
                double gridStopHz, QString* error) override;
  void setMode(Mode mode) override;
  bool hasBuiltInLegend() const override { return true; }
  void setMarkersVisible(bool visible) override;

 private:
  struct GoalChart {
    AltawrGoalPanelKind kind;
    QChart* chart = nullptr;
  };

  // Rebuilds every series of the main panel from the stored curves and the
  // current mode's goal routing.
  void rebuildMainChart();
  // Rebuilds the stacked goal panels (their set and their series).
  void rebuildGoalCharts();
  // Re-asserts the markers visibility on every series of one chart.
  void applyMarkerVisibility(QChart* chart);

 public:
  // The headless-test surface (altawr_qtcharts_test): the library objects
  // behind the panels, asserted directly (the view accessor drives the
  // zoom/pan events through the widget's own chart view — a chart lives
  // in exactly one QChartView).
  QChart* mainChartForTest() const { return mainChart; }
  AltawrChartView* mainViewForTest() const { return mainView; }
  QList<GoalChart> goalChartsForTest() const { return goalCharts_; }

  AltawrRunoptSCurves curvesBefore_;
  AltawrRunoptSCurves curvesAfter_;
  bool curvesStored_ = false;
  QList<AltawrRunoptGoal> goals_;
  double gridStartHz_ = 0.0;
  double gridStopHz_ = 0.0;
  Mode mode_ = Mode::Db;
  bool markersVisible_ = false;
  QChart* mainChart = nullptr;
  AltawrChartView* mainView = nullptr;
  QList<GoalChart> goalCharts_; // the VSWR/VSWR-dB/Angle kind panels, in
                                // the native panel order
};

#endif // QUCS_ALTAWR_RESULTCHART_HPP

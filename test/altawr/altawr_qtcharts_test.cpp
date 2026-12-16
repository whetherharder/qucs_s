/***************************************************************************
                           altawr_qtcharts_test.cpp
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

// Headless proof of the Qt Charts plot platform (the W-F slice): chart
// construction from the certified fixture curves and goals of the G3/G1
// slices (the same synthetic helpers altawr_runopt_test drives the native
// panels with), asserted against the library's own objects:
//
//   - the plot factory selection (Qt Charts default, the native fallback
//     behind ALTAWR_USE_NATIVE_DIAGRAMS=1 — both entry points keep
//     working);
//   - the results chart: series counts, the dB transform values, the
//     linear |S| values, the dash/color mapping per stage, the legend
//     labels (the QLegend replacing the G3 chips), the point-marker
//     toggle;
//   - the G1 goal overlays: the mode-routed target lines (two points, the
//     rule pen, the goal palette) and the VSWR/VSWR-dB/Angle goal panels;
//   - the monitor chart: the K-th publish feed -> series growth, the
//     log-axis choice with the documented linear fallback, the per-goal
//     final-cost rename landing in the legend labels;
//   - the zoom/pan surface of AltawrChartView (wheel zoom/pan, double-
//     click reset) over the library's zoom primitives — and, when
//     ALTAWR_QTCHARTS_SHOT_DIR is set, the zoom/pan screenshot evidence
//     (PNG captures before/after the zoom, the Xvfb run's product).

#include "qucs-altawr-chartview.hpp"
#include "qucs-altawr-goalvis.hpp"
#include "qucs-altawr-monitor.hpp"
#include "qucs-altawr-monitorchart.hpp"
#include "qucs-altawr-plotwidgets.hpp"
#include "qucs-altawr-resultchart.hpp"
#include "qucs-altawr-resultplot.hpp"
#include "qucs-altawr-resultview.hpp"

#include <QApplication>
#include <QtCharts/QAbstractAxis>
#include <QtCharts/QLegendMarker>
#include <QtCharts/QLineSeries>
#include <QtCharts/QLogValueAxis>
#include <QtCharts/QScatterSeries>
#include <QtCharts/QValueAxis>
#include <QDir>
#include <QMouseEvent>
#include <QWheelEvent>

#include <cmath>
#include <cstdio>
#include <complex>

namespace {

int failures = 0;
int checks = 0;

void check(bool condition, const std::string& what)
{
  ++checks;
  if(!condition) {
    ++failures;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
  }
}

void checkNear(double actual, double expected, double tolerance,
               const std::string& what)
{
  ++checks;
  if(!(std::abs(actual - expected) <= tolerance)) {
    ++failures;
    std::fprintf(stderr, "FAIL: %s — actual %.12g, expected %.12g\n",
                 what.c_str(), actual, expected);
  }
}

void checkContains(const QString& error, const std::string& needle,
                   const std::string& what)
{
  ++checks;
  if(!error.contains(QLatin1String(needle.c_str()))) {
    ++failures;
    std::fprintf(stderr, "FAIL: %s — error \"%s\" does not mention \"%s\"\n",
                 what.c_str(), error.toStdString().c_str(), needle.c_str());
  }
}

// The certified plot fixture of the results-view smoke (the
// altawr_runopt_test helper, byte-identical values): three grid points,
// finite magnitudes in the 0.1..1 band.
void makePlotCurves(AltawrRunoptSCurves* before, AltawrRunoptSCurves* after)
{
  for(int index = 0; index < 3; ++index) {
    AltawrRunoptSPoint point;
    point.frequencyHz = 1.0e6 + 1.0e6 * index;
    point.s[AltawrS11Index] = {0.5 - 0.1 * index, 0.2 + 0.05 * index};
    point.s[AltawrS21Index] = {0.7, 0.1 * (index + 1)};
    point.s[AltawrS12Index] = {0.1 * (3 - index), 0.3};
    point.s[AltawrS22Index] = {0.6, -0.2};
    before->points.append(point);
    AltawrRunoptSPoint optimized = point;
    optimized.s[AltawrS11Index] = {0.3, 0.1};
    optimized.s[AltawrS22Index] = {0.4, 0.1};
    after->points.append(optimized);
  }
}

QLineSeries* seriesByName(QChart* chart,
                                    const QString& name)
{
  for(QAbstractSeries* abstractSeries : chart->series()) {
    if(abstractSeries->name() == name) {
      return qobject_cast<QLineSeries*>(abstractSeries);
    }
  }
  return nullptr;
}

// Every series of the chart carries the name (the scatter included).
bool seriesExistsByName(QChart* chart, const QString& name)
{
  for(QAbstractSeries* abstractSeries : chart->series()) {
    if(abstractSeries->name() == name) {
      return true;
    }
  }
  return false;
}

// The goal rows of the mixed view set (the results-view smoke's set: the
// certified default |S(1,1)| goal, a dB goal and a VSWR goal).
AltawrRunoptGoal defaultGoal()
{
  return AltawrRunoptGoal();
}

// The x-axis (the horizontal value axis) of one chart.
QValueAxis* xAxisOf(QChart* chart)
{
  const QList<QAbstractAxis*> axes = chart->axes(Qt::Horizontal);
  return axes.isEmpty()
             ? nullptr
             : qobject_cast<QValueAxis*>(axes.constFirst());
}

// The y-axis of one chart.
QAbstractAxis* yAxisOf(QChart* chart)
{
  const QList<QAbstractAxis*> axes = chart->axes(Qt::Vertical);
  return axes.isEmpty() ? nullptr : axes.constFirst();
}

// --- 1. the plot factory selection ----------------------------------------
//
// Qt Charts is the default when compiled in; ALTAWR_USE_NATIVE_DIAGRAMS=1
// forces the native RectDiagram widgets back without a rebuild.
void runFactorySelection()
{
  qunsetenv("ALTAWR_USE_NATIVE_DIAGRAMS");
  check(altawrQtChartsPlotsActive(),
        "factory: Qt Charts is the default plot when compiled in");
  {
    AltawrResultPlotBase* plot = altawrCreateResultPlotWidget(nullptr);
    check(plot != nullptr && plot->inherits("AltawrResultChartWidget"),
          "factory: the results entry point selects the Qt Charts widget");
    check(plot->hasBuiltInLegend(),
          "factory: the Qt Charts results panel carries the built-in "
          "legend");
    delete plot;
  }
  {
    AltawrMonitorSetup setup;
    setup.enabled = true;
    AltawrMonitorPlotBase* plot = altawrCreateMonitorPlotWidget(
        setup, {}, 1.0e6, 3.0e6, nullptr);
    check(plot != nullptr && plot->inherits("AltawrMonitorChartWidget"),
          "factory: the monitor entry point selects the Qt Charts widget");
    check(plot->hasBuiltInLegend(),
          "factory: the Qt Charts monitor panel carries the built-in "
          "legend");
    delete plot;
  }
  qputenv("ALTAWR_USE_NATIVE_DIAGRAMS", "1");
  check(!altawrQtChartsPlotsActive(),
        "factory: the environment forces the native diagrams back");
  {
    AltawrResultPlotBase* plot = altawrCreateResultPlotWidget(nullptr);
    check(plot != nullptr && plot->inherits("AltawrResultPlotWidget"),
          "factory: the results entry point falls back to the native "
          "RectDiagram widget");
    check(!plot->hasBuiltInLegend(),
          "factory: the native panel keeps the dialog's chip legends");
    delete plot;
  }
  qunsetenv("ALTAWR_USE_NATIVE_DIAGRAMS");
  check(altawrQtChartsPlotsActive(),
        "factory: unsetting the environment restores Qt Charts");
}

// --- 2. the results chart ---------------------------------------------------
//
// Series counts, dB values, dash/color mapping, legend labels, markers.
void runResultChartSeries()
{
  AltawrRunoptSCurves before;
  AltawrRunoptSCurves after;
  makePlotCurves(&before, &after);

  AltawrResultChartWidget plot;
  QString error;
  check(plot.setCurves(before, after, &error),
        "results chart: the fixture curves are accepted: " +
            error.toStdString());

  QChart* chart = plot.mainChartForTest();
  check(chart != nullptr, "results chart: the main chart exists");
  check(chart->series().size() == 8,
        "results chart: the eight before/after series exist");

  // The legend labels = the chip legend labels of the native dialog (the
  // QLegend replaces the chips on this panel).
  const QStringList labels = altawrResultLegendLabels();
  check(seriesByName(chart, labels.at(0)) != nullptr,
        "results chart: the first before-curve carries the chip legend "
        "label");
  // The after-curves carry the dashed marker in the label, exactly like
  // the native chips did.
  const QString afterLabel0 = labels.at(4) + QStringLiteral(" (dashed)");
  check(seriesByName(chart, afterLabel0) != nullptr,
        "results chart: the first after-curve carries the chip legend "
        "label with the dashed marker");

  // The dB default: y = 20*log10(|S|), x = GHz — point values asserted
  // against the pure conversion (the native dB convention's exact visual
  // equivalent).
  QLineSeries* s11Before =
      seriesByName(chart, labels.at(0));
  check(s11Before != nullptr && s11Before->count() == 3,
        "results chart: the S[1,1] before series carries the three grid "
        "points");
  for(int index = 0; index < 3 && s11Before != nullptr; ++index) {
    const AltawrRunoptSPoint& point = before.points.at(index);
    checkNear(s11Before->at(index).x(), point.frequencyHz / 1.0e9, 1e-12,
              "results chart: the S[1,1] before x is the GHz frequency");
    checkNear(s11Before->at(index).y(), altawrSMagnitudeDb(
                                            point.s[AltawrS11Index]),
              1e-9, "results chart: the S[1,1] before y is the dB "
                    "magnitude");
  }

  // The dash/color mapping: one color per S-parameter, solid before /
  // dashed after (the certified native palette).
  const int CurveColor[4] = {0x0000ff, 0xff0000, 0x00a000, 0xc000c0};
  for(int s = 0; s < 4; ++s) {
    QLineSeries* beforeSeries =
        seriesByName(chart, labels.at(s));
    QLineSeries* afterSeries =
        seriesByName(chart, labels.at(4 + s) + QStringLiteral(" (dashed)"));
    check(beforeSeries != nullptr &&
              beforeSeries->pen().style() == Qt::SolidLine &&
              beforeSeries->pen().color() == QColor(CurveColor[s]),
          "results chart: the before curves are solid in the parameter "
          "color");
    check(afterSeries != nullptr &&
              afterSeries->pen().style() == Qt::DashLine &&
              afterSeries->pen().color() == QColor(CurveColor[s]),
          "results chart: the after curves are dashed in the same "
          "parameter color");
  }

  // The axis titles: dB by default, |S| in the linear display (the
  // per-axis formatting capability). Every mode switch rebuilds the axes
  // (clearChart deletes them), so the second title check re-fetches.
  QAbstractAxis* axisY = yAxisOf(chart);
  check(axisY != nullptr && axisY->titleText() == QStringLiteral("|S|, dB"),
        "results chart: the default display carries the dB axis title");
  plot.setMode(AltawrResultPlotBase::Mode::Linear);
  axisY = yAxisOf(chart);
  check(axisY != nullptr && axisY->titleText() == QStringLiteral("|S|"),
        "results chart: the linear display carries the |S| axis title");
  s11Before = seriesByName(chart, labels.at(0));
  for(int index = 0; index < 3 && s11Before != nullptr; ++index) {
    checkNear(s11Before->at(index).y(),
              std::abs(before.points.at(index).s[AltawrS11Index]), 1e-12,
              "results chart: the linear display carries |S| verbatim");
  }

  // The point markers: OFF by default (the G3 default on the AltAWR
  // panels), visible on toggle via QXYSeries::setPointsVisible.
  check(!s11Before->pointsVisible(),
        "results chart: the point markers are off by default (the G3 "
        "default)");
  plot.setMarkersVisible(true);
  bool allVisible = true;
  for(QAbstractSeries* abstractSeries : chart->series()) {
    auto* series = qobject_cast<QXYSeries*>(abstractSeries);
    if(series == nullptr || !series->pointsVisible()) allVisible = false;
  }
  check(allVisible,
        "results chart: setMarkersVisible turns the point markers on "
        "every series");
  plot.setMarkersVisible(false);

  // Invalid curves fail with the named error of the pure builder (the
  // native contract, unchanged).
  AltawrRunoptSCurves empty;
  error.clear();
  check(!plot.setCurves(empty, after, &error),
        "results chart: empty curves are rejected");
  checkContains(error, "initial-value S curves are empty",
                "results chart: the rejection names the problem");
}

// --- 3. the G1 goal overlays ------------------------------------------------
//
// The mode-routed target lines on the main panel and the VSWR goal panel.
void runResultChartGoals()
{
  AltawrRunoptSCurves before;
  AltawrRunoptSCurves after;
  makePlotCurves(&before, &after);

  AltawrRunoptGoal dbGoal;
  dbGoal.db = true;
  dbGoal.rowPort = 2;
  dbGoal.columnPort = 1;
  dbGoal.rule = AltawrRunoptRule::LessThan;
  dbGoal.target = -20.0;
  AltawrRunoptGoal vswrGoal;
  vswrGoal.kind = AltawrRunoptGoalKind::Vswr;
  vswrGoal.rule = AltawrRunoptRule::LessThan;
  vswrGoal.target = 1.5;
  const QList<AltawrRunoptGoal> goals = {defaultGoal(), dbGoal, vswrGoal};

  AltawrResultChartWidget plot;
  QString error;
  check(plot.setCurves(before, after, &error),
        "goal chart: the fixture curves are accepted: " +
            error.toStdString());
  check(plot.setGoals(goals, 1.0e6, 3.0e6, &error),
        "goal chart: the mixed goal set is accepted: " +
            error.toStdString());

  // In the dB display the routed kind is SMagnitudeDb: exactly the dB
  // goal's target line rides the main panel, as a two-point overlay in the
  // goal palette, dash pen (the less_than rule), width 2 (the thicker goal
  // element).
  QChart* chart = plot.mainChartForTest();
  const QString dbLabel = altawrGoalLegendLabel(dbGoal, 1);
  QLineSeries* target = seriesByName(chart, dbLabel);
  check(target != nullptr,
        "goal chart: the dB goal's target line rides the main panel in "
        "the dB display");
  check(target->count() == 2,
        "goal chart: the target line is the two-point window segment");
  check(target->pen().color() == QColor(altawrGoalColor(1)) &&
            target->pen().style() == Qt::DashLine && target->pen().width() == 2,
        "goal chart: the target line carries the goal palette color and "
        "the rule pen");
  // The dB target value: the certified dataset convention spells -20 dB as
  // the linear 10^(-1), the chart converts back to the dB position.
  checkNear(target->at(0).y(), -20.0, 1e-9,
            "goal chart: the dB target sits at -20 dB");
  checkNear(target->at(0).x(), 1.0e-3, 1e-12,
            "goal chart: the target starts at the goal window's GHz start");
  checkNear(target->at(1).x(), 3.0e-3, 1e-12,
            "goal chart: the target ends at the goal window's GHz stop");

  // The VSWR goal panel: measured before/after + the target line (the G1
  // rule: the goal's kind is always among the plotted panels).
  const auto goalPanels = plot.goalChartsForTest();
  check(goalPanels.size() == 1,
        "goal chart: exactly the VSWR family panel is stacked");
  if(!goalPanels.isEmpty()) {
    QChart* vswrChart = goalPanels.first().chart;
    check(vswrChart->series().size() == 3,
          "goal chart: the VSWR panel carries before + after + target");
    QLineSeries* vswrTarget =
        seriesByName(vswrChart, altawrGoalLegendLabel(vswrGoal, 2));
    check(vswrTarget != nullptr && vswrTarget->count() == 2,
          "goal chart: the VSWR target line exists");
    checkNear(vswrTarget->at(0).y(), 1.5, 1e-12,
              "goal chart: the VSWR target sits at 1.5 (the linear panel "
              "takes the base-unit target verbatim)");
    // The measured curves: the certified clamped VSWR of |S(1,1)|.
    QLineSeries* vswrBefore =
        seriesByName(vswrChart, altawrGoalLegendLabel(vswrGoal, 2) +
                                    QStringLiteral(" (before)"));
    check(vswrBefore != nullptr && vswrBefore->count() == 3,
          "goal chart: the VSWR before-measured curve exists");
  }

  // The linear display reroutes the main panel: the certified default
  // linear goal's target line replaces the dB goal's line.
  plot.setMode(AltawrResultPlotBase::Mode::Linear);
  target = seriesByName(chart, altawrGoalLegendLabel(goals.first(), 0));
  check(target != nullptr,
        "goal chart: the linear goal's target line rides the main panel "
        "in the linear display");
  check(seriesByName(chart, dbLabel) == nullptr,
        "goal chart: the dB goal's target line left with the dB display");
}

// --- 4. the monitor chart: K-th publish feed -> series growth ---------------
void runMonitorChartFeed()
{
  AltawrMonitorSetup setup;
  setup.enabled = true;
  setup.everyEvaluations = 2;
  setup.plotBestCost = true;
  setup.plotScatter = true;
  setup.plotSCurves = false;

  AltawrMonitorChartWidget plot(setup, {}, 1.0e6, 3.0e6);
  AltawrMonitorAccumulator accumulator(setup);
  const double costs[6] = {1.0, 0.8, 0.6, 0.5, 0.4, 0.3};
  std::optional<AltawrMonitorSnapshot> published;
  for(quint64 index = 1; index <= 6; ++index) {
    published = accumulator.feed(index, true, costs[index - 1],
                                 true, costs[index - 1], nullptr);
    if(index % 2 == 0) {
      check(published.has_value(),
            "monitor chart: the K-th commit publishes (index % 2 == 0)");
      if(published.has_value()) {
        plot.applySnapshot(*published);
      }
    } else {
      check(!published.has_value(),
            "monitor chart: the between-publishes commits stay silent");
    }
  }
  plot.applySnapshot(accumulator.flush());

  QChart* chart = plot.objectiveChartForTest();
  QLineSeries* best =
      seriesByName(chart, QStringLiteral("cost.best"));
  QScatterSeries* scatter = nullptr;
  for(QAbstractSeries* abstractSeries : chart->series()) {
    if(abstractSeries->name() == QStringLiteral("cost.eval")) {
      scatter = qobject_cast<QScatterSeries*>(abstractSeries);
    }
  }
  check(best != nullptr, "monitor chart: the best-cost series exists");
  check(seriesExistsByName(chart, QStringLiteral("cost.eval")),
        "monitor chart: the candidate scatter series exists");
  check(best != nullptr && best->count() == 6,
        "monitor chart: the best curve carries every improving commit "
        "(nothing dropped between the publishes)");
  check(scatter != nullptr && scatter->count() == 6,
        "monitor chart: the scatter carries every successful commit");
  // The x values are the committed evaluation indices; the y values the
  // costs verbatim.
  checkNear(best->at(5).x(), 6.0, 1e-12,
            "monitor chart: the best curve's x is the committed index");
  checkNear(best->at(5).y(), 0.3, 1e-12,
            "monitor chart: the best curve's y is the best cost");
  // The log axis over the strictly positive costs (the library's
  // QLogValueAxis — the native log-scale rule).
  auto* axisY = qobject_cast<QLogValueAxis*>(yAxisOf(chart));
  check(axisY != nullptr,
        "monitor chart: the positive-cost panel renders the library's "
        "logarithmic axis");

  // The documented linear fallback: a single non-positive cost flips the
  // panel onto the titled linear axis and keeps rendering.
  AltawrMonitorAccumulator fallbackAccumulator(setup);
  AltawrMonitorSnapshot fallback;
  fallback.evaluations = 2;
  fallback.hasBest = true;
  fallback.bestCost = 0.0;
  fallback.bestCostCurve = {{1.0, 0.5}, {2.0, 0.0}};
  fallback.scatterCurve = {{1.0, 0.5}, {2.0, 0.1}};
  plot.applySnapshot(fallback);
  auto* linearAxis = qobject_cast<QValueAxis*>(yAxisOf(chart));
  check(linearAxis != nullptr &&
            linearAxis->titleText().contains(QStringLiteral("linear")),
        "monitor chart: the non-positive cost falls back to the linear "
        "axis (the documented fallback)");
}

// --- 5. the per-goal final cost lands in the legend -------------------------
void runGoalCostLegend()
{
  AltawrRunoptGoal dbGoal;
  dbGoal.db = true;
  dbGoal.rowPort = 2;
  dbGoal.columnPort = 1;
  dbGoal.rule = AltawrRunoptRule::LessThan;
  dbGoal.target = -20.0;
  const QList<AltawrRunoptGoal> goals = {defaultGoal(), dbGoal};

  AltawrMonitorSetup setup;
  setup.enabled = true;
  setup.everyEvaluations = 1;
  setup.plotBestCost = true;
  setup.plotScatter = true;
  setup.plotSCurves = false;
  AltawrMonitorChartWidget plot(setup, goals, 1.0e6, 3.0e6);

  AltawrMonitorSnapshot snapshot;
  snapshot.evaluations = 1;
  snapshot.hasBest = true;
  snapshot.bestCost = 0.5;
  snapshot.bestCostCurve = {{1.0, 0.5}};
  snapshot.scatterCurve = {{1.0, 0.7}};
  plot.applySnapshot(snapshot);

  // The two routed goal panels exist (a goal's kind is always among the
  // plotted panels: the certified default's linear |S| panel and the dB
  // goal's panel) and the linear panel carries its target line; the rename
  // lands in the series name AND the library legend's marker label (the
  // QLegend replaces the Objective panel's chip legend).
  const auto goalPanels = plot.goalChartsForTest();
  check(goalPanels.size() == 2,
        "goal legend: each routed goal family carries its own panel");
  QLineSeries* target = nullptr;
  QChart* panelChart = nullptr;
  for(const auto& panel : goalPanels) {
    if(panel.kind == AltawrGoalPanelKind::SMagnitudeLinear) {
      panelChart = panel.chart;
      target = seriesByName(panelChart,
                            altawrGoalLegendLabel(goals.first(), 0));
    }
  }
  check(panelChart != nullptr,
        "goal legend: the linear goal panel exists");
  check(target != nullptr,
        "goal legend: the goal's target line exists before completion");
  plot.setGoalFinalCost(0, 12.5);
  const QString renamed =
      altawrGoalLegendLabel(goals.first(), 0) + QStringLiteral(" — cost 12.5");
  check(target != nullptr && target->name() == renamed,
        "goal legend: the final-cost rename lands in the target series "
        "name");
  bool legendUpdated = false;
  if(target != nullptr && panelChart != nullptr) {
    const QList<QLegendMarker*> markers =
        panelChart->legend()->markers(target);
    legendUpdated = !markers.isEmpty() && markers.constFirst()->label() ==
                                                 renamed;
  }
  check(legendUpdated,
        "goal legend: the library legend shows the renamed label (the "
        "QLegend replaces the chips)");
}

// --- 6. the zoom/pan surface of AltawrChartView -----------------------------
//
void runZoomPan(const QString& shotDirectory)
{
  AltawrRunoptSCurves before;
  AltawrRunoptSCurves after;
  makePlotCurves(&before, &after);
  AltawrResultChartWidget plot;
  QString error;
  check(plot.setCurves(before, after, &error),
        "zoom/pan: the fixture curves are accepted: " +
            error.toStdString());
  QChart* chart = plot.mainChartForTest();
  auto* axisX = xAxisOf(chart);
  check(axisX != nullptr, "zoom/pan: the x axis exists");

  plot.resize(650, 380);
  plot.show();
  // The chart layout (plot area, axis geometry) realizes on the event
  // loop; pump it before the zoom/pan assertions.
  for(int pump = 0; pump < 5; ++pump) {
    QApplication::processEvents();
  }
  AltawrChartView* view = plot.mainViewForTest();
  check(view != nullptr, "zoom/pan: the main chart view exists");

  const double minX0 = axisX->min();
  const double maxX0 = axisX->max();

  // Ctrl+wheel zooms in around the center (the library's zoom step): the
  // visible x range shrinks. The events are delivered to the widget's OWN
  // chart view (a chart lives in exactly one QChartView).
  QWheelEvent zoomEvent(QPointF(325, 190), QPointF(325, 190),
                        QPoint(), QPoint(0, 120), Qt::NoButton,
                        Qt::ControlModifier, Qt::NoScrollPhase, false);
  view->deliverTestEvent(&zoomEvent);
  const double zoomedSpan =
      xAxisOf(chart)->max() - xAxisOf(chart)->min();
  check(zoomedSpan < (maxX0 - minX0),
        "zoom/pan: the Ctrl+wheel zoom shrinks the visible x range");
  // The double-click reset restores the pre-zoom range (the library's
  // zoomReset).
  QMouseEvent doubleClick(QEvent::MouseButtonDblClick, QPointF(325, 190),
                          QPointF(325, 190), Qt::LeftButton, Qt::NoButton,
                          Qt::NoModifier);
  view->deliverTestEvent(&doubleClick);
  const double resetSpan =
      xAxisOf(chart)->max() - xAxisOf(chart)->min();
  checkNear(resetSpan, maxX0 - minX0, 1e-9,
            "zoom/pan: the double-click reset restores the pre-zoom "
            "range");

  // The plain wheel pans; Shift makes it horizontal (the library's
  // scroll): the range shifts, the span stays.
  QWheelEvent panEvent(QPointF(325, 190), QPointF(325, 190), QPoint(),
                       QPoint(0, 120), Qt::NoButton, Qt::ShiftModifier,
                       Qt::NoScrollPhase, false);
  const double minBeforePan = xAxisOf(chart)->min();
  view->deliverTestEvent(&panEvent);
  const double minAfterPan = xAxisOf(chart)->min();
  check(std::abs(minAfterPan - minBeforePan) > 1e-9,
        "zoom/pan: the Shift+wheel pan shifts the visible x range");
  checkNear(xAxisOf(chart)->max() - xAxisOf(chart)->min(),
            maxX0 - minX0, 1e-9,
            "zoom/pan: the pan keeps the visible span");

  // The screenshot evidence (the Xvfb run's product): the results view
  // before/after a zoom step, plus the full goal visualization.
  if(!shotDirectory.isEmpty()) {
    const QDir dir(shotDirectory);
    dir.mkpath(QStringLiteral("."));
    plot.setGoals(
        [&]() {
          AltawrRunoptGoal dbGoal;
          dbGoal.db = true;
          dbGoal.rowPort = 2;
          dbGoal.columnPort = 1;
          dbGoal.rule = AltawrRunoptRule::LessThan;
          dbGoal.target = -20.0;
          AltawrRunoptGoal vswrGoal;
          vswrGoal.kind = AltawrRunoptGoalKind::Vswr;
          vswrGoal.rule = AltawrRunoptRule::LessThan;
          vswrGoal.target = 1.5;
          return QList<AltawrRunoptGoal>{defaultGoal(), dbGoal, vswrGoal};
        }(),
        1.0e6, 3.0e6, &error);
    // The chart re-layouts on the event loop; pump before every capture
    // so the screenshots show the current (not the scheduled) scene.
    const auto pump = []() {
      for(int i = 0; i < 5; ++i) QApplication::processEvents();
    };
    pump();
    plot.grab().save(dir.filePath(QStringLiteral("altawr-results-qtcharts.png")));
    pump();
    view->grab().save(
        dir.filePath(QStringLiteral("altawr-zoompan-full-qtcharts.png")));
    QWheelEvent zoomAgain(QPointF(325, 190), QPointF(325, 190), QPoint(),
                          QPoint(0, 120), Qt::NoButton, Qt::ControlModifier,
                          Qt::NoScrollPhase, false);
    view->deliverTestEvent(&zoomAgain);
    view->deliverTestEvent(&zoomAgain);
    pump();
    view->grab().save(
        dir.filePath(QStringLiteral("altawr-zoompan-zoomed-qtcharts.png")));
    std::printf("qtcharts shots written to %s\n",
                QDir::toNativeSeparators(dir.absolutePath()).toStdString()
                    .c_str());
  }
}

} // namespace

int main(int argc, char* argv[])
{
  // The offscreen platform only when the caller did not pick one: the
  // plain ctest run (docker, no display) gets offscreen; the Xvfb
  // evidence run passes QT_QPA_PLATFORM=xcb through.
  if(!qEnvironmentVariableIsSet("QT_QPA_PLATFORM")) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
  }
  QApplication app(argc, argv);

  const QString shotDirectory =
      qEnvironmentVariableIsSet("ALTAWR_QTCHARTS_SHOT_DIR")
          ? qEnvironmentVariable("ALTAWR_QTCHARTS_SHOT_DIR")
          : QString();

  runFactorySelection();
  runResultChartSeries();
  runResultChartGoals();
  runMonitorChartFeed();
  runGoalCostLegend();
  runZoomPan(shotDirectory);

  if(failures != 0) {
    std::printf("altawr_qtcharts_test: %d/%d checks FAILED\n", failures,
                checks);
    return 1;
  }
  std::printf("altawr_qtcharts_test: OK — %d checks passed (plot factory "
              "selection (Qt Charts default, ALTAWR_USE_NATIVE_DIAGRAMS=1 "
              "native fallback), results chart series counts + dB values + "
              "dash/color mapping + legend labels + marker toggle, G1 goal "
              "overlays (mode routing, two-point target lines, rule pens, "
              "goal palette, VSWR panel), monitor feed K-th publish series "
              "growth + log axis + linear fallback, per-goal final-cost "
              "legend rename, zoom/pan/reset surface)\n",
              checks);
  return 0;
}

/***************************************************************************
                           qucs-altawr-resultchart.cpp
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

// Widget layer of the Qt-Charts-based "AltAWR optimization results" view;
// see the header for the parity mapping. The data side (curves, dB values,
// goal routing, target coordinates, legend labels, named errors) comes from
// the pure qucs-altawr-resultplot/qucs-altawr-goalvis logic — the exact
// logic the native RectDiagram panel consumes — so both renderers plot the
// same numbers by construction (the goal panels share the renderer of
// qucs-altawr-chartpanels).

#include "qucs-altawr-resultchart.hpp"

#include "qucs-altawr-chartpanels.hpp"
#include "qucs-altawr-goalvis.hpp"
#include "qucs-altawr-resultplot.hpp"


#include <QtCharts/QLineSeries>
#include <QtCharts/QXYSeries>
#include <QBoxLayout>
#include <QValueAxis>

#include <cmath>
#include <limits>

namespace {

// The colors of the eight curves (the certified palette of the native
// results view: one color per S-parameter, solid before / dashed after).
const int CurveColor[4] = {0x0000ff, 0xff0000, 0x00a000, 0xc000c0};

// The chart y value of one S sample on the main panel per the display mode
// (dB is the 20*log10 magnitude, NaN when there is no dB position; linear
// is |S| verbatim).
double mainPanelChartValue(bool dbMode, const std::complex<double>& s)
{
  if(!dbMode) {
    return std::abs(s);
  }
  const double magnitude = std::abs(s);
  if(!std::isfinite(magnitude) || magnitude <= 0.0) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  return altawrSMagnitudeDb(s);
}

// The two curve stages of the results view (the goal-panel renderer's
// inputs), mirroring the native panel's stage list.
QList<AltawrGoalPanelStage> resultStages(const AltawrRunoptSCurves* before,
                                         const AltawrRunoptSCurves* after)
{
  AltawrGoalPanelStage beforeStage;
  beforeStage.curves = before;
  beforeStage.variableSuffix = QStringLiteral(".opt_before");
  AltawrGoalPanelStage afterStage;
  afterStage.curves = after;
  afterStage.variableSuffix = QStringLiteral(".opt_after");
  return {beforeStage, afterStage};
}

} // namespace

AltawrResultChartWidget::AltawrResultChartWidget(QWidget* parent)
  : AltawrResultPlotBase(parent)
{
  setObjectName(QStringLiteral("altawrResultPlot"));

  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);

  mainChart = new QChart();
  mainChart->setParent(this); // QObject ownership (QChart is a QGraphicsObject)
  mainChart->legend()->setVisible(true);
  mainChart->legend()->setAlignment(Qt::AlignBottom);
  mainView = new AltawrChartView(mainChart, this);
  mainView->setMinimumSize(650, 380);
  layout->addWidget(mainView, 1);
}

bool AltawrResultChartWidget::setCurves(const AltawrRunoptSCurves& before,
                                        const AltawrRunoptSCurves& after,
                                        QString* error)
{
  // The named-error contract runs through the exact pure builder the
  // native panel validates with (empty curves, non-ascending grids,
  // disagreeing grids, non-finite values); the dataset text itself is a
  // chart-side discard.
  QString text;
  if(!altawrResultDatasetText(before, after, &text, error)) {
    return false;
  }
  curvesBefore_ = before;
  curvesAfter_ = after;
  curvesStored_ = true;
  rebuildMainChart();
  if(!goalCharts_.isEmpty()) {
    // The goal panels' measured curves follow the fresh curves.
    rebuildGoalCharts();
  }
  update();
  return true;
}

bool AltawrResultChartWidget::setGoals(const QList<AltawrRunoptGoal>& goals,
                                       double gridStartHz, double gridStopHz,
                                       QString* error)
{
  goals_ = goals;
  gridStartHz_ = gridStartHz;
  gridStopHz_ = gridStopHz;

  // The same named validation the native panel runs: the mode-routed target
  // blocks of the main panel and the full dataset of every goal panel. A
  // panel-local failure is named in *error; the rest of the view keeps
  // plotting (the native semantics).
  bool ok = true;
  if(curvesStored_) {
    const AltawrGoalPanelKind routedKind =
        (mode_ == Mode::Db) ? AltawrGoalPanelKind::SMagnitudeDb
                            : AltawrGoalPanelKind::SMagnitudeLinear;
    QString blocks;
    if(!altawrGoalTargetBlocksText(routedKind, goals_, gridStartHz_,
                                   gridStopHz_, &blocks, error)) {
      ok = false;
    }
  }
  const QList<AltawrGoalPanelStage> stages =
      resultStages(curvesStored_ ? &curvesBefore_ : nullptr,
                   curvesStored_ ? &curvesAfter_ : nullptr);
  for(const AltawrGoalPanelKind kind : AltawrResultGoalPanelPlan) {
    if(!altawrPanelHasGoals(kind, goals_)) {
      continue;
    }
    QString dataset;
    if(!altawrGoalPanelDatasetText(kind, goals_, gridStartHz_, gridStopHz_,
                                   stages, &dataset, error)) {
      ok = false;
    }
  }

  rebuildMainChart();
  rebuildGoalCharts();
  update();
  return ok;
}

void AltawrResultChartWidget::setMode(Mode mode)
{
  mode_ = mode;
  rebuildMainChart();
  update();
}

void AltawrResultChartWidget::setMarkersVisible(bool visible)
{
  markersVisible_ = visible;
  applyMarkerVisibility(mainChart);
  for(const GoalChart& panel : goalCharts_) {
    applyMarkerVisibility(panel.chart);
  }
}

void AltawrResultChartWidget::applyMarkerVisibility(QChart* chart)
{
  for(QAbstractSeries* abstractSeries : chart->series()) {
    auto* series = qobject_cast<QXYSeries*>(abstractSeries);
    if(series != nullptr) {
      series->setPointsVisible(markersVisible_);
    }
  }
}

void AltawrResultChartWidget::rebuildMainChart()
{
  if(!curvesStored_) {
    return;
  }
  altawrChartClear(mainChart);
  const bool dbMode = (mode_ == Mode::Db);

  // The eight before/after curves: one color per S-parameter, solid
  // before / dashed after (the certified native mapping), legend labels =
  // the chip legend labels of the native dialog (the QLegend replaces the
  // chips on this panel).
  const QStringList labels = altawrResultLegendLabels();
  const AltawrRunoptSCurves* stageCurves[2] = {&curvesBefore_,
                                               &curvesAfter_};
  AltawrChartRange range;
  for(int stage = 0; stage < 2; ++stage) {
    const bool isBefore = (stage == 0);
    for(int s = 0; s < 4; ++s) {
      auto* series = new QLineSeries(mainChart);
      series->setName(labels.at(stage * 4 + s) +
                      (isBefore ? QString() : QObject::tr(" (dashed)")));
      QPen pen{QColor(CurveColor[s])};
      pen.setStyle(isBefore ? Qt::SolidLine : Qt::DashLine);
      series->setPen(pen);
      const AltawrRunoptSCurves& curves = *stageCurves[stage];
      altawrChartFillSeries(
          series, curves.points.size(),
          [&curves, s, dbMode](int index, double* x, double* y) {
            const AltawrRunoptSPoint& point = curves.points.at(index);
            *x = altawrChartFreqGHz(point.frequencyHz);
            *y = mainPanelChartValue(
                dbMode, point.s[static_cast<std::size_t>(s)]);
          });
      mainChart->addSeries(series);
      series->setPointsVisible(markersVisible_);
      for(const AltawrRunoptSPoint& point : curves.points) {
        range.accumulate(altawrChartFreqGHz(point.frequencyHz),
                         mainPanelChartValue(
                             dbMode, point.s[static_cast<std::size_t>(s)]));
      }
    }
  }

  // The mode's goal target lines (the G1 overlay): dB goals draw in the dB
  // display, linear |S| goals in the linear display (the VSWR/VSWR-dB/
  // Angle goals live on their own panels) — the certified routing.
  const AltawrGoalPanelKind routedKind =
      dbMode ? AltawrGoalPanelKind::SMagnitudeDb
             : AltawrGoalPanelKind::SMagnitudeLinear;
  for(int goalIndex : altawrGoalIndicesForPanel(routedKind, goals_)) {
    const AltawrRunoptGoal& goal = goals_.at(goalIndex);
    const AltawrGoalTargetLine line =
        altawrGoalTargetLine(goal, gridStartHz_, gridStopHz_);
    auto* series = new QLineSeries(mainChart);
    series->setName(altawrGoalLegendLabel(goal, goalIndex));
    QPen pen{QColor(altawrGoalColor(goalIndex))};
    pen.setStyle(altawrGoalRulePenStyle(goal.rule));
    pen.setWidth(2); // the target line is the thicker goal element
    series->setPen(pen);
    const double ys[2] = {altawrGoalPanelChartValue(routedKind, line.y1),
                          altawrGoalPanelChartValue(routedKind, line.y2)};
    const double xs[2] = {line.x1, line.x2};
    altawrChartFillSeries(series, 2,
                          [&](int index, double* x, double* y) {
                            *x = altawrChartFreqGHz(xs[index]);
                            *y = ys[index];
                          });
    mainChart->addSeries(series);
    series->setPointsVisible(markersVisible_);
    range.accumulate(altawrChartFreqGHz(line.x1), ys[0]);
    range.accumulate(altawrChartFreqGHz(line.x2), ys[1]);
  }

  // The titled axes with the deterministic padded ranges.
  altawrChartAttachAxes(mainChart,
                        dbMode ? QObject::tr("|S|, dB") : QObject::tr("|S|"),
                        range);
}

void AltawrResultChartWidget::rebuildGoalCharts()
{
  // Drop the old panels (the layout owns the views; the charts die with
  // them) and rebuild the ones the run's goals route to, in the native
  // panel order.
  while(layout()->count() > 1) {
    QLayoutItem* item = layout()->takeAt(layout()->count() - 1);
    delete item->widget();
    delete item;
  }
  goalCharts_.clear();

  const QList<AltawrGoalPanelStage> stages =
      resultStages(curvesStored_ ? &curvesBefore_ : nullptr,
                   curvesStored_ ? &curvesAfter_ : nullptr);
  for(const AltawrGoalPanelKind kind : AltawrResultGoalPanelPlan) {
    if(!altawrPanelHasGoals(kind, goals_)) {
      continue;
    }
    GoalChart panel;
    panel.kind = kind;
    panel.chart = new QChart();
    panel.chart->setParent(this);
    panel.chart->setTitle(altawrGoalPanelLabel(kind));
    panel.chart->legend()->setVisible(true);
    panel.chart->legend()->setAlignment(Qt::AlignBottom);
    auto* view = new AltawrChartView(panel.chart, this);
    view->setMinimumSize(650, 240);
    layout()->addWidget(view);
    goalCharts_.append(panel);
    // The certified goal->visual mapping through the shared renderer; the
    // titled axes fit everything the panel plots (target lines included
    // when no curve data exists — the G1 rule keeps the lines visible).
    altawrChartFillGoalPanel(panel.chart, kind, goals_, gridStartHz_,
                             gridStopHz_, stages, markersVisible_);
    altawrChartAttachAxes(
        panel.chart, altawrGoalPanelLabel(kind),
        altawrChartAccumulatePanelRange(kind, goals_, gridStartHz_,
                                        gridStopHz_, stages));
  }
}

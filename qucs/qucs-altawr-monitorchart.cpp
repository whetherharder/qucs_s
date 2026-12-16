/***************************************************************************
                           qucs-altawr-monitorchart.cpp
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

// Widget layer of the Qt-Charts-based live AltAWR optimization monitor; see
// the header. Cross-thread delivery is unchanged: the worker calls the
// dialog's publishSnapshot, which re-invokes applySnapshot on this object's
// thread through a queued connection carrying the snapshot by value.

#include "qucs-altawr-monitorchart.hpp"

#include "qucs-altawr-chartpanels.hpp"
#include "qucs-altawr-goalvis.hpp"

#include <QtCharts/QLineSeries>
#include <QtCharts/QLogValueAxis>
#include <QtCharts/QScatterSeries>
#include <QtCharts/QXYSeries>
#include <QBoxLayout>
#include <QValueAxis>

#include <algorithm>
#include <cmath>

namespace {

// The live-curve colors (the certified native mapping): the best-so-far
// cost dark red solid, the candidate scatter blue; the S curves reuse the
// results view's per-parameter colors.
constexpr int BestCostColor = 0xc00000;
constexpr int ScatterColor = 0x0000ff;
const int SCurveColor[4] = {0x0000ff, 0xff0000, 0x00a000, 0xc000c0};

// The legacy linear-panel S variables (the run-monitor slice's dataset
// variables, spelled ".live").
const char* const LiveSVariables[4] = {"S[1,1].live", "S[2,1].live",
                                       "S[1,2].live", "S[2,2].live"};

} // namespace

AltawrMonitorChartWidget::AltawrMonitorChartWidget(
    const AltawrMonitorSetup& setup, const QList<AltawrRunoptGoal>& goals,
    double gridStartHz, double gridStopHz, QWidget* parent)
  : AltawrMonitorPlotBase(parent), setup_(setup), goals_(goals),
    gridStartHz_(gridStartHz), gridStopHz_(gridStopHz)
{
  setObjectName(QStringLiteral("altawrMonitorPlot"));

  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);

  objectiveChart = new QChart();
  objectiveChart->setParent(this); // QObject ownership
  objectiveChart->setTitle(QStringLiteral("Objective: cost"));
  objectiveChart->legend()->setVisible(true);
  objectiveChart->legend()->setAlignment(Qt::AlignBottom);
  auto* objectiveView = new AltawrChartView(objectiveChart, this);
  objectiveView->setMinimumSize(650, 240);
  layout->addWidget(objectiveView);

  // The goal panels, in panel order: the legacy linear |S| view (the
  // run-monitor slice) when the S toggle is on or a linear goal routes
  // there, then one panel per goal measurement family with routed goals —
  // a goal's kind is always among the plotted panels, with or without
  // curve data (the G1 rule). The native panel plan, verbatim.
  const bool linearPanel =
      setup_.plotSCurves ||
      altawrPanelHasGoals(AltawrGoalPanelKind::SMagnitudeLinear, goals_);
  const struct {
    AltawrGoalPanelKind kind;
    bool exists;
  } panelPlan[] = {
      {AltawrGoalPanelKind::SMagnitudeLinear, linearPanel},
      {AltawrGoalPanelKind::SMagnitudeDb,
       altawrPanelHasGoals(AltawrGoalPanelKind::SMagnitudeDb, goals_)},
      {AltawrGoalPanelKind::VswrLinear,
       altawrPanelHasGoals(AltawrGoalPanelKind::VswrLinear, goals_)},
      {AltawrGoalPanelKind::VswrDb,
       altawrPanelHasGoals(AltawrGoalPanelKind::VswrDb, goals_)},
      {AltawrGoalPanelKind::Angle,
       altawrPanelHasGoals(AltawrGoalPanelKind::Angle, goals_)},
  };
  for(const auto& entry : panelPlan) {
    if(!entry.exists) {
      continue;
    }
    GoalChart panel;
    panel.kind = entry.kind;
    panel.legacyLinear =
        entry.kind == AltawrGoalPanelKind::SMagnitudeLinear;
    panel.chart = new QChart();
    panel.chart->setParent(this);
    panel.chart->setTitle(altawrGoalPanelLabel(entry.kind));
    panel.chart->legend()->setVisible(true);
    panel.chart->legend()->setAlignment(Qt::AlignBottom);
    auto* view = new AltawrChartView(panel.chart, this);
    view->setMinimumSize(650, 240);
    layout->addWidget(view);
    goalCharts_.append(panel);
  }
}

void AltawrMonitorChartWidget::applySnapshot(
    const AltawrMonitorSnapshot& snapshot)
{
  rebuildObjectiveChart(snapshot);
  // The goal target series of every panel, in build order (the
  // final-cost legend rename walks them).
  targetSeries_.clear();
  targetGoalIndices_.clear();
  for(GoalChart& panel : goalCharts_) {
    rebuildGoalChart(panel, snapshot);
  }
  update();
}

void AltawrMonitorChartWidget::rebuildObjectiveChart(
    const AltawrMonitorSnapshot& snapshot)
{
  // The same early-out the native panel applies through the pure cost
  // dataset builder (both curve lists may be empty only before the first
  // successful commit — nothing plotted yet); the dataset text itself is a
  // chart-side discard, the named validation stays identical.
  QString text;
  QString error;
  if(!altawrMonitorCostDatasetText(snapshot, &text, &error)) {
    return;
  }

  altawrChartClear(objectiveChart);
  if(setup_.plotBestCost && !snapshot.bestCostCurve.isEmpty()) {
    auto* bestSeries = new QLineSeries(objectiveChart);
    bestSeries->setName(QStringLiteral("cost.best"));
    QPen pen{QColor(BestCostColor)};
    pen.setStyle(Qt::SolidLine);
    bestSeries->setPen(pen);
    altawrChartFillSeries(bestSeries, snapshot.bestCostCurve.size(),
                          [&snapshot](int index, double* x, double* y) {
                            const AltawrMonitorPoint& point =
                                snapshot.bestCostCurve.at(index);
                            *x = point.x;
                            *y = point.y;
                          });
    objectiveChart->addSeries(bestSeries);
    bestSeries->setPointsVisible(markersVisible_);
  }
  if(setup_.plotScatter && !snapshot.scatterCurve.isEmpty()) {
    auto* scatterSeries = new QScatterSeries(objectiveChart);
    scatterSeries->setName(QStringLiteral("cost.eval"));
    scatterSeries->setColor(QColor(ScatterColor));
    scatterSeries->setMarkerShape(QScatterSeries::MarkerShapeCircle);
    scatterSeries->setMarkerSize(6.0);
    altawrChartFillSeries(scatterSeries, snapshot.scatterCurve.size(),
                          [&snapshot](int index, double* x, double* y) {
                            const AltawrMonitorPoint& point =
                                snapshot.scatterCurve.at(index);
                            *x = point.x;
                            *y = point.y;
                          });
    objectiveChart->addSeries(scatterSeries);
  }

  // Log-scale y (the G1 dedicated improving-objective curve) whenever every
  // plotted cost is positive — the exact native rule; a single
  // non-positive cost has no logarithm, so the panel falls back to the
  // titled linear axis and keeps rendering.
  bool logScale = true;
  if(setup_.plotBestCost) {
    for(const AltawrMonitorPoint& point : snapshot.bestCostCurve) {
      if(point.y <= 0.0) logScale = false;
    }
  }
  if(setup_.plotScatter) {
    for(const AltawrMonitorPoint& point : snapshot.scatterCurve) {
      if(point.y <= 0.0) logScale = false;
    }
  }

  AltawrChartRange range;
  const auto accumulate = [&](const QList<AltawrMonitorPoint>& curve) {
    for(const AltawrMonitorPoint& point : curve) {
      range.accumulate(point.x, point.y);
    }
  };
  if(setup_.plotBestCost) accumulate(snapshot.bestCostCurve);
  if(setup_.plotScatter) accumulate(snapshot.scatterCurve);

  auto* axisX = new QValueAxis(objectiveChart);
  axisX->setTitleText(QStringLiteral("evaluation"));
  axisX->setLabelFormat(QStringLiteral("%g"));
  objectiveChart->addAxis(axisX, Qt::AlignBottom);
  double lo = 0.0;
  double hi = 1.0;
  QAbstractAxis* axisY = nullptr;
  if(logScale) {
    auto* logAxis = new QLogValueAxis(objectiveChart);
    logAxis->setTitleText(QStringLiteral("Objective: cost"));
    objectiveChart->addAxis(logAxis, Qt::AlignLeft);
    // The padded range clamps into the strictly positive domain of the
    // library's logarithmic axis.
    double minCost = range.first ? 1.0 : range.minY;
    if(!std::isfinite(minCost) || minCost <= 0.0) minCost = 1e-12;
    double maxCost = range.first ? 10.0 : range.maxY;
    if(!std::isfinite(maxCost) || maxCost <= minCost) maxCost = minCost * 10;
    double loY = 0.0;
    double hiY = 1.0;
    altawrChartPadMinMax(minCost, maxCost, &loY, &hiY);
    logAxis->setRange(std::max(loY, 1e-300), hiY);
    axisY = logAxis;
  } else {
    auto* linearAxis = new QValueAxis(objectiveChart);
    linearAxis->setTitleText(QStringLiteral("Objective: cost (linear)"));
    linearAxis->setLabelFormat(QStringLiteral("%g"));
    objectiveChart->addAxis(linearAxis, Qt::AlignLeft);
    altawrChartPadRange(range, &lo, &hi);
    linearAxis->setRange(lo, hi);
    axisY = linearAxis;
  }
  if(!range.first) {
    altawrChartPadMinMax(range.minX, range.maxX, &lo, &hi);
    axisX->setRange(lo, hi);
  }
  for(QAbstractSeries* series : objectiveChart->series()) {
    series->attachAxis(axisX);
    series->attachAxis(axisY);
  }
}

void AltawrMonitorChartWidget::rebuildGoalChart(
    GoalChart& panel, const AltawrMonitorSnapshot& snapshot)
{
  // The curve stage: the best-so-far commit's S curves when the feed
  // carried them and the setup asked for them (the native semantics; the
  // goal target lines draw regardless — the G1 rule).
  const bool haveSCurves = setup_.plotSCurves && snapshot.hasSCurves;
  AltawrGoalPanelStage liveStage;
  if(haveSCurves) {
    liveStage.curves = &snapshot.bestSCurves;
    liveStage.variableSuffix = QStringLiteral(".live");
  }
  const QList<AltawrGoalPanelStage> stages =
      haveSCurves ? QList<AltawrGoalPanelStage>{liveStage}
                  : QList<AltawrGoalPanelStage>{};

  AltawrChartRange range;
  if(panel.legacyLinear) {
    // The legacy all-four live S view (the run-monitor slice): the four
    // curves in the per-parameter colors; the routed goals' target lines
    // ride the same panel, and the goals' measured curves ride the four
    // legacy curves (no separate measured series — the native semantics,
    // so the renderer gets no measured stage here).
    if(haveSCurves) {
      for(int s = 0; s < 4; ++s) {
        auto* series = new QLineSeries(panel.chart);
        series->setName(QLatin1String(LiveSVariables[s]));
        QPen pen{QColor(SCurveColor[s])};
        pen.setStyle(Qt::SolidLine);
        series->setPen(pen);
        altawrChartFillSeries(
            series, snapshot.bestSCurves.points.size(),
            [&snapshot, s](int index, double* x, double* y) {
              const AltawrRunoptSPoint& point =
                  snapshot.bestSCurves.points.at(index);
              *x = altawrChartFreqGHz(point.frequencyHz);
              *y = std::abs(point.s[static_cast<std::size_t>(s)]);
            });
        panel.chart->addSeries(series);
        series->setPointsVisible(markersVisible_);
        for(const AltawrRunoptSPoint& point : snapshot.bestSCurves.points) {
          range.accumulate(
              altawrChartFreqGHz(point.frequencyHz),
              std::abs(point.s[static_cast<std::size_t>(s)]));
        }
      }
    }
    const QList<QLineSeries*> targets = altawrChartFillGoalPanel(
        panel.chart, panel.kind, goals_, gridStartHz_, gridStopHz_, {},
        markersVisible_);
    targetSeries_.append(targets);
    const QList<int> routed =
        altawrGoalIndicesForPanel(panel.kind, goals_);
    targetGoalIndices_.append(routed);
    // Union the target-line extremes into the range (min/max extremes
    // merge corner-wise).
    const AltawrChartRange targetRange = altawrChartAccumulatePanelRange(
        panel.kind, goals_, gridStartHz_, gridStopHz_, {});
    if(!targetRange.first) {
      range.accumulate(targetRange.minX, targetRange.minY);
      range.accumulate(targetRange.maxX, targetRange.maxY);
    }
  } else {
    // The goal panels: the shared renderer (the measured .live curves of
    // every routed goal next to its target line).
    const QList<QLineSeries*> targets = altawrChartFillGoalPanel(
        panel.chart, panel.kind, goals_, gridStartHz_, gridStopHz_, stages,
        markersVisible_);
    targetSeries_.append(targets);
    targetGoalIndices_.append(
        altawrGoalIndicesForPanel(panel.kind, goals_));
    range = altawrChartAccumulatePanelRange(panel.kind, goals_,
                                            gridStartHz_, gridStopHz_,
                                            stages);
  }
  altawrChartAttachAxes(panel.chart, altawrGoalPanelLabel(panel.kind),
                        range);
}

void AltawrMonitorChartWidget::setGoalFinalCost(int goalIndex, double cost)
{
  // The completion transition's per-goal final cost: folded into the goal
  // target series' legend label (the QLegend replaces the Objective
  // panel's chip legend on these panels).
  const int count = qMin(targetSeries_.size(), targetGoalIndices_.size());
  for(int index = 0; index < count; ++index) {
    if(targetGoalIndices_.at(index) != goalIndex) {
      continue;
    }
    QLineSeries* series = targetSeries_.at(index);
    if(series == nullptr) {
      continue;
    }
    series->setName(series->name() + QObject::tr(" — cost %1")
                                          .arg(QString::number(
                                              cost, 'g', 10)));
  }
}

void AltawrMonitorChartWidget::setMarkersVisible(bool visible)
{
  markersVisible_ = visible;
  applyMarkerVisibility(objectiveChart);
  for(const GoalChart& panel : goalCharts_) {
    applyMarkerVisibility(panel.chart);
  }
}

void AltawrMonitorChartWidget::applyMarkerVisibility(QChart* chart)
{
  for(QAbstractSeries* abstractSeries : chart->series()) {
    auto* series = qobject_cast<QXYSeries*>(abstractSeries);
    if(series != nullptr) {
      series->setPointsVisible(markersVisible_);
    }
  }
}

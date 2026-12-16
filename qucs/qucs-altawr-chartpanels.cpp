/***************************************************************************
                           qucs-altawr-chartpanels.cpp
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

// The shared series/axes plumbing of the two AltAWR Qt Charts widgets; see
// the header.

#include "qucs-altawr-chartpanels.hpp"

#include <QtCharts/QLineSeries>
#include <QtCharts/QXYSeries>
#include <QValueAxis>

#include <algorithm>
#include <cmath>
#include <limits>

double altawrChartFreqGHz(double frequencyHz) { return frequencyHz / 1.0e9; }

double altawrGoalPanelChartValue(AltawrGoalPanelKind kind,
                                 double datasetValue)
{
  if(!std::isfinite(datasetValue)) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  return altawrGoalPanelIsDb(kind) ? 20.0 * std::log10(datasetValue)
                                   : datasetValue;
}

Qt::PenStyle altawrGoalRulePenStyle(AltawrRunoptRule rule)
{
  // The certified scheme via the single-source-of-truth mapping
  // (altawrGoalRuleStyle: 0 = equal/solid, 1 = less_than/dash,
  // 3 = greater_than/dash-dot — the diagram layer's style ids, spelled in
  // library pen styles).
  const int style = altawrGoalRuleStyle(rule);
  if(style == 1) {
    return Qt::DashLine;
  }
  if(style == 3) {
    return Qt::DashDotLine;
  }
  return Qt::SolidLine;
}

void altawrChartClear(QChart* chart)
{
  chart->removeAllSeries();
  const QList<QAbstractAxis*> axes = chart->axes();
  for(QAbstractAxis* axis : axes) {
    chart->removeAxis(axis);
    delete axis;
  }
}

void AltawrChartRange::accumulate(double x, double y)
{
  if(!std::isfinite(y)) {
    return; // the |S| == 0 convention (negative infinity) has no position
  }
  if(first || x < minX) minX = x;
  if(first || x > maxX) maxX = x;
  if(first || y < minY) minY = y;
  if(first || y > maxY) maxY = y;
  first = false;
}

void altawrChartPadMinMax(double minimum, double maximum, double* lo,
                          double* hi)
{
  // Deterministic and test-assertable: the library's auto-range only
  // applies to createDefaultAxes, and the AltAWR panels use titled custom
  // axes, so the ranges are computed here.
  if(!std::isfinite(minimum) || !std::isfinite(maximum)) {
    *lo = 0.0;
    *hi = 1.0;
    return;
  }
  if(minimum > maximum) {
    std::swap(minimum, maximum);
  }
  const double span = maximum - minimum;
  if(span <= 0.0) {
    *lo = minimum - 0.5;
    *hi = maximum + 0.5;
    return;
  }
  const double pad = span * 0.05;
  *lo = minimum - pad;
  *hi = maximum + pad;
}

void altawrChartPadRange(const AltawrChartRange& range, double* lo,
                         double* hi)
{
  if(!range.first) {
    altawrChartPadMinMax(range.minY, range.maxY, lo, hi);
    return;
  }
  *lo = 0.0;
  *hi = 1.0;
}

QValueAxis* altawrChartAttachAxes(QChart* chart, const QString& yTitle,
                                  const AltawrChartRange& range)
{
  auto* axisX = new QValueAxis(chart);
  axisX->setTitleText(QObject::tr("frequency, GHz"));
  axisX->setLabelFormat(QStringLiteral("%g"));
  auto* axisY = new QValueAxis(chart);
  axisY->setTitleText(yTitle);
  axisY->setLabelFormat(QStringLiteral("%g"));
  chart->addAxis(axisX, Qt::AlignBottom);
  chart->addAxis(axisY, Qt::AlignLeft);
  double lo = 0.0;
  double hi = 1.0;
  altawrChartPadMinMax(range.minX, range.maxX, &lo, &hi);
  axisX->setRange(lo, hi);
  altawrChartPadMinMax(range.minY, range.maxY, &lo, &hi);
  axisY->setRange(lo, hi);
  for(QAbstractSeries* series : chart->series()) {
    series->attachAxis(axisX);
    series->attachAxis(axisY);
  }
  return axisY;
}

const AltawrGoalPanelKind AltawrResultGoalPanelPlan[3] = {
    AltawrGoalPanelKind::VswrLinear,
    AltawrGoalPanelKind::VswrDb,
    AltawrGoalPanelKind::Angle,
};

namespace {

// The measured-curve y of one goal sample on one panel.
double measuredY(const AltawrRunoptGoal& goal, AltawrGoalPanelKind kind,
                 const AltawrRunoptSPoint& point)
{
  const std::complex<double> sample =
      altawrGoalSample(goal, point.s[AltawrS11Index],
                       point.s[AltawrS21Index], point.s[AltawrS12Index],
                       point.s[AltawrS22Index]);
  return altawrGoalPanelChartValue(
      kind, altawrGoalPanelMeasurement(goal, sample));
}

} // namespace

QList<QLineSeries*> altawrChartFillGoalPanel(
    QChart* chart, AltawrGoalPanelKind kind,
    const QList<AltawrRunoptGoal>& goals, double gridStartHz,
    double gridStopHz, const QList<AltawrGoalPanelStage>& stages,
    bool markersVisible)
{
  QList<QLineSeries*> targetSeries;
  const QList<int> routed = altawrGoalIndicesForPanel(kind, goals);
  for(int goalIndex : routed) {
    const AltawrRunoptGoal& goal = goals.at(goalIndex);
    if(altawrGoalHasPlottableSample(goal)) {
      for(const AltawrGoalPanelStage& stage : stages) {
        if(stage.curves == nullptr) {
          continue;
        }
        // The stage spelling: ".opt_before" before solid / ".opt_after"
        // after dashed (the results view); ".live" the best-so-far solid
        // curve with the plain goal label (the live window).
        const QString suffix = stage.variableSuffix;
        const bool isLive = suffix == QLatin1String(".live");
        const bool isBefore = suffix == QLatin1String(".opt_before");
        auto* series = new QLineSeries(chart);
        series->setName(altawrGoalLegendLabel(goal, goalIndex) +
                        (isLive ? QString()
                                : (isBefore ? QObject::tr(" (before)")
                                            : QObject::tr(" (after)"))));
        QPen pen{QColor(altawrGoalColor(goalIndex))};
        pen.setStyle((isLive || isBefore) ? Qt::SolidLine : Qt::DashLine);
        series->setPen(pen);
        const AltawrRunoptSCurves* curves = stage.curves;
        altawrChartFillSeries(
            series, curves->points.size(),
            [&](int index, double* x, double* y) {
              const AltawrRunoptSPoint& point = curves->points.at(index);
              *x = altawrChartFreqGHz(point.frequencyHz);
              *y = measuredY(goal, kind, point);
            });
        chart->addSeries(series);
        series->setPointsVisible(markersVisible);
      }
    }
    const AltawrGoalTargetLine line =
        altawrGoalTargetLine(goal, gridStartHz, gridStopHz);
    auto* target = new QLineSeries(chart);
    target->setName(altawrGoalLegendLabel(goal, goalIndex));
    QPen pen{QColor(altawrGoalColor(goalIndex))};
    pen.setStyle(altawrGoalRulePenStyle(goal.rule));
    pen.setWidth(2); // the target line is the thicker goal element
    target->setPen(pen);
    const double ys[2] = {altawrGoalPanelChartValue(kind, line.y1),
                          altawrGoalPanelChartValue(kind, line.y2)};
    const double xs[2] = {line.x1, line.x2};
    altawrChartFillSeries(
        target, 2, [&](int index, double* x, double* y) {
          *x = altawrChartFreqGHz(xs[index]);
          *y = ys[index];
        });
    chart->addSeries(target);
    target->setPointsVisible(markersVisible);
    targetSeries.append(target);
  }
  return targetSeries;
}

AltawrChartRange altawrChartAccumulatePanelRange(
    AltawrGoalPanelKind kind, const QList<AltawrRunoptGoal>& goals,
    double gridStartHz, double gridStopHz,
    const QList<AltawrGoalPanelStage>& stages)
{
  AltawrChartRange range;
  const QList<int> routed = altawrGoalIndicesForPanel(kind, goals);
  for(int goalIndex : routed) {
    const AltawrRunoptGoal& goal = goals.at(goalIndex);
    if(altawrGoalHasPlottableSample(goal)) {
      for(const AltawrGoalPanelStage& stage : stages) {
        if(stage.curves == nullptr) {
          continue;
        }
        for(const AltawrRunoptSPoint& point : stage.curves->points) {
          range.accumulate(altawrChartFreqGHz(point.frequencyHz),
                           measuredY(goal, kind, point));
        }
      }
    }
    const AltawrGoalTargetLine line =
        altawrGoalTargetLine(goal, gridStartHz, gridStopHz);
    range.accumulate(altawrChartFreqGHz(line.x1),
                     altawrGoalPanelChartValue(kind, line.y1));
    range.accumulate(altawrChartFreqGHz(line.x2),
                     altawrGoalPanelChartValue(kind, line.y2));
  }
  return range;
}

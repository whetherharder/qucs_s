/***************************************************************************
                           qucs-altawr-monitor.cpp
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

// Pure QtCore logic of the live AltAWR optimization monitor; see the header.
// The dataset spelling helpers mirror qucs-altawr-resultplot.cpp (the byte
// conventions of Graph::loadDatFile).

#include "qucs-altawr-monitor.hpp"

#include <QLatin1String>

#include <tools/e2e_core.hpp>

#include <charconv>
#include <cmath>
#include <iterator>
#include <limits>
#include <system_error>

namespace {

// Signed scientific spelling of a double with full round-trip precision
// (the dataset convention; identical to the results view's helper).
QString datasetNumber(double value)
{
  char buffer[64];
  const auto result = std::to_chars(std::begin(buffer), std::end(buffer),
                                    value, std::chars_format::scientific, 17);
  if(result.ec != std::errc{}) {
    return QStringLiteral("+0.00000000000000000e+00");
  }
  QString text = QString::fromLatin1(buffer, static_cast<int>(result.ptr - buffer));
  if(!text.startsWith(QLatin1Char('-'))) {
    text.prepend(QLatin1Char('+'));
  }
  return text;
}

QString datasetMagnitude(double value)
{
  char buffer[64];
  const auto result = std::to_chars(std::begin(buffer), std::end(buffer),
                                    value, std::chars_format::scientific, 17);
  if(result.ec != std::errc{}) {
    return QStringLiteral("0.00000000000000000e+00");
  }
  return QString::fromLatin1(buffer, static_cast<int>(result.ptr - buffer));
}

QString datasetComplex(const std::complex<double>& value)
{
  QString text = datasetNumber(value.real());
  const double imag = value.imag();
  if(imag != 0.0) {
    text += (imag < 0.0) ? QLatin1String("-j") : QLatin1String("+j");
    text += datasetMagnitude(std::abs(imag));
  }
  return text;
}

const char* SVariableNames[] = {
    "S[1,1]", "S[2,1]", "S[1,2]", "S[2,2]",
};

} // namespace

bool altawrValidateMonitorSetup(const AltawrMonitorSetup& setup, QString* error)
{
  if(!setup.enabled) {
    return true; // a disabled monitor has no constraints
  }
  if(setup.everyEvaluations < 1) {
    *error = QStringLiteral(
        "the monitoring update frequency must be at least one evaluation");
    return false;
  }
  return true;
}

bool altawrMonitorSCurvesFromEvaluation(
    const altawr::engine::EvaluationResult& result, AltawrRunoptSCurves* out)
{
  AltawrRunoptSCurves curves;
  curves.points.reserve(static_cast<int>(result.points.size()));
  for(const altawr::engine::SParameterPoint& point : result.points) {
    if(point.s.portCount() != 2) {
      return false; // the live view plots two-port curves; swallow quietly
    }
    AltawrRunoptSPoint out;
    out.frequencyHz = point.frequency_hz;
    out.s[AltawrS11Index] = point.s11();
    out.s[AltawrS21Index] = point.s21();
    out.s[AltawrS12Index] = point.s12();
    out.s[AltawrS22Index] = point.s22();
    curves.points.append(out);
  }
  if(curves.points.isEmpty()) {
    return false;
  }
  *out = curves;
  return true;
}

AltawrMonitorAccumulator::AltawrMonitorAccumulator(AltawrMonitorSetup setup)
  : setup_(setup)
{
}

AltawrMonitorSnapshot AltawrMonitorAccumulator::currentSnapshot() const
{
  AltawrMonitorSnapshot snapshot;
  snapshot.evaluations = evaluations_;
  snapshot.hasBest = hasBest_;
  snapshot.bestCost = bestCost_;
  snapshot.bestCostCurve = bestCostCurve_;
  snapshot.scatterCurve = scatterCurve_;
  if(setup_.plotSCurves && hasSCurves_) {
    snapshot.hasSCurves = true;
    snapshot.bestSCurves = bestSCurves_;
  }
  return snapshot;
}

std::optional<AltawrMonitorSnapshot> AltawrMonitorAccumulator::feed(
    quint64 evaluationIndex, bool success, std::optional<double> totalCost,
    bool improved, double bestCost, const AltawrRunoptSCurves* sCurves)
{
  ++evaluations_;
  if(success && totalCost.has_value()) {
    scatterCurve_.append({static_cast<double>(evaluationIndex), *totalCost});
  }
  if(improved) {
    bestCostCurve_.append({static_cast<double>(evaluationIndex), bestCost});
  }
  hasBest_ = hasBest_ || improved;
  if(improved) {
    bestCost_ = bestCost;
    if(setup_.plotSCurves && sCurves != nullptr) {
      hasSCurves_ = true;
      bestSCurves_ = *sCurves;
    }
  }
  // The throttle: publish exactly at every K-th committed evaluation.
  if(setup_.everyEvaluations > 0 &&
     evaluations_ % static_cast<quint64>(setup_.everyEvaluations) == 0) {
    return currentSnapshot();
  }
  return std::nullopt;
}

AltawrMonitorSnapshot AltawrMonitorAccumulator::flush() const
{
  AltawrMonitorSnapshot snapshot = currentSnapshot();
  snapshot.finalFlush = true;
  return snapshot;
}

bool altawrMonitorCostDatasetText(const AltawrMonitorSnapshot& snapshot,
                                  QString* text, QString* error)
{
  const QList<AltawrMonitorPoint>& best = snapshot.bestCostCurve;
  const QList<AltawrMonitorPoint>& scatter = snapshot.scatterCurve;
  if(best.isEmpty() && scatter.isEmpty()) {
    *error = QStringLiteral(
        "the live monitor has no successful evaluation yet; nothing to plot");
    return false;
  }
  // The two curves share the evaluation-index independent variable; every
  // x must be a strictly ascending 1-based index.
  double previous = 0.0;
  for(const AltawrMonitorPoint& point : best) {
    if(!(point.x > previous) || !std::isfinite(point.x) ||
        !std::isfinite(point.y)) {
      *error = QStringLiteral(
                   "the live best-cost curve is not strictly ascending or "
                   "carries a non-finite value at index %1")
                   .arg(QString::number(point.x, 'g', 17));
      return false;
    }
    previous = point.x;
  }
  previous = 0.0;
  for(const AltawrMonitorPoint& point : scatter) {
    if(!(point.x > previous) || !std::isfinite(point.x) ||
        !std::isfinite(point.y)) {
      *error = QStringLiteral(
                   "the live candidate scatter is not strictly ascending or "
                   "carries a non-finite value at index %1")
                   .arg(QString::number(point.x, 'g', 17));
      return false;
    }
    previous = point.x;
  }

  const int sampleCount = qMax(best.size(), scatter.size());
  QString out = QStringLiteral("<Qucs Dataset 0.0.18>\n");
  out += QStringLiteral("<indep evaluation %1>\n").arg(sampleCount);
  for(int index = 1; index <= sampleCount; ++index) {
    out += QStringLiteral("  ") + datasetNumber(static_cast<double>(index)) +
           QLatin1Char('\n');
  }
  out += QLatin1String("</indep>\n");
  for(const char* variable : {"cost.best", "cost.eval"}) {
    const bool bestCurve = variable[5] == 'b'; // "cost.best" vs "cost.eval"
    const QList<AltawrMonitorPoint>& curve = bestCurve ? best : scatter;
    out += QLatin1String("<dep ") + QLatin1String(variable) +
           QLatin1String(" evaluation>\n");
    for(const AltawrMonitorPoint& point : curve) {
      out += QLatin1String("  ") + datasetNumber(point.y) + QLatin1Char('\n');
    }
    out += QLatin1String("</dep>\n");
  }
  *text = out;
  return true;
}

bool altawrMonitorSDatasetText(const AltawrRunoptSCurves& curves,
                               QString* text, QString* error)
{
  if(curves.points.isEmpty()) {
    *error = QStringLiteral(
        "the live S curves of the current best are empty; nothing to plot");
    return false;
  }
  double previous = -std::numeric_limits<double>::infinity();
  for(int index = 0; index < curves.points.size(); ++index) {
    const AltawrRunoptSPoint& point = curves.points.at(index);
    if(!(point.frequencyHz > previous)) {
      *error = QStringLiteral(
                   "the live S-curve grid is not strictly ascending at "
                   "point %1 (%2 Hz)")
                   .arg(index + 1)
                   .arg(QString::number(point.frequencyHz, 'g', 17));
      return false;
    }
    previous = point.frequencyHz;
    for(std::size_t s = 0; s < point.s.size(); ++s) {
      if(!std::isfinite(point.s[s].real()) || !std::isfinite(point.s[s].imag())) {
        *error = QStringLiteral(
                     "the live S curves carry a non-finite value at point %1")
                     .arg(index + 1);
        return false;
      }
    }
  }

  QString out = QStringLiteral("<Qucs Dataset 0.0.18>\n");
  out += QStringLiteral("<indep frequency %1>\n").arg(curves.points.size());
  for(const AltawrRunoptSPoint& point : curves.points) {
    out += QStringLiteral("  ") + datasetNumber(point.frequencyHz) +
           QLatin1Char('\n');
  }
  out += QLatin1String("</indep>\n");
  for(int s = 0; s < 4; ++s) {
    QString variable = QLatin1String(SVariableNames[s]);
    variable += QLatin1String(".live");
    out += QLatin1String("<dep ") + variable +
           QLatin1String(" frequency>\n");
    for(const AltawrRunoptSPoint& point : curves.points) {
      out += QLatin1String("  ") +
             datasetComplex(point.s[static_cast<std::size_t>(s)]) +
             QLatin1Char('\n');
    }
    out += QLatin1String("</dep>\n");
  }
  *text = out;
  return true;
}

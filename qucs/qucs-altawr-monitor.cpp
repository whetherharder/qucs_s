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
  if(setup.enabled && std::isnan(setup.updateSeconds)) {
    *error = QStringLiteral("the live-monitor update interval must be a "
                            "finite number of seconds (0 or negative "
                            "disables the time-based publishes)");
    return false;
  }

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
  // The performance readout clock (the live project-graphs slice): starts
  // at the FIRST feed (the run's committed-evaluation clock, not the
  // construction time — an idle accumulator reports zeros).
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
  // The performance readout (the owner's requirement: «там же должно быть
  // указано число итераций в секунду» — mean and trailing-window rates
  // plus the elapsed wall time). rateSamples_ keeps (elapsedMs,
  // evaluations) per feed; the window is the trailing 10 s.
  if(runClock_.isValid() && !rateSamples_.isEmpty()) {
    const RateSample& last = rateSamples_.last();
    const double elapsed = last.elapsedMs / 1000.0;
    snapshot.elapsedSeconds = elapsed;
    if(elapsed > 0.0) {
      snapshot.meanEvalsPerSecond =
          static_cast<double>(last.evaluations) / elapsed;
    }
    const qint64 windowMs = 10 * 1000;
    const qint64 windowStart = last.elapsedMs - windowMs;
    qsizetype windowIndex = 0;
    while(windowIndex + 1 < rateSamples_.size() &&
          rateSamples_.at(windowIndex + 1).elapsedMs <= windowStart) {
      ++windowIndex;
    }
    const RateSample& base = rateSamples_.at(windowIndex);
    const double windowSeconds = (last.elapsedMs - base.elapsedMs) / 1000.0;
    if(windowSeconds > 0.0) {
      snapshot.windowEvalsPerSecond =
          static_cast<double>(last.evaluations - base.evaluations) /
          windowSeconds;
    }
  }
  return snapshot;
}

std::optional<AltawrMonitorSnapshot> AltawrMonitorAccumulator::feed(
    quint64 evaluationIndex, bool success, std::optional<double> totalCost,
    bool improved, double bestCost, const AltawrRunoptSCurves* sCurves)
{
  ++evaluations_;
  if(!runClock_.isValid()) {
    runClock_.start();
  }
  rateSamples_.append(
      {runClock_.elapsed(), static_cast<std::size_t>(evaluations_)});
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
  // The throttle: publish at every K-th committed evaluation OR when the
  // configured update interval has elapsed since the previous publish,
  // whichever comes first (the acceptance 6.2/6.3 "updates at the set
  // frequency": a 1 Hz setting yields ~1 Hz live graphs even between the
  // K-th evaluation boundaries).
  bool publish = setup_.everyEvaluations > 0 &&
                 evaluations_ % static_cast<quint64>(setup_.everyEvaluations) == 0;
  if(!publish && setup_.updateSeconds > 0.0) {
    if(!publishClock_.isValid()) {
      publishClock_.start();
    }
    publish = publishClock_.elapsed() >=
              static_cast<qint64>(setup_.updateSeconds * 1000.0);
  }
  if(publish) {
    if(publishClock_.isValid()) {
      publishClock_.restart();
    }
    return currentSnapshot();
  }
  return std::nullopt;
}

void AltawrMonitorAccumulator::adoptBestSCurves(
    const AltawrRunoptSCurves& curves)
{
  if(!setup_.plotSCurves || curves.points.isEmpty()) {
    return;
  }
  hasSCurves_ = true;
  bestSCurves_ = curves;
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

bool altawrLivePageDatasetText(const AltawrRunoptSCurves& curves,
                               const QStringList& expressions,
                               QString* text, QString* error)
{
  if(curves.points.isEmpty()) {
    *error = QStringLiteral(
        "the live S curves of the current best are empty; nothing to plot");
    return false;
  }
  if(expressions.isEmpty()) {
    *error = QStringLiteral("no trace expression requested; nothing to plot");
    return false;
  }

  // The supported trace spellings of the AltAWR project pages, resolved to
  // one of the four two-port S indices. Case-insensitive; the AWR page Eqn
  // names (dB21 = dB(S[2,1]) etc.), the VSWR ports and the raw/absolute
  // S(i,j) spellings of the certified measurement families.
  const auto sIndex = [](const QString& expression,
                         bool* ok) -> std::optional<int> {
    const QString normalized = expression.simplified().remove(QLatin1Char(' '));
    static const struct {
      const char* name;
      int index;
    } names[] = {
        {"dB11", AltawrS11Index}, {"dB21", AltawrS21Index},
        {"dB12", AltawrS12Index}, {"dB22", AltawrS22Index},
        {"VSWR1", AltawrS11Index}, {"VSWR2", AltawrS22Index},
        {"VSWR(1)", AltawrS11Index}, {"VSWR(2)", AltawrS22Index},
        {"VSWR(1,1)", AltawrS11Index}, {"VSWR(2,2)", AltawrS22Index},
        {"S(1,1)", AltawrS11Index}, {"S(2,1)", AltawrS21Index},
        {"S(1,2)", AltawrS12Index}, {"S(2,2)", AltawrS22Index},
        {"S[1,1]", AltawrS11Index}, {"S[2,1]", AltawrS21Index},
        {"S[1,2]", AltawrS12Index}, {"S[2,2]", AltawrS22Index},
        {"|S(1,1)|", AltawrS11Index}, {"|S(2,1)|", AltawrS21Index},
        {"|S(1,2)|", AltawrS12Index}, {"|S(2,2)|", AltawrS22Index},
        {"DB(|S(1,1)|)", AltawrS11Index}, {"DB(|S(2,1)|)", AltawrS21Index},
        {"DB(|S(1,2)|)", AltawrS12Index}, {"DB(|S(2,2)|)", AltawrS22Index},
    };
    for(const auto& candidate : names) {
      if(normalized.compare(QLatin1String(candidate.name),
                            Qt::CaseInsensitive) == 0) {
        *ok = true;
        return candidate.index;
      }
    }
    *ok = false;
    return std::nullopt;
  };

  struct TraceColumn {
    QString variable;                          // the dataset <dep> name
    QList<double> realValues;                  // real spellings
    QList<std::complex<double>> complexValues; // raw S(i,j) spellings
    bool complex = false;
  };
  QList<TraceColumn> columns;
  for(const QString& expression : expressions) {
    bool ok = false;
    const std::optional<int> index = sIndex(expression, &ok);
    if(!ok) {
      *error = QStringLiteral(
                   "the live project page traces '%1'; the supported live "
                   "spellings are dB11/dB21/dB12/dB22, VSWR1/VSWR2, S(i,j) "
                   "and |S(i,j)| / DB(|S(i,j)|)")
                   .arg(expression);
      return false;
    }
    TraceColumn column;
    column.variable = expression.simplified().remove(QLatin1Char(' '));
    column.complex = column.variable.startsWith(QLatin1String("S(")) ||
                     column.variable.startsWith(QLatin1String("S["));
    if(column.complex) {
      column.complexValues.reserve(curves.points.size());
      for(const AltawrRunoptSPoint& point : curves.points) {
        column.complexValues.append(
            point.s[static_cast<std::size_t>(*index)]);
      }
    } else {
      const bool isDb = column.variable.startsWith(QLatin1String("DB"),
                                                   Qt::CaseInsensitive) ||
                        column.variable.startsWith(QLatin1String("dB"),
                                                   Qt::CaseInsensitive);
      const bool isVswr = column.variable.startsWith(QLatin1String("VSWR"),
                                                     Qt::CaseInsensitive);
      column.realValues.reserve(curves.points.size());
      for(const AltawrRunoptSPoint& point : curves.points) {
        const std::complex<double>& s =
            point.s[static_cast<std::size_t>(*index)];
        const double magnitude = std::abs(s);
        if(isVswr) {
          // The VSWR of the port magnitude; the total reflection of a
          // penalty point (|S| = 1-1e-12) yields the huge one-way value
          // the diagram still draws (the AWR convention).
          const double denominator = 1.0 - std::min(magnitude, 1.0 - 1e-12);
          column.realValues.append((1.0 + magnitude) / denominator);
        } else if(isDb) {
          column.realValues.append(altawrSMagnitudeDb(s));
        } else {
          column.realValues.append(magnitude);
        }
      }
    }
    columns.append(std::move(column));
  }

  QString out = QStringLiteral("<Qucs Dataset 0.0.18>\n");
  out += QStringLiteral("<indep frequency %1>\n").arg(curves.points.size());
  for(const AltawrRunoptSPoint& point : curves.points) {
    out += QStringLiteral("  ") + datasetNumber(point.frequencyHz) +
           QLatin1Char('\n');
  }
  out += QLatin1String("</indep>\n");
  for(const TraceColumn& column : columns) {
    out += QLatin1String("<dep ") + column.variable +
           QLatin1String(" frequency>\n");
    if(column.complex) {
      for(const std::complex<double>& value : column.complexValues) {
        out += QLatin1String("  ") + datasetComplex(value) + QLatin1Char('\n');
      }
    } else {
      for(double value : column.realValues) {
        if(!std::isfinite(value)) {
          *error = QStringLiteral(
                       "the live project page dataset carries a non-finite "
                       "value for trace '%1'")
                       .arg(column.variable);
          return false;
        }
        out += QLatin1String("  ") + datasetNumber(value) + QLatin1Char('\n');
      }
    }
    out += QLatin1String("</dep>\n");
  }
  *text = out;
  return true;
}

/***************************************************************************
                           qucs-altawr-resultplot.cpp
                              ---------------------
    begin                : Mon Dec 14 2026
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

// Pure QtCore logic of the "AltAWR optimization results" view; see the
// header. The altawr core entry behind the curve collection is
// tools/e2e_core.hpp's evaluateCanonicalS (linked from ALTAWR_CORE_DIR),
// the same library the run itself uses.

#include "qucs-altawr-resultplot.hpp"

#include <QLatin1String>
#include <QStringList>

#include <tools/e2e_core.hpp>

#include <charconv>
#include <cmath>
#include <iterator>
#include <limits>
#include <system_error>

namespace {

// Signed scientific spelling of a double with full round-trip precision
// ("+1.14283615487786608e-01"), the dataset convention of the Qucs dataset
// files the diagram layer reads. Locale-independent (std::to_chars).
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

// The unsigned spelling of a non-negative magnitude ("5.00000000000000000e-01");
// the imaginary part of a complex dataset sample must be spelled WITHOUT its
// own sign after the 'j' ("+re+jim"): Graph::loadDatFile replaces the 'j'
// with the sign and parses the bare digits, so a second sign would make the
// parse stop and silently read zero.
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

// The dataset spelling of one complex sample: "+re+jim" / "+re-jim", the
// exact grammar Graph::loadDatFile parses (the 'j' sits between the sign and
// the unsigned magnitude); a zero imaginary part spells the real part only.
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

// Appends one <dep> block of the stage curve for the given matrix index.
void appendDepBlock(QString& out, const AltawrRunoptSCurves& curves,
                    int sIndex, const char* stageSuffix)
{
  QString variable = QLatin1String(SVariableNames[sIndex]);
  variable += QLatin1String(stageSuffix);
  out += QLatin1String("<dep ") + variable + QLatin1String(" frequency>\n");
  for(const AltawrRunoptSPoint& point : curves.points) {
    out += QLatin1String("  ") + datasetComplex(point.s[static_cast<std::size_t>(sIndex)]) +
           QLatin1Char('\n');
  }
  out += QLatin1String("</dep>\n");
}

// Shared validation of altawrResultDatasetText: named fail-fasts before any
// text is produced.
bool validateCurves(const AltawrRunoptSCurves& before,
                    const AltawrRunoptSCurves& after, QString* error)
{
  if(before.points.isEmpty()) {
    *error = QStringLiteral(
        "the initial-value S curves are empty; nothing to plot");
    return false;
  }
  if(after.points.isEmpty()) {
    *error = QStringLiteral(
        "the optimized-value S curves are empty; nothing to plot");
    return false;
  }
  if(before.points.size() != after.points.size()) {
    *error = QStringLiteral(
                 "the before/after grids differ in length (%1 vs %2 points)")
                 .arg(before.points.size())
                 .arg(after.points.size());
    return false;
  }
  double previous = -std::numeric_limits<double>::infinity();
  for(int index = 0; index < before.points.size(); ++index) {
    const AltawrRunoptSPoint& beforePoint = before.points.at(index);
    const AltawrRunoptSPoint& afterPoint = after.points.at(index);
    if(!(beforePoint.frequencyHz > previous)) {
      *error = QStringLiteral(
                   "the frequency grid is not strictly ascending at point %1 (%2 Hz)")
                   .arg(index + 1)
                   .arg(QString::number(beforePoint.frequencyHz, 'g', 17));
      return false;
    }
    previous = beforePoint.frequencyHz;
    if(beforePoint.frequencyHz != afterPoint.frequencyHz) {
      *error = QStringLiteral(
                   "the before/after grids differ at point %1 (%2 vs %3 Hz)")
                   .arg(index + 1)
                   .arg(QString::number(beforePoint.frequencyHz, 'g', 17),
                        QString::number(afterPoint.frequencyHz, 'g', 17));
      return false;
    }
    for(std::size_t s = 0; s < beforePoint.s.size(); ++s) {
      for (const double part : {beforePoint.s[s].real(), beforePoint.s[s].imag(),
                                afterPoint.s[s].real(), afterPoint.s[s].imag()}) {
        if(!std::isfinite(part)) {
          *error = QStringLiteral(
                       "the curves carry a non-finite S value at point %1")
                       .arg(index + 1);
          return false;
        }
      }
    }
  }
  return true;
}

// One evaluation of one canonical JSON through the altawr core's shared
// evaluateCanonicalS entry, mapped onto the pure curve struct. Throws; the
// caller names the stage in its message.
AltawrRunoptSCurves evaluateStage(const QString& path, double gridStartHz,
                                  double gridStopHz, quint64 gridPoints)
{
  const altawr::engine::EvaluationResult result =
      altawr::tools::evaluateCanonicalS(
          std::filesystem::path(path.toStdString()), gridStartHz, gridStopHz,
          static_cast<std::uint64_t>(gridPoints));
  AltawrRunoptSCurves curves;
  curves.points.reserve(static_cast<int>(result.points.size()));
  for(const altawr::engine::SParameterPoint& point : result.points) {
    AltawrRunoptSPoint out;
    out.frequencyHz = point.frequency_hz;
    if(point.s.portCount() != 2) {
      throw std::runtime_error(
          "the evaluation returned " +
          std::to_string(point.s.portCount()) +
          "-port S parameters; the results view plots two-port curves");
    }
    out.s[AltawrS11Index] = point.s11();
    out.s[AltawrS21Index] = point.s21();
    out.s[AltawrS12Index] = point.s12();
    out.s[AltawrS22Index] = point.s22();
    curves.points.append(out);
  }
  return curves;
}

} // namespace

double altawrSMagnitudeDb(const std::complex<double>& s)
{
  const double magnitude = std::abs(s);
  if(magnitude <= 0.0) {
    return -std::numeric_limits<double>::infinity();
  }
  return 20.0 * std::log10(magnitude);
}

bool altawrCollectResultCurves(const QString& canonicalBeforePath,
                               const QString& canonicalAfterPath,
                               double gridStartHz, double gridStopHz,
                               quint64 gridPoints,
                               AltawrRunoptSCurves* before,
                               AltawrRunoptSCurves* after, QString* error)
{
  try {
    *before = evaluateStage(canonicalBeforePath, gridStartHz, gridStopHz,
                            gridPoints);
  } catch(const std::exception& e) {
    *error = QStringLiteral("S-curve evaluation of the initial schematic "
                            "failed: %1")
                 .arg(QString::fromUtf8(e.what()));
    return false;
  }
  try {
    *after = evaluateStage(canonicalAfterPath, gridStartHz, gridStopHz,
                           gridPoints);
  } catch(const std::exception& e) {
    *error = QStringLiteral("S-curve evaluation of the optimized schematic "
                            "failed: %1")
                 .arg(QString::fromUtf8(e.what()));
    return false;
  }
  return true;
}

bool altawrResultDatasetText(const AltawrRunoptSCurves& before,
                             const AltawrRunoptSCurves& after,
                             QString* text, QString* error)
{
  if(!validateCurves(before, after, error)) {
    return false;
  }

  QString out = QStringLiteral("<Qucs Dataset 0.0.18>\n");
  out += QStringLiteral("<indep frequency %1>\n").arg(before.points.size());
  for(const AltawrRunoptSPoint& point : before.points) {
    out += QStringLiteral("  ") + datasetNumber(point.frequencyHz) +
           QLatin1Char('\n');
  }
  out += QLatin1String("</indep>\n");
  static const char* Stages[] = {".opt_before", ".opt_after"};
  for(int stage = 0; stage < 2; ++stage) {
    const AltawrRunoptSCurves& curves = (stage == 0) ? before : after;
    for(int s = 0; s < 4; ++s) {
      appendDepBlock(out, curves, s, Stages[stage]);
    }
  }
  *text = out;
  return true;
}

QStringList altawrResultLegendLabels()
{
  QStringList labels;
  for(const char* variable : SVariableNames) {
    labels.append(QStringLiteral("%1 before").arg(QLatin1String(variable)));
  }
  for(const char* variable : SVariableNames) {
    labels.append(QStringLiteral("%1 after").arg(QLatin1String(variable)));
  }
  return labels;
}

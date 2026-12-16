/***************************************************************************
                           qucs-altawr-goalvis.cpp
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

// Pure QtCore mapping of the AltAWR optimization goals onto the visual
// elements of the AltAWR plot panels; see the header for the design.

#include "qucs-altawr-goalvis.hpp"

#include <QLatin1String>
#include <QSet>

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

// The unsigned spelling of a non-negative magnitude; the imaginary part of
// a complex dataset sample must be spelled WITHOUT its own sign after the
// 'j' (Graph::loadDatFile replaces the 'j' with the sign and parses the
// bare digits, so a second sign would make the parse stop and silently
// read zero).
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

// Shortest-round-trip plain decimal of a goal number in the legend label
// (the report dialog's number idiom).
QString goalNumberText(double value)
{
  return QString::number(value, 'g', 10);
}

} // namespace

AltawrGoalPanelKind altawrGoalPanelKind(const AltawrRunoptGoal& goal)
{
  switch(goal.kind) {
  case AltawrRunoptGoalKind::SMagnitude:
    return goal.db ? AltawrGoalPanelKind::SMagnitudeDb
                   : AltawrGoalPanelKind::SMagnitudeLinear;
  case AltawrRunoptGoalKind::Vswr:
    return goal.db ? AltawrGoalPanelKind::VswrDb
                   : AltawrGoalPanelKind::VswrLinear;
  case AltawrRunoptGoalKind::Angle:
    break; // the angle family has no dB form; the flag is ignored
  }
  return AltawrGoalPanelKind::Angle;
}

QString altawrGoalPanelLabel(AltawrGoalPanelKind kind)
{
  switch(kind) {
  case AltawrGoalPanelKind::SMagnitudeLinear:
    return QStringLiteral("|S|");
  case AltawrGoalPanelKind::SMagnitudeDb:
    return QStringLiteral("|S|, dB");
  case AltawrGoalPanelKind::VswrLinear:
    return QStringLiteral("VSWR");
  case AltawrGoalPanelKind::VswrDb:
    return QStringLiteral("VSWR, dB");
  case AltawrGoalPanelKind::Angle:
    break;
  }
  return QStringLiteral("Ang, rad");
}

bool altawrGoalPanelIsDb(AltawrGoalPanelKind kind)
{
  return kind == AltawrGoalPanelKind::SMagnitudeDb ||
         kind == AltawrGoalPanelKind::VswrDb;
}

int altawrGoalRuleStyle(AltawrRunoptRule rule)
{
  switch(rule) {
  case AltawrRunoptRule::Equal:
    return 0; // GRAPHSTYLE_SOLID
  case AltawrRunoptRule::LessThan:
    return 1; // GRAPHSTYLE_DASH
  case AltawrRunoptRule::GreaterThan:
    break;
  }
  return 3; // GRAPHSTYLE_DASH_DOT
}

int altawrGoalColor(int goalIndex)
{
  // Six fixed colors distinct from the S-parameter curve colors (blue,
  // red, green, magenta) and the live cost curves (dark red, blue).
  static const int palette[] = {
      0xe06000, // orange
      0x008080, // teal
      0x8000c0, // purple
      0x806000, // olive
      0x0060a0, // steel blue
      0xa00050, // maroon
  };
  static constexpr int paletteSize =
      static_cast<int>(sizeof(palette) / sizeof(palette[0]));
  const int index = goalIndex % paletteSize;
  return palette[index >= 0 ? index : index + paletteSize];
}

QString altawrGoalMeasurementSpelling(const AltawrRunoptGoal& goal)
{
  switch(goal.kind) {
  case AltawrRunoptGoalKind::SMagnitude:
    return goal.db
               ? QStringLiteral("DB(|S(%1,%2)|)")
                     .arg(goal.rowPort)
                     .arg(goal.columnPort)
               : QStringLiteral("|S(%1,%2)|")
                     .arg(goal.rowPort)
                     .arg(goal.columnPort);
  case AltawrRunoptGoalKind::Vswr:
    return goal.db ? QStringLiteral("DB(VSWR(%1))").arg(goal.rowPort)
                   : QStringLiteral("VSWR(%1)").arg(goal.rowPort);
  case AltawrRunoptGoalKind::Angle:
    break;
  }
  return QStringLiteral("Ang(S(%1,%2))").arg(goal.rowPort).arg(goal.columnPort);
}

QString altawrGoalLegendLabel(const AltawrRunoptGoal& goal, int goalIndex)
{
  QString ruleGlyph;
  QString unitSuffix;
  switch(goal.rule) {
  case AltawrRunoptRule::Equal:
    ruleGlyph = QStringLiteral("=");
    break;
  case AltawrRunoptRule::LessThan:
    ruleGlyph = QStringLiteral("<");
    break;
  case AltawrRunoptRule::GreaterThan:
    ruleGlyph = QStringLiteral(">");
    break;
  }
  switch(altawrGoalPanelKind(goal)) {
  case AltawrGoalPanelKind::SMagnitudeDb:
  case AltawrGoalPanelKind::VswrDb:
    unitSuffix = QStringLiteral(" dB");
    break;
  case AltawrGoalPanelKind::Angle:
    unitSuffix = QStringLiteral(" rad");
    break;
  case AltawrGoalPanelKind::SMagnitudeLinear:
  case AltawrGoalPanelKind::VswrLinear:
    break;
  }
  return QStringLiteral("G%1: %2 %3 %4%5 (weight %6)")
      .arg(goalIndex + 1)
      .arg(altawrGoalMeasurementSpelling(goal), ruleGlyph,
           goalNumberText(goal.target), unitSuffix,
           goalNumberText(goal.weight));
}

QString altawrGoalIndepVariable(int goalIndex)
{
  return QStringLiteral("goalfreq%1").arg(goalIndex + 1);
}

QString altawrGoalTargetVariable(int goalIndex)
{
  return QStringLiteral("goal.%1.target").arg(goalIndex + 1);
}

double altawrGoalTargetDatasetValue(const AltawrRunoptGoal& goal, double target)
{
  if(altawrGoalPanelIsDb(altawrGoalPanelKind(goal))) {
    // The log-axis dB convention: the dataset carries the linear magnitude,
    // the axis renders 20*log10 with dB tick labels (the results view's
    // Axis::dbUnits idiom).
    return std::pow(10.0, target / 20.0);
  }
  return target;
}

AltawrGoalTargetLine altawrGoalTargetLine(const AltawrRunoptGoal& goal,
                                          double gridStartHz,
                                          double gridStopHz)
{
  AltawrGoalTargetLine line;
  // The goal's own window (W-G-2): the explicit per-goal range when set,
  // else the run grid (the historical whole-grid window).
  line.x1 = goal.hasFrequencyRange ? goal.rangeStartHz : gridStartHz;
  line.x2 = goal.hasFrequencyRange ? goal.rangeStopHz : gridStopHz;
  line.y1 = altawrGoalTargetDatasetValue(goal, goal.target);
  // A sloped goal interpolates target -> target_stop over the goal window,
  // so the stop endpoint sits at the window's stop bound (the run grid's
  // stop for a whole-grid goal). A degenerate slope (target_stop == target)
  // is horizontal, exactly like the objective layer's degenerate-slope rule.
  line.y2 = goal.slopedTarget
                ? altawrGoalTargetDatasetValue(goal, goal.targetStop)
                : line.y1;
  return line;
}

double altawrGoalPanelMeasurement(const AltawrRunoptGoal& goal,
                                  const std::complex<double>& s)
{
  const double magnitude = std::abs(s);
  switch(altawrGoalPanelKind(goal)) {
  case AltawrGoalPanelKind::SMagnitudeLinear:
  case AltawrGoalPanelKind::SMagnitudeDb:
    // The magnitude families feed the dataset the linear magnitude (a dB
    // panel's log axis renders it as 20*log10 with dB tick labels).
    return magnitude;
  case AltawrGoalPanelKind::VswrLinear:
  case AltawrGoalPanelKind::VswrDb: {
    // The clamped AWR VSWR (mirrors the core's vswrFromMagnitude exactly,
    // golden-verified in run objective-ext-20261214): VSWR = (1+|S|)/(1-|S|)
    // with the +/-1e15 clamp; the clamp sign follows the computed ratio's
    // sign, so a magnitude exactly at 1 yields the positive clamp.
    const double ratio = (1.0 + magnitude) / (1.0 - magnitude);
    if(std::abs(ratio) <= 1.0e15) {
      return ratio;
    }
    return std::copysign(1.0e15, ratio);
  }
  case AltawrGoalPanelKind::Angle:
    break;
  }
  // AWR Ang(S(i,j)): the wrapped angle in (-pi, pi] (atan2 semantics).
  return std::arg(s);
}

bool altawrGoalHasPlottableSample(const AltawrRunoptGoal& goal)
{
  if(goal.kind == AltawrRunoptGoalKind::Vswr) {
    return goal.rowPort >= 1 && goal.rowPort <= 2;
  }
  return goal.rowPort >= 1 && goal.rowPort <= 2 && goal.columnPort >= 1 &&
         goal.columnPort <= 2;
}

std::complex<double> altawrGoalSample(const AltawrRunoptGoal& goal,
                                      const std::complex<double>& s11,
                                      const std::complex<double>& s21,
                                      const std::complex<double>& s12,
                                      const std::complex<double>& s22)
{
  // VSWR-style measurements read |S(row,row)| and ignore the column port
  // exactly like AWR ignores the second VSWR argument.
  if(goal.kind == AltawrRunoptGoalKind::Vswr) {
    return goal.rowPort == 2 ? s22 : s11;
  }
  if(goal.rowPort == 2) {
    return goal.columnPort == 1 ? s21 : s22;
  }
  return goal.columnPort == 1 ? s11 : s12;
}

QString altawrGoalCurveVariable(const AltawrRunoptGoal& goal,
                                const QString& variableSuffix)
{
  switch(altawrGoalPanelKind(goal)) {
  case AltawrGoalPanelKind::SMagnitudeLinear:
  case AltawrGoalPanelKind::SMagnitudeDb:
    return QStringLiteral("S[%1,%2]%3")
        .arg(goal.rowPort)
        .arg(goal.columnPort)
        .arg(variableSuffix);
  case AltawrGoalPanelKind::VswrLinear:
  case AltawrGoalPanelKind::VswrDb:
    return QStringLiteral("vswr%1%2")
        .arg(goal.rowPort)
        .arg(variableSuffix);
  case AltawrGoalPanelKind::Angle:
    break;
  }
  return QStringLiteral("ang[%1,%2]%3")
      .arg(goal.rowPort)
      .arg(goal.columnPort)
      .arg(variableSuffix);
}

QList<int> altawrGoalIndicesForPanel(AltawrGoalPanelKind kind,
                                     const QList<AltawrRunoptGoal>& goals)
{
  QList<int> routed;
  for(int index = 0; index < goals.size(); ++index) {
    if(altawrGoalPanelKind(goals.at(index)) == kind) {
      routed.append(index);
    }
  }
  return routed;
}

bool altawrPanelHasGoals(AltawrGoalPanelKind kind,
                         const QList<AltawrRunoptGoal>& goals)
{
  return !altawrGoalIndicesForPanel(kind, goals).isEmpty();
}

bool altawrGoalTargetBlocksText(AltawrGoalPanelKind kind,
                                const QList<AltawrRunoptGoal>& goals,
                                double gridStartHz, double gridStopHz,
                                QString* blocks, QString* error)
{
  QString out;
  const QList<int> routed = altawrGoalIndicesForPanel(kind, goals);
  for(int goalIndex : routed) {
    const AltawrRunoptGoal& goal = goals.at(goalIndex);
    if(!qIsFinite(goal.target) || !qIsFinite(goal.targetStop)) {
      *error = QStringLiteral("goal %1 carries a non-finite target")
                   .arg(goalIndex + 1);
      return false;
    }
    const AltawrGoalTargetLine line =
        altawrGoalTargetLine(goal, gridStartHz, gridStopHz);
    // Three collinear points (the window midpoint interpolates the two
    // endpoint targets exactly): the diagram layer's line pipeline carries
    // a marker heuristic that collapses any two-point line graph, so the
    // third point keeps the segment drawable. The middle dataset value is
    // the exact interpolation in the panel's RENDERED space: the arithmetic
    // midpoint for the linear panels, the geometric midpoint (whose
    // logarithm is the dB midpoint) for the dB panels — both render exactly
    // on the straight line between the two endpoint positions.
    const double midFrequency =
        0.5 * (line.x1 + line.x2);
    const double midValue = altawrGoalPanelIsDb(kind)
                                ? std::sqrt(line.y1 * line.y2)
                                : 0.5 * (line.y1 + line.y2);
    out += QStringLiteral("<indep %1 3>\n")
               .arg(altawrGoalIndepVariable(goalIndex));
    out += QStringLiteral("  ") + datasetNumber(line.x1) + QLatin1Char('\n');
    out += QStringLiteral("  ") + datasetNumber(midFrequency) +
           QLatin1Char('\n');
    out += QStringLiteral("  ") + datasetNumber(line.x2) + QLatin1Char('\n');
    out += QLatin1String("</indep>\n");
    out += QLatin1String("<dep ") + altawrGoalTargetVariable(goalIndex) +
           QLatin1Char(' ') + altawrGoalIndepVariable(goalIndex) +
           QLatin1String(">\n");
    out += QStringLiteral("  ") + datasetNumber(line.y1) + QLatin1Char('\n');
    out += QStringLiteral("  ") + datasetNumber(midValue) + QLatin1Char('\n');
    out += QStringLiteral("  ") + datasetNumber(line.y2) + QLatin1Char('\n');
    out += QLatin1String("</indep>\n");
  }
  *blocks = out;
  return true;
}

bool altawrGoalPanelDatasetText(AltawrGoalPanelKind kind,
                                const QList<AltawrRunoptGoal>& goals,
                                double gridStartHz, double gridStopHz,
                                const QList<AltawrGoalPanelStage>& stages,
                                QString* text, QString* error)
{
  const QList<int> routed = altawrGoalIndicesForPanel(kind, goals);
  if(routed.isEmpty()) {
    *error = QStringLiteral("the goal panel has no routed goals");
    return false;
  }
  QList<AltawrRunoptGoal> routedGoals;
  for(int index : routed) {
    routedGoals.append(goals.at(index));
  }

  // The curve grid: the first stage carrying curves defines it; every
  // later curve stage must agree. Without curve data the two-point run
  // grid backs the panel (the goal lines still draw).
  const AltawrRunoptSCurves* gridCurves = nullptr;
  for(const AltawrGoalPanelStage& stage : stages) {
    if(stage.curves != nullptr && !stage.curves->points.isEmpty()) {
      if(gridCurves == nullptr) {
        gridCurves = stage.curves;
      } else if(gridCurves->points.size() != stage.curves->points.size()) {
        *error = QStringLiteral("the panel's curve grids disagree in length "
                                "(%1 vs %2 points)")
                     .arg(gridCurves->points.size())
                     .arg(stage.curves->points.size());
        return false;
      }
    }
  }

  QString out = QStringLiteral("<Qucs Dataset 0.0.18>\n");
  if(gridCurves != nullptr) {
    double previous = -std::numeric_limits<double>::infinity();
    for(int index = 0; index < gridCurves->points.size(); ++index) {
      const AltawrRunoptSPoint& point = gridCurves->points.at(index);
      if(!(point.frequencyHz > previous)) {
        *error = QStringLiteral("the panel's curve grid is not strictly "
                                "ascending at point %1 (%2 Hz)")
                     .arg(index + 1)
                     .arg(QString::number(point.frequencyHz, 'g', 17));
        return false;
      }
      previous = point.frequencyHz;
      for(std::size_t s = 0; s < point.s.size(); ++s) {
        if(!std::isfinite(point.s[s].real()) ||
            !std::isfinite(point.s[s].imag())) {
          *error = QStringLiteral(
                       "the panel's curve data carries a non-finite S value "
                       "at point %1")
                       .arg(index + 1);
          return false;
        }
      }
    }
    out += QStringLiteral("<indep frequency %1>\n").arg(gridCurves->points.size());
    for(const AltawrRunoptSPoint& point : gridCurves->points) {
      out += QStringLiteral("  ") + datasetNumber(point.frequencyHz) +
             QLatin1Char('\n');
    }
    out += QLatin1String("</indep>\n");
  } else {
    if(!qIsFinite(gridStartHz) || !qIsFinite(gridStopHz)) {
      *error = QStringLiteral("the run grid endpoints are not finite");
      return false;
    }
    out += QStringLiteral("<indep frequency 2>\n");
    out += QStringLiteral("  ") + datasetNumber(gridStartHz) + QLatin1Char('\n');
    out += QStringLiteral("  ") + datasetNumber(gridStopHz) + QLatin1Char('\n');
    out += QLatin1String("</indep>\n");
  }

  // The measured curve of each routed goal with a plottable sample, per
  // stage, deduplicated by variable name (two goals sharing the same
  // ports on the same panel spell one block; each goal still gets its own
  // graph on the same data).
  QSet<QString> spelled;
  for(const AltawrGoalPanelStage& stage : stages) {
    if(stage.curves == nullptr || stage.curves->points.isEmpty()) {
      continue; // a stage without curves contributes nothing
    }
    for(const AltawrRunoptGoal& goal : routedGoals) {
      if(!altawrGoalHasPlottableSample(goal)) {
        continue; // the target line still draws; no measured curve exists
      }
      const QString variable =
          altawrGoalCurveVariable(goal, stage.variableSuffix);
      if(spelled.contains(variable)) {
        continue;
      }
      spelled.insert(variable);
      out += QLatin1String("<dep ") + variable +
             QLatin1String(" frequency>\n");
      const bool complexSpelling =
          kind == AltawrGoalPanelKind::SMagnitudeLinear ||
          kind == AltawrGoalPanelKind::SMagnitudeDb;
      for(const AltawrRunoptSPoint& point : stage.curves->points) {
        const std::complex<double> sample = altawrGoalSample(
            goal, point.s[0], point.s[1], point.s[2], point.s[3]);
        if(complexSpelling) {
          out += QStringLiteral("  ") + datasetComplex(sample) +
                 QLatin1Char('\n');
        } else {
          const double value = altawrGoalPanelMeasurement(goal, sample);
          out += QStringLiteral("  ") + datasetNumber(value) +
                 QLatin1Char('\n');
        }
      }
      out += QLatin1String("</dep>\n");
    }
  }

  // The target lines: one two-point pair per routed goal, numbered by the
  // goal's one-based position in the run's goal list (the flat goal spells
  // the same dataset value twice, the sloped goal the two endpoint
  // targets).
  QString blocks;
  if(!altawrGoalTargetBlocksText(kind, goals, gridStartHz, gridStopHz,
                                 &blocks, error)) {
    return false;
  }
  out += blocks;
  *text = out;
  return true;
}

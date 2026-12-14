/***************************************************************************
                             qucs-altawr-bridge.cpp
                              ---------------------
    begin                : Sat Dec 13 2026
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

#include "qucs-altawr-bridge.hpp"

#if ALTAWR_BRIDGE
#include <QFile>
#include <QList>
#include <QRegularExpression>
#include <QStringList>
#include <QtGlobal>

#include <cmath>
#include <stdexcept>
#include <variant>

// The altawr repository headers are reached via its src/ include directory,
// e.g. <core/qucs_s_importer.hpp> for src/core/qucs_s_importer.hpp.
#include <core/circuit.hpp>
#include <core/qucs_s_importer.hpp>

#include "qucs-altawr-canonical.hpp"

// The fork-native "Opt" optimization marking (a trailing string property on
// L/C/R/MLIN components, edited in the properties dialog; MLIN carries a
// second "OptL" property for its length) travels through the schematic file.
// This export lifts it into the canonical parameter_metadata: the Opt
// property pairs are stripped from the schematic text (the altawr core
// importer keeps parsing the upstream property profile), the schematic is
// imported, and the markings are re-attached as metadata before writing.
//
// Mapping (mirrors the bridge element identity, see qucs-altawr-canonical.hpp):
//   component model "L"    property index 0 ("L") -> parameter "L", henry
//   component model "C"    property index 0 ("C") -> parameter "C", farad
//   component model "R"    property index 0 ("R") -> parameter "R", ohm
//   component model "MLIN" property index 1 ("W") -> parameter "W", meter
//                          property index 2 ("L") -> parameter "L", meter
//                          (the "Opt" pair marks W, the "OptL" pair marks L)
//
// Grammar of the Opt text — the single source of truth for the marking
// (the nominal shown in the metadata is the component's current parameter
// value at export time):
//   ""                       not optimized, no metadata (schematics without
//                            the property export byte-compatibly as before)
//   "#min nominal max"       bounded optimization; three quantities in the
//                            parameter's unit with an optional SI prefix and
//                            unit letters ("8n", "15.53nH", "0.5mm"); all
//                            three share one display unit; min <= max and
//                            the current value must lie inside the bounds
//   "\"                      unbounded optimization ("bounded":false)
//   anything else            fail fast with an error naming the component;
//                            no JSON is written

namespace {

struct OptTargetInfo {
  const char* model;      // component Model in the schematic
  const char* parameter;  // canonical parameter name
  const char* baseSuffix; // display unit base spelling ("H", "F", "Ohm", "m")
  altawr::core::Unit unit;
};

// The (model, parameter) pair identifies the marking target: MLIN carries two
// ("Opt" marks W, "OptL" marks L), every other model one.
const OptTargetInfo* optTargetForMark(const QString& model,
                                      const QString& parameter)
{
  static const QList<OptTargetInfo> targets = {
      {"L", "L", "H", altawr::core::Unit::henry},
      {"C", "C", "F", altawr::core::Unit::farad},
      {"R", "R", "Ohm", altawr::core::Unit::ohm},
      {"MLIN", "W", "m", altawr::core::Unit::meter},
      {"MLIN", "L", "m", altawr::core::Unit::meter},
  };
  for (const OptTargetInfo& candidate : targets) {
    if (model == QLatin1String(candidate.model) &&
        parameter == QLatin1String(candidate.parameter)) {
      return &candidate;
    }
  }
  return nullptr;
}

// One quantity of an Opt text or property value: the number as spelled (in
// prefix units) and its SI expansion.
struct OptQuantity {
  double displayValue = 0.0;
  double prefixFactor = 1.0;
  double siValue = 0.0;
  QString prefix; // "" or a single SI prefix letter, as spelled
};

// Parses one quantity spelling like "8n", "15.53nH", "0.5mm", "30" against
// the parameter's base unit suffix. Spaces are ignored ("15.53 nH"). The
// optional letters after the SI prefix must spell the base suffix
// (case-insensitive): "8n" and "8nH" are both fine for henry, "8nF" is not.
bool parseOptQuantity(const QString& rawToken, const QString& baseSuffix,
                      OptQuantity* out, QString* errorDetail)
{
  QString token = rawToken;
  token.remove(QLatin1Char(' '));

  int position = 0;
  if (position < token.size() &&
      (token.at(position) == QLatin1Char('+') ||
       token.at(position) == QLatin1Char('-'))) {
    ++position;
  }
  int digits = 0;
  while (position < token.size() && token.at(position).isDigit()) {
    ++position;
    ++digits;
  }
  if (position < token.size() && token.at(position) == QLatin1Char('.')) {
    ++position;
    while (position < token.size() && token.at(position).isDigit()) {
      ++position;
      ++digits;
    }
  }
  if (digits == 0) {
    *errorDetail = QObject::tr("'%1' is not a number").arg(rawToken.trimmed());
    return false;
  }
  if (position < token.size() &&
      (token.at(position) == QLatin1Char('e') ||
       token.at(position) == QLatin1Char('E'))) {
    int exponentEnd = position + 1;
    if (exponentEnd < token.size() &&
        (token.at(exponentEnd) == QLatin1Char('+') ||
         token.at(exponentEnd) == QLatin1Char('-'))) {
      ++exponentEnd;
    }
    int exponentDigits = 0;
    while (exponentEnd < token.size() && token.at(exponentEnd).isDigit()) {
      ++exponentEnd;
      ++exponentDigits;
    }
    if (exponentDigits > 0) position = exponentEnd;
  }

  bool numberOk = false;
  const double number = token.left(position).toDouble(&numberOk);
  const QString tail = token.mid(position);
  double factor = 1.0;
  QString prefix;
  if (!tail.isEmpty()) {
    switch (tail.at(0).toLatin1()) {
    case 'T': factor = 1e12; break;
    case 'G': factor = 1e9; break;
    case 'M': factor = 1e6; break;
    case 'k': factor = 1e3; break;
    case 'c': factor = 1e-2; break;
    case 'm': factor = 1e-3; break;
    case 'u': factor = 1e-6; break;
    case 'n': factor = 1e-9; break;
    case 'p': factor = 1e-12; break;
    case 'f': factor = 1e-15; break;
    default:
      *errorDetail = QObject::tr("'%1' does not start with a known SI prefix")
                         .arg(rawToken.trimmed());
      return false;
    }
    prefix = tail.at(0);
    const QString unitTail = tail.mid(1);
    if (!unitTail.isEmpty() &&
        unitTail.compare(baseSuffix, Qt::CaseInsensitive) != 0) {
      *errorDetail = QObject::tr("'%1' carries unit \"%2\", but the parameter "
                                 "unit is \"%3\"")
                         .arg(rawToken.trimmed(), unitTail, baseSuffix);
      return false;
    }
  }
  const double si = number * factor;
  if (!qIsFinite(number) || !qIsFinite(si)) {
    *errorDetail = QObject::tr("'%1' is not a finite quantity")
                       .arg(rawToken.trimmed());
    return false;
  }
  out->displayValue = number;
  out->prefixFactor = factor;
  out->siValue = si;
  out->prefix = prefix;
  return true;
}

// Parses the Opt text of one marking into canonical metadata. Throws
// std::runtime_error with a message naming the component on any problem.
altawr::core::ParameterMetadata buildOptMetadata(const AltawrOptMark& mark,
                                                 double liveSi,
                                                 const OptTargetInfo& target)
{
  const QString baseSuffix = QLatin1String(target.baseSuffix);
  const QString optText = mark.optText.trimmed();
  const QString what = QStringLiteral("component %1").arg(mark.componentName);
  const auto fail = [&what, &optText](const QString& detail) {
    throw std::runtime_error(QObject::tr("%1: malformed AltAWR Opt property "
                                         "\"%2\": %3")
                                 .arg(what, optText, detail)
                                 .toStdString());
  };

  altawr::core::ParameterMetadata metadata;
  metadata.name = target.parameter;

  altawr::core::OptimizationMetadata optimization;
  optimization.optimize = true;
  optimization.tune = false;

  if (optText == QLatin1String("\\")) {
    // Unbounded: bounds carry no information and are omitted from the
    // canonical JSON. The display entry spells the current value in
    // component units when the value text allows it.
    optimization.bounded = false;
    OptQuantity live;
    QString detail;
    if (parseOptQuantity(mark.propertyText, baseSuffix, &live, &detail)) {
      metadata.display = altawr::core::DisplayReal{
          live.displayValue, (live.prefix + baseSuffix).toStdString()};
    } else {
      metadata.display =
          altawr::core::DisplayReal{liveSi, baseSuffix.toStdString()};
    }
  } else if (optText.startsWith(QLatin1Char('#'))) {
    // Bounded: "#min nominal max" (the '#' may also stand alone before the
    // minimum). The bounds come from the text; the nominal in the metadata
    // is the current parameter value at export time.
    const QStringList parts =
        optText.split(QRegularExpression(QStringLiteral("\\s+")),
                      Qt::SkipEmptyParts);
    QString minToken;
    QString nominalToken;
    QString maxToken;
    if (parts.size() == 4 && parts.first() == QLatin1String("#")) {
      minToken = parts.at(1);
      nominalToken = parts.at(2);
      maxToken = parts.at(3);
    } else if (parts.size() == 3 && parts.first().size() > 1) {
      minToken = parts.first().mid(1);
      nominalToken = parts.at(1);
      maxToken = parts.at(2);
    } else {
      fail(QObject::tr("expected '#min nominal max'"));
    }
    OptQuantity minimum;
    OptQuantity nominal;
    OptQuantity maximum;
    QString detail;
    if (!parseOptQuantity(minToken, baseSuffix, &minimum, &detail) ||
        !parseOptQuantity(nominalToken, baseSuffix, &nominal, &detail) ||
        !parseOptQuantity(maxToken, baseSuffix, &maximum, &detail)) {
      fail(detail);
    }
    if (minimum.prefix != nominal.prefix || minimum.prefix != maximum.prefix) {
      fail(QObject::tr("all three bounds must share one display unit (got "
                       "prefixes \"%1\", \"%2\", \"%3\")")
               .arg(minimum.prefix, nominal.prefix, maximum.prefix));
    }
    if (minimum.siValue > nominal.siValue || nominal.siValue > maximum.siValue) {
      fail(QObject::tr("bounds require min <= nominal <= max"));
    }
    if (liveSi < minimum.siValue || liveSi > maximum.siValue) {
      throw std::runtime_error(
          QObject::tr("%1: the current %2 value %3 lies outside the Opt "
                      "bounds [%4, %5]")
              .arg(what, QLatin1String(target.parameter),
                   QString::number(liveSi, 'g', 17),
                   QString::number(minimum.siValue, 'g', 17),
                   QString::number(maximum.siValue, 'g', 17))
              .toStdString());
    }
    const QString displayUnit = minimum.prefix + baseSuffix;
    metadata.display = altawr::core::DisplayReal{
        liveSi / minimum.prefixFactor, displayUnit.toStdString()};
    optimization.minimum = altawr::core::Real{minimum.siValue, target.unit};
    optimization.maximum = altawr::core::Real{maximum.siValue, target.unit};
    optimization.display_minimum = altawr::core::DisplayReal{
        minimum.displayValue, displayUnit.toStdString()};
    optimization.display_maximum = altawr::core::DisplayReal{
        maximum.displayValue, displayUnit.toStdString()};
  } else {
    fail(QObject::tr("expected '#min nominal max' or a single backslash"));
  }

  metadata.optimization = std::move(optimization);
  return metadata;
}

} // namespace
#endif // ALTAWR_BRIDGE

QString altawrBridgeExportCanonicalJson(const QString& schPath,
                                        const QString& jsonOutPath)
{
#if ALTAWR_BRIDGE
  try {
    QFile file(schPath);
    if (!file.open(QIODevice::ReadOnly)) {
      return QObject::tr("Cannot open %1: %2")
          .arg(schPath, file.errorString());
    }
    const QString schText = QString::fromUtf8(file.readAll());

    // Lift the Opt markings out of the property lists; the stripped text
    // matches the upstream property profile the core importer requires.
    QString strippedText;
    QList<AltawrOptMark> marks;
    QString extractError;
    if (!altawrExtractOptMarks(schText, &strippedText, &marks,
                               &extractError)) {
      return extractError;
    }

    altawr::core::Schematic schematic =
        altawr::core::parseQucsSSchematic(strippedText.toStdString());

    // Re-attach the markings as canonical parameter_metadata on the matching
    // elements (element id == component Name).
    for (const AltawrOptMark& mark : marks) {
      if (mark.optText.trimmed().isEmpty()) continue; // not marked
      const OptTargetInfo* target =
          optTargetForMark(mark.model, mark.parameterName);
      if (!target) {
        throw std::runtime_error(
            QObject::tr("component %1: the AltAWR Opt marking is not "
                        "supported for model %2 parameter %3")
                .arg(mark.componentName, mark.model, mark.parameterName)
                .toStdString());
      }
      altawr::core::Element* element = nullptr;
      for (altawr::core::Element& candidate : schematic.circuit.elements) {
        if (candidate.id.value == mark.componentName.toStdString()) {
          element = &candidate;
          break;
        }
      }
      if (!element) {
        throw std::runtime_error(
            QObject::tr("component %1: the AltAWR Opt marking has no "
                        "matching element in the exported circuit")
                .arg(mark.componentName)
                .toStdString());
      }
      const altawr::core::Parameter* parameter = nullptr;
      for (const altawr::core::Parameter& candidate : element->parameters) {
        if (candidate.name == target->parameter) {
          parameter = &candidate;
          break;
        }
      }
      if (!parameter || !std::holds_alternative<altawr::core::Real>(
                            parameter->value)) {
        throw std::runtime_error(
            QObject::tr("component %1: the AltAWR Opt marking target "
                        "parameter \"%2\" is missing or not a real number")
                .arg(mark.componentName, QLatin1String(target->parameter))
                .toStdString());
      }
      const double liveSi = std::get<altawr::core::Real>(parameter->value).value;
      element->parameter_metadata.push_back(
          buildOptMetadata(mark, liveSi, *target));
    }

    const std::string json = altawr::core::canonical(schematic);

    QFile out(jsonOutPath);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
      return QObject::tr("Cannot open %1 for writing: %2")
          .arg(jsonOutPath, out.errorString());
    }
    const QByteArray data(json.data(), static_cast<qsizetype>(json.size()));
    if (out.write(data) != static_cast<qint64>(data.size())) {
      return QObject::tr("Cannot write %1: %2")
          .arg(jsonOutPath, out.errorString());
    }
    return QString();
  } catch (const altawr::core::Error& e) {
    return QString::fromUtf8(e.what());
  } catch (const std::exception& e) {
    return QString::fromUtf8(e.what());
  }
#else
  return QObject::tr("AltAWR support was not compiled in; configure with "
                     "-DALTAWR_CORE_DIR=<path to the altawr repository> "
                     "to enable the canonical JSON export.");
#endif
}

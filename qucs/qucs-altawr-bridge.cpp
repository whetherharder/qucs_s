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
#include <optional>
#include <stdexcept>
#include <variant>
#include <vector>

// The altawr repository headers are reached via its src/ include directory,
// e.g. <core/qucs_s_importer.hpp> for src/core/qucs_s_importer.hpp.
#include <core/circuit.hpp>
#include <core/qucs_s_importer.hpp>

#include "qucs-altawr-canonical.hpp"
#include "qucs-altawr-project.hpp"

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

// The schema unit of one certified Opt target, keyed by the shared
// AltawrOptTarget's display unit base suffix ("H", "F", "Ohm", "m").
altawr::core::Unit unitForOptSuffix(const QString& baseSuffix)
{
  if (baseSuffix == QLatin1String("H")) return altawr::core::Unit::henry;
  if (baseSuffix == QLatin1String("F")) return altawr::core::Unit::farad;
  if (baseSuffix == QLatin1String("Ohm")) return altawr::core::Unit::ohm;
  return altawr::core::Unit::meter; // "m"
}

// Converts the collected fork project model into the altawr core
// ProjectTree (the canonical "project" member). The fork model uses the
// canonical vocabulary one-to-one, so the conversion is mechanical; the
// core validation (unique names, dataset references, axis names per graph
// type) runs inside the canonical writer and surfaces as the export error.
altawr::core::ProjectTree buildCoreProject(
    const AltawrCanonicalProject& project)
{
  altawr::core::ProjectTree tree;
  tree.name = project.name.toStdString();
  const auto convertItems =
      [](const QList<AltawrProjectItem>& items) {
        std::vector<altawr::core::ProjectItem> out;
        out.reserve(static_cast<std::size_t>(items.size()));
        for (const AltawrProjectItem& item : items) {
          out.push_back(altawr::core::ProjectItem{item.name.toStdString(),
                                                  item.file.toStdString()});
        }
        return out;
      };
  tree.schematics = convertItems(project.schematics);
  tree.datasets = convertItems(project.datasets);
  tree.graphs.reserve(static_cast<std::size_t>(project.graphs.size()));
  for (const AltawrNamedGraph& graph : project.graphs) {
    altawr::core::NamedGraph coreGraph;
    coreGraph.name = graph.name.toStdString();
    const std::optional<altawr::core::GraphType> type =
        altawr::core::graphTypeFromName(graph.graphType.toStdString());
    if (!type) {
      throw std::runtime_error(
          QObject::tr("named graph %1: unknown graph type \"%2\"")
              .arg(graph.name, graph.graphType)
              .toStdString());
    }
    coreGraph.type = *type;
    coreGraph.dataset = graph.dataset.toStdString();
    coreGraph.axes.reserve(static_cast<std::size_t>(graph.axes.size()));
    for (const AltawrGraphAxis& axis : graph.axes) {
      altawr::core::GraphAxis coreAxis;
      coreAxis.name = axis.name.toStdString();
      coreAxis.log = axis.log;
      coreAxis.auto_scale = axis.autoScale;
      coreAxis.minimum = axis.minimum;
      coreAxis.maximum = axis.maximum;
      coreAxis.step = axis.step;
      coreAxis.label = axis.label.toStdString();
      coreGraph.axes.push_back(coreAxis);
    }
    coreGraph.traces.reserve(static_cast<std::size_t>(graph.traces.size()));
    for (const AltawrGraphTrace& trace : graph.traces) {
      coreGraph.traces.push_back(
          altawr::core::GraphTrace{trace.expression.toStdString(),
                                   trace.dataset.toStdString()});
    }
    tree.graphs.push_back(std::move(coreGraph));
  }
  return tree;
}

// Parses the Opt text of one marking into canonical metadata. Throws
// std::runtime_error with a message naming the component on any problem.
altawr::core::ParameterMetadata buildOptMetadata(const AltawrOptMark& mark,
                                                 double liveSi,
                                                 const AltawrOptTarget& target)
{
  const QString baseSuffix = target.unitSuffix;
  const QString optText = mark.optText.trimmed();
  const QString what = QStringLiteral("component %1").arg(mark.componentName);
  const auto fail = [&what, &optText](const QString& detail) {
    throw std::runtime_error(QObject::tr("%1: malformed AltAWR Opt property "
                                         "\"%2\": %3")
                                 .arg(what, optText, detail)
                                 .toStdString());
  };

  altawr::core::ParameterMetadata metadata;
  metadata.name = target.parameter.toStdString();

  altawr::core::OptimizationMetadata optimization;
  optimization.optimize = true;
  optimization.tune = false;

  if (optText == QLatin1String("\\")) {
    // Unbounded: bounds carry no information and are omitted from the
    // canonical JSON. The display entry spells the current value in
    // component units when the value text allows it.
    optimization.bounded = false;
    AltawrOptQuantity live;
    QString detail;
    if (altawrParseOptQuantity(mark.propertyText, baseSuffix, &live, &detail)) {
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
    AltawrOptQuantity minimum;
    AltawrOptQuantity nominal;
    AltawrOptQuantity maximum;
    QString detail;
    if (!altawrParseOptQuantity(minToken, baseSuffix, &minimum, &detail) ||
        !altawrParseOptQuantity(nominalToken, baseSuffix, &nominal, &detail) ||
        !altawrParseOptQuantity(maxToken, baseSuffix, &maximum, &detail)) {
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
              .arg(what, target.parameter,
                   QString::number(liveSi, 'g', 17),
                   QString::number(minimum.siValue, 'g', 17),
                   QString::number(maximum.siValue, 'g', 17))
              .toStdString());
    }
    const QString displayUnit = minimum.prefix + baseSuffix;
    metadata.display = altawr::core::DisplayReal{
        liveSi / minimum.prefixFactor, displayUnit.toStdString()};
    optimization.minimum = altawr::core::Real{
        minimum.siValue, unitForOptSuffix(baseSuffix)};
    optimization.maximum = altawr::core::Real{
        maximum.siValue, unitForOptSuffix(baseSuffix)};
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
      const AltawrOptTarget* target =
          altawrOptTargetForMark(mark.model, mark.parameterName);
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
        if (candidate.name == target->parameter.toStdString()) {
          parameter = &candidate;
          break;
        }
      }
      if (!parameter || !std::holds_alternative<altawr::core::Real>(
                            parameter->value)) {
        throw std::runtime_error(
            QObject::tr("component %1: the AltAWR Opt marking target "
                        "parameter \"%2\" is missing or not a real number")
                .arg(mark.componentName, target->parameter)
                .toStdString());
      }
      const double liveSi = std::get<altawr::core::Real>(parameter->value).value;
      element->parameter_metadata.push_back(
          buildOptMetadata(mark, liveSi, *target));
    }

    // W-O: the AWR-parity project tree — named schematics/datasets/graphs
    // collected from the schematic's project directory, the graphs read
    // from the Data Display pages and bound to their datasets by name
    // (the sample data stays in the .dat files). The tree travels as the
    // additive optional top-level "project" member of the canonical JSON.
    AltawrCanonicalProject project;
    QString projectError;
    if (!altawrCollectProject(schPath, &project, &projectError)) {
      return projectError;
    }
    schematic.project = buildCoreProject(project);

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

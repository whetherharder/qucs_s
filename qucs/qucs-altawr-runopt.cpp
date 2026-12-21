/***************************************************************************
                           qucs-altawr-runopt.cpp
                              ---------------------
    begin                : Sun Dec 14 2026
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

// Pure QtCore orchestration of the "Run AltAWR optimization" action; see the
// header. The altawr e2e core (tools/e2e_core.hpp, linked from
// ALTAWR_CORE_DIR) runs the certified import -> optimize -> patch chain
// in-process; this file only prepares its input and consumes its summary.

#include "qucs-altawr-runopt.hpp"

#include "qucs-altawr-bridge.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QPair>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtGlobal>

#include <engine/detail/solver_backend.hpp>
#include <engine/evaluation.hpp>
#include <remote/remote_backend.hpp>
#include <remote/socket.hpp>
#include <tools/e2e_core.hpp>
#include <tools/opt_checkpoint.hpp>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <utility>

namespace {

// The property names of a fork-saved .SP record in save order (sp_sim.cpp
// Props; the first four positions carry Type/Start/Stop/Points for the
// certified linear profile).
const char* SpPropertyNames[] = {
    "Type", "Start", "Stop", "Points",
    "Noise", "NoiseIP", "NoiseOP", "saveCVs", "saveAll",
};
constexpr int SpRequiredPairs = 4; // Type, Start, Stop, Points

// One .SP analysis record of the schematic: the component name and the
// property values of the certified positions (Type/Start/Stop/Points).
struct CollectedSpAnalysis {
  QString name;
  QMap<QString, QString> properties;
};

// Walks the Components section and collects EVERY .SP analysis record
// (multi-.SP extension, the AWR model: several .SP definitions may exist
// side by side — nothing fails at definition time; the run binds one).
// Returns false with *error naming the schematic when the certified record
// shape is not met.
bool collectSpAnalyses(const QString& schText, const QString& schematicName,
                       QList<CollectedSpAnalysis>* analyses, QString* error)
{
  QList<AltawrTextToken> tokens;
  QString tokenError;
  const QStringList lines = schText.split(QLatin1Char('\n'));
  bool insideComponents = false;
  for (const QString& line : lines) {
    const QString trimmed = line.trimmed();
    if (!insideComponents) {
      if (trimmed == QLatin1String("<Components>")) insideComponents = true;
      continue;
    }
    if (trimmed == QLatin1String("</Components>")) break;
    if (trimmed.isEmpty()) continue;

    tokens.clear();
    tokenError.clear();
    if (!altawrTokenizeRecordLine(line, &tokens, &tokenError)) {
      *error = QStringLiteral("schematic '%1': %2")
                   .arg(schematicName, tokenError);
      return false;
    }
    if (tokens.size() < 9) continue;
    if (tokens.at(0).value != QLatin1String(".SP")) continue;
    CollectedSpAnalysis analysis;
    analysis.name = tokens.at(1).value;
    const int propertyTokens = tokens.size() - 9;
    if (propertyTokens < 2 * SpRequiredPairs) {
      *error = QStringLiteral(
                   "schematic '%1': the .SP analysis %2 carries %3 "
                   "property pairs, expected at least %4")
                   .arg(schematicName, analysis.name)
                   .arg(propertyTokens / 2)
                   .arg(SpRequiredPairs);
      return false;
    }
    for (int index = 0; index < SpRequiredPairs; ++index) {
      analysis.properties.insert(QLatin1String(SpPropertyNames[index]),
                                 tokens.at(9 + 2 * index).value);
    }
    analyses->append(analysis);
  }
  if (!insideComponents) {
    *error = QStringLiteral("schematic '%1': the schematic text has no "
                            "<Components> section")
                 .arg(schematicName);
    return false;
  }
  if (analyses->isEmpty()) {
    *error = QStringLiteral(
                 "schematic '%1': the schematic has no .SP S-parameter "
                 "analysis; place one S-parameter simulation on the schematic "
                 "first")
                 .arg(schematicName);
    return false;
  }
  return true;
}

// Validates ONE .SP analysis record against the certified profile (linear
// sweep, no noise, no characteristic-values output, a well-formed grid) —
// the exact checks the bridge export certifies for every record. Returns
// the parsed grid; *error names the schematic and the analysis otherwise.
bool validateSpAnalysis(const CollectedSpAnalysis& analysis,
                        const QString& schematicName, double* startHz,
                        double* stopHz, quint64* points, QString* error)
{
  const QString what =
      QStringLiteral("schematic '%1': the .SP analysis %2")
          .arg(schematicName, analysis.name);
  const QString sweepType = analysis.properties.value(QLatin1String("Type"));
  if (sweepType != QLatin1String("lin")) {
    *error = QStringLiteral(
                 "%1 sweeps '%2'; the AltAWR run supports linear sweeps only")
                 .arg(what, sweepType);
    return false;
  }
  if (analysis.properties.value(QLatin1String("Noise")) ==
      QLatin1String("yes")) {
    *error = QStringLiteral(
                 "%1 enables noise output; the AltAWR run does not support "
                 "noise")
                 .arg(what);
    return false;
  }
  if (analysis.properties.value(QLatin1String("saveCVs")) ==
          QLatin1String("yes") ||
      analysis.properties.value(QLatin1String("saveAll")) ==
          QLatin1String("yes")) {
    *error = QStringLiteral(
                 "%1 enables characteristic-values output; the AltAWR run "
                 "does not support the saveCVs/saveAll options")
                 .arg(what);
    return false;
  }
  bool startOk = false;
  bool stopOk = false;
  *startHz = altawrParseQucsQuantity(
      analysis.properties.value(QLatin1String("Start")), &startOk);
  *stopHz = altawrParseQucsQuantity(
      analysis.properties.value(QLatin1String("Stop")), &stopOk);
  bool pointsOk = false;
  const qlonglong parsedPoints =
      analysis.properties.value(QLatin1String("Points"))
          .trimmed()
          .toLongLong(&pointsOk);
  if (!startOk || !stopOk || !pointsOk) {
    *error = QStringLiteral(
                 "%1 carries a degenerate grid; Start, Stop and Points must "
                 "be numbers (got \"%2\", \"%3\", \"%4\")")
                 .arg(what,
                      analysis.properties.value(QLatin1String("Start")),
                      analysis.properties.value(QLatin1String("Stop")),
                      analysis.properties.value(QLatin1String("Points")));
    return false;
  }
  if (*startHz < 0.0 || *stopHz <= *startHz || !qIsFinite(*startHz) ||
      !qIsFinite(*stopHz)) {
    *error = QStringLiteral(
                 "%1 carries a degenerate grid; the frequencies must "
                 "satisfy 0 <= Start < Stop (got %2..%3 Hz)")
                 .arg(what)
                 .arg(QString::number(*startHz, 'g', 17))
                 .arg(QString::number(*stopHz, 'g', 17));
    return false;
  }
  if (parsedPoints < 2) {
    *error = QStringLiteral(
                 "%1 carries a degenerate grid; at least two frequency "
                 "points are required (got %2)")
                 .arg(what)
                 .arg(parsedPoints);
    return false;
  }
  *points = static_cast<quint64>(parsedPoints);
  return true;
}

// Parses "#min nominal max" Opt text into its bounds (the '#' may stand alone
// before the minimum), mirroring the export's buildOptMetadata grammar: all
// three quantities are parsed against the parameter's base unit suffix and
// the ordering min <= nominal <= max is enforced.
bool splitBoundedOptText(const QString& optText, const QString& baseSuffix,
                         AltawrOptQuantity* minimum, AltawrOptQuantity* maximum,
                         QString* errorDetail)
{
  const QStringList parts = optText.split(
      QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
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
    *errorDetail = QStringLiteral("expected '#min nominal max'");
    return false;
  }
  AltawrOptQuantity nominal;
  QString detail;
  if (!altawrParseOptQuantity(minToken, baseSuffix, minimum, &detail) ||
      !altawrParseOptQuantity(nominalToken, baseSuffix, &nominal, &detail) ||
      !altawrParseOptQuantity(maxToken, baseSuffix, maximum, &detail)) {
    *errorDetail = detail;
    return false;
  }
  if (minimum->siValue > nominal.siValue ||
      nominal.siValue > maximum->siValue) {
    *errorDetail = QStringLiteral("bounds require min <= nominal <= max");
    return false;
  }
  return true;
}

// Enumerates the Opt-marked parameters of the current schematic text.
// Returns false with *error naming the schematic and component on any
// problem; *variables carries one entry per bounded marking, in order.
bool collectOptVariables(const QString& schText, const QString& schematicName,
                         QList<AltawrRunoptVariable>* variables, QString* error)
{
  QString strippedText;
  QList<AltawrOptMark> marks;
  QString extractError;
  if (!altawrExtractOptMarks(schText, &strippedText, &marks, &extractError)) {
    *error = QStringLiteral("schematic '%1': %2")
                 .arg(schematicName, extractError);
    return false;
  }

  bool anyMarked = false;
  for (const AltawrOptMark& mark : marks) {
    const QString optText = mark.optText.trimmed();
    if (optText.isEmpty()) continue; // not marked
    anyMarked = true;
    const QString what = QStringLiteral(
        "schematic '%1': component %2").arg(schematicName, mark.componentName);
    const AltawrOptTarget* target =
        altawrOptTargetForMark(mark.model, mark.parameterName);
    if (!target) {
      *error = QStringLiteral(
                   "%1: the AltAWR Opt marking is not supported for model %2 "
                   "parameter %3")
                   .arg(what, mark.model, mark.parameterName);
      return false;
    }

    AltawrRunoptVariable variable;
    variable.componentName = mark.componentName;
    variable.model = mark.model;
    variable.parameter = mark.parameterName;
    variable.unitSuffix = target->unitSuffix;
    variable.valueText = mark.propertyText;
    AltawrOptQuantity live;
    QString detail;
    if (altawrParseOptQuantity(mark.propertyText, target->unitSuffix, &live,
                               &detail)) {
      variable.valueSiValid = true;
      variable.valueSi = live.siValue;
    }

    if (optText == QLatin1String("\\")) {
      *error = QStringLiteral(
                   "%1: the unbounded AltAWR Opt marking \"\\\" is not "
                   "supported by Run AltAWR optimization; give bounds '#min "
                   "nominal max' in the component's Opt property")
                   .arg(what);
      return false;
    }
    if (!optText.startsWith(QLatin1Char('#'))) {
      *error = QStringLiteral(
                   "%1: malformed AltAWR Opt property \"%2\": expected '#min "
                   "nominal max' or a single backslash")
                   .arg(what, optText);
      return false;
    }

    AltawrOptQuantity minimum;
    AltawrOptQuantity maximum;
    if (!splitBoundedOptText(optText, target->unitSuffix, &minimum, &maximum,
                             &detail)) {
      *error = QStringLiteral("%1: malformed AltAWR Opt property \"%2\": %3")
                   .arg(what, optText, detail);
      return false;
    }
    if (minimum.prefix != maximum.prefix) {
      *error = QStringLiteral(
                   "%1: malformed AltAWR Opt property \"%2\": all three "
                   "bounds must share one display unit")
                   .arg(what, optText);
      return false;
    }
    if (variable.valueSiValid &&
        (variable.valueSi < minimum.siValue ||
         variable.valueSi > maximum.siValue)) {
      *error = QStringLiteral(
                   "%1: the current %2 value %3 lies outside the Opt bounds "
                   "[%4, %5]")
                   .arg(what, mark.parameterName, mark.propertyText,
                        QString::number(minimum.displayValue) + minimum.prefix,
                        QString::number(maximum.displayValue) + maximum.prefix);
      return false;
    }
    variable.minimumSi = minimum.siValue;
    variable.maximumSi = maximum.siValue;
    variable.minimumText = QString::number(minimum.displayValue) +
                           QLatin1Char(' ') + minimum.prefix +
                           target->unitSuffix;
    variable.maximumText = QString::number(maximum.displayValue) +
                           QLatin1Char(' ') + maximum.prefix +
                           target->unitSuffix;
    variables->append(variable);
  }

  if (!anyMarked) {
    *error = QStringLiteral(
                 "schematic '%1': no component carries an AltAWR Opt "
                 "marking; mark the values to optimize in their properties "
                 "dialog first (Opt text '#min nominal max')")
                 .arg(schematicName);
    return false;
  }
  return true;
}

// Reads the exported canonical JSON's evaluation grid. Returns false when
// the expected structure is missing.
bool readCanonicalGrid(const QString& jsonText, double* startHz,
                       double* stopHz, quint64* points, QString* error)
{
  const QJsonDocument document = QJsonDocument::fromJson(jsonText.toUtf8());
  const QJsonValue analysis =
      document.object().value(QLatin1String("analysis"));
  const QJsonValue grid =
      analysis.toObject().value(QLatin1String("frequency_grid"));
  const QJsonObject gridObject = grid.toObject();
  // The explicit sweep list (VM export DECISIONS 2026-12-19 #5): the value
  // list IS the project sweep (the acceptance full fixture carries it).
  // The dialog fields show first/last/count; an unchanged run keeps the
  // document bytes untouched (the identity short-circuit in
  // overrideCanonicalGrid compares exactly these three numbers), so the
  // certified sweep list survives the run.
  const QJsonValue values = gridObject.value(QLatin1String("values_hz"));
  if (gridObject.value(QLatin1String("type")).toString() ==
          QLatin1String("explicit") &&
      values.isArray()) {
    const QJsonArray list = values.toArray();
    if (list.isEmpty() || !list.first().isDouble() || !list.last().isDouble()) {
      *error = QStringLiteral(
          "the exported canonical JSON carries an empty explicit "
          "frequency grid");
      return false;
    }
    *startHz = list.first().toDouble();
    *stopHz = list.last().toDouble();
    *points = static_cast<quint64>(list.size());
    return true;
  }
  const QJsonValue start = gridObject.value(QLatin1String("start_hz"));
  const QJsonValue stop = gridObject.value(QLatin1String("stop_hz"));
  const QJsonValue pointsValue = gridObject.value(QLatin1String("points"));
  if (!start.isDouble() || !stop.isDouble() || !pointsValue.isDouble()) {
    *error = QStringLiteral(
        "the exported canonical JSON carries no analysis frequency grid");
    return false;
  }
  *startHz = start.toDouble();
  *stopHz = stop.toDouble();
  *points = static_cast<quint64>(pointsValue.toDouble());
  return true;
}

// Overrides the exported canonical JSON's evaluation grid with the run
// grid. The exporter is the single writer of the file, so when the grids
// already agree the bytes stay untouched. The multi-.SP extension keeps
// the file self-consistent: the SELECTED analysis's entry in the analyses
// list (matched by id, the first entry for the default selection) is
// rewritten to the same grid, because the e2e core rebinds the run grid
// from the selected analysis's entry — a dialog-edited grid must reach the
// run through it, not be clobbered by the rebinding.
bool overrideCanonicalGrid(const QString& jsonInPath, double startHz,
                           double stopHz, quint64 points,
                           const QString& selectedAnalysis, QString* error)
{
  QFile file(jsonInPath);
  if (!file.open(QIODevice::ReadOnly)) {
    *error = QStringLiteral("Cannot open %1: %2")
                 .arg(jsonInPath, file.errorString());
    return false;
  }
  const QString jsonText = QString::fromUtf8(file.readAll());
  file.close();

  double exportedStart = 0.0;
  double exportedStop = 0.0;
  quint64 exportedPoints = 0;
  QString readError;
  if (!readCanonicalGrid(jsonText, &exportedStart, &exportedStop,
                         &exportedPoints, &readError)) {
    *error = readError;
    return false;
  }
  if (exportedStart == startHz && exportedStop == stopHz &&
      exportedPoints == points) {
    return true; // the exported grid is already the run grid
  }

  const auto gridJson = [startHz, stopHz, points]() {
    QJsonObject grid;
    grid.insert(QLatin1String("type"), QLatin1String("linear"));
    grid.insert(QLatin1String("start_hz"), startHz);
    grid.insert(QLatin1String("stop_hz"), stopHz);
    grid.insert(QLatin1String("points"), static_cast<double>(points));
    return grid;
  };

  QJsonDocument document = QJsonDocument::fromJson(jsonText.toUtf8());
  QJsonObject root = document.object();
  QJsonObject analysis = root.value(QLatin1String("analysis")).toObject();
  analysis.insert(QLatin1String("frequency_grid"), gridJson());
  if (analysis.contains(QLatin1String("analyses"))) {
    QJsonArray analyses = analysis.value(QLatin1String("analyses")).toArray();
    int selected = -1;
    for (int index = 0; index < analyses.size(); ++index) {
      const QJsonObject entry = analyses.at(index).toObject();
      if (entry.value(QLatin1String("id")).toString() == selectedAnalysis) {
        selected = index;
        break;
      }
    }
    if (selected < 0 && !analyses.isEmpty()) {
      selected = 0; // the default (first) binding
    }
    if (selected >= 0) {
      QJsonObject entry = analyses.at(selected).toObject();
      entry.insert(QLatin1String("frequency_grid"), gridJson());
      analyses.replace(selected, entry);
      analysis.insert(QLatin1String("analyses"), analyses);
    }
  }
  root.insert(QLatin1String("analysis"), analysis);
  document.setObject(root);

  if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    *error = QStringLiteral("Cannot open %1 for writing: %2")
                 .arg(jsonInPath, file.errorString());
    return false;
  }
  const QByteArray data = document.toJson(QJsonDocument::Compact);
  if (file.write(data) != static_cast<qint64>(data.size())) {
    *error = QStringLiteral("Cannot write %1: %2")
                 .arg(jsonInPath, file.errorString());
    return false;
  }
  return true;
}

// The variable-driven document mode (the A1 fix, qucs_s nb/varopt-run-dialog):
// collects the OPTIMIZE VARIABLES of an AltAWR canonical JSON document onto
// the same variable-row shape the element Opt marks produce, so the Run
// dialog owns the variable-driven form with no second code path. The bounds
// are the document's SI optimization bounds; valueSi is the MEAN of the
// bounds (the owner's standing mean-init rule — the run input rewrites the
// document's nominals to the same means, so prefill and start agree).
// Returns false with *error naming the file and field on any structural
// problem (unreadable, not JSON, no optimize variable, degenerate grid).
bool collectCanonicalVariables(const QString& jsonText, const QString& path,
                               QList<AltawrRunoptVariable>* variables,
                               double* startHz, double* stopHz,
                               quint64* points, QString* error)
{
  double gridStart = 0.0;
  double gridStop = 0.0;
  quint64 gridPoints = 0;
  QString gridError;
  if (!readCanonicalGrid(jsonText, &gridStart, &gridStop, &gridPoints,
                         &gridError)) {
    *error = QStringLiteral("%1: %2").arg(path, gridError);
    return false;
  }
  if (!(gridStart >= 0.0) || gridStop <= gridStart || gridPoints < 2) {
    *error = QStringLiteral(
                 "%1: the analysis frequency grid is degenerate "
                 "(%2..%3 Hz, %4 points; the certified profile requires "
                 "0 <= start < stop and at least two points)")
                 .arg(path, QString::number(gridStart),
                      QString::number(gridStop),
                      QString::number(gridPoints));
    return false;
  }

  const QJsonDocument document = QJsonDocument::fromJson(jsonText.toUtf8());
  const QJsonValue variablesValue =
      document.object().value(QLatin1String("variables"));
  if (!variablesValue.isArray()) {
    *error = QStringLiteral(
                 "%1: the document carries no variables member; the "
                 "variable-driven run needs the core's PR #112 variables")
                 .arg(path);
    return false;
  }
  const QJsonArray entries = variablesValue.toArray();
  for (int index = 0; index < entries.size(); ++index) {
    const QJsonObject entry = entries.at(index).toObject();
    const QString name = entry.value(QLatin1String("name")).toString();
    if (name.isEmpty()) {
      continue;
    }
    const QJsonObject optimization =
        entry.value(QLatin1String("optimization")).toObject();
    if (!optimization.value(QLatin1String("optimize")).toBool(false)) {
      continue;
    }
    const QJsonObject minimum =
        optimization.value(QLatin1String("minimum")).toObject();
    const QJsonObject maximum =
        optimization.value(QLatin1String("maximum")).toObject();
    if (!minimum.value(QLatin1String("value")).isDouble() ||
        !maximum.value(QLatin1String("value")).isDouble()) {
      *error = QStringLiteral(
                   "%1: the optimize variable '%2' carries no numeric SI "
                   "minimum/maximum bounds")
                   .arg(path, name);
      return false;
    }
    const double minimumSi = minimum.value(QLatin1String("value")).toDouble();
    const double maximumSi = maximum.value(QLatin1String("value")).toDouble();
    if (!qIsFinite(minimumSi) || !qIsFinite(maximumSi) ||
        minimumSi >= maximumSi) {
      *error = QStringLiteral(
                   "%1: the optimize variable '%2' has a degenerate domain "
                   "[%3, %4]; the bounds must be finite with min < max")
                   .arg(path, name, QString::number(minimumSi),
                        QString::number(maximumSi));
      return false;
    }
    AltawrRunoptVariable variable;
    variable.variableDriven = true;
    variable.model = QStringLiteral("VAR");
    variable.parameter = name;
    variable.minimumSi = minimumSi;
    variable.maximumSi = maximumSi;
    // The owner's standing mean-init rule: the dialog shows the start the
    // run will use, and the run input rewrites the document's nominals to
    // the same means.
    const double meanSi = minimumSi + (maximumSi - minimumSi) / 2.0;
    variable.valueSiValid = true;
    variable.valueSi = meanSi;
    variable.valueText = QString::number(meanSi, 'g', 10);
    variable.minimumText = QString::number(minimumSi, 'g', 10);
    variable.maximumText = QString::number(maximumSi, 'g', 10);
    variables->append(variable);
  }
  if (variables->isEmpty()) {
    *error = QStringLiteral(
                 "%1: the document carries no optimize variable (variables "
                 "with optimization.optimize = true); the variable-driven "
                 "run has no axis to optimize")
                 .arg(path);
    return false;
  }
  *startHz = gridStart;
  *stopHz = gridStop;
  *points = gridPoints;
  return true;
}

// Builds the run input of the variable-driven document mode: the document is
// COPIED into the run's temporary directory (the original file is never
// written), every optimize variable's nominal is set to mean(min,max) (the
// owner's standing mean-init start rule) and the caller's grid override
// (overrideCanonicalGrid) rewrites the analysis grid exactly like the
// element mode does.
bool altawrPrepareCanonicalRunInput(const AltawrRunoptRequest& request,
                                    const QString& jsonIn, QString* error)
{
  QFile document(request.canonicalDocumentPath);
  if (!document.open(QIODevice::ReadOnly)) {
    *error = QStringLiteral("Cannot open %1: %2")
                 .arg(QDir::toNativeSeparators(request.canonicalDocumentPath),
                      document.errorString());
    return false;
  }
  const QString jsonText = QString::fromUtf8(document.readAll());
  document.close();

  QJsonDocument parsed = QJsonDocument::fromJson(jsonText.toUtf8());
  if (!parsed.isObject()) {
    *error = QStringLiteral("%1 is not a JSON object")
                 .arg(QDir::toNativeSeparators(
                          request.canonicalDocumentPath));
    return false;
  }
  QJsonObject root = parsed.object();
  QJsonArray variables = root.value(QLatin1String("variables")).toArray();
  for (int index = 0; index < variables.size(); ++index) {
    QJsonObject entry = variables.at(index).toObject();
    const QJsonObject optimization =
        entry.value(QLatin1String("optimization")).toObject();
    if (!optimization.value(QLatin1String("optimize")).toBool(false)) {
      continue;
    }
    const QJsonObject minimum =
        optimization.value(QLatin1String("minimum")).toObject();
    const QJsonObject maximum =
        optimization.value(QLatin1String("maximum")).toObject();
    if (!minimum.value(QLatin1String("value")).isDouble() ||
        !maximum.value(QLatin1String("value")).isDouble()) {
      continue; // the pre-flight already rejected this document
    }
    const double minimumSi = minimum.value(QLatin1String("value")).toDouble();
    const double maximumSi = maximum.value(QLatin1String("value")).toDouble();
    const double meanSi = minimumSi + (maximumSi - minimumSi) / 2.0;
    QJsonObject value = entry.value(QLatin1String("value")).toObject();
    value.insert(QLatin1String("value"), meanSi);
    entry.insert(QLatin1String("value"), value);
    variables.replace(index, entry);
  }
  root.insert(QLatin1String("variables"), variables);
  // The run consumes the SIMULATION model (circuit, analysis, variables,
  // equations); the canonical "project" member is pure presentation
  // metadata (the AWR project tree the import dock renders) and the
  // core's canonical importer validates it strictly (graph -> dataset
  // references must resolve inside the member, src/core/circuit.cpp).
  // The phase-3 Filt6resT2 mean document's member references dataset
  // names its own list does not carry (the VM GUI import tolerated that:
  // the fork's dock parser is structural, the core's run import is
  // strict) — a run from the document would fail on presentation data it
  // never uses. Drop the member from the run input; the original file
  // keeps it (the import dock flow is untouched).
  root.remove(QLatin1String("project"));
  parsed.setObject(root);

  QFile out(jsonIn);
  if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    *error = QStringLiteral("Cannot write %1: %2")
                 .arg(jsonIn, out.errorString());
    return false;
  }
  const QByteArray data = parsed.toJson(QJsonDocument::Compact);
  if (out.write(data) != static_cast<qint64>(data.size())) {
    *error = QStringLiteral("Cannot write %1: %2")
                 .arg(jsonIn, out.errorString());
    return false;
  }
  return true;
}

// Patches the BEST POINT of a running/finished variable-driven run onto a
// copy of the run input text (the tick re-evaluation of the current best's
// S curves, the core's documented out-of-band consumer path via
// evaluateCanonicalS): the optimize variables take the best values in
// domain order (the canonical optimize variables ARE the whole domain in
// document order). Returns the patched text or a named failure.
bool altawrPatchCanonicalVariables(const QString& jsonText,
                                  const std::vector<double>& bestValuesSi,
                                  QString* patchedText, QString* error)
{
  QJsonDocument parsed = QJsonDocument::fromJson(jsonText.toUtf8());
  if (!parsed.isObject()) {
    *error = QStringLiteral("the run input is not a JSON object");
    return false;
  }
  QJsonObject root = parsed.object();
  QJsonArray variables = root.value(QLatin1String("variables")).toArray();
  int axis = 0;
  for (int index = 0; index < variables.size(); ++index) {
    QJsonObject entry = variables.at(index).toObject();
    const QJsonObject optimization =
        entry.value(QLatin1String("optimization")).toObject();
    if (!optimization.value(QLatin1String("optimize")).toBool(false)) {
      continue;
    }
    if (axis >= static_cast<int>(bestValuesSi.size())) {
      *error = QStringLiteral(
                   "the best point carries %1 value(s) but the document has "
                   "more optimize variables")
                   .arg(bestValuesSi.size());
      return false;
    }
    QJsonObject value = entry.value(QLatin1String("value")).toObject();
    value.insert(QLatin1String("value"), bestValuesSi.at(axis));
    entry.insert(QLatin1String("value"), value);
    variables.replace(index, entry);
    ++axis;
  }
  if (axis != bestValuesSi.size()) {
    *error = QStringLiteral(
                 "the best point carries %1 value(s) but the document has "
                 "%2 optimize variables")
                 .arg(bestValuesSi.size()).arg(axis);
    return false;
  }
  root.insert(QLatin1String("variables"), variables);
  parsed.setObject(root);
  *patchedText = QString::fromUtf8(parsed.toJson(QJsonDocument::Compact));
  return true;
}

} // namespace

bool altawrPreflightRunopt(const QString& schText, const QString& schematicName,
                           AltawrRunoptPreflight* out, QString* error,
                           const QString& preferredAnalysis)
{
  QList<CollectedSpAnalysis> collected;
  if (!collectSpAnalyses(schText, schematicName, &collected, error)) {
    return false;
  }

  // Multi-.SP selection (the AWR binding model): every analysis is kept;
  // the run binds ONE — the stored setup preference when it matches one of
  // the schematic's analyses, else the first. The notice states the
  // binding explicitly («analysis 'X' selected of N»), including the
  // fallback when a stored name no longer exists — never a silent choice.
  for (const CollectedSpAnalysis& analysis : collected) {
    AltawrRunoptAnalysis entry;
    entry.name = analysis.name;
    double startHz = 0.0;
    double stopHz = 0.0;
    quint64 points = 0;
    if (!validateSpAnalysis(analysis, schematicName, &startHz, &stopHz,
                            &points, error)) {
      return false;
    }
    entry.gridStartHz = startHz;
    entry.gridStopHz = stopHz;
    entry.gridPoints = points;
    out->analyses.append(entry);
  }
  int selectedIndex = 0;
  QString storedNote;
  for (int index = 0; index < out->analyses.size(); ++index) {
    if (out->analyses.at(index).name == preferredAnalysis) {
      selectedIndex = index;
      storedNote = QStringLiteral(" (stored selection)");
      break;
    }
  }
  if (!preferredAnalysis.isEmpty() && storedNote.isEmpty()) {
    // The stored name no longer matches any analysis (the schematic
    // changed): fall back to the first and mark it in the notice.
    storedNote = QStringLiteral(" (stored selection '%1' no longer exists; "
                                "default first)")
                     .arg(preferredAnalysis);
  }
  if (storedNote.isEmpty() && out->analyses.size() > 1) {
    storedNote = QStringLiteral(" (default: first)");
  }
  out->selectedAnalysis = out->analyses.at(selectedIndex).name;
  out->analysisNotice = QStringLiteral("analysis '%1' selected of %2%3")
                            .arg(out->selectedAnalysis)
                            .arg(out->analyses.size())
                            .arg(out->analyses.size() > 1 ? storedNote : QString());
  const AltawrRunoptAnalysis& selected = out->analyses.at(selectedIndex);
  out->gridStartHz = selected.gridStartHz;
  out->gridStopHz = selected.gridStopHz;
  out->gridPoints = selected.gridPoints;

  out->schematicName = schematicName;
  return collectOptVariables(schText, schematicName, &out->variables, error);
}

bool altawrPreflightCanonicalRunopt(const QString& canonicalPath,
                                    AltawrRunoptPreflight* out,
                                    QString* error)
{
  QFile document(canonicalPath);
  if (!document.open(QIODevice::ReadOnly)) {
    *error = QStringLiteral("Cannot open %1: %2")
                 .arg(QDir::toNativeSeparators(canonicalPath),
                      document.errorString());
    return false;
  }
  const QString jsonText = QString::fromUtf8(document.readAll());
  document.close();

  double startHz = 0.0;
  double stopHz = 0.0;
  quint64 points = 0;
  if (!collectCanonicalVariables(jsonText, canonicalPath, &out->variables,
                                 &startHz, &stopHz, &points, error)) {
    return false;
  }
  out->gridStartHz = startHz;
  out->gridStopHz = stopHz;
  out->gridPoints = points;
  // The document mode binds THE DOCUMENT's analysis: no .SP selection, the
  // notice says so explicitly (never a silent choice).
  out->selectedAnalysis = QStringLiteral("canonical");
  out->analysisNotice = QStringLiteral(
      "variable-driven document: %1 (%2 optimize variable(s), the "
      "document's analysis grid, start = mean(min,max))")
        .arg(QFileInfo(canonicalPath).fileName())
        .arg(out->variables.size());
  out->canonicalDocumentPath = canonicalPath;
  out->schematicName = QFileInfo(canonicalPath).fileName();
  return true;
}

// The certified algorithm registry of this build (the W-J UI overhaul):
// the fork renders the core's e2eAlgorithmRegistry() verbatim — the same
// surface the CLI --algorithm choices come from — so a new core-certified
// algorithm appears in the GUI automatically and no fork-side list can go
// stale. The descriptors carry the certified defaults/bounds/choice sets;
// the core's fail-fasts stay the validation authority (mirrored here).
QList<AltawrRunoptAlgorithmEntry> altawrRunoptAlgorithmEntries()
{
  QList<AltawrRunoptAlgorithmEntry> entries;
  for (const altawr::tools::E2eAlgorithmEntry& core :
       altawr::tools::e2eAlgorithmRegistry()) {
    AltawrRunoptAlgorithmEntry entry;
    entry.name = QLatin1String(core.name);
    entry.label = QLatin1String(core.label);
    entry.library = QLatin1String(core.library);
    entry.available = core.available;
    entry.executor = core.executor;
    entry.recommendedDefault = core.recommended_default;
    for (std::size_t index = 0; index < core.param_count; ++index) {
      const altawr::tools::E2eAlgorithmParam& coreParam =
          core.params[index];
      AltawrRunoptAlgorithmParam param;
      param.key = QLatin1String(coreParam.key);
      param.label = QLatin1String(coreParam.label);
      switch (coreParam.type) {
      case altawr::tools::E2eAlgorithmParam::Type::uinteger:
        param.type = AltawrRunoptAlgorithmParam::Type::Uinteger;
        break;
      case altawr::tools::E2eAlgorithmParam::Type::real:
        param.type = AltawrRunoptAlgorithmParam::Type::Real;
        break;
      case altawr::tools::E2eAlgorithmParam::Type::choice:
        param.type = AltawrRunoptAlgorithmParam::Type::Choice;
        break;
      case altawr::tools::E2eAlgorithmParam::Type::uint_list:
        param.type = AltawrRunoptAlgorithmParam::Type::UintList;
        break;
      }
      param.defaultValue = coreParam.default_value;
      param.minimum = coreParam.minimum;
      param.maximum = coreParam.maximum;
      const QString choices = QLatin1String(coreParam.choices);
      if (!choices.isEmpty()) {
        param.choices = choices.split(QLatin1Char('|'));
      }
      param.meaning = QLatin1String(coreParam.meaning);
      entry.params.append(param);
    }
    entries.append(entry);
  }
  return entries;
}

QString altawrRunoptDefaultAlgorithmName()
{
  for (const AltawrRunoptAlgorithmEntry& entry :
       altawrRunoptAlgorithmEntries()) {
    if (entry.recommendedDefault && entry.available) {
      return entry.name;
    }
  }
  for (const AltawrRunoptAlgorithmEntry& entry :
       altawrRunoptAlgorithmEntries()) {
    if (entry.available) {
      return entry.name; // the certified fallback: the first available
    }
  }
  return QStringLiteral("grid");
}

bool altawrIsCertifiedAlgorithmName(const QString& name)
{
  for (const AltawrRunoptAlgorithmEntry& entry :
       altawrRunoptAlgorithmEntries()) {
    if (entry.name == name) {
      return true;
    }
  }
  return false;
}

bool altawrValidateRunoptGoals(const QList<AltawrRunoptGoal>& goals,
                               QString* error)
{
  if(goals.isEmpty()) {
    *error = QStringLiteral("at least one goal row is required; add a goal "
                            "in the Goal table");
    return false;
  }
  for(int index = 0; index < goals.size(); ++index) {
    const AltawrRunoptGoal& goal = goals.at(index);
    const QString what =
        QStringLiteral("goal %1 (row %2)").arg(index + 1).arg(index + 1);
    if(goal.rowPort == 0) {
      *error = QStringLiteral("%1: the row port must be 1 or greater")
                   .arg(what);
      return false;
    }
    if(goal.kind != AltawrRunoptGoalKind::Vswr && goal.columnPort == 0) {
      *error = QStringLiteral("%1: the column port must be 1 or greater")
                   .arg(what);
      return false;
    }
    if(!qIsFinite(goal.target)) {
      *error = QStringLiteral("%1: the target must be a finite number")
                   .arg(what);
      return false;
    }
    // The sloped stop target must be finite even on a flat goal (the core
    // validates the member unconditionally; the fork keeps the same rule so
    // a persisted row can never carry a latent garbage stop value).
    if(!qIsFinite(goal.targetStop)) {
      *error = QStringLiteral("%1: the target stop must be a finite number")
                   .arg(what);
      return false;
    }
    if(!qIsFinite(goal.weight) || goal.weight <= 0.0) {
      *error = QStringLiteral(
                   "%1: the weight must be a positive finite number")
                   .arg(what);
      return false;
    }
    // The explicit per-goal window (W-G-2): the fail-fasts mirror the core's
    // objective validation wording ("goal N: frequency range ...").
    if(goal.hasFrequencyRange) {
      if(!qIsFinite(goal.rangeStartHz)) {
        *error = QStringLiteral(
                     "%1: the frequency range start must be finite")
                     .arg(what);
        return false;
      }
      if(!qIsFinite(goal.rangeStopHz)) {
        *error = QStringLiteral(
                     "%1: the frequency range stop must be finite")
                     .arg(what);
        return false;
      }
      if(goal.rangeStopHz < goal.rangeStartHz) {
        *error = QStringLiteral(
                     "%1: the frequency range requires finite start <= stop "
                     "(got %2..%3 Hz)")
                     .arg(what)
                     .arg(QString::number(goal.rangeStartHz, 'g', 17))
                     .arg(QString::number(goal.rangeStopHz, 'g', 17));
        return false;
      }
    }
  }
  return true;
}

// The goal window that covers at least one run-grid point (the core measures
// no interpolation and fails the run with "goal N: frequency range contains
// no result points" otherwise; the fork fails fast with the same message
// before any file is created). Returns false with *error naming the goal.
bool altawrGoalWindowSelectsGridPoints(const AltawrRunoptGoal& goal,
                                       int goalIndex, double gridStartHz,
                                       double gridStopHz, QString* error)
{
  const double windowStart =
      goal.hasFrequencyRange ? goal.rangeStartHz : gridStartHz;
  const double windowStop =
      goal.hasFrequencyRange ? goal.rangeStopHz : gridStopHz;
  if(windowStart <= gridStopHz && windowStop >= gridStartHz) {
    return true;
  }
  *error = QStringLiteral(
               "goal %1: frequency range contains no result points (the "
               "window %2..%3 Hz selects none of the run grid %4..%5 Hz)")
               .arg(goalIndex + 1)
               .arg(QString::number(windowStart, 'g', 17))
               .arg(QString::number(windowStop, 'g', 17))
               .arg(QString::number(gridStartHz, 'g', 17))
               .arg(QString::number(gridStopHz, 'g', 17));
  return false;
}

// The e2e core measurement kind of a goal row: the dB checkbox turns the
// magnitude families into their DB kinds; the angle family has no dB form
// (the dialog disables the checkbox there, and the orchestration maps the
// plain angle kind regardless).
altawr::tools::E2eGoalKind altawrRunoptGoalCoreKind(const AltawrRunoptGoal& goal)
{
  switch(goal.kind) {
  case AltawrRunoptGoalKind::SMagnitude:
    return goal.db ? altawr::tools::E2eGoalKind::s11_db
                   : altawr::tools::E2eGoalKind::s11_linear;
  case AltawrRunoptGoalKind::Vswr:
    return goal.db ? altawr::tools::E2eGoalKind::s11_db_vswr
                   : altawr::tools::E2eGoalKind::s11_vswr;
  case AltawrRunoptGoalKind::Angle:
    return altawr::tools::E2eGoalKind::s11_angle;
  }
  return altawr::tools::E2eGoalKind::s11_linear;
}

void altawrGoalFromCoreKind(altawr::tools::E2eGoalKind kind,
                            AltawrRunoptGoal* out)
{
  switch(kind) {
  case altawr::tools::E2eGoalKind::s11_linear:
    out->kind = AltawrRunoptGoalKind::SMagnitude;
    out->db = false;
    break;
  case altawr::tools::E2eGoalKind::s11_db:
    out->kind = AltawrRunoptGoalKind::SMagnitude;
    out->db = true;
    break;
  case altawr::tools::E2eGoalKind::s11_vswr:
    out->kind = AltawrRunoptGoalKind::Vswr;
    out->db = false;
    break;
  case altawr::tools::E2eGoalKind::s11_db_vswr:
    out->kind = AltawrRunoptGoalKind::Vswr;
    out->db = true;
    break;
  case altawr::tools::E2eGoalKind::s11_angle:
  case altawr::tools::E2eGoalKind::s11_angle_unwrapped:
    out->kind = AltawrRunoptGoalKind::Angle;
    out->db = false;
    break;
  }
}

bool altawrRunOptimization(const AltawrRunoptRequest& request,
                           AltawrRunoptReport* report, QString* error)
{
  return altawrRunOptimization(request, report, error, {}, {});
}

bool altawrValidateRemoteEndpoints(const QStringList& endpoints,
                                   QString* error)
{
  for(const QString& text : endpoints) {
    try {
      altawr::remote::Endpoint::parse(text.toStdString());
    } catch(const std::exception& e) {
      *error = QStringLiteral("the remote worker endpoint '%1' is not a "
                              "host:port spelling (%2)")
                   .arg(text, QString::fromUtf8(e.what()));
      return false;
    }
  }
  return true;
}

bool altawrValidateParallelConfig(const AltawrRunoptRequest& request,
                                  QString* error)
{
  // The remote-worker section (parallel-remote GUI slice): enabled implies
  // at least one endpoint, and every endpoint must parse. A disabled
  // section is never consumed, so stored endpoints there stay inert (the
  // QSettings list can carry work-in-progress rows without failing the
  // whole stored state).
  if(request.remoteEnabled) {
    if(request.remoteEndpoints.isEmpty()) {
      *error = QStringLiteral(
          "remote workers are enabled but no worker endpoint is configured; "
          "add at least one host:port endpoint or switch remote workers off");
      return false;
    }
    if(!altawrValidateRemoteEndpoints(request.remoteEndpoints, error)) {
      return false;
    }
  }
  if(request.workers < 1) {
    *error = QStringLiteral("the worker count must be at least one");
    return false;
  }
  // The algorithm identity (registry-driven, the W-J UI overhaul): the
  // request must name a certified registry algorithm compiled into this
  // build. The named fail-fasts mirror the core's own run-time gates
  // ("requires an NLopt-enabled build" / "requires a pagmo-enabled build")
  // and fire before any file is created.
  //
  // The registry is taken by value and stays alive for the whole function:
  // `entry` points INTO this list, and the range-for over the function's
  // temporary return value destroyed the list at the `break` - every later
  // `entry->...` read freed memory (a use-after-free read that full page
  // heap catches as an access violation; fixwave A, the heap-corruption
  // hunt of acceptance 6-D7).
  const QList<AltawrRunoptAlgorithmEntry> registry =
      altawrRunoptAlgorithmEntries();
  const AltawrRunoptAlgorithmEntry* entry = nullptr;
  for (const AltawrRunoptAlgorithmEntry& candidate : registry) {
    if (candidate.name == request.algorithm) {
      entry = &candidate;
      break;
    }
  }
  if (entry == nullptr) {
    QStringList certified;
    for (const AltawrRunoptAlgorithmEntry& candidate : registry) {
      certified.append(candidate.name);
    }
    *error = QStringLiteral(
                 "the algorithm '%1' is not a certified registry name "
                 "(certified: %2)")
                 .arg(request.algorithm, certified.join(
                          QStringLiteral(", ")));
    return false;
  }
  if (!entry->available) {
    *error = QStringLiteral(
                 "the algorithm '%1' is not compiled into this build "
                 "(requires %2)")
                 .arg(request.algorithm,
                      entry->library == QLatin1String("nlopt")
                          ? QStringLiteral("an NLopt-enabled build")
                          : QStringLiteral("a pagmo-enabled build"));
    return false;
  }
  // The solver backend of the run (sparse-default REV 2): "" or "default"
  // = the runtime default chain (klu > openblas > eigen > own over the
  // compiled-in backends); otherwise an exact registry name that must be
  // compiled into this build (the named fail-fast lists the compiled-in
  // registry and mirrors the core's evaluation-time error).
  if(!request.solverBackend.isEmpty() &&
     request.solverBackend != QStringLiteral("default")) {
    const std::string name = request.solverBackend.toStdString();
    const auto backend = altawr::engine::solverBackendFromName(name);
    if(!backend.has_value()) {
      *error = QStringLiteral("the solver backend '%1' is not a registry "
                              "name (own, eigen, openblas, klu)")
                   .arg(request.solverBackend);
      return false;
    }
    // The explicit compiled_default spelling behaves like "default" (the
    // runtime chain); every named backend must be compiled in.
    if(*backend != altawr::engine::SolverBackend::compiled_default &&
       !altawr::engine::detail::solverBackendAvailable(*backend)) {
      QString compiledIn = QStringLiteral("own");
      for(const auto candidate :
          {altawr::engine::SolverBackend::eigen,
           altawr::engine::SolverBackend::openblas,
           altawr::engine::SolverBackend::klu}) {
        if(altawr::engine::detail::solverBackendAvailable(candidate)) {
          compiledIn += QStringLiteral(", ") +
                        altawr::engine::solverBackendName(candidate);
        }
      }
      *error = QStringLiteral("the solver backend '%1' is not compiled into "
                              "this build (compiled-in backends: %2)")
                   .arg(request.solverBackend, compiledIn);
      return false;
    }
  }

  if(request.freqThreads < 1) {
    *error = QStringLiteral("the frequency-thread count must be at least one");
    return false;
  }
  // The executor surface (the registry's executor flag — multistart and
  // archipelago): the core's P_total budget rule — a worker's engine may
  // not ask for more frequency threads than its enclosing worker budget.
  if(entry->executor && request.workers > 1 &&
     request.freqThreads > request.workers) {
    *error = QStringLiteral(
        "the frequency-thread count (%1) must not exceed the worker count "
        "(%2); one worker owns one engine and the total parallelism is "
        "workers x freq_threads")
            .arg(request.freqThreads)
            .arg(request.workers);
    return false;
  }
  // The W-P worker-surface guard, mirrored before any file is created (the
  // core fails fast at run time with the same rule): workers > 1 is
  // meaningful only for the registry's executor algorithms (grid
  // ordered-commit candidates, multistart starts, archipelago island
  // phases, pagmo_de/pagmo_pso_gen batch fitness generations); a worker
  // count that would be silently ignored on a serial algorithm is a
  // misconfiguration the dialog names.
  if(!entry->executor && request.workers > 1) {
    *error = QStringLiteral(
        "the worker count %1 has no effect on the serial algorithm '%2' "
        "and is rejected; the parallelizable selections are grid, "
        "multistart, archipelago and pagmo_de/pagmo_pso_gen (batch "
        "fitness). Set the worker count back to 1 or pick a "
        "parallelizable algorithm.")
            .arg(request.workers)
            .arg(request.algorithm);
    return false;
  }
  // The W-P population knob gate (the pagmo-library entries; the
  // per-kernel minimums stay the core adapter's run-time authority).
  if(entry->library == QLatin1String("pagmo") && request.pagmoPopulation < 1) {
    *error = QStringLiteral("the pagmo population size must be at least one");
    return false;
  }
  if(request.algorithm == QLatin1String("multistart")) {
    if(request.multistartK < 1) {
      *error = QStringLiteral("the multistart start count must be at least one");
      return false;
    }
    if(request.multistartLocalAlgorithm != QLatin1String("LN_SBPLX") &&
       request.multistartLocalAlgorithm != QLatin1String("LN_NELDERMEAD") &&
       request.multistartLocalAlgorithm != QLatin1String("LD_SLSQP")) {
      *error = QStringLiteral(
          "the multistart local algorithm must be LN_SBPLX, LN_NELDERMEAD, "
          "or LD_SLSQP; got '%1'")
          .arg(request.multistartLocalAlgorithm);
      return false;
    }
  }
  if(request.algorithm == QLatin1String("archipelago")) {
    if(request.archIslands < 2) {
      *error = QStringLiteral(
          "the archipelago island count must be at least two");
      return false;
    }
    if(request.archGensPerBarrier < 1) {
      *error = QStringLiteral(
          "the archipelago generations per barrier must be at least one");
      return false;
    }
    if(request.archLocalAlgorithm != QLatin1String("de") &&
       request.archLocalAlgorithm != QLatin1String("pso_gen")) {
      *error = QStringLiteral(
          "the archipelago local algorithm must be de or pso_gen; got '%1'")
          .arg(request.archLocalAlgorithm);
      return false;
    }
    if(!request.archPopSizes.isEmpty()) {
      if(request.archPopSizes.size() != static_cast<int>(request.archIslands)) {
        *error = QStringLiteral(
            "the archipelago population list must be empty (the default 20 "
            "per island) or carry exactly one size per island (%1 islands; "
            "got %2 entries)")
            .arg(request.archIslands)
            .arg(request.archPopSizes.size());
        return false;
      }
      const quint64 minimum =
          request.archLocalAlgorithm == QLatin1String("de") ? 5 : 1;
      for(int index = 0; index < request.archPopSizes.size(); ++index) {
        if(request.archPopSizes.at(index) < minimum) {
          *error = QStringLiteral(
              "archipelago island %1 carries a population of %2; the de "
              "kernel requires at least five members per island and the "
              "pso_gen kernel at least one")
              .arg(index + 1)
              .arg(request.archPopSizes.at(index));
          return false;
        }
      }
    }
  }
  // The 32-bit pagmo seed range (the registry's pagmo-library algorithms;
  // the mirrors of the core's run-time gate).
  if(entry->library == QLatin1String("pagmo") &&
     request.pagmoSeed > quint64(0xffffffffULL)) {
    *error = QStringLiteral(
        "the pagmo seed must fit the 32-bit pagmo seed range (max "
        "4294967295); got %1")
        .arg(request.pagmoSeed);
    return false;
  }
  // The §5.1 MBH-restart gates (algorithm == pagmo_mbh; the exact adapter
  // fail-fast wordings, moved before any file is created).
  if(request.algorithm == QLatin1String("pagmo_mbh")) {
    if(request.mbhInnerAlgorithm != QLatin1String("de") &&
       request.mbhInnerAlgorithm != QLatin1String("pso_gen") &&
       request.mbhInnerAlgorithm != QLatin1String("sga") &&
       request.mbhInnerAlgorithm != QLatin1String("sade") &&
       request.mbhInnerAlgorithm != QLatin1String("de1220")) {
      *error = QStringLiteral(
          "pagmo mbh inner algorithm must be one of de, pso_gen, sga, sade, "
          "de1220; got '%1'")
          .arg(request.mbhInnerAlgorithm);
      return false;
    }
    if(request.mbhInnerGenerations < 1) {
      *error = QStringLiteral(
          "pagmo mbh inner generations must be at least one");
      return false;
    }
    if(request.mbhStop < 1) {
      *error = QStringLiteral("pagmo mbh stop must be at least one");
      return false;
    }
    if(!qIsFinite(request.mbhPerturb) || request.mbhPerturb <= 0.0 ||
       request.mbhPerturb > 1.0) {
      *error = QStringLiteral("pagmo mbh perturb must be in (0, 1]");
      return false;
    }
  }
  if(!altawrValidateMonitorSetup(request.monitor, error)) {
    return false;
  }
  return true;
}

bool altawrRunOptimization(const AltawrRunoptRequest& request,
                           AltawrRunoptReport* report, QString* error,
                           const std::function<bool()>& cancelled)
{
  return altawrRunOptimization(request, report, error, cancelled, {});
}

bool altawrRunOptimization(const AltawrRunoptRequest& request,
                           AltawrRunoptReport* report, QString* error,
                           const std::function<bool()>& cancelled,
                           const AltawrMonitorSink& monitorSink)
{
  // Clean gate before any file is created: the grid must satisfy the
  // canonical importer's validate() (0 <= start < stop, points >= 2).
  if (!(request.gridStartHz >= 0.0) || !qIsFinite(request.gridStartHz) ||
      !qIsFinite(request.gridStopHz) ||
      request.gridStopHz <= request.gridStartHz) {
    *error = QStringLiteral(
        "the run frequency grid is degenerate; it must satisfy 0 <= start < "
        "stop (got %1..%2 Hz)")
            .arg(QString::number(request.gridStartHz, 'g', 17))
            .arg(QString::number(request.gridStopHz, 'g', 17));
    return false;
  }
  if (request.gridPoints < 2) {
    *error = QStringLiteral(
        "the run frequency grid is degenerate; at least two frequency "
        "points are required (got %1)")
            .arg(request.gridPoints);
    return false;
  }

  // Clean gate before any file is created: the goal rows must validate
  // (fail-fast per row) and at least one row must be present.
  if(!altawrValidateRunoptGoals(request.goals, error)) {
    return false;
  }
  // Clean gate before any file is created (W-G-2): every goal window — the
  // explicit per-goal range or the run grid itself — must select at least
  // one run-grid point (the core's evaluation-time fail-fast, mirrored here
  // before any file is created).
  for(int index = 0; index < request.goals.size(); ++index) {
    if(!altawrGoalWindowSelectsGridPoints(request.goals.at(index), index,
                                          request.gridStartHz,
                                          request.gridStopHz, error)) {
      return false;
    }
  }
  // Clean gate before any file is created: the parallel-execution and
  // monitoring configuration must satisfy the core's named rules.
  if(!altawrValidateParallelConfig(request, error)) {
    return false;
  }

  QTemporaryDir directory;
  if (!directory.isValid()) {
    *error = QStringLiteral("cannot create a temporary directory for the "
                            "AltAWR run");
    return false;
  }
  const QString jsonIn = directory.filePath(QStringLiteral("run.altawr.json"));
  const QString jsonPatched =
      directory.filePath(QStringLiteral("run.patched.altawr.json"));

  // 1) the run input. The variable-driven document mode (the A1 fix) copies
  // the AltAWR canonical JSON document — the original file is never written,
  // every optimize variable's nominal becomes mean(min,max) (the owner's
  // standing mean-init start rule) — and the grid override below rewrites
  // the document's analysis grid exactly like the element mode. The element
  // mode exports the saved schematic as canonical JSON (the certified bridge
  // export; fails fast naming the schematic or component).
  if (!request.canonicalDocumentPath.isEmpty()) {
    QString prepareError;
    if (!altawrPrepareCanonicalRunInput(request, jsonIn, &prepareError)) {
      *error = prepareError;
      return false;
    }
  } else {
    const QString exportError =
        altawrBridgeExportCanonicalJson(request.schematicPath, jsonIn);
    if (!exportError.isEmpty()) {
      *error = exportError;
      return false;
    }
  }

  // 2) honor an edited dialog grid: override the exported evaluation grid
  // (the canonical importer uses the embedded grid when present). The
  // selected analysis's entry is rewritten to the same grid, so the core's
  // rebinding of a multi-.SP run reproduces the dialog grid exactly.
  if (!overrideCanonicalGrid(jsonIn, request.gridStartHz, request.gridStopHz,
                             request.gridPoints, request.spAnalysis, error)) {
    return false;
  }

  // 3) run the e2e chain in-process: import canonical JSON -> optimize the
  // marked parameters -> write the patched canonical JSON.
  altawr::tools::E2eConfig config;
  config.canonical = std::filesystem::path(jsonIn.toStdString());
  config.patched_canonical_out =
      std::filesystem::path(jsonPatched.toStdString());
  // The .SP binding (multi-.SP extension, the AWR binding model): the
  // dialog's selected analysis feeds the core's sp_analysis verbatim; the
  // core rebinds the run grid to the selected analysis's grid and the
  // summary reports the binding. Empty = the default first analysis.
  config.sp_analysis = request.spAnalysis.toStdString();
  // The goal rows become the e2e goals collection (one E2eGoalConfig per
  // row, in table order). The per-goal members (W-G-2) lift 1:1 onto the
  // core fields of the same names: the goal window (the explicit per-goal
  // range when set — validated above to select at least one grid point —
  // else the whole run grid), the AWR exponent L (2 = the squared default,
  // L <= 0 = minimax), the sloped 2-point target ramp and the normalized
  // difference. The defaults reproduce the historical whole-grid flat
  // squared objective byte-identically.
  for (const AltawrRunoptGoal& goal : request.goals) {
    altawr::tools::E2eGoalConfig coreGoal;
    coreGoal.kind = altawrRunoptGoalCoreKind(goal);
    coreGoal.db = false; // the row's dB checkbox already picked the kind
    coreGoal.row_port = goal.rowPort;
    coreGoal.column_port = goal.columnPort;
    switch (goal.rule) {
    case AltawrRunoptRule::Equal:
      coreGoal.rule = altawr::optimizer::GoalType::equal;
      break;
    case AltawrRunoptRule::LessThan:
      coreGoal.rule = altawr::optimizer::GoalType::less_than;
      break;
    case AltawrRunoptRule::GreaterThan:
      coreGoal.rule = altawr::optimizer::GoalType::greater_than;
      break;
    }
    coreGoal.target = goal.target;
    coreGoal.weight = goal.weight;
    coreGoal.range_start_hz =
        goal.hasFrequencyRange ? goal.rangeStartHz : request.gridStartHz;
    coreGoal.range_stop_hz =
        goal.hasFrequencyRange ? goal.rangeStopHz : request.gridStopHz;
    coreGoal.norm = goal.norm;
    coreGoal.sloped_target = goal.slopedTarget;
    coreGoal.target_stop = goal.targetStop;
    coreGoal.normalized_difference = goal.normalizedDifference;
    config.goals.push_back(coreGoal);
  }
  // The algorithm identity (registry-driven): the request carries the
  // canonical registry name; the core parser resolves it (the validation
  // gate above already certified it — a failure here is a named guard).
  try {
    config.algorithm = altawr::tools::checkpointAlgorithmFromName(
        request.algorithm.toStdString());
  } catch (const std::exception& e) {
    *error = QString::fromUtf8(e.what());
    return false;
  }
  config.max_evals = static_cast<std::size_t>(request.maxEvals);
  // The parallel-execution configuration (run-monitor configuration slice,
  // additive; the certified defaults above keep a legacy-shaped request
  // byte-identical).
  config.workers = static_cast<std::size_t>(request.workers);
  config.freq_threads = static_cast<std::size_t>(request.freqThreads);
  // One solver backend for the whole run (sparse-default REV 2): the empty
  // request value and "default" keep the compiled_default runtime chain; an
  // explicit registry name binds the run's engines to it (certification
  // runs use "own").
  if(!request.solverBackend.isEmpty() &&
     request.solverBackend != QStringLiteral("default")) {
    config.solver_backend =
        *altawr::engine::solverBackendFromName(
            request.solverBackend.toStdString());
  }
  // The additive infeasible-point policy (the core's
  // E2eConfig::infeasible_penalty, qucs_s nb/varopt-run-dialog): price
  // domain-infeasible / engine-failed evaluations as total-reflection
  // penalty records instead of terminating the run (the phase-3 guard
  // semantics; a variable-driven search box over AWR VAR bounds holds such
  // points — the real Filt6resT2 project dies at evaluation 15 without
  // it). Default false keeps the certified terminal behavior
  // bit-identically.
  config.infeasible_penalty = request.infeasiblePenalty;
#ifdef ALTAWR_RCCOAX_LIBRARY_FILE
  // The certified RCCOAX RLGC library shipped with the core (the build's
  // ALTAWR_RCCOAX_LIBRARY_FILE): the default resolution of a run whose
  // circuit carries RCCOAX elements — the real AWR transcriptions refuse
  // to evaluate without it (the closed-form engine fail-fasts naming the
  // route). The core resolves the CLI path first, then the environment
  // variable; the fork adds the shipped-file default here, gated on
  // existence at run time (a stripped checkout degrades to the core's
  // named fail-fast).
  if(!config.rccoax_library.has_value()) {
    // Resolution order: the installed copy next to the binary first (the
    // share/qucs-s/altawr install rule — the deployed layout), then the
    // baked build-tree path (a build-container gate run), then nothing
    // (the core's environment-variable fallback and named fail-fast).
    std::filesystem::path shippedLibrary(ALTAWR_RCCOAX_LIBRARY_FILE);
    const QString installedLibrary =
        QCoreApplication::applicationDirPath() +
        QStringLiteral("/../share/qucs-s/altawr/rccoax_rlgc_library.json");
    if(std::filesystem::exists(installedLibrary.toStdString())) {
      shippedLibrary = installedLibrary.toStdString();
    }
    if(std::filesystem::exists(shippedLibrary)) {
      config.rccoax_library = shippedLibrary;
      // The out-of-band consumers of the same engine (the tick
      // re-evaluation of the current best and the before/after results
      // curves through the core's evaluateCanonicalS) resolve the library
      // through the environment only — publish the resolved file there so
      // an RCCOAX circuit's S curves evaluate exactly like the run's own
      // engines do.
      qputenv("ALTAWR_RCCOAX_LIBRARY",
              shippedLibrary.string().c_str());
    }
  }
#endif

  config.multistart_k = static_cast<std::size_t>(request.multistartK);
  config.multistart_local_algorithm =
      request.multistartLocalAlgorithm.toStdString();
  config.multistart_seed = request.multistartSeed;
  config.arch_islands = static_cast<std::size_t>(request.archIslands);
  config.arch_gens_per_barrier =
      static_cast<std::size_t>(request.archGensPerBarrier);
  config.arch_local_algorithm = request.archLocalAlgorithm.toStdString();
  for (quint64 size : request.archPopSizes) {
    config.arch_pop_sizes.push_back(static_cast<std::size_t>(size));
  }
  config.arch_seed = request.archSeed;
  config.pagmo_seed = request.pagmoSeed;
  // The W-P population knob: forwarded onto every pagmo algorithm (the
  // certified default 20 keeps every pre-wave request byte-identical).
  config.pagmo_population = static_cast<std::size_t>(request.pagmoPopulation);
  // The §5.1 MBH-restart surface: consumed only by the pagmo_mbh kernel
  // (every other algorithm ignores the fields); the defaults above are the
  // certified e2e defaults.
  config.mbh_inner_algorithm = request.mbhInnerAlgorithm.toStdString();
  config.mbh_inner_generations =
      static_cast<std::size_t>(request.mbhInnerGenerations);
  config.mbh_stop = request.mbhStop;
  config.mbh_perturb = request.mbhPerturb;
  config.run_id = "qucs-s-runopt";
  // The live-history wiring (live-history slice): every GUI run writes its
  // JSONL log and the shared SQLite run history into
  // `<schematic directory>/altawr-run/` — the same derive-from-schematic-
  // path pattern as the optstate checkpoint file (altawrCheckpointPath),
  // so a schematic's runs accumulate a live-queryable history next to the
  // project (the owner's live-monitor requirement: the graph reads the
  // database, not in-process callbacks). The log name is deterministic (the
  // schematic's base name — the next run of the same schematic republishes
  // it atomically); the history database is the ONE shared per-directory
  // file altawr_history.db (run identity by rows, the W-L contract).
  // OPTIONAL semantics: old states keep working — the paths are derived
  // fresh per run (never stored in requests or checkpoints), and when the
  // directory cannot be created (a read-only project directory) the run
  // proceeds exactly as before — no log, no history, no failure.
  {
    const QFileInfo schematic(request.schematicPath);
    const QString runDirectory =
        schematic.absolutePath() + QStringLiteral("/altawr-run");
    if (QDir().mkpath(runDirectory)) {
      const QString base = schematic.completeBaseName().isEmpty()
          ? QStringLiteral("run") : schematic.completeBaseName();
      config.log = std::filesystem::path(
          (runDirectory + QStringLiteral("/") + base +
           QStringLiteral(".altawr-run.jsonl")).toStdString());
      config.history_db = std::filesystem::path(
          (runDirectory + QStringLiteral("/altawr_history.db")).toStdString());
    }
  }
  // Resume provenance chain (algorithm-composable Continue): only the
  // checkpoint-resumed requests carry it (altawrRequestFromCheckpoint
  // mirrors the core applyResumeCheckpoint seeding — the recorded chain
  // when present, else the single recorded algorithm); fresh runs leave it
  // empty, so the core field stays unset and the summary/checkpoint bytes
  // stay identical to the pre-chain behavior.
  for(const QString& step : request.resumeAlgoChain) {
    config.algo_chain.push_back(step.toStdString());
  }
  // The budget carry-over of a continued run: forwarded onto the core so
  // the checkpoint the core writes accumulates the interrupted run(s)'s
  // evaluations exactly like the GUI's own checkpoint writer (the
  // altawrWriteRunCheckpoint priorEvaluations contract).
  config.evaluations_before_run = request.priorEvaluations;
  // The kill-safe checkpoint surface (acceptance 13-D1/7-D2, core PR #129):
  // EVERY GUI run — element mode AND the canonical variable-driven document
  // mode — writes the optstate checkpoint next to the schematic through the
  // core's own writer: once at every orderly termination (stop, budget,
  // completion, failure) and REFRESHED during the run at most once per 5 s
  // (the atomic write+rename — a hard kill leaves a valid, current
  // checkpoint whose age is bounded by the interval). Before this wiring
  // the checkpoint existed only after an orderly element-mode stop (the
  // GUI writer in altawrFinishRun), so a kill left nothing and a canonical
  // run never produced one at all. The GUI finish flow keeps its
  // element-mode writer (the display-spelling enrichment + the exact
  // legacy bytes) and clears the file on completed runs. A mid-run refresh
  // failure is the core's named stderr note and never fails the run.
  // The surface is OPTIONAL exactly like the live history below: a project
  // directory that cannot take the file (read-only) runs WITHOUT a
  // checkpoint, named once on stderr. The core's final store at an orderly
  // termination threw "altawr optstate: cannot create <...>.tmp" there, and
  // a complete run was reported as failed only because its checkpoint could
  // not be persisted next to the schematic. Such a run has no Stop/Continue
  // (nothing can be persisted for it); everything else is unchanged.
  const QString optstatePath = altawrCheckpointPath(request.schematicPath);
  if(QFileInfo(QFileInfo(optstatePath).absolutePath()).isWritable()) {
    config.optstate_out = std::filesystem::path(optstatePath.toStdString());
    config.optstate_interval = std::chrono::seconds(5);
  } else {
    std::fprintf(stderr, "AltAWR optimization: the project directory is not "
                         "writable, the run keeps no checkpoint: %s\n",
                 QDir::toNativeSeparators(optstatePath).toLocal8Bit().constData());
    std::fflush(stderr);
  }
  // Remote worker dispatch (parallel-remote GUI slice): enabled with a
  // non-empty endpoint list binds the run onto the RemoteBackend factory,
  // mirroring the refbench CLI --remote path exactly (the factory, the run
  // token convention — the run id — and the eager handshakes: the factory
  // invokes RemoteBackend's constructor per executor worker at executor
  // construction time, so a dead or incompatible worker fails the run at
  // construction, before any evaluation). The e2e core honors the factory
  // for the multistart/archipelago executor algorithms; every other
  // algorithm ignores it and keeps its local path. Disabled (or empty)
  // leaves the factory unset: the core runs the byte-identical legacy path.
  if(request.remoteEnabled && !request.remoteEndpoints.isEmpty()) {
    std::vector<altawr::remote::Endpoint> endpoints;
    endpoints.reserve(static_cast<std::size_t>(request.remoteEndpoints.size()));
    try {
      for(const QString& text : request.remoteEndpoints) {
        endpoints.push_back(
            altawr::remote::Endpoint::parse(text.toStdString()));
      }
    } catch(const std::exception& e) {
      *error = QStringLiteral("cannot bind the remote workers: %1")
                   .arg(QString::fromUtf8(e.what()));
      return false;
    }
    altawr::remote::RemoteBackend::Options remoteOptions;
    // The run token follows the refbench CLI convention: the run id.
    remoteOptions.run_token = config.run_id;
    config.remote_backend_factory =
        altawr::remote::makeRemoteBackendFactory(endpoints, remoteOptions);
  }
  // Cooperative cancellation (Stop + checkpoint extension): only a set hook
  // reaches the core, so a plain run is unchanged.
  if(cancelled) {
    config.cancel = cancelled;
  }
  // Warm start (checkpoint resume): a non-empty initial-value list overrides
  // every variable's start (the core fail-fasts on count/bound violations,
  // naming the variable — a stale checkpoint can never warm-start the wrong
  // axis silently).
  // A resumed run (fixwave C): the checkpoint reaches the core, which pairs
  // it with the run's variables BY NAME - the stale gate and the warm start
  // both - so the canonical at-rest order of the checkpoint never meets the
  // positional start list (the two orders differ on a schematic whose
  // document order is not the identity order).
  if(request.resumeCheckpoint) {
    config.resume_checkpoint = request.resumeCheckpoint;
  } else if(!request.initialValuesSi.isEmpty()) {
    config.initial_values =
        std::vector<double>(request.initialValuesSi.cbegin(),
                            request.initialValuesSi.cend());
  }

  // Live monitoring (run-monitor extension): the throttled accumulator is
  // fed by the core's per-commit monitor callback on this (worker) thread;
  // every publish point goes to the sink, which the caller marshals to the
  // GUI thread. An exception inside the plotting layer is swallowed here —
  // plotting is auxiliary and must never stop the optimization (the core
  // contract lets monitor exceptions propagate; this sink is the fork's
  // protective boundary). Disabled monitoring sets no callback at all: the
  // core then runs its byte-identical legacy path with zero overhead.
  AltawrMonitorAccumulator accumulator(request.monitor);
  // The re-evaluation state lives at FUNCTION scope (fixwave A, acceptance
  // 6-D7). The monitor callback below captures these three objects BY
  // REFERENCE and runs inside runE2e; they used to be declared inside the
  // `if (request.monitor.enabled && monitorSink) { ... }` block, which closes
  // BEFORE the run starts - so every capture was a dangling reference and the
  // callback wrote `reevalClock.start()` and `lastReevalBestIndex = ...` into
  // whatever the compiler had placed in the reused stack slots (the summary,
  // the patched-input strings): the heap corruption 0xC0000374 / the access
  // violation of the live-monitor Archipelago runs (the out-of-band
  // re-evaluation fires for the master commits of multistart/archipelago with
  // live S curves - exactly the acceptance recipe).
  QElapsedTimer reevalClock;
  reevalClock.invalidate();
  quint64 lastReevalBestIndex = 0;
  const auto writeTextFile = [](const QString& path,
                                const QString& text) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
      return false;
    }
    const QByteArray data = text.toUtf8();
    return file.write(data) == static_cast<qint64>(data.size());
  };
  if(request.monitor.enabled && monitorSink) {
    // The tick re-evaluation of the current best's S curves (the live
    // project-graphs slice, qucs_s nb/varopt-run-dialog): the core's own
    // header documents the out-of-band consumer path for the
    // multistart/archipelago master commits — their feed carries no engine
    // result (evaluation = nullopt), so "a consumer wanting the
    // current-best S there re-evaluates it out of band, e.g. through
    // evaluateCanonicalS". The fork re-evaluates the best point ON THIS
    // (worker) thread at improving commits, throttled to at most one
    // evaluation per MinReevalSeconds and skipped while the best point has
    // not moved since the previous re-evaluation. Cost on this slice:
    // ~0.3-0.6 s per re-evaluation (a 241-point two-port through the
    // run's engine) — negligible at the publish cadence. Serial paths
    // keep the free in-feed curves bit-identically (this branch never
    // fires when the feed carries the engine result).
    // The re-evaluation cadence follows the monitor's update interval (the
    // acceptance 6.3: the project graphs refresh at the SET rate — a 1 Hz
    // interval refreshes the best point's S ~1 Hz). The floor keeps the
    // cost bounded; the evals-only legacy default stays 2 s.
    const qint64 MinReevalSeconds =
        request.monitor.updateSeconds > 0.0
            ? qBound<qint64>(1,
                             static_cast<qint64>(request.monitor.updateSeconds),
                             static_cast<qint64>(3600))
            : 2;
    config.monitor = [&accumulator, &monitorSink, &request, &jsonIn,
                      &reevalClock, &lastReevalBestIndex, &writeTextFile,
                      MinReevalSeconds](
        const altawr::optimizer::EvaluationMonitorRecord& record) {
      try {
        AltawrRunoptSCurves curves;
        const AltawrRunoptSCurves* curvesPointer = nullptr;
        if(accumulator.setup().plotSCurves && record.evaluation) {
          if(altawrMonitorSCurvesFromEvaluation(*record.evaluation, &curves)) {
            curvesPointer = &curves;
          }
        } else if(accumulator.setup().plotSCurves && !record.evaluation &&
                  record.has_best && record.improved &&
                  record.best_evaluation_index != lastReevalBestIndex &&
                  (!reevalClock.isValid() ||
                   reevalClock.elapsed() >= MinReevalSeconds * 1000)) {
          // The out-of-band best-point re-evaluation: read the run input
          // fresh (the throttle keeps this at most once per two seconds),
          // patch the optimize variables to the best point, evaluate the
          // patched document through the core's evaluateCanonicalS on the
          // run grid and adopt the curves into the accumulator — they stay
          // the current best's S until a later improving re-evaluation
          // replaces them. Any failure keeps the previous live curves and
          // never touches the run.
          QString runInputText;
          {
            QFile runInput(jsonIn);
            if (runInput.open(QIODevice::ReadOnly)) {
              runInputText = QString::fromUtf8(runInput.readAll());
            }
          }
          QString patchedText;
          QString patchError;
          const QString patchedPath = jsonIn + QStringLiteral(".best.json");
          if(!runInputText.isEmpty() &&
             altawrPatchCanonicalVariables(runInputText, record.best_values,
                                           &patchedText, &patchError) &&
             writeTextFile(patchedPath, patchedText)) {
            try {
              altawr::engine::EvaluationResult evaluation =
                  altawr::tools::evaluateCanonicalS(
                      std::filesystem::path(patchedPath.toStdString()),
                      request.gridStartHz, request.gridStopHz,
                      request.gridPoints);
              if(altawrMonitorSCurvesFromEvaluation(evaluation, &curves)) {
                accumulator.adoptBestSCurves(curves);
                lastReevalBestIndex = record.best_evaluation_index;
                reevalClock.start();
              }
            } catch(const std::exception&) {
              // A re-evaluation failure never touches the run; the live
              // view keeps the previous best curves.
            }
          }
        }
        std::optional<double> totalCost;
        if(record.total_cost) {
          totalCost = *record.total_cost;
        }
        std::optional<AltawrMonitorSnapshot> snapshot = accumulator.feed(
            record.evaluation_index,
            record.status == altawr::optimizer::EvaluationStatus::success,
            totalCost, record.improved,
            record.has_best ? record.best_cost : 0.0, curvesPointer);
        if(snapshot) {
          monitorSink(*snapshot);
        }
      } catch(const std::exception&) {
        // Auxiliary plotting never stops the optimization.
      } catch(...) {
      }
    };
  }

  altawr::tools::E2eSummary summary;
  try {
    summary = altawr::tools::runE2e(config);
    if(request.monitor.enabled && monitorSink) {
      // The documented completion flush: the final state reaches the live
      // view once, regardless of the throttle phase.
      monitorSink(accumulator.flush());
    }
  } catch (const std::exception& e) {
    *error = QString::fromUtf8(e.what());
    return false;
  }

  // 4) collect the before/after S curves of the finished run for the results
  // view: the exported canonical JSON (initial values) and the patched one
  // (best values), evaluated on the run grid through the run's engine. A
  // collection failure never discards the run: the report stays complete and
  // curvesError carries the named message.
  altawrCollectResultCurves(jsonIn, jsonPatched, request.gridStartHz,
                            request.gridStopHz, request.gridPoints,
                            &report->curvesBefore, &report->curvesAfter,
                            &report->curvesError);

  // 5) import-back plan: match the patched canonical JSON to the current
  // schematic (the same pure plan the manual import action uses). The
  // variable-driven document mode SKIPS the plan: the patched document's
  // driven parameter values are the certified re-resolution of the best
  // variables, not schematic component properties, and the open schematic
  // (the project page the run started from) carries none of the canonical's
  // element ids 1:1 — the results land in the results view / live window
  // and the patched document is copied next to the schematic instead
  // (altawrFinishRun).
  AltawrImportPlan plan;
  if (request.canonicalDocumentPath.isEmpty()) {
    QFile patchedFile(jsonPatched);
    if (!patchedFile.open(QIODevice::ReadOnly)) {
      *error = QStringLiteral("Cannot open %1: %2")
                   .arg(jsonPatched, patchedFile.errorString());
      return false;
    }
    const QString patchedText = QString::fromUtf8(patchedFile.readAll());

    QList<AltawrCanonicalElement> elements;
    if (!altawrParseCanonicalElements(patchedText, &elements, error)) {
      return false;
    }
    QList<AltawrComponentSnapshot> snapshots;
    QString snapshotError;
    if (!altawrSnapshotsFromSchematicText(request.schematicText, &snapshots,
                                          &snapshotError)) {
      *error = snapshotError;
      return false;
    }
    plan = altawrPlanCanonicalImport(elements, snapshots);
  } else {
    // Publish the patched document next to the schematic (the run
    // directory convention of the live-history slice) so the best point's
    // canonical form survives the temporary directory.
    const QFileInfo schematic(request.schematicPath);
    const QString runDirectory =
        schematic.absolutePath() + QStringLiteral("/altawr-run");
    if (QDir().mkpath(runDirectory)) {
      const QString base = schematic.completeBaseName().isEmpty()
          ? QStringLiteral("run") : schematic.completeBaseName();
      const QString patchedOut =
          runDirectory + QStringLiteral("/") + base +
          QStringLiteral(".patched.altawr.json");
      QFile patchedFile(jsonPatched);
      if (patchedFile.open(QIODevice::ReadOnly)) {
        QFile out(patchedOut);
        if (out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
          out.write(QString::fromUtf8(patchedFile.readAll()).toUtf8());
        }
      }
    }
  }

  report->engine = QString::fromStdString(summary.engine);
  report->algorithm = QString::fromStdString(summary.algorithm);
  report->termination = QString::fromStdString(summary.termination);
  report->terminationDetail =
      QString::fromStdString(summary.termination_detail);
  report->initialCost = summary.initial_cost;
  report->bestCost = summary.best_cost;
  report->evaluations = static_cast<quint64>(summary.evaluations);
  // The goal definitions of the run, in goal order (the G1 goal-visualization
  // slice): the plot windows draw each goal's target line from these, over
  // the goal's own window (explicit range or the run grid).
  report->goals = request.goals;
  report->gridStartHz = request.gridStartHz;
  report->gridStopHz = request.gridStopHz;
  // Per-goal costs of the summary's goal report, in goal order (the total
  // bestCost is the exact sum of these costs).
  for (const altawr::tools::E2eGoalSummary& goal : summary.goals) {
    AltawrRunoptGoalCost cost;
    cost.measurement = QString::fromStdString(goal.measurement);
    cost.rule = QString::fromStdString(goal.rule);
    cost.target = goal.target;
    cost.weight = goal.weight;
    cost.cost = goal.cost;
    report->goalCosts.append(cost);
  }
  report->changes = plan.updates;
  report->unmatched = plan.unmatched;
  // The best point in SI, in the core summary's (canonical identity) order;
  // bestValueIdentities names the variable of every entry. The pre-flight
  // lists the same variables in document order, so every consumer pairs the
  // two BY IDENTITY, never by position (fixwave C, acceptance 7-D3).
  for (const altawr::tools::E2eCapSummary& cap : summary.caps) {
    report->bestValuesSi.append(cap.optimized_si);
    report->bestValueIdentities.append(cap.netlist_variable.empty()
        ? QString::fromStdString(cap.element) + QLatin1Char('.') +
          QString::fromStdString(cap.parameter)
        : QString::fromStdString(cap.netlist_variable));
  }
  return true;
}

namespace {

// The identity key of a schematic pre-flight variable - the spelling the
// core's checkpointVariableIdentity uses for the matching checkpoint variable:
// the netlist alias of a variable-driven axis, "element.parameter" otherwise.
QString preflightVariableIdentity(const AltawrRunoptVariable& variable) {
  return variable.variableDriven
      ? variable.parameter
      : variable.componentName + QLatin1Char('.') + variable.parameter;
}

// The checkpoint goal row of an AltAWR goal: the certified AWR spelling of
// the row's measurement kind (+ ports), rule, target, weight, window,
// exponent, slope and normalized-difference flag. The recorded window is the
// goal's own window (the explicit per-goal range when set, else the run grid
// the caller passes) and the exponent/slope members ride the core's additive
// checkpoint encoding, so a continued run reproduces the exact objective.
altawr::tools::OptCheckpointGoal checkpointGoal(
    const AltawrRunoptGoal& goal, double rangeStartHz, double rangeStopHz)
{
  altawr::tools::E2eGoalConfig coreGoal;
  coreGoal.kind = altawrRunoptGoalCoreKind(goal);
  coreGoal.db = false; // the row's dB checkbox already picked the kind
  coreGoal.row_port = goal.rowPort;
  coreGoal.column_port = goal.columnPort;
  switch (goal.rule) {
  case AltawrRunoptRule::Equal:
    coreGoal.rule = altawr::optimizer::GoalType::equal;
    break;
  case AltawrRunoptRule::LessThan:
    coreGoal.rule = altawr::optimizer::GoalType::less_than;
    break;
  case AltawrRunoptRule::GreaterThan:
    coreGoal.rule = altawr::optimizer::GoalType::greater_than;
    break;
  }
  coreGoal.target = goal.target;
  coreGoal.weight = goal.weight;
  coreGoal.range_start_hz =
      goal.hasFrequencyRange ? goal.rangeStartHz : rangeStartHz;
  coreGoal.range_stop_hz =
      goal.hasFrequencyRange ? goal.rangeStopHz : rangeStopHz;
  coreGoal.norm = goal.norm;
  coreGoal.sloped_target = goal.slopedTarget;
  coreGoal.target_stop = goal.targetStop;
  coreGoal.normalized_difference = goal.normalizedDifference;
  return altawr::tools::checkpointGoalFromConfig(coreGoal);
}

AltawrRunoptRule runoptRule(const std::string& rule)
{
  if(rule == "less_than") return AltawrRunoptRule::LessThan;
  if(rule == "greater_than") return AltawrRunoptRule::GreaterThan;
  return AltawrRunoptRule::Equal;
}

} // namespace

QString altawrCheckpointPath(const QString& schematicPath)
{
  return schematicPath + QStringLiteral(".altawr.optstate.json");
}

bool altawrWriteRunCheckpoint(const QString& schematicPath,
                              const AltawrRunoptRequest& request,
                              const AltawrRunoptPreflight& preflight,
                              const AltawrRunoptReport& report,
                              quint64 priorEvaluations, QString* error)
{
  altawr::tools::OptCheckpoint checkpoint;
  // The report stores the e2e algorithm name verbatim; accept exactly the
  // names the core's checkpoint layer knows (checkpointAlgorithmFromName —
  // the single source of truth, so every algorithm the core certifies
  // checkpoints without this list going stale; an unknown name still fails
  // the named write-off below).
  {
    const std::string name = report.algorithm.toStdString();
    try {
      (void)altawr::tools::checkpointAlgorithmFromName(name);
      checkpoint.algorithm = name;
    } catch (const std::exception&) {
      *error = QStringLiteral(
          "the run report names the unknown algorithm '%1'; no checkpoint "
          "written").arg(report.algorithm);
      return false;
    }
  }
  checkpoint.fstart_hz = request.gridStartHz;
  checkpoint.fstop_hz = request.gridStopHz;
  checkpoint.points = request.gridPoints;
  for (const AltawrRunoptGoal& goal : request.goals) {
    checkpoint.goals.push_back(
        checkpointGoal(goal, request.gridStartHz, request.gridStopHz));
  }
  if (checkpoint.goals.empty()) {
    *error = QStringLiteral(
        "the run carries no goals; no checkpoint written");
    return false;
  }
  if (preflight.variables.isEmpty() ||
      report.bestValuesSi.size() != preflight.variables.size()) {
    *error = QStringLiteral(
        "the best point (%1 value(s)) does not match the Opt-marked "
        "variables (%2); no checkpoint written")
            .arg(report.bestValuesSi.size())
            .arg(preflight.variables.size());
    return false;
  }
  const bool identified =
      report.bestValueIdentities.size() == report.bestValuesSi.size();
  for (int index = 0; index < preflight.variables.size(); ++index) {
    const AltawrRunoptVariable& variable = preflight.variables.at(index);
    altawr::tools::OptCheckpointVariable entry;
    entry.element = variable.componentName.toStdString();
    entry.parameter = variable.parameter.toStdString();
    entry.minimum = variable.minimumSi;
    entry.maximum = variable.maximumSi;
    entry.minimum_display = variable.minimumText.toStdString();
    entry.maximum_display = variable.maximumText.toStdString();
    // Pair the best value BY IDENTITY (fixwave C, acceptance 7-D3): the
    // report lists the best point in the core summary's order, the pre-flight
    // in document order - a positional take crossed the axes. A report that
    // carries no identities (a hand-built one) keeps the positional take.
    int valueIndex = index;
    if (identified) {
      valueIndex = report.bestValueIdentities.indexOf(preflightVariableIdentity(variable));
      if (valueIndex < 0) {
        *error = QStringLiteral(
                     "the best point does not carry the Opt-marked variable "
                     "%1 (%2); no checkpoint written")
                     .arg(variable.componentName, variable.parameter);
        return false;
      }
    }
    checkpoint.variables.push_back(std::move(entry));
    checkpoint.best_values.push_back(report.bestValuesSi.at(valueIndex));
  }
  checkpoint.best_cost = report.bestCost;
  checkpoint.evaluations_consumed =
      priorEvaluations + report.evaluations;
  checkpoint.engine = report.engine.toStdString();
  checkpoint.provenance_engine = report.engine.toStdString();
  checkpoint.provenance_version = altawr::tools::kAltawrOptCheckpointVersion;
  checkpoint.run_id = "qucs-s-runopt";
  // The multi-.SP binding (additive core member): the continued run
  // rebinds the SAME analysis (empty = the default first binding; the
  // member is then not serialized, keeping legacy checkpoint bytes).
  checkpoint.sp_analysis = request.spAnalysis.toStdString();
  // The resume provenance chain (algorithm-composable Continue, additive):
  // a resumed request carries the chain it extends (the parsed algo_chain,
  // else the single recorded algorithm); forwarding it keeps the
  // GUI-written checkpoint chain-accurate, so Stop -> Continue -> Stop ->
  // Continue accumulates the whole execution order exactly like the core's
  // own optstate_out writer. THIS run's algorithm appends last — the same
  // runE2e contract (the core writer appends the current algorithm onto
  // config.algo_chain), so the GUI rewrite at finish never drops the
  // continued run's own step. A fresh run's empty chain serializes only
  // its single algorithm (the member stays omitted for the one-entry
  // chain, keeping legacy checkpoint bytes byte-identical).
  for (const QString& step : request.resumeAlgoChain) {
    checkpoint.algo_chain.push_back(step.toStdString());
  }
  {
    const std::string currentAlgorithm = checkpoint.algorithm;
    if (checkpoint.algo_chain.empty() ||
        checkpoint.algo_chain.back() != currentAlgorithm) {
      checkpoint.algo_chain.push_back(currentAlgorithm);
    }
  }
  try {
    altawr::tools::storeOptCheckpoint(
        std::filesystem::path(altawrCheckpointPath(schematicPath).toStdString()),
        checkpoint);
  } catch (const std::exception& e) {
    *error = QString::fromUtf8(e.what());
    return false;
  }
  return true;
}

bool altawrLoadRunCheckpoint(const QString& schematicPath,
                             altawr::tools::OptCheckpoint* out, QString* error)
{
  try {
    *out = altawr::tools::loadOptCheckpoint(
        std::filesystem::path(altawrCheckpointPath(schematicPath).toStdString()));
  } catch (const std::exception& e) {
    *error = QString::fromUtf8(e.what());
    return false;
  }
  return true;
}

bool altawrHasValidCheckpoint(const QString& schematicPath)
{
  altawr::tools::OptCheckpoint checkpoint;
  QString ignored;
  return altawrLoadRunCheckpoint(schematicPath, &checkpoint, &ignored);
}

bool altawrCheckpointMatchesPreflight(
    const altawr::tools::OptCheckpoint& checkpoint,
    const AltawrRunoptPreflight& preflight, QString* error,
    QList<qsizetype>* checkpointIndexOfPreflight)
{
  if (checkpointIndexOfPreflight != nullptr) *checkpointIndexOfPreflight = QList<qsizetype>();
  if (checkpoint.variables.size() != static_cast<std::size_t>(preflight.variables.size())) {
    *error = QStringLiteral(
        "the checkpoint carries %1 optimized variable(s); the schematic has "
        "%2 Opt-marked variable(s). The schematic changed since the stopped "
        "run; delete %3 or re-run the optimization.")
            .arg(static_cast<qulonglong>(checkpoint.variables.size()))
            .arg(preflight.variables.size())
            .arg(QFileInfo(altawrCheckpointPath(preflight.schematicName.isEmpty()
                                                 ? QStringLiteral("schematic")
                                                 : preflight.schematicName))
                     .fileName());
    return false;
  }
  // The variable set is paired BY IDENTITY, never by position (fixwave C,
  // acceptance 13-D2): the checkpoint at rest lists its variables in the
  // canonical identity order (the core writer sorts them by name) while the
  // schematic pre-flight enumerates them in document order - an index compare
  // rejected every resumable checkpoint of a schematic whose two orders
  // differ, and crossed the warm start of the rest. The identity is the same
  // rule the core's validateCheckpointVariables applies: the netlist VARIABLE
  // name for the canonical variable-driven axes (the core writes element and
  // parameter EMPTY plus the netlist_variable member), the element/parameter
  // pair for the element-mode axes.
  QList<qsizetype> mapping;
  mapping.reserve(preflight.variables.size());
  QList<bool> used;
  used.fill(false, static_cast<qsizetype>(checkpoint.variables.size()));
  for (int liveIndex = 0; liveIndex < preflight.variables.size(); ++liveIndex) {
    const AltawrRunoptVariable& live = preflight.variables.at(liveIndex);
    qsizetype match = -1;
    for (std::size_t index = 0; index < checkpoint.variables.size(); ++index) {
      const qsizetype candidate = static_cast<qsizetype>(index);
      if (used.at(candidate)) continue;
      const altawr::tools::OptCheckpointVariable& stored = checkpoint.variables[index];
      const bool same = live.variableDriven
          ? (stored.element.empty() &&
             (stored.netlist_variable.empty()
                  ? stored.parameter == live.parameter.toStdString()
                  : stored.netlist_variable == live.parameter.toStdString()))
          : (stored.netlist_variable.empty() &&
             stored.element == live.componentName.toStdString() &&
             stored.parameter == live.parameter.toStdString());
      if (same) {
        match = candidate;
        break;
      }
    }
    if (match < 0) {
      *error = QStringLiteral(
          "the checkpoint does not carry the schematic's Opt-marked variable "
          "%1 (%2): the recorded variable set does not match. The schematic "
          "changed since the stopped run; delete the checkpoint or re-run.")
              .arg(live.componentName, live.parameter);
      return false;
    }
    used[match] = true;
    const altawr::tools::OptCheckpointVariable& stored =
        checkpoint.variables[static_cast<std::size_t>(match)];
    if (stored.minimum != live.minimumSi || stored.maximum != live.maximumSi) {
      *error = QStringLiteral(
          "the Opt bounds of %1 (%2) changed since the stopped run "
          "(checkpoint [%3, %4], schematic [%5, %6]); delete the checkpoint "
          "or re-run the optimization.")
              .arg(live.componentName, live.parameter)
              .arg(QString::number(stored.minimum, 'g', 17),
                   QString::number(stored.maximum, 'g', 17),
                   QString::number(live.minimumSi, 'g', 17),
                   QString::number(live.maximumSi, 'g', 17));
      return false;
    }
    mapping.append(match);
  }
  if (checkpointIndexOfPreflight != nullptr) *checkpointIndexOfPreflight = mapping;
  if (checkpoint.goals.empty()) {
    *error = QStringLiteral("the checkpoint carries no goals");
    return false;
  }
  return true;
}

bool altawrRequestFromCheckpoint(
    const altawr::tools::OptCheckpoint& checkpoint,
    quint64 newBudgetEvaluations, AltawrRunoptRequest* out, QString* error)
{
  // Start from the caller-supplied request: schematicPath and schematicText
  // stay caller-owned (the header contract), everything below is rebuilt
  // from the checkpoint.
  AltawrRunoptRequest request = *out;
  // The algorithm identity is the checkpoint's canonical registry name
  // verbatim (the registry-driven surface: every certified name the core
  // wrote is representable); an unknown name stays the named fail-fast.
  try {
    (void)altawr::tools::checkpointAlgorithmFromName(checkpoint.algorithm);
    request.algorithm = QString::fromStdString(checkpoint.algorithm);
  } catch (const std::exception& e) {
    *error = QString::fromUtf8(e.what());
    return false;
  }
  // The resume provenance chain (mirrors the core applyResumeCheckpoint
  // seeding): the recorded chain when present, else the single recorded
  // algorithm — runE2e appends the resumed run's algorithm onto it.
  request.resumeAlgoChain = QStringList();
  if(!checkpoint.algo_chain.empty()) {
    for(const std::string& step : checkpoint.algo_chain) {
      request.resumeAlgoChain.append(QString::fromStdString(step));
    }
  } else {
    request.resumeAlgoChain.append(
        QString::fromStdString(checkpoint.algorithm));
  }
  if (!(checkpoint.fstart_hz >= 0.0) ||
      checkpoint.fstop_hz <= checkpoint.fstart_hz || checkpoint.points < 2) {
    *error = QStringLiteral(
        "the checkpoint grid is degenerate (%1..%2 Hz, %3 point(s))")
            .arg(QString::number(checkpoint.fstart_hz, 'g', 17))
            .arg(QString::number(checkpoint.fstop_hz, 'g', 17))
            .arg(static_cast<qulonglong>(checkpoint.points));
    return false;
  }
  request.gridStartHz = checkpoint.fstart_hz;
  request.gridStopHz = checkpoint.fstop_hz;
  request.gridPoints = checkpoint.points;
  for (const altawr::tools::OptCheckpointGoal& entry : checkpoint.goals) {
    altawr::tools::E2eGoalConfig coreGoal;
    try {
      coreGoal = altawr::tools::checkpointGoalToConfig(entry);
    } catch (const std::exception& e) {
      *error = QString::fromUtf8(e.what());
      return false;
    }
    AltawrRunoptGoal goal;
    altawrGoalFromCoreKind(coreGoal.kind, &goal);
    goal.rule = runoptRule(entry.rule);
    goal.rowPort = coreGoal.row_port;
    goal.columnPort = coreGoal.column_port;
    goal.target = coreGoal.target;
    goal.weight = coreGoal.weight;
    // The checkpoint records every goal's window verbatim (W-G-2): restore
    // it explicitly so the continuation reproduces the identical goal
    // windows even when the user edits the run grid in the dialog.
    goal.hasFrequencyRange = true;
    goal.rangeStartHz = coreGoal.range_start_hz;
    goal.rangeStopHz = coreGoal.range_stop_hz;
    // The exponent/slope members ride the core's additive checkpoint
    // encoding: a continued run keeps its minimax/sloped/normalized goals.
    goal.norm = coreGoal.norm;
    goal.slopedTarget = coreGoal.sloped_target;
    goal.targetStop = coreGoal.target_stop;
    goal.normalizedDifference = coreGoal.normalized_difference;
    request.goals.append(goal);
  }
  if (!altawrValidateRunoptGoals(request.goals, error)) {
    return false;
  }
  if (checkpoint.best_values.empty() ||
      checkpoint.best_values.size() != checkpoint.variables.size()) {
    *error = QStringLiteral(
        "the checkpoint best point does not match its variable set");
    return false;
  }
  request.initialValuesSi =
      QList<double>(checkpoint.best_values.cbegin(), checkpoint.best_values.cend());
  // The resumed run carries the checkpoint itself (fixwave C): runE2e pairs
  // it with the run's variables BY NAME for both the stale gate and the warm
  // start (E2eConfig::resume_checkpoint). initialValuesSi above stays the
  // checkpoint's canonical-order record for the callers that display it; the
  // run no longer warm-starts from a positional list.
  request.resumeCheckpoint =
      std::make_shared<const altawr::tools::OptCheckpoint>(checkpoint);
  // The multi-.SP binding: the interrupted run's analysis rebinds on
  // continue (empty for legacy checkpoints = the default first binding).
  request.spAnalysis = QString::fromStdString(checkpoint.sp_analysis);
  request.maxEvals = newBudgetEvaluations;
  *out = request;
  return true;
}

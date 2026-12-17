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
#include <remote/remote_backend.hpp>
#include <remote/socket.hpp>
#include <tools/e2e_core.hpp>
#include <tools/opt_checkpoint.hpp>
#include <tools/qucsator_engine.hpp>

#include <cmath>
#include <utility>
#include <vector>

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
// qucsatorEngine selects the marking table: the qucsator engine accepts
// every registered marking (the certified models plus the models only
// qucsator simulates, e.g. COAX); the default awr_core route keeps the
// certified profile. Every variable records whether it lies inside the
// certified profile (AltawrRunoptVariable::certifiedProfile).
bool collectOptVariables(const QString& schText, const QString& schematicName,
                         QList<AltawrRunoptVariable>* variables, QString* error,
                         bool qucsatorEngine)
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
        qucsatorEngine
            ? altawrQucsatorOptTargetForMark(mark.model, mark.parameterName)
            : altawrOptTargetForMark(mark.model, mark.parameterName);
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
    variable.certifiedProfile =
        altawrOptTargetForMark(mark.model, mark.parameterName) != nullptr;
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

} // namespace

bool altawrPreflightRunopt(const QString& schText, const QString& schematicName,
                           AltawrRunoptPreflight* out, QString* error,
                           const QString& preferredAnalysis)
{
  // The pre-flight itself is engine-independent (it collects through the
  // marking table; see the tail of this function).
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
  // The pre-flight runs BEFORE the dialog picks the engine: it collects
  // through the qucsator table (a superset of the certified one) so the
  // dialog can show every Opt-marked parameter; each variable records
  // whether the certified awr_core engine accepts it, and the dialog/run
  // gate (altawrValidateEngineForVariables) fails fast otherwise.
  return collectOptVariables(schText, schematicName, &out->variables, error,
                             true);
}

// ---- Switchable circuit evaluation engine ----

QString altawrAwrCoreEngineName()
{
  return QStringLiteral("awr_core");
}

QString altawrQucsatorEngineName()
{
  return QStringLiteral("qucsator");
}

bool altawrIsRunoptEngineName(const QString& name)
{
  return name == altawrAwrCoreEngineName() ||
         name == altawrQucsatorEngineName();
}

bool altawrValidateEngineForVariables(const QString& engine,
                                      const QList<AltawrRunoptVariable>& variables,
                                      QString* error)
{
  if (!altawrIsRunoptEngineName(engine)) {
    *error = QStringLiteral(
                 "unknown circuit evaluation engine '%1'; the certified "
                 "spellings are %2 and %3")
                 .arg(engine, altawrAwrCoreEngineName(),
                      altawrQucsatorEngineName());
    return false;
  }
  if (engine != altawrAwrCoreEngineName()) {
    return true; // qucsator accepts every registered marking
  }
  for (const AltawrRunoptVariable& variable : variables) {
    if (variable.certifiedProfile) continue;
    *error = QStringLiteral(
                 "component %1 (model %2, parameter %3) lies outside the "
                 "certified AltAWR profile: the %4 engine cannot evaluate it. "
                 "Switch the circuit evaluation engine to %5 (the external "
                 "qucsator simulator) in the Run dialog")
                 .arg(variable.componentName, variable.model, variable.parameter,
                      altawrAwrCoreEngineName(), altawrQucsatorEngineName());
    return false;
  }
  return true;
}

namespace {

altawr::core::Unit coreUnitForSuffix(const QString& suffix)
{
  if (suffix == QLatin1String("H")) return altawr::core::Unit::henry;
  if (suffix == QLatin1String("F")) return altawr::core::Unit::farad;
  if (suffix == QLatin1String("Ohm")) return altawr::core::Unit::ohm;
  if (suffix == QLatin1String("m")) return altawr::core::Unit::meter;
  if (suffix == QLatin1String("Hz")) return altawr::core::Unit::hertz;
  return altawr::core::Unit::none;
}

} // namespace

bool altawrBuildQucsatorTemplate(
    const QString& netlistText, const QList<AltawrRunoptVariable>& variables,
    QString* templateText,
    std::vector<altawr::tools::E2eQucsatorVariable>* coreVariables,
    QString* error)
{
  coreVariables->clear();
  if (variables.isEmpty()) {
    *error = QStringLiteral(
                 "the qucsator template needs at least one Opt-marked variable");
    return false;
  }
  QStringList lines = netlistText.split(QLatin1Char('\n'));
  for (int index = 0; index < variables.size(); ++index) {
    const AltawrRunoptVariable& variable = variables.at(index);
    const QString what =
        QStringLiteral("component %1 (%2)")
            .arg(variable.componentName, variable.model);
    // Exactly one netlist record "<Model>:<Name> ..." (the netlister's
    // component identity, the same the core's element ids use).
    const QString record = variable.model + QLatin1Char(':') +
                           variable.componentName;
    int lineIndex = -1;
    int matches = 0;
    for (int line = 0; line < lines.size(); ++line) {
      const QString& text = lines.at(line);
      if (!text.startsWith(record)) continue;
      if (text.size() == record.size() ||
          text.at(record.size()).isSpace()) {
        ++matches;
        lineIndex = line;
      }
    }
    if (matches != 1) {
      *error = QStringLiteral(
                   "the qucsator netlist carries %1 record(s) for %2; "
                   "exactly one is required")
                   .arg(matches)
                   .arg(what);
      return false;
    }
    // The property token ` <property>="` of that record.
    const QString tokenHead = variable.parameter + QLatin1String("=\"");
    QString& line = lines[lineIndex];
    int position = 0;
    int tokenStart = -1;
    while (true) {
      const int candidate = line.indexOf(tokenHead, position);
      if (candidate < 0) break;
      if (candidate > 0 && line.at(candidate - 1).isSpace()) {
        if (tokenStart >= 0) {
          *error = QStringLiteral(
                       "the qucsator netlist record of %1 carries the "
                       "property '%2' more than once")
                       .arg(what, variable.parameter);
          return false;
        }
        tokenStart = candidate;
      }
      position = candidate + tokenHead.size();
    }
    if (tokenStart < 0) {
      *error = QStringLiteral(
                   "the qucsator netlist record of %1 carries no property "
                   "'%2' (the netlister does not emit it for this model)")
                   .arg(what, variable.parameter);
      return false;
    }
    // valueBegin: tokenStart + "<property>=\"" (the quote included).
    const int valueBegin = tokenStart + variable.parameter.size() + 2;
    const int valueEnd = line.indexOf(QLatin1Char('"'), valueBegin);
    if (valueEnd < 0) {
      *error = QStringLiteral(
                   "the qucsator netlist record of %1 has an unterminated "
                   "'%2' value")
                   .arg(what, variable.parameter);
      return false;
    }
    const QString netlistValue = line.mid(valueBegin, valueEnd - valueBegin);
    if (!variable.valueSiValid ||
        netlistValue.trimmed() != variable.valueText.trimmed()) {
      *error = QStringLiteral(
                   "the qucsator netlist spells %1.%2 as \"%3\" but the "
                   "schematic's current value is \"%4\"; the netlist does "
                   "not match the saved schematic")
                   .arg(variable.componentName, variable.parameter,
                        netlistValue, variable.valueText);
      return false;
    }
    // The template keeps the value's unit affixes; the placeholder takes
    // the number's place (the engine spells <si / scale> + suffix).
    double number = 0.0;
    double scale = 1.0;
    std::string suffix;
    if (!altawr::tools::parseQucsatorValue(
            variable.valueText.toStdString(), &number, &scale, &suffix) ||
        std::abs(number * scale - variable.valueSi) >
            1.0e-9 * std::max(1.0, std::abs(variable.valueSi))) {
      *error = QStringLiteral(
                   "the value \"%1\" of %2.%3 does not spell %4 in SI (read "
                   "%5); the qucsator template cannot bind it")
                   .arg(variable.valueText, variable.componentName,
                        variable.parameter)
                   .arg(variable.valueSi, 0, 'g', 17)
                   .arg(number * scale, 0, 'g', 17);
      return false;
    }
    const AltawrOptTarget* target =
        altawrQucsatorOptTargetForMark(variable.model, variable.parameter);
    if (!target) {
      *error = QStringLiteral(
                   "%1: no Opt marking is registered for parameter %2")
                   .arg(what, variable.parameter);
      return false;
    }
    altawr::tools::E2eQucsatorVariable coreVariable;
    coreVariable.component = variable.componentName.toStdString();
    coreVariable.property = variable.parameter.toStdString();
    coreVariable.nominal_si = variable.valueSi;
    coreVariable.minimum_si = variable.minimumSi;
    coreVariable.maximum_si = variable.maximumSi;
    coreVariable.unit = coreUnitForSuffix(target->unitSuffix);
    coreVariable.scale = scale;
    coreVariable.suffix = suffix;
    coreVariables->push_back(coreVariable);
    const QString placeholder =
        QLatin1String(altawr::tools::qucsatorPlaceholder(
                          static_cast<std::size_t>(index)).c_str());
    line = line.left(valueBegin) + placeholder + line.mid(valueEnd);
  }
  *templateText = lines.join(QLatin1Char('\n'));
  // No placeholder outside the bound ones may remain (the core engine
  // re-checks this before any process runs).
  QString check = *templateText;
  for (std::size_t index = 0; index < coreVariables->size(); ++index) {
    const QString placeholder =
        QLatin1String(altawr::tools::qucsatorPlaceholder(index).c_str());
    if (!check.contains(QLatin1Char('"') + placeholder + QLatin1Char('"'))) {
      *error = QStringLiteral(
                   "internal: the placeholder of variable %1 is not a quoted "
                   "value of the template")
                   .arg(static_cast<qulonglong>(index));
      return false;
    }
    check.replace(placeholder, QStringLiteral("x"));
  }
  if (check.contains(QStringLiteral("__ALTAWR_OPT_"))) {
    *error = QStringLiteral(
                 "the qucsator template carries a placeholder that no "
                 "variable covers");
    return false;
  }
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
  const AltawrRunoptAlgorithmEntry* entry = nullptr;
  for (const AltawrRunoptAlgorithmEntry& candidate :
       altawrRunoptAlgorithmEntries()) {
    if (candidate.name == request.algorithm) {
      entry = &candidate;
      break;
    }
  }
  if (entry == nullptr) {
    QStringList certified;
    for (const AltawrRunoptAlgorithmEntry& candidate :
         altawrRunoptAlgorithmEntries()) {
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
  // The circuit evaluation engine's own rules (the core's named gates,
  // mirrored here before any file is created): qucsator runs one external
  // process per evaluation — no frequency threading, no MNA solver binding
  // and no remote workers (they solve with the awr_core engines).
  if(!altawrIsRunoptEngineName(request.engine)) {
    *error = QStringLiteral(
                 "unknown circuit evaluation engine '%1'; the certified "
                 "spellings are %2 and %3")
                 .arg(request.engine, altawrAwrCoreEngineName(),
                      altawrQucsatorEngineName());
    return false;
  }
  if(request.engine == altawrQucsatorEngineName()) {
    if(request.freqThreads > 1) {
      *error = QStringLiteral(
                   "the qucsator engine runs one external process per "
                   "evaluation and has no frequency threading; set the "
                   "frequency threads to 1 (got %1)")
                   .arg(request.freqThreads);
      return false;
    }
    if(!request.solverBackend.isEmpty() &&
       request.solverBackend != QLatin1String("default")) {
      *error = QStringLiteral(
                   "the qucsator engine binds no MNA solver backend; keep the "
                   "default solver backend (got '%1')")
                   .arg(request.solverBackend);
      return false;
    }
    if(request.remoteEnabled) {
      *error = QStringLiteral(
                   "the qucsator engine cannot dispatch evaluations to remote "
                   "workers (they solve with the %1 engine); disable the "
                   "remote-worker section")
                   .arg(altawrAwrCoreEngineName());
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
  // Clean gate before any file is created: the circuit evaluation engine
  // (the core's E2eEngine) and its inputs. awr_core (the default) keeps
  // every certified request shape byte-identical. qucsator needs the
  // netlist of the saved schematic (the standard Qucs-S netlister through
  // the request's producer) and evaluates through a TEMPLATE: every
  // Opt-marked property value replaced by its placeholder.
  const bool qucsatorRun = request.engine == altawrQucsatorEngineName();
  if (!altawrIsRunoptEngineName(request.engine)) {
    *error = QStringLiteral(
                 "unknown circuit evaluation engine '%1'; the certified "
                 "spellings are %2 and %3")
                 .arg(request.engine, altawrAwrCoreEngineName(),
                      altawrQucsatorEngineName());
    return false;
  }
  QList<AltawrRunoptVariable> qucsatorVariables;
  std::vector<altawr::tools::E2eQucsatorVariable> qucsatorCoreVariables;
  QString qucsatorTemplate;
  if (qucsatorRun) {
    const QString schematicName =
        QFileInfo(request.schematicPath).fileName();
    if (!request.netlistProducer) {
      *error = QStringLiteral(
                   "the qucsator engine needs the netlist of the saved "
                   "schematic; no netlist producer was supplied");
      return false;
    }
    QString netlist;
    QString netlistError;
    if (!request.netlistProducer(&netlist, &netlistError)) {
      *error = QStringLiteral(
                   "cannot netlist the schematic for the qucsator engine: %1")
                   .arg(netlistError);
      return false;
    }
    if (!collectOptVariables(request.schematicText, schematicName,
                             &qucsatorVariables, error, true)) {
      return false;
    }
    if (!altawrValidateEngineForVariables(request.engine, qucsatorVariables,
                                          error)) {
      return false;
    }
    if (!altawrBuildQucsatorTemplate(netlist, qucsatorVariables,
                                     &qucsatorTemplate,
                                     &qucsatorCoreVariables, error)) {
      return false;
    }
    // qucsator sweeps the saved schematic's own .SP record: the run grid IS
    // the selected analysis's sweep (a dialog-edited grid cannot reach the
    // netlist of the saved schematic).
    QList<CollectedSpAnalysis> analyses;
    if (!collectSpAnalyses(request.schematicText, schematicName, &analyses,
                           error)) {
      return false;
    }
    const CollectedSpAnalysis* selected = nullptr;
    for (const CollectedSpAnalysis& analysis : analyses) {
      if (analysis.name == request.spAnalysis) {
        selected = &analysis;
        break;
      }
    }
    if (!selected && !analyses.isEmpty()) {
      selected = &analyses.first();
    }
    if (selected) {
      double startHz = 0.0;
      double stopHz = 0.0;
      quint64 points = 0;
      if (!validateSpAnalysis(*selected, schematicName, &startHz, &stopHz,
                              &points, error)) {
        return false;
      }
      if (startHz != request.gridStartHz || stopHz != request.gridStopHz ||
          points != request.gridPoints) {
        *error = QStringLiteral(
                     "the qucsator engine evaluates the saved schematic's own "
                     ".SP sweep (%1 .. %2 Hz, %3 points); the run grid %4 .. "
                     "%5 Hz, %6 points differs. Edit the .SP properties of "
                     "the schematic instead of the dialog grid")
                     .arg(startHz, 0, 'g', 17).arg(stopHz, 0, 'g', 17)
                     .arg(points)
                     .arg(request.gridStartHz, 0, 'g', 17)
                     .arg(request.gridStopHz, 0, 'g', 17)
                     .arg(request.gridPoints);
        return false;
      }
    }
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

  // 1) export the saved schematic as canonical JSON (the certified bridge
  // export; fails fast naming the schematic or component). The qucsator
  // route has no export: its input of record is the template built above.
  if (!qucsatorRun) {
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
  if (!qucsatorRun &&
      !overrideCanonicalGrid(jsonIn, request.gridStartHz, request.gridStopHz,
                             request.gridPoints, request.spAnalysis, error)) {
    return false;
  }

  // 3) run the e2e chain in-process: import canonical JSON -> optimize the
  // marked parameters -> write the patched canonical JSON. The qucsator
  // route hands the core its template and selects E2eEngine::qucsator (the
  // saved schematic is then the run's recorded input path only).
  altawr::tools::E2eConfig config;
  if (qucsatorRun) {
    config.engine = altawr::tools::E2eEngine::qucsator;
    config.qucsator_template = qucsatorTemplate.toStdString();
    config.qucsator_variables = qucsatorCoreVariables;
    if (!request.qucsatorBinary.isEmpty()) {
      config.qucsator_binary =
          std::filesystem::path(request.qucsatorBinary.toStdString());
    }
    if (QFileInfo::exists(request.schematicPath)) {
      config.canonical =
          std::filesystem::path(request.schematicPath.toStdString());
    }
  } else {
    config.canonical = std::filesystem::path(jsonIn.toStdString());
    config.patched_canonical_out =
        std::filesystem::path(jsonPatched.toStdString());
  }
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
  // Resume provenance chain (algorithm-composable Continue): only the
  // checkpoint-resumed requests carry it (altawrRequestFromCheckpoint
  // mirrors the core applyResumeCheckpoint seeding — the recorded chain
  // when present, else the single recorded algorithm); fresh runs leave it
  // empty, so the core field stays unset and the summary/checkpoint bytes
  // stay identical to the pre-chain behavior.
  for(const QString& step : request.resumeAlgoChain) {
    config.algo_chain.push_back(step.toStdString());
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
  if(!request.initialValuesSi.isEmpty()) {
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
  if(request.monitor.enabled && monitorSink) {
    config.monitor = [&accumulator, &monitorSink](
        const altawr::optimizer::EvaluationMonitorRecord& record) {
      try {
        AltawrRunoptSCurves curves;
        const AltawrRunoptSCurves* curvesPointer = nullptr;
        if(accumulator.setup().plotSCurves && record.evaluation) {
          if(altawrMonitorSCurvesFromEvaluation(*record.evaluation, &curves)) {
            curvesPointer = &curves;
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

  AltawrImportPlan plan;
  if (qucsatorRun) {
    // 4) the qucsator twins of the result curves: the same template
    // evaluated at the Opt nominals and at the best point (a collection
    // failure never discards the run, curvesError names it).
    try {
      std::vector<double> nominal;
      std::vector<double> best;
      for (const auto& variable : qucsatorCoreVariables) {
        nominal.push_back(variable.nominal_si);
      }
      for (const auto& cap : summary.caps) {
        best.push_back(cap.optimized_si);
      }
      AltawrRunoptSCurves before;
      AltawrRunoptSCurves after;
      if (altawrMonitorSCurvesFromEvaluation(
              altawr::tools::evaluateQucsatorTemplate(config, nominal),
              &before) &&
          altawrMonitorSCurvesFromEvaluation(
              altawr::tools::evaluateQucsatorTemplate(config, best),
              &after)) {
        report->curvesBefore = before;
        report->curvesAfter = after;
      } else {
        report->curvesError = QStringLiteral(
            "the qucsator result curves carry no S-parameters");
      }
    } catch (const std::exception& e) {
      report->curvesError = QString::fromUtf8(e.what());
    }
    // 5) import-back plan: the best point spelled back into the Opt-marked
    // properties (the template's own unit affixes, the shortest round-trip
    // digits), in schematic order; a value the optimizer left on its
    // nominal produces no change (the 1-ulp rule of the core summary). The
    // property index is the pair position in the model's property profile.
    for (int index = 0;
         index < qucsatorVariables.size() &&
             index < static_cast<int>(summary.caps.size());
         ++index) {
      const AltawrRunoptVariable& variable = qucsatorVariables.at(index);
      const altawr::tools::E2eQucsatorVariable& core =
          qucsatorCoreVariables[static_cast<std::size_t>(index)];
      const altawr::tools::E2eCapSummary& cap =
          summary.caps[static_cast<std::size_t>(index)];
      if (cap.text_preserved) {
        continue; // the nominal stays, byte for byte
      }
      AltawrRunoptChange change;
      change.componentName = variable.componentName;
      change.propertyName = variable.parameter;
      change.propertyIndex =
          altawrOptProfilePropertyNames(variable.model)
              .indexOf(variable.parameter);
      change.expectedModel = variable.model;
      change.oldValue = variable.valueText;
      change.newValue = QString::fromStdString(
          altawr::tools::formatQucsatorValue(
              cap.optimized_si, core.scale, core.suffix));
      change.siValue = cap.optimized_si;
      plan.updates.append(change);
    }
  } else {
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
  // schematic (the same pure plan the manual import action uses).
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
  plan =
      altawrPlanCanonicalImport(elements, snapshots);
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
  // The best point in SI, in pre-flight variable order (the summary caps are
  // the same certified element/parameter set in the same element order).
  // Feeds the checkpoint writer of a stopped run.
  for (const altawr::tools::E2eCapSummary& cap : summary.caps) {
    report->bestValuesSi.append(cap.optimized_si);
  }
  return true;
}

namespace {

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
  for (int index = 0; index < preflight.variables.size(); ++index) {
    const AltawrRunoptVariable& variable = preflight.variables.at(index);
    altawr::tools::OptCheckpointVariable entry;
    entry.element = variable.componentName.toStdString();
    entry.parameter = variable.parameter.toStdString();
    entry.minimum = variable.minimumSi;
    entry.maximum = variable.maximumSi;
    entry.minimum_display = variable.minimumText.toStdString();
    entry.maximum_display = variable.maximumText.toStdString();
    checkpoint.variables.push_back(std::move(entry));
    checkpoint.best_values.push_back(report.bestValuesSi.at(index));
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
  // own optstate_out writer. A fresh run's empty chain serializes nothing
  // (the member is omitted, keeping legacy checkpoint bytes).
  for (const QString& step : request.resumeAlgoChain) {
    checkpoint.algo_chain.push_back(step.toStdString());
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
    const AltawrRunoptPreflight& preflight, QString* error)
{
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
  for (std::size_t index = 0; index < checkpoint.variables.size(); ++index) {
    const altawr::tools::OptCheckpointVariable& stored = checkpoint.variables[index];
    const AltawrRunoptVariable& live = preflight.variables.at(static_cast<int>(index));
    const QString storedElement = QString::fromStdString(stored.element);
    const QString storedParameter = QString::fromStdString(stored.parameter);
    if (storedElement != live.componentName || storedParameter != live.parameter) {
      *error = QStringLiteral(
          "the checkpoint variable %1 (%2) does not match the schematic's "
          "Opt-marked variable %3 (%4) at position %5. The schematic changed "
          "since the stopped run; delete the checkpoint or re-run.")
              .arg(storedElement, storedParameter, live.componentName,
                   live.parameter)
              .arg(static_cast<qulonglong>(index + 1));
      return false;
    }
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
  }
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
    // The engine of the stopped run (the checkpoint records the core's
    // engine name): a qucsator run continues as qucsator, anything else as
    // the certified default. The caller re-supplies the netlist producer.
    request.engine = checkpoint.engine == "QucsatorEngine"
                          ? altawrQucsatorEngineName()
                          : altawrAwrCoreEngineName();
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
  // The multi-.SP binding: the interrupted run's analysis rebinds on
  // continue (empty for legacy checkpoints = the default first binding).
  request.spAnalysis = QString::fromStdString(checkpoint.sp_analysis);
  request.maxEvals = newBudgetEvaluations;
  *out = request;
  return true;
}

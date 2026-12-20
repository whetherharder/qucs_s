/***************************************************************************
                          altawr_bridge_test.cpp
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

// GUI-free verification of the AltAWR bridge loop:
//   export -> (patch the canonical JSON like the AltAWR optimizer would)
//   -> plan the import -> apply -> assert the schematic values changed.
// The schematic is exercised at the file-text level
// (qucs-altawr-canonical.hpp), so no QApplication/display is needed; the
// re-export goes through the certified altawr core importer.

#include "qucs-altawr-bridge.hpp"
#include "qucs-altawr-canonical.hpp"
#include "qucs-altawr-project.hpp"

// The altawr core is the canonical schema contract owner: the round trip
// below asserts the fork-exported "project" member loads (and re-writes
// byte-stable) through the core importer/writer, exactly like the
// altawr_opt_e2e_test consumes the core sources.
#include <core/canonical_json_importer.hpp>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QTemporaryDir>

#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

int failures = 0;
int checks = 0;

void check(bool condition, const QString& what)
{
  ++checks;
  if(!condition) {
    ++failures;
    std::fprintf(stderr, "FAIL: %s\n", what.toUtf8().constData());
  }
}

void checkEqString(const QString& actual, const QString& expected,
                   const QString& what)
{
  ++checks;
  if(actual != expected) {
    ++failures;
    std::fprintf(stderr, "FAIL: %s — expected \"%s\", got \"%s\"\n",
                 what.toUtf8().constData(), expected.toUtf8().constData(),
                 actual.toUtf8().constData());
  }
}

void checkEqInt(long long actual, long long expected, const QString& what)
{
  ++checks;
  if(actual != expected) {
    ++failures;
    std::fprintf(stderr, "FAIL: %s — expected %lld, got %lld\n",
                 what.toUtf8().constData(), expected, actual);
  }
}

void checkNear(double actual, double expected, const QString& what)
{
  ++checks;
  if(std::fabs(actual - expected) > 1e-15 * std::fabs(expected)) {
    ++failures;
    std::fprintf(stderr, "FAIL: %s — expected %.17g, got %.17g\n",
                 what.toUtf8().constData(), expected, actual);
  }
}

QString readFileOrDie(const QString& path)
{
  QFile file(path);
  if(!file.open(QIODevice::ReadOnly)) {
    std::fprintf(stderr, "FAIL: cannot open %s\n", path.toUtf8().constData());
    std::exit(2);
  }
  return QString::fromUtf8(file.readAll());
}

const AltawrValueUpdate* findUpdate(const AltawrImportPlan& plan,
                                    const QString& componentName)
{
  for (const AltawrValueUpdate& update : plan.updates) {
    if (update.componentName == componentName) return &update;
  }
  return nullptr;
}

bool hasUnmatched(const AltawrImportPlan& plan, const QString& id)
{
  for (const AltawrUnmatchedElement& unmatched : plan.unmatched) {
    if (unmatched.id == id) return true;
  }
  return false;
}

// Finds a canonical element in exported JSON and returns its SI value.
double elementSi(const QString& jsonText, const QString& id, bool* ok)
{
  *ok = false;
  const QJsonDocument document = QJsonDocument::fromJson(jsonText.toUtf8());
  if(document.isNull()) return 0.0;
  const QJsonArray elements = document.object()
                                  .value(QLatin1String("circuit"))
                                  .toObject()
                                  .value(QLatin1String("elements"))
                                  .toArray();
  for (const QJsonValue& item : elements) {
    const QJsonObject object = item.toObject();
    if(object.value(QLatin1String("id")).toString() != id) continue;
    const QJsonArray parameters =
        object.value(QLatin1String("parameters")).toArray();
    for (const QJsonValue& parameterValue : parameters) {
      const QJsonObject parameter = parameterValue.toObject();
      if(parameter.value(QLatin1String("name")).toString() ==
         QLatin1String("L")) {
        *ok = true;
        return parameter.value(QLatin1String("value"))
            .toObject()
            .value(QLatin1String("value"))
            .toDouble();
      }
    }
  }
  return 0.0;
}

// Finds one named parameter of one canonical element and returns its SI value.
double elementParameterSi(const QString& jsonText, const QString& id,
                          const QString& parameterName, bool* ok)
{
  *ok = false;
  const QJsonDocument document = QJsonDocument::fromJson(jsonText.toUtf8());
  if(document.isNull()) return 0.0;
  const QJsonArray elements = document.object()
                                  .value(QLatin1String("circuit"))
                                  .toObject()
                                  .value(QLatin1String("elements"))
                                  .toArray();
  for (const QJsonValue& item : elements) {
    const QJsonObject object = item.toObject();
    if(object.value(QLatin1String("id")).toString() != id) continue;
    const QJsonArray parameters =
        object.value(QLatin1String("parameters")).toArray();
    for (const QJsonValue& parameterValue : parameters) {
      const QJsonObject parameter = parameterValue.toObject();
      if(parameter.value(QLatin1String("name")).toString() != parameterName) {
        continue;
      }
      const QJsonValue number = parameter.value(QLatin1String("value"))
                                    .toObject()
                                    .value(QLatin1String("value"));
      if(number.isDouble()) {
        *ok = true;
        return number.toDouble();
      }
    }
  }
  return 0.0;
}

// Reads the circuit.substrate record of the exported JSON (null when absent).
QJsonObject substrateRecord(const QString& jsonText, bool* ok)
{
  *ok = false;
  const QJsonDocument document = QJsonDocument::fromJson(jsonText.toUtf8());
  if(document.isNull()) return QJsonObject();
  const QJsonValue value = document.object()
                               .value(QLatin1String("circuit"))
                               .toObject()
                               .value(QLatin1String("substrate"));
  if(!value.isObject()) return QJsonObject();
  *ok = true;
  return value.toObject();
}

// Patches the SI value of exactly one named parameter of one canonical
// element (the way the AltAWR optimizer patches the W of an MLIN).
QString patchCanonicalParameter(const QString& jsonText, const QString& id,
                                const QString& parameterName, double newSi)
{
  QJsonDocument document = QJsonDocument::fromJson(jsonText.toUtf8());
  QJsonObject root = document.object();
  QJsonObject circuit = root.value(QLatin1String("circuit")).toObject();
  QJsonArray elements = circuit.value(QLatin1String("elements")).toArray();
  for (int i = 0; i < elements.size(); ++i) {
    QJsonObject object = elements.at(i).toObject();
    if(object.value(QLatin1String("id")).toString() != id) continue;
    QJsonArray parameters = object.value(QLatin1String("parameters")).toArray();
    for (int j = 0; j < parameters.size(); ++j) {
      QJsonObject parameter = parameters.at(j).toObject();
      if(parameter.value(QLatin1String("name")).toString() != parameterName) {
        continue;
      }
      QJsonObject value = parameter.value(QLatin1String("value")).toObject();
      value.insert(QLatin1String("value"), newSi);
      parameter.insert(QLatin1String("value"), value);
      parameters.replace(j, parameter);
    }
    object.insert(QLatin1String("parameters"), parameters);
    elements.replace(i, object);
  }
  circuit.insert(QLatin1String("elements"), elements);
  root.insert(QLatin1String("circuit"), circuit);
  document.setObject(root);
  return QString::fromUtf8(document.toJson(QJsonDocument::Indented));
}

// Patches the canonical JSON like the AltAWR optimizer would: sets the SI
// value of one element, and (optionally) appends an unknown element and a
// "canonical_patch" summary block.
QString patchCanonicalJson(const QString& jsonText, const QString& id,
                           double newSi, bool addExtras)
{
  QJsonDocument document = QJsonDocument::fromJson(jsonText.toUtf8());
  QJsonObject root = document.object();
  QJsonObject circuit =
      root.value(QLatin1String("circuit")).toObject();
  QJsonArray elements =
      circuit.value(QLatin1String("elements")).toArray();
  for (int i = 0; i < elements.size(); ++i) {
    QJsonObject object = elements.at(i).toObject();
    if(object.value(QLatin1String("id")).toString() != id) continue;
    QJsonArray parameters =
        object.value(QLatin1String("parameters")).toArray();
    for (int j = 0; j < parameters.size(); ++j) {
      QJsonObject parameter = parameters.at(j).toObject();
      QJsonObject value =
          parameter.value(QLatin1String("value")).toObject();
      value.insert(QLatin1String("value"), newSi);
      parameter.insert(QLatin1String("value"), value);
      parameters.replace(j, parameter);
    }
    object.insert(QLatin1String("parameters"), parameters);
    elements.replace(i, object);
  }
  if(addExtras) {
    QJsonObject stranger;
    stranger.insert(QLatin1String("type"),
                    QLatin1String("element"));
    stranger.insert(QLatin1String("id"), QLatin1String("L99"));
    stranger.insert(QLatin1String("kind"), QLatin1String("inductor"));
    QJsonArray strangerPorts;
    strangerPorts.append(QLatin1String("L99.1"));
    strangerPorts.append(QLatin1String("L99.2"));
    stranger.insert(QLatin1String("ports"), strangerPorts);
    QJsonArray strangerParameters;
    QJsonObject strangerValue;
    strangerValue.insert(QLatin1String("type"), QLatin1String("real"));
    strangerValue.insert(QLatin1String("unit"), QLatin1String("henry"));
    strangerValue.insert(QLatin1String("value"), 1e-6);
    QJsonObject strangerParameter;
    strangerParameter.insert(QLatin1String("name"), QLatin1String("L"));
    strangerParameter.insert(QLatin1String("value"), strangerValue);
    strangerParameters.append(strangerParameter);
    stranger.insert(QLatin1String("parameters"), strangerParameters);
    elements.append(stranger);
  }
  circuit.insert(QLatin1String("elements"), elements);
  root.insert(QLatin1String("circuit"), circuit);
  if(addExtras) {
    // the optimizer's summary block; the importer must tolerate it
    QJsonObject summary;
    summary.insert(QLatin1String("tool"), QLatin1String("altawr-optimize"));
    summary.insert(QLatin1String("iterations"),
                   QJsonValue(static_cast<double>(42)));
    root.insert(QLatin1String("canonical_patch"), summary);
  }
  document.setObject(root);
  return QString::fromUtf8(document.toJson(QJsonDocument::Indented));
}

// Finds the parameter_metadata array of one canonical element (empty and
// *ok=false when the element has no metadata or does not exist).
QJsonArray elementMetadata(const QString& jsonText, const QString& id,
                           bool* ok)
{
  *ok = false;
  const QJsonDocument document = QJsonDocument::fromJson(jsonText.toUtf8());
  if(document.isNull()) return QJsonArray();
  const QJsonArray elements = document.object()
                                  .value(QLatin1String("circuit"))
                                  .toObject()
                                  .value(QLatin1String("elements"))
                                  .toArray();
  for (const QJsonValue& item : elements) {
    const QJsonObject object = item.toObject();
    if(object.value(QLatin1String("id")).toString() != id) continue;
    const QJsonValue metadata =
        object.value(QLatin1String("parameter_metadata"));
    if(!metadata.isArray()) return QJsonArray();
    *ok = true;
    return metadata.toArray();
  }
  return QJsonArray();
}

// Returns the one metadata entry named *name from an element's metadata
// array, or a null object.
QJsonObject namedMetadata(const QJsonArray& metadata, const QString& name)
{
  for (const QJsonValue& item : metadata) {
    const QJsonObject object = item.toObject();
    if(object.value(QLatin1String("name")).toString() == name) return object;
  }
  return QJsonObject();
}

} // namespace


// The variable-driven optimization passthrough (altawr core #112): the
// optimizer's patched canonical JSON now carries the additive optional
// "variables"/"equations" members (the AWR VAR model — optimizable VARs
// with '#low nominal high' bounds plus the EQN reader-order block). The
// fork contract proven here, headless:
//   1. the FORK parser of the patched import (altawrParseCanonicalElements)
//      tolerates the new members — the value-apply flow is byte-for-byte
//      unchanged (the plan for a patched value is identical with and
//      without the members);
//   2. the fork-pinned core importer/writer round trip preserves the
//      variables (names, unitless values, the Opt bounds quartet) and the
//      equations byte-stably;
//   3. the fork export stays member-free (a Qucs-S schematic has no VAR
//      blocks), so legacy files keep their exact bytes.
void runVariableDrivenScenarios(const QString& schPath)
{
  QTemporaryDir dir;
  if(!dir.isValid()) {
    std::fprintf(stderr, "FAIL: cannot create temporary directory\n");
    std::exit(2);
  }
  const QString schText = readFileOrDie(schPath);

  // ---- the fork export carries no variables member -------------------
  const QString jsonPath = dir.filePath("export.altawr.json");
  QString error = altawrBridgeExportCanonicalJson(schPath, jsonPath);
  check(error.isEmpty(),
        QStringLiteral("variable scenario export succeeds (error: %1)")
            .arg(error));
  if (!error.isEmpty()) return;
  const QString baseJson = readFileOrDie(jsonPath);
  check(!baseJson.contains(QLatin1String("\"variables\"")),
        "fork export carries no variables member (legacy bytes)");

  // ---- inject the optimizer's variables/equations members ------------
  altawr::core::Schematic schematic;
  bool coreOk = false;
  try {
    schematic = altawr::core::parseCanonicalSchematic(baseJson.toStdString());
    coreOk = true;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL: core parse of the base export: %s\n", e.what());
  }
  check(coreOk, "core parses the base export");

  altawr::core::Variable d1;
  d1.name = "d1";
  d1.value = altawr::core::Real{1.0, altawr::core::Unit::none};
  altawr::core::OptimizationMetadata bounds;
  bounds.optimize = true;
  bounds.tune = false;
  bounds.minimum = altawr::core::Real{0.5, altawr::core::Unit::none};
  bounds.maximum = altawr::core::Real{2.0, altawr::core::Unit::none};
  bounds.display_minimum = altawr::core::DisplayReal{0.5, ""};
  bounds.display_maximum = altawr::core::DisplayReal{2.0, ""};
  d1.optimization = bounds;
  altawr::core::Variable fixed;
  fixed.name = "d2";
  fixed.value = altawr::core::Real{5.0, altawr::core::Unit::none};
  altawr::core::Equation equation;
  equation.name = "Leq";
  equation.expression = "{ 10*d2 }";
  schematic.variables = {d1, fixed};
  schematic.equations = {equation};
  const std::string withVariables = altawr::core::canonical(schematic);

  // ---- core round trip preserves the variables byte-stably -----------
  altawr::core::Schematic back;
  coreOk = false;
  try {
    back = altawr::core::parseCanonicalSchematic(withVariables);
    coreOk = true;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL: core parse of the variables document: %s\n",
                 e.what());
  }
  check(coreOk, "core parses the variables document");
  if (coreOk) {
    checkEqInt(static_cast<int>(back.variables.size()), 2,
               "core round trip keeps both variables");
    checkEqInt(static_cast<int>(back.equations.size()), 1,
               "core round trip keeps the equation");
    if (back.variables.size() == 2) {
      checkEqString(QString::fromStdString(back.variables[0].name),
                    QLatin1String("d1"), "variable d1 name survives");
      const auto* real =
          std::get_if<altawr::core::Real>(&back.variables[0].value);
      check(real != nullptr && real->value == 1.0 &&
                real->unit == altawr::core::Unit::none,
            "variable d1 value survives unitless");
      check(back.variables[0].optimization.has_value() &&
                back.variables[0].optimization->optimize &&
                back.variables[0].optimization->bounded &&
                back.variables[0].optimization->minimum.value == 0.5 &&
                back.variables[0].optimization->maximum.value == 2.0,
            "variable d1 Opt bounds survive");
    }
    const std::string rewritten = altawr::core::canonical(back);
    check(rewritten == withVariables,
          "core re-write of the variables document is byte-identical");
  }

  // ---- the fork value-apply flow is unchanged by the members ---------
  QList<AltawrComponentSnapshot> components;
  error.clear();
  check(altawrSnapshotsFromSchematicText(schText, &components, &error),
        "variable scenario snapshots parse");
  QList<AltawrCanonicalElement> baseElements;
  check(altawrParseCanonicalElements(baseJson, &baseElements, &error),
        "fork parser reads the base export");
  QList<AltawrCanonicalElement> withElements;
  check(altawrParseCanonicalElements(
            QString::fromStdString(withVariables), &withElements, &error),
        QStringLiteral("fork parser tolerates the variables member (error: %1)")
            .arg(error));
  checkEqInt(static_cast<int>(withElements.size()),
             static_cast<int>(baseElements.size()),
             "the variables member changes no element");
  // A patched value drives the SAME plan with and without the members:
  const QString basePatched =
      patchCanonicalJson(baseJson, QLatin1String("L1"), 2e-8, true);
  const QString variablesPatched = QString::fromStdString(withVariables);
  // Inject the same L1 patch into the variables document (value surgery on
  // the typed model keeps everything else identical).
  for (auto& element : schematic.circuit.elements) {
    if (element.id.value == "L1") {
      for (auto& parameter : element.parameters) {
        if (parameter.name == "L") {
          parameter.value = altawr::core::Real{2e-8, altawr::core::Unit::henry};
        }
      }
    }
  }
  const QString variablesPatchedText =
      QString::fromStdString(altawr::core::canonical(schematic));
  QList<AltawrCanonicalElement> basePatchedElements;
  check(altawrParseCanonicalElements(basePatched, &basePatchedElements, &error),
        "fork parser reads the patched base");
  QList<AltawrCanonicalElement> variablesPatchedElements;
  check(altawrParseCanonicalElements(
            variablesPatchedText, &variablesPatchedElements, &error),
        "fork parser reads the patched variables document");
  const AltawrImportPlan basePlan =
      altawrPlanCanonicalImport(basePatchedElements, components);
  const AltawrImportPlan variablesPlan =
      altawrPlanCanonicalImport(variablesPatchedElements, components);
  checkEqInt(static_cast<int>(variablesPlan.updates.size()),
             static_cast<int>(basePlan.updates.size()),
             "the import plan is unchanged by the variables member");
  // The value-apply flow is identical: same component, same old/new
  // spellings. (The not-matched lists are deliberately NOT compared: the
  // base-patched text carries the scenario-4 stranger element L99, the
  // typed-model variant does not — matching behavior, not stranger
  // bookkeeping, is the contract here.)
  check(!variablesPlan.updates.isEmpty(), "the variables plan has updates");
  if (!basePlan.updates.isEmpty() && !variablesPlan.updates.isEmpty()) {
    for (const AltawrValueUpdate& baseUpdate : basePlan.updates) {
      const AltawrValueUpdate* variablesUpdate =
          findUpdate(variablesPlan, baseUpdate.componentName);
      check(variablesUpdate != nullptr,
            QStringLiteral("the variables plan updates %1 too")
                .arg(baseUpdate.componentName));
      if (variablesUpdate != nullptr) {
        checkEqString(variablesUpdate->oldValue, baseUpdate.oldValue,
                      QStringLiteral("%1 old value unchanged")
                          .arg(baseUpdate.componentName));
        checkEqString(variablesUpdate->newValue, baseUpdate.newValue,
                      QStringLiteral("%1 new value unchanged")
                          .arg(baseUpdate.componentName));
      }
    }
  }
}

// The original lumped scenarios, exercised on the LPF sample fixture.
void runLumpedScenarios(const QString& schPath)
{
  QTemporaryDir dir;
  if(!dir.isValid()) {
    std::fprintf(stderr, "FAIL: cannot create temporary directory\n");
    std::exit(2);
  }
  const QString schText = readFileOrDie(schPath);

  // ---- scenario 1: the export itself -------------------------------
  const QString jsonPath = dir.filePath("export.altawr.json");
  QString error = altawrBridgeExportCanonicalJson(schPath, jsonPath);
  check(error.isEmpty(), "export returns no error");
  const QString jsonText = readFileOrDie(jsonPath);
  check(!jsonText.isEmpty(), "exported JSON is not empty");
  check(jsonText.contains(QLatin1String("\"elements\"")) &&
            jsonText.contains(QLatin1String("\"ports\"")),
        "exported JSON contains \"elements\" and \"ports\"");

  // ---- scenario 2: component snapshots from the sample schematic ---
  QList<AltawrComponentSnapshot> components;
  error.clear();
  check(altawrSnapshotsFromSchematicText(schText, &components, &error),
        "snapshots parse the sample schematic");
  checkEqInt(components.size(), 15, "sample has 15 component records");
  const AltawrComponentSnapshot* l1 = nullptr;
  const AltawrComponentSnapshot* c2 = nullptr;
  for (const AltawrComponentSnapshot& snapshot : components) {
    if (snapshot.name == QLatin1String("L1")) l1 = &snapshot;
    if (snapshot.name == QLatin1String("C2")) c2 = &snapshot;
  }
  check(l1 != nullptr && c2 != nullptr, "snapshots contain L1 and C2");
  if(l1 && c2) {
    checkEqString(l1->model, QLatin1String("L"), "L1 model");
    checkEqString(l1->properties.value(QLatin1String("L")),
                  QLatin1String("15.53 nH"), "L1 inductance string");
    checkEqString(c2->properties.value(QLatin1String("C")),
                  QLatin1String("9.197 pF"), "C2 capacitance string");
  }

  // ---- scenario 3: unpatched round trip changes nothing ------------
  QList<AltawrCanonicalElement> elements;
  check(altawrParseCanonicalElements(jsonText, &elements, &error),
        "unpatched JSON parses");
  checkEqInt(elements.size(), 7, "export has 7 L/C elements");
  const AltawrImportPlan plainPlan =
      altawrPlanCanonicalImport(elements, components);
  checkEqInt(plainPlan.updates.size(), 0,
             "unpatched plan has no updates");
  checkEqInt(plainPlan.unmatched.size(), 0,
             "unpatched plan matches every element");
  QString roundTripText;
  check(altawrApplyPlanToSchematicText(schText, plainPlan, &roundTripText,
                                       &error),
        "unpatched apply succeeds");
  check(roundTripText == schText,
        "unpatched round trip keeps the schematic byte-identical");

  // ---- scenario 4: patched import updates the schematic ------------
  bool siOk = false;
  const double l2OriginalSi = elementSi(jsonText, QLatin1String("L2"), &siOk);
  check(siOk, "exported JSON has L2");
  const QString patchedJson = patchCanonicalJson(
      jsonText, QLatin1String("L1"), 2e-8, true);
  const QString patchedC2 = patchCanonicalJson(
      patchedJson, QLatin1String("C2"), 6e-12, false);

  QList<AltawrCanonicalElement> patchedElements;
  check(altawrParseCanonicalElements(patchedC2, &patchedElements, &error),
        "patched JSON (extra element + canonical_patch block) parses");
  checkEqInt(patchedElements.size(), 8,
             "patched JSON has 8 elements including the stranger");
  const AltawrImportPlan patchedPlan =
      altawrPlanCanonicalImport(patchedElements, components);
  checkEqInt(patchedPlan.updates.size(), 2, "patched plan has 2 updates");
  checkEqInt(patchedPlan.unmatched.size(), 1,
             "unknown element id is reported as not matched");
  check(hasUnmatched(patchedPlan, QLatin1String("L99")),
        "L99 lands in the not-matched list");

  const AltawrValueUpdate* l1Update =
      findUpdate(patchedPlan, QLatin1String("L1"));
  const AltawrValueUpdate* c2Update =
      findUpdate(patchedPlan, QLatin1String("C2"));
  check(l1Update != nullptr && c2Update != nullptr,
        "patched plan updates L1 and C2");
  if(l1Update) {
    checkEqString(l1Update->oldValue, QLatin1String("15.53 nH"),
                  "L1 update old value");
    checkEqString(l1Update->newValue,
                  altawrFormatCanonicalSiValue(2e-8, QStringLiteral("H")),
                  "L1 update new value");
    checkNear(l1Update->siValue, 2e-8, "L1 update SI value");
  }
  if(c2Update) {
    checkEqString(c2Update->oldValue, QLatin1String("9.197 pF"),
                  "C2 update old value");
    checkEqString(c2Update->newValue,
                  altawrFormatCanonicalSiValue(6e-12, QStringLiteral("F")),
                  "C2 update new value");
  }

  QString patchedText;
  check(altawrApplyPlanToSchematicText(schText, patchedPlan, &patchedText,
                                       &error),
        "patched apply succeeds");
  int changedLines = 0;
  {
    const QStringList before =
        schText.split(QLatin1Char('\n'));
    const QStringList after =
        patchedText.split(QLatin1Char('\n'));
    checkEqInt(after.size(), before.size(),
               "apply keeps the line count");
    for (int i = 0; i < before.size() && i < after.size(); ++i) {
      if(before.at(i) != after.at(i)) ++changedLines;
    }
    checkEqInt(changedLines, 2, "apply changes exactly 2 lines");
    // untouched neighbours keep their bytes, updated values are present
    check(patchedText.contains(QLatin1String("<L L1 1 240 230 -31 -62 0 0 "
                                              "\"") +
                               (l1Update ? l1Update->newValue
                                         : QString()) +
                               QLatin1String("\"")),
          "L1 line carries the patched value");
    check(patchedText.contains(QLatin1String("<C C2 1 700 280 17 -26 0 1 "
                                              "\"") +
                               (c2Update ? c2Update->newValue
                                         : QString()) +
                               QLatin1String("\"")),
          "C2 line carries the patched value");
    check(patchedText.contains(QLatin1String("31.94 nH")),
          "L2 string stays untouched");
  }

  // the patched schematic re-exports with the patched SI values
  const QString patchedSchPath = dir.filePath("patched.sch");
  {
    QFile out(patchedSchPath);
    check(out.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "patched schematic file opens for writing");
    out.write(patchedText.toUtf8());
    out.flush();
  }
  const QString patchedJsonPath = dir.filePath("patched.altawr.json");
  error = altawrBridgeExportCanonicalJson(patchedSchPath, patchedJsonPath);
  check(error.isEmpty(),
        QStringLiteral("re-export of the patched schematic succeeds (error: %1)")
            .arg(error));
  const double l1ReSi =
      elementSi(readFileOrDie(patchedJsonPath), QLatin1String("L1"), &siOk);
  check(siOk, "re-exported JSON has L1");
  checkNear(l1ReSi, 2e-8, "re-exported L1 SI equals the patched value");
  const double l2ReSi =
      elementSi(readFileOrDie(patchedJsonPath), QLatin1String("L2"), &siOk);
  check(siOk, "re-exported JSON has L2");
  checkEqInt(static_cast<long long>(memcmp(&l2OriginalSi, &l2ReSi,
                                           sizeof(double))),
             0, "re-exported L2 SI is bit-identical to the original");

  // ---- scenario 5: formatting sanity -------------------------------
  checkEqString(altawrFormatCanonicalSiValue(15.53e-9, QStringLiteral("H")),
                QLatin1String("15.53 nH"), "format 15.53e-9 H");
  checkEqString(altawrFormatCanonicalSiValue(0.0, QStringLiteral("F")),
                QLatin1String("0 F"), "format 0 F");
  checkEqString(altawrFormatCanonicalSiValue(1e-3, QStringLiteral("H")),
                QLatin1String("1 mH"), "format 1e-3 H");

  // ---- scenario 6: malformed JSON fails with offset/path -----------
  const QString truncated = jsonText.left(jsonText.size() / 2);
  QList<AltawrCanonicalElement> ignore;
  error.clear();
  check(!altawrParseCanonicalElements(truncated, &ignore, &error),
        "truncated JSON fails to parse");
  check(error.contains(QLatin1String("offset")), "truncated JSON error "
        "names the offset");
  error.clear();
  check(!altawrParseCanonicalElements(
            QStringLiteral("{\"type\":\"schematic\"}"), &ignore, &error),
        "JSON without circuit fails to parse");
  check(error.contains(QLatin1String("circuit")), "structural error names "
        "the JSON path");

  // ---- scenario 7: schema violations for the consumed value --------
  {
    QJsonDocument document = QJsonDocument::fromJson(jsonText.toUtf8());
    QJsonObject root = document.object();
    QJsonObject circuit =
        root.value(QLatin1String("circuit")).toObject();
    QJsonArray elements = circuit.value(QLatin1String("elements")).toArray();
    for (int i = 0; i < elements.size(); ++i) {
      QJsonObject object = elements.at(i).toObject();
      if(object.value(QLatin1String("id")).toString() !=
         QLatin1String("L1")) {
        continue;
      }
      QJsonObject parameter = object.value(QLatin1String("parameters"))
                                  .toArray()
                                  .at(0)
                                  .toObject();
      QJsonObject value = parameter.value(QLatin1String("value")).toObject();
      value.insert(QLatin1String("unit"), QLatin1String("ohm"));
      parameter.insert(QLatin1String("value"), value);
      object.insert(QLatin1String("parameters"),
                    QJsonArray{parameter});
      elements.replace(i, object);
    }
    circuit.insert(QLatin1String("elements"), elements);
    root.insert(QLatin1String("circuit"), circuit);
    document.setObject(root);
    error.clear();
    check(!altawrParseCanonicalElements(
              QString::fromUtf8(document.toJson()), &ignore, &error),
          "wrong value unit fails to parse");
    check(error.contains(QLatin1String("henry")) &&
              error.contains(QLatin1String("circuit.elements")),
          "unit error names the path and the expected unit");
  }

  // ---- scenario 8: unusable values go to the not-matched list ------
  {
    const QString negative = patchCanonicalJson(
        jsonText, QLatin1String("L1"), -1e-9, false);
    QList<AltawrCanonicalElement> negativeElements;
    check(altawrParseCanonicalElements(negative, &negativeElements, &error),
          "negative JSON parses");
    const AltawrImportPlan negativePlan =
        altawrPlanCanonicalImport(negativeElements, components);
    checkEqInt(negativePlan.updates.size(), 0,
               "negative value produces no update");
    check(hasUnmatched(negativePlan, QLatin1String("L1")),
          "negative value is not matched");
  }

}

// Microstrip scenarios on the SUBST + MLIN fixture: the export carries the
// canonical substrate record and an mlin element (W/L/MSUB), the patched W
// import-back touches only the W property token, and the re-export confirms
// the new width.
void runMsubScenarios(const QString& schPath)
{
  QTemporaryDir dir;
  if(!dir.isValid()) {
    std::fprintf(stderr, "FAIL: cannot create temporary directory\n");
    std::exit(2);
  }
  const QString schText = readFileOrDie(schPath);

  // ---- export carries the substrate and the mlin element --------------
  const QString jsonPath = dir.filePath("msub_export.altawr.json");
  QString error = altawrBridgeExportCanonicalJson(schPath, jsonPath);
  check(error.isEmpty(), "msub export returns no error");
  const QString jsonText = readFileOrDie(jsonPath);

  bool subOk = false;
  const QJsonObject substrate = substrateRecord(jsonText, &subOk);
  check(subOk, "exported JSON carries a substrate record");
  checkEqString(substrate.value(QLatin1String("type")).toString(),
                QLatin1String("substrate"), "substrate type");
  checkEqString(substrate.value(QLatin1String("id")).toString(),
                QLatin1String("Subst1"), "substrate id");
  checkNear(substrate.value(QLatin1String("er")).toObject()
                .value(QLatin1String("value")).toDouble(), 4.4, "substrate Er");
  checkNear(substrate.value(QLatin1String("er_nom")).toObject()
                .value(QLatin1String("value")).toDouble(), 4.4,
            "substrate ErNom mirrors Er");
  checkNear(substrate.value(QLatin1String("h")).toObject()
                .value(QLatin1String("value")).toDouble(), 1.5e-3,
            "substrate H in SI meters");
  checkEqString(substrate.value(QLatin1String("h")).toObject()
                    .value(QLatin1String("unit")).toString(),
                QLatin1String("meter"), "substrate H unit");
  checkNear(substrate.value(QLatin1String("t")).toObject()
                .value(QLatin1String("value")).toDouble(), 35e-6,
            "substrate T in SI meters");
  checkNear(substrate.value(QLatin1String("rho")).toObject()
                .value(QLatin1String("value")).toDouble(), 0.7,
            "substrate Rho");
  checkNear(substrate.value(QLatin1String("tand")).toObject()
                .value(QLatin1String("value")).toDouble(), 0.0,
            "substrate Tand");

  bool wOk = false;
  const double wExportedSi = elementParameterSi(jsonText, QLatin1String("TL1"),
                                                QLatin1String("W"), &wOk);
  check(wOk, "exported JSON has TL1 W");
  checkNear(wExportedSi, 6e-3, "TL1 W exports in SI meters");
  bool lOk = false;
  const double lExportedSi = elementParameterSi(jsonText, QLatin1String("TL1"),
                                                QLatin1String("L"), &lOk);
  check(lOk, "exported JSON has TL1 L");
  checkNear(lExportedSi, 5e-3, "TL1 L exports in SI meters");

  // ---- snapshots recover the MLIN properties --------------------------
  QList<AltawrComponentSnapshot> components;
  error.clear();
  check(altawrSnapshotsFromSchematicText(schText, &components, &error),
        "msub snapshots parse the sample schematic");
  const AltawrComponentSnapshot* tl1 = nullptr;
  const AltawrComponentSnapshot* subst1 = nullptr;
  for (const AltawrComponentSnapshot& snapshot : components) {
    if (snapshot.name == QLatin1String("TL1")) tl1 = &snapshot;
    if (snapshot.name == QLatin1String("Subst1")) subst1 = &snapshot;
  }
  check(tl1 != nullptr && subst1 != nullptr, "snapshots contain TL1 and Subst1");
  if(tl1) {
    checkEqString(tl1->model, QLatin1String("MLIN"), "TL1 model");
    checkEqString(tl1->properties.value(QLatin1String("W")),
                  QLatin1String("6 mm"), "TL1 width string");
    checkEqString(tl1->properties.value(QLatin1String("Subst")),
                  QLatin1String("Subst1"), "TL1 substrate reference");
    checkEqString(tl1->properties.value(QLatin1String("L")),
                  QLatin1String("5 mm"), "TL1 length string");
  }
  if(subst1) {
    // SUBST is read-only in this slice: the snapshot recovers its model but
    // no editable properties (the substrate flows through the export only).
    checkEqString(subst1->model, QLatin1String("SUBST"), "Subst1 model");
  }

  // ---- unpatched round trip changes nothing ---------------------------
  QList<AltawrCanonicalElement> elements;
  check(altawrParseCanonicalElements(jsonText, &elements, &error),
        "msub JSON parses");
  checkEqInt(elements.size(), 1, "msub export has 1 editable element");
  const AltawrImportPlan plainPlan =
      altawrPlanCanonicalImport(elements, components);
  checkEqInt(plainPlan.updates.size(), 0,
             "unpatched msub plan has no updates");
  checkEqInt(plainPlan.unmatched.size(), 0,
             "unpatched msub plan matches the mlin element");
  QString roundTripText;
  check(altawrApplyPlanToSchematicText(schText, plainPlan, &roundTripText,
                                       &error),
        "unpatched msub apply succeeds");
  check(roundTripText == schText,
        "unpatched msub round trip keeps the schematic byte-identical");

  // ---- patched W import updates only the W token ----------------------
  const QString patchedJson = patchCanonicalParameter(
      jsonText, QLatin1String("TL1"), QLatin1String("W"), 3e-3);
  QList<AltawrCanonicalElement> patchedElements;
  check(altawrParseCanonicalElements(patchedJson, &patchedElements, &error),
        "patched msub JSON parses");
  const AltawrImportPlan patchedPlan =
      altawrPlanCanonicalImport(patchedElements, components);
  checkEqInt(patchedPlan.updates.size(), 1, "patched msub plan has 1 update");
  checkEqInt(patchedPlan.unmatched.size(), 0,
             "patched msub plan has no unmatched elements");
  const AltawrValueUpdate* wUpdate =
      patchedPlan.updates.isEmpty() ? nullptr : &patchedPlan.updates.first();
  check(wUpdate != nullptr, "patched msub plan updates TL1");
  if(wUpdate) {
    checkEqString(wUpdate->componentName, QLatin1String("TL1"),
                  "msub update component");
    checkEqString(wUpdate->propertyName, QLatin1String("W"),
                  "msub update property");
    checkEqInt(wUpdate->propertyIndex, 1, "msub W sits at property index 1");
    checkEqString(wUpdate->oldValue, QLatin1String("6 mm"),
                  "msub update old value");
    checkEqString(wUpdate->newValue,
                  altawrFormatCanonicalSiValue(3e-3, QStringLiteral("m")),
                  "msub update new value");
    checkNear(wUpdate->siValue, 3e-3, "msub update SI value");
  }

  QString patchedText;
  check(altawrApplyPlanToSchematicText(schText, patchedPlan, &patchedText,
                                       &error),
        "patched msub apply succeeds");
  {
    int changedLines = 0;
    const QStringList before = schText.split(QLatin1Char('\n'));
    const QStringList after = patchedText.split(QLatin1Char('\n'));
    checkEqInt(after.size(), before.size(), "msub apply keeps the line count");
    for (int i = 0; i < before.size() && i < after.size(); ++i) {
      if(before.at(i) != after.at(i)) ++changedLines;
    }
    checkEqInt(changedLines, 1, "msub apply changes exactly 1 line");
    check(patchedText.contains(QLatin1String("\"Subst1\" 0 \"3 mm\" 1")),
          "msub W token is replaced");
    check(patchedText.contains(QLatin1String("\"5 mm\" 1")),
          "msub L token stays untouched");
    check(patchedText.contains(QLatin1String("<SUBST Subst1")),
          "msub substrate line stays untouched");
  }

  // ---- the patched schematic re-exports with the patched width --------
  const QString patchedSchPath = dir.filePath("msub_patched.sch");
  {
    QFile out(patchedSchPath);
    check(out.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "patched msub schematic file opens for writing");
    out.write(patchedText.toUtf8());
    out.flush();
  }
  const QString patchedJsonPath = dir.filePath("msub_patched.altawr.json");
  error = altawrBridgeExportCanonicalJson(patchedSchPath, patchedJsonPath);
  check(error.isEmpty(),
        QStringLiteral("re-export of the patched msub schematic succeeds "
                       "(error: %1)").arg(error));
  bool reOk = false;
  const double wReSi = elementParameterSi(readFileOrDie(patchedJsonPath),
                                          QLatin1String("TL1"),
                                          QLatin1String("W"), &reOk);
  check(reOk, "re-exported msub JSON has TL1 W");
  checkNear(wReSi, 3e-3, "re-exported TL1 W equals the patched width");
  const double lReSi = elementParameterSi(readFileOrDie(patchedJsonPath),
                                          QLatin1String("TL1"),
                                          QLatin1String("L"), &reOk);
  check(reOk, "re-exported msub JSON has TL1 L");
  checkNear(lReSi, 5e-3, "re-exported TL1 L is unchanged");

  // ---- schema violation: wrong unit on the consumed W value -----------
  {
    QJsonDocument document = QJsonDocument::fromJson(jsonText.toUtf8());
    QJsonObject root = document.object();
    QJsonObject circuit = root.value(QLatin1String("circuit")).toObject();
    QJsonArray exported = circuit.value(QLatin1String("elements")).toArray();
    for (int i = 0; i < exported.size(); ++i) {
      QJsonObject object = exported.at(i).toObject();
      if(object.value(QLatin1String("id")).toString() != QLatin1String("TL1")) {
        continue;
      }
      QJsonArray parameters = object.value(QLatin1String("parameters")).toArray();
      for (int j = 0; j < parameters.size(); ++j) {
        QJsonObject parameter = parameters.at(j).toObject();
        if(parameter.value(QLatin1String("name")).toString() !=
           QLatin1String("W")) {
          continue;
        }
        QJsonObject value = parameter.value(QLatin1String("value")).toObject();
        value.insert(QLatin1String("unit"), QLatin1String("farad"));
        parameter.insert(QLatin1String("value"), value);
        parameters.replace(j, parameter);
      }
      object.insert(QLatin1String("parameters"), parameters);
      exported.replace(i, object);
    }
    circuit.insert(QLatin1String("elements"), exported);
    root.insert(QLatin1String("circuit"), circuit);
    document.setObject(root);
    error.clear();
    QList<AltawrCanonicalElement> ignore;
    check(!altawrParseCanonicalElements(
              QString::fromUtf8(document.toJson()), &ignore, &error),
          "wrong W unit fails to parse");
    check(error.contains(QLatin1String("meter")) &&
              error.contains(QLatin1String("circuit.elements")),
          "W unit error names the path and the expected unit");
  }

  // ---- unusable W values go to the not-matched list -------------------
  {
    const QString negative = patchCanonicalParameter(
        jsonText, QLatin1String("TL1"), QLatin1String("W"), -1e-3);
    QList<AltawrCanonicalElement> negativeElements;
    check(altawrParseCanonicalElements(negative, &negativeElements, &error),
          "negative W JSON parses");
    const AltawrImportPlan negativePlan =
        altawrPlanCanonicalImport(negativeElements, components);
    checkEqInt(negativePlan.updates.size(), 0,
               "negative W produces no update");
    check(hasUnmatched(negativePlan, QLatin1String("TL1")),
          "negative W is not matched");
  }
}

// AltAWR "Opt" optimization marking scenarios: bounded/unbounded/empty
// markings on the LPF fixture travel into parameter_metadata, unmarked and
// legacy components stay metadata-free, malformed markings fail the export
// fast with a named error, and the marking survives the schematic text
// round trip (the property text is the single source of truth).
void runOptScenarios(const QString& lpfOptPath, const QString& msubOptPath,
                     const QString& badPath)
{
  QTemporaryDir dir;
  if(!dir.isValid()) {
    std::fprintf(stderr, "FAIL: cannot create temporary directory\n");
    std::exit(2);
  }
  const QString schText = readFileOrDie(lpfOptPath);

  // ---- bounded/unbounded/empty markings land in parameter_metadata ----
  const QString jsonPath = dir.filePath("lpf_opt.altawr.json");
  QString error = altawrBridgeExportCanonicalJson(lpfOptPath, jsonPath);
  check(error.isEmpty(),
        QStringLiteral("export of the Opt-marked LPF succeeds (error: %1)")
            .arg(error));
  const QString jsonText = readFileOrDie(jsonPath);

  bool metaOk = false;
  const QJsonArray l1Meta =
      elementMetadata(jsonText, QLatin1String("L1"), &metaOk);
  check(metaOk, "L1 carries parameter_metadata");
  checkEqInt(l1Meta.size(), 1, "L1 metadata has one entry");
  const QJsonObject l1 = namedMetadata(l1Meta, QLatin1String("L"));
  check(!l1.isEmpty(), "L1 metadata names the \"L\" parameter");
  checkNear(l1.value(QLatin1String("display")).toObject()
                .value(QLatin1String("value")).toDouble(),
            15.53, "L1 metadata display value");
  checkEqString(l1.value(QLatin1String("display")).toObject()
                    .value(QLatin1String("unit")).toString(),
                QLatin1String("nH"), "L1 metadata display unit");
  const QJsonObject l1Opt =
      l1.value(QLatin1String("optimization")).toObject();
  check(!l1Opt.isEmpty(), "L1 metadata carries optimization");
  check(l1Opt.value(QLatin1String("optimize")).toBool(false),
        "L1 optimization optimize=true");
  check(!l1Opt.value(QLatin1String("tune")).toBool(true),
        "L1 optimization tune=false");
  check(!l1Opt.contains(QLatin1String("bounded")),
        "bounded L1 omits the bounded key");
  checkEqString(l1Opt.value(QLatin1String("minimum")).toObject()
                    .value(QLatin1String("type")).toString(),
                QLatin1String("real"), "L1 minimum is real");
  checkEqString(l1Opt.value(QLatin1String("minimum")).toObject()
                    .value(QLatin1String("unit")).toString(),
                QLatin1String("henry"), "L1 minimum unit");
  checkNear(l1Opt.value(QLatin1String("minimum")).toObject()
                .value(QLatin1String("value")).toDouble(),
            8e-9, "L1 minimum value");
  checkEqString(l1Opt.value(QLatin1String("maximum")).toObject()
                    .value(QLatin1String("unit")).toString(),
                QLatin1String("henry"), "L1 maximum unit");
  checkNear(l1Opt.value(QLatin1String("maximum")).toObject()
                .value(QLatin1String("value")).toDouble(),
            30e-9, "L1 maximum value");
  checkNear(l1Opt.value(QLatin1String("display_minimum")).toObject()
                .value(QLatin1String("value")).toDouble(),
            8.0, "L1 display minimum");
  checkEqString(l1Opt.value(QLatin1String("display_minimum")).toObject()
                    .value(QLatin1String("unit")).toString(),
                QLatin1String("nH"), "L1 display minimum unit");
  checkNear(l1Opt.value(QLatin1String("display_maximum")).toObject()
                .value(QLatin1String("value")).toDouble(),
            30.0, "L1 display maximum");
  checkEqString(l1Opt.value(QLatin1String("display_maximum")).toObject()
                    .value(QLatin1String("unit")).toString(),
                QLatin1String("nH"), "L1 display maximum unit");

  const QJsonObject l3 = namedMetadata(
      elementMetadata(jsonText, QLatin1String("L3"), &metaOk),
      QLatin1String("L"));
  check(metaOk && !l3.isEmpty(), "L3 (unbounded) carries L metadata");
  const QJsonObject l3Opt =
      l3.value(QLatin1String("optimization")).toObject();
  check(l3Opt.value(QLatin1String("optimize")).toBool(false),
        "L3 optimization optimize=true");
  check(!l3Opt.value(QLatin1String("tune")).toBool(true),
        "L3 optimization tune=false");
  check(l3Opt.contains(QLatin1String("bounded")) &&
            !l3Opt.value(QLatin1String("bounded")).toBool(true),
        "unbounded L3 writes bounded=false");
  check(!l3Opt.contains(QLatin1String("minimum")) &&
            !l3Opt.contains(QLatin1String("maximum")) &&
            !l3Opt.contains(QLatin1String("display_minimum")) &&
            !l3Opt.contains(QLatin1String("display_maximum")),
        "unbounded L3 omits the bounds keys");
  checkEqString(l3.value(QLatin1String("display")).toObject()
                    .value(QLatin1String("unit")).toString(),
                QLatin1String("nH"), "L3 display unit");
  checkNear(l3.value(QLatin1String("display")).toObject()
                .value(QLatin1String("value")).toDouble(),
            33.26, "L3 display value");

  const QJsonObject c1 = namedMetadata(
      elementMetadata(jsonText, QLatin1String("C1"), &metaOk),
      QLatin1String("C"));
  check(metaOk && !c1.isEmpty(), "C1 carries C metadata");
  checkEqString(c1.value(QLatin1String("display")).toObject()
                    .value(QLatin1String("unit")).toString(),
                QLatin1String("pF"), "C1 metadata display unit");
  checkNear(c1.value(QLatin1String("display")).toObject()
                .value(QLatin1String("value")).toDouble(),
            9.596, "C1 metadata display value");
  checkEqString(c1.value(QLatin1String("optimization")).toObject()
                    .value(QLatin1String("minimum")).toObject()
                    .value(QLatin1String("unit")).toString(),
                QLatin1String("farad"), "C1 minimum unit");
  checkNear(c1.value(QLatin1String("optimization")).toObject()
                .value(QLatin1String("minimum")).toObject()
                .value(QLatin1String("value")).toDouble(),
            7e-12, "C1 minimum value");
  checkNear(c1.value(QLatin1String("optimization")).toObject()
                .value(QLatin1String("maximum")).toObject()
                .value(QLatin1String("value")).toDouble(),
            14e-12, "C1 maximum value");

  // unmarked components (legacy line or empty Opt pair) stay metadata-free
  for (const QString& id : {QStringLiteral("L2"), QStringLiteral("L4"),
                            QStringLiteral("C2"), QStringLiteral("C3")}) {
    elementMetadata(jsonText, id, &metaOk);
    check(!metaOk,
          QStringLiteral("%1 has no parameter_metadata").arg(id));
  }

  // ---- the marking survives the text round trip ------------------------
  QList<AltawrComponentSnapshot> components;
  error.clear();
  check(altawrSnapshotsFromSchematicText(schText, &components, &error),
        QStringLiteral("snapshots parse the Opt-marked LPF (%1)").arg(error));
  checkEqInt(components.size(), 15, "Opt LPF has 15 component records");
  const AltawrComponentSnapshot* l1Snap = nullptr;
  const AltawrComponentSnapshot* l2Snap = nullptr;
  const AltawrComponentSnapshot* l3Snap = nullptr;
  const AltawrComponentSnapshot* l4Snap = nullptr;
  const AltawrComponentSnapshot* tlSnap = nullptr;
  QList<AltawrComponentSnapshot> msubComponents;
  const QString msubText = readFileOrDie(msubOptPath);
  check(altawrSnapshotsFromSchematicText(msubText, &msubComponents, &error),
        "snapshots parse the Opt-marked msub schematic");
  for (const AltawrComponentSnapshot& snapshot : components) {
    if (snapshot.name == QLatin1String("L1")) l1Snap = &snapshot;
    if (snapshot.name == QLatin1String("L2")) l2Snap = &snapshot;
    if (snapshot.name == QLatin1String("L3")) l3Snap = &snapshot;
    if (snapshot.name == QLatin1String("L4")) l4Snap = &snapshot;
  }
  for (const AltawrComponentSnapshot& snapshot : msubComponents) {
    if (snapshot.name == QLatin1String("TL1")) tlSnap = &snapshot;
  }
  check(l1Snap && l2Snap && l3Snap && l4Snap && tlSnap,
        "snapshots contain L1..L4 and TL1");
  if(l1Snap) {
    checkEqString(l1Snap->properties.value(QLatin1String("Opt")),
                  QLatin1String("#8n 15.53n 30n"), "L1 Opt text round trip");
    checkEqString(l1Snap->properties.value(QLatin1String("L")),
                  QLatin1String("15.53 nH"), "L1 value survives the round trip");
  }
  if(l2Snap) {
    check(!l2Snap->properties.contains(QLatin1String("Opt")),
          "legacy L2 line has no Opt property");
  }
  if(l3Snap) {
    checkEqString(l3Snap->properties.value(QLatin1String("Opt")),
                  QLatin1String("\\"), "L3 unbounded Opt text round trip");
  }
  if(l4Snap) {
    checkEqString(l4Snap->properties.value(QLatin1String("Opt")),
                  QString(), "L4 empty Opt text round trip");
  }
  if(tlSnap) {
    checkEqString(tlSnap->properties.value(QLatin1String("Opt")),
                  QLatin1String("#2mm 6mm 12mm"), "TL1 Opt text round trip");
    checkEqString(tlSnap->properties.value(QLatin1String("W")),
                  QLatin1String("6 mm"), "TL1 W survives the round trip");
  }

  // import-back still works on an Opt-marked schematic: patch W, apply, and
  // the Opt pair stays in the line while the value changes
  const QString msubJsonPath = dir.filePath("msub_opt.altawr.json");
  error = altawrBridgeExportCanonicalJson(msubOptPath, msubJsonPath);
  check(error.isEmpty(),
        QStringLiteral("export of the Opt-marked msub succeeds (error: %1)")
            .arg(error));
  const QString msubJson = readFileOrDie(msubJsonPath);
  bool siOk = false;
  checkNear(elementParameterSi(msubJson, QLatin1String("TL1"),
                               QLatin1String("W"), &siOk),
            6e-3, "TL1 W exports in SI meters despite the marking");
  QList<AltawrCanonicalElement> elements;
  check(altawrParseCanonicalElements(msubJson, &elements, &error),
        "Opt-marked export parses for the import plan");
  const QString patchedMsubJson = patchCanonicalParameter(
      msubJson, QLatin1String("TL1"), QLatin1String("W"), 3e-3);
  QList<AltawrCanonicalElement> patchedElements;
  check(altawrParseCanonicalElements(patchedMsubJson, &patchedElements,
                                     &error),
        "patched Opt-marked msub JSON parses");
  const AltawrImportPlan plan =
      altawrPlanCanonicalImport(patchedElements, msubComponents);
  checkEqInt(plan.updates.size(), 1, "Opt-marked msub plan has 1 update");
  QString patchedMsubText;
  check(altawrApplyPlanToSchematicText(msubText, plan, &patchedMsubText,
                                       &error),
        "Opt-marked msub apply succeeds");
  check(patchedMsubText.contains(QLatin1String("\"3 mm\" 1 \"5 mm\"")),
        "import-back replaces only the W token");
  check(patchedMsubText.contains(QLatin1String("\"#2mm 6mm 12mm\" 0>")),
        "import-back keeps the Opt pair");
  // re-export applies the "current value wins" rule for the metadata nominal
  const QString patchedMsubPath = dir.filePath("msub_opt_patched.sch");
  {
    QFile out(patchedMsubPath);
    check(out.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "patched Opt msub file opens for writing");
    out.write(patchedMsubText.toUtf8());
    out.flush();
  }
  const QString patchedMsubJsonPath =
      dir.filePath("msub_opt_patched.altawr.json");
  error = altawrBridgeExportCanonicalJson(patchedMsubPath,
                                          patchedMsubJsonPath);
  check(error.isEmpty(),
        QStringLiteral("re-export of the patched Opt msub succeeds "
                       "(error: %1)").arg(error));
  const QJsonObject tlRe = namedMetadata(
      elementMetadata(readFileOrDie(patchedMsubJsonPath),
                      QLatin1String("TL1"), &metaOk),
      QLatin1String("W"));
  check(metaOk && !tlRe.isEmpty(), "re-exported TL1 keeps W metadata");
  checkNear(tlRe.value(QLatin1String("display")).toObject()
                .value(QLatin1String("value")).toDouble(),
            3.0, "re-exported TL1 metadata follows the new current value");
  checkEqString(tlRe.value(QLatin1String("display")).toObject()
                    .value(QLatin1String("unit")).toString(),
                QLatin1String("mm"), "re-exported TL1 display unit");
  checkNear(tlRe.value(QLatin1String("optimization")).toObject()
                .value(QLatin1String("minimum")).toObject()
                .value(QLatin1String("value")).toDouble(),
            2e-3, "re-exported TL1 bounds stay at the Opt text");

  // ---- msub export carries the substrate record and the W metadata -----
  {
    bool subOk = false;
    const QJsonObject record = substrateRecord(msubJson, &subOk);
    check(subOk &&
              record.value(QLatin1String("id")).toString() ==
                  QLatin1String("Subst1"),
          "msub export keeps the substrate record");
    checkNear(elementParameterSi(msubJson, QLatin1String("TL1"),
                                 QLatin1String("L"), &siOk),
              5e-3, "TL1 L stays metadata-free value-wise");
    elementMetadata(msubJson, QLatin1String("TL1"), &metaOk);
    const QJsonObject tlW = namedMetadata(
        elementMetadata(msubJson, QLatin1String("TL1"), &metaOk),
        QLatin1String("W"));
    check(metaOk && !tlW.isEmpty(), "msub export carries TL1 W metadata");
    checkNear(tlW.value(QLatin1String("optimization")).toObject()
                  .value(QLatin1String("minimum")).toObject()
                  .value(QLatin1String("value")).toDouble(),
              2e-3, "TL1 W minimum in SI meters");
    checkEqString(tlW.value(QLatin1String("optimization")).toObject()
                      .value(QLatin1String("minimum")).toObject()
                      .value(QLatin1String("unit")).toString(),
                  QLatin1String("meter"), "TL1 W minimum unit");
    checkNear(tlW.value(QLatin1String("optimization")).toObject()
                  .value(QLatin1String("maximum")).toObject()
                  .value(QLatin1String("value")).toDouble(),
              12e-3, "TL1 W maximum in SI meters");
    checkEqString(tlW.value(QLatin1String("display")).toObject()
                      .value(QLatin1String("unit")).toString(),
                  QLatin1String("mm"), "TL1 W display unit");
    checkNear(tlW.value(QLatin1String("display")).toObject()
                  .value(QLatin1String("value")).toDouble(),
              6.0, "TL1 W display value");
    // only W carries metadata; the L parameter metadata is absent
    check(namedMetadata(
              elementMetadata(msubJson, QLatin1String("TL1"), &metaOk),
              QLatin1String("L")).isEmpty(),
          "TL1 L has no metadata (W is the mlin marking target)");
  }

  // ---- malformed Opt text fails the export fast ------------------------
  const QString badJsonPath = dir.filePath("never_written.altawr.json");
  QFile::remove(badJsonPath);
  error = altawrBridgeExportCanonicalJson(badPath, badJsonPath);
  check(!error.isEmpty(), "malformed Opt text fails the export");
  check(error.contains(QLatin1String("L1")),
        QStringLiteral("malformed error names the component (%1)").arg(error));
  check(error.contains(QLatin1String("malformed")),
        "malformed error names the problem");
  check(!QFile::exists(badJsonPath), "failed export writes no JSON file");

  // ---- current value outside the Opt bounds fails the export -----------
  {
    const QString drifted = schText;
    const int at = drifted.indexOf(QLatin1String("\"15.53 nH\""));
    check(at >= 0, "drift scenario finds the L1 value text");
    QString driftedText = drifted;
    driftedText.replace(at, static_cast<int>(strlen("\"15.53 nH\"")),
                        QLatin1String("\"40 nH\""));
    const QString driftedPath = dir.filePath("lpf_opt_drifted.sch");
    {
      QFile out(driftedPath);
      check(out.open(QIODevice::WriteOnly | QIODevice::Truncate),
            "drifted schematic file opens for writing");
      out.write(driftedText.toUtf8());
      out.flush();
    }
    const QString driftedJsonPath = dir.filePath("never_written2.altawr.json");
    error = altawrBridgeExportCanonicalJson(driftedPath, driftedJsonPath);
    check(!error.isEmpty(),
          "current value outside the Opt bounds fails the export");
    check(error.contains(QLatin1String("L1")) &&
              error.contains(QLatin1String("bounds")),
          QStringLiteral("drift error names the component and the bounds (%1)")
              .arg(error));
  }
}

// Resistor scenarios on the r_opt fixture: the marked R exports "ohm"
// metadata, unmarked and legacy resistors stay metadata-free, the import-back
// applies patched R values to the R property, and the re-export confirms the
// new resistance.
void runResistorScenarios(const QString& schPath)
{
  QTemporaryDir dir;
  if(!dir.isValid()) {
    std::fprintf(stderr, "FAIL: cannot create temporary directory\n");
    std::exit(2);
  }
  const QString schText = readFileOrDie(schPath);

  // ---- export: marked R carries ohm metadata, others stay clean ---------
  const QString jsonPath = dir.filePath("r_opt.altawr.json");
  QString error = altawrBridgeExportCanonicalJson(schPath, jsonPath);
  check(error.isEmpty(),
        QStringLiteral("export of the Opt-marked resistor succeeds (error: %1)")
            .arg(error));
  const QString jsonText = readFileOrDie(jsonPath);

  bool rOk = false;
  checkNear(elementParameterSi(jsonText, QLatin1String("R1"),
                               QLatin1String("R"), &rOk),
            50.0, "R1 R exports in SI ohms");
  check(rOk, "exported JSON has R1 R");

  bool metaOk = false;
  const QJsonArray r1Meta =
      elementMetadata(jsonText, QLatin1String("R1"), &metaOk);
  check(metaOk, "R1 carries parameter_metadata");
  checkEqInt(r1Meta.size(), 1, "R1 metadata has one entry");
  const QJsonObject r1 = namedMetadata(r1Meta, QLatin1String("R"));
  check(!r1.isEmpty(), "R1 metadata names the \"R\" parameter");
  checkNear(r1.value(QLatin1String("display")).toObject()
                .value(QLatin1String("value")).toDouble(),
            50.0, "R1 metadata display value");
  checkEqString(r1.value(QLatin1String("display")).toObject()
                    .value(QLatin1String("unit")).toString(),
                QLatin1String("Ohm"), "R1 metadata display unit");
  const QJsonObject r1Opt = r1.value(QLatin1String("optimization")).toObject();
  check(!r1Opt.isEmpty(), "R1 metadata carries optimization");
  check(r1Opt.value(QLatin1String("optimize")).toBool(false),
        "R1 optimization optimize=true");
  check(!r1Opt.contains(QLatin1String("bounded")),
        "bounded R1 omits the bounded key");
  checkEqString(r1Opt.value(QLatin1String("minimum")).toObject()
                    .value(QLatin1String("unit")).toString(),
                QLatin1String("ohm"), "R1 minimum unit");
  checkNear(r1Opt.value(QLatin1String("minimum")).toObject()
                .value(QLatin1String("value")).toDouble(),
            10.0, "R1 minimum value");
  checkEqString(r1Opt.value(QLatin1String("maximum")).toObject()
                    .value(QLatin1String("unit")).toString(),
                QLatin1String("ohm"), "R1 maximum unit");
  checkNear(r1Opt.value(QLatin1String("maximum")).toObject()
                .value(QLatin1String("value")).toDouble(),
            100.0, "R1 maximum value");
  checkEqString(r1Opt.value(QLatin1String("display_minimum")).toObject()
                    .value(QLatin1String("unit")).toString(),
                QLatin1String("Ohm"), "R1 display minimum unit");
  checkEqString(r1Opt.value(QLatin1String("display_maximum")).toObject()
                    .value(QLatin1String("unit")).toString(),
                QLatin1String("Ohm"), "R1 display maximum unit");

  // unmarked resistors (empty Opt pair or legacy line) stay metadata-free
  for (const QString& id : {QStringLiteral("R2"), QStringLiteral("R3")}) {
    elementMetadata(jsonText, id, &metaOk);
    check(!metaOk,
          QStringLiteral("%1 has no parameter_metadata").arg(id));
  }

  // ---- snapshots recover the resistor properties ------------------------
  QList<AltawrComponentSnapshot> components;
  error.clear();
  check(altawrSnapshotsFromSchematicText(schText, &components, &error),
        QStringLiteral("snapshots parse the resistor fixture (%1)").arg(error));
  const AltawrComponentSnapshot* r1Snap = nullptr;
  const AltawrComponentSnapshot* r2Snap = nullptr;
  const AltawrComponentSnapshot* r3Snap = nullptr;
  for (const AltawrComponentSnapshot& snapshot : components) {
    if (snapshot.name == QLatin1String("R1")) r1Snap = &snapshot;
    if (snapshot.name == QLatin1String("R2")) r2Snap = &snapshot;
    if (snapshot.name == QLatin1String("R3")) r3Snap = &snapshot;
  }
  check(r1Snap && r2Snap && r3Snap, "snapshots contain R1, R2 and R3");
  if(r1Snap) {
    checkEqString(r1Snap->model, QLatin1String("R"), "R1 model");
    checkEqString(r1Snap->properties.value(QLatin1String("R")),
                  QLatin1String("50 Ohm"), "R1 resistance string");
    checkEqString(r1Snap->properties.value(QLatin1String("Opt")),
                  QLatin1String("#10 50 100"), "R1 Opt text round trip");
  }
  if(r2Snap) {
    checkEqString(r2Snap->properties.value(QLatin1String("Opt")),
                  QString(), "R2 empty Opt text round trip");
  }
  if(r3Snap) {
    check(!r3Snap->properties.contains(QLatin1String("Opt")),
          "legacy R3 line has no Opt property");
  }

  // ---- patched R import-back touches only the R token -------------------
  const QString patchedJson = patchCanonicalParameter(
      jsonText, QLatin1String("R1"), QLatin1String("R"), 30.0);
  const QString patchedBoth = patchCanonicalParameter(
      patchedJson, QLatin1String("R2"), QLatin1String("R"), 60.0);
  QList<AltawrCanonicalElement> patchedElements;
  check(altawrParseCanonicalElements(patchedBoth, &patchedElements, &error),
        "patched resistor JSON parses");
  const AltawrImportPlan plan =
      altawrPlanCanonicalImport(patchedElements, components);
  checkEqInt(plan.updates.size(), 2, "patched resistor plan has 2 updates");
  checkEqInt(plan.unmatched.size(), 0,
             "patched resistor plan has no unmatched elements");
  const AltawrValueUpdate* r1Update =
      findUpdate(plan, QLatin1String("R1"));
  const AltawrValueUpdate* r2Update =
      findUpdate(plan, QLatin1String("R2"));
  check(r1Update != nullptr && r2Update != nullptr,
        "patched resistor plan updates R1 and R2");
  if(r1Update) {
    checkEqString(r1Update->propertyName, QLatin1String("R"),
                  "R1 update property");
    checkEqInt(r1Update->propertyIndex, 0, "R1 R sits at property index 0");
    checkEqString(r1Update->expectedModel, QLatin1String("R"),
                  "R1 update expected model");
    checkEqString(r1Update->oldValue, QLatin1String("50 Ohm"),
                  "R1 update old value");
    checkEqString(r1Update->newValue,
                  altawrFormatCanonicalSiValue(30.0, QStringLiteral("Ohm")),
                  "R1 update new value");
    checkNear(r1Update->siValue, 30.0, "R1 update SI value");
  }
  if(r2Update) {
    checkEqString(r2Update->oldValue, QLatin1String("50 Ohm"),
                  "R2 update old value");
    checkEqString(r2Update->newValue,
                  altawrFormatCanonicalSiValue(60.0, QStringLiteral("Ohm")),
                  "R2 update new value");
  }

  QString patchedText;
  check(altawrApplyPlanToSchematicText(schText, plan, &patchedText, &error),
        "patched resistor apply succeeds");
  check(patchedText.contains(QLatin1String("\"30 Ohm\" 1 \"26.85\"")),
        "resistor R1 token is replaced");
  check(patchedText.contains(QLatin1String("\"60 Ohm\" 1 \"26.85\"")),
        "resistor R2 token is replaced");
  check(patchedText.contains(QLatin1String("\"#10 50 100\" 0>")),
        "resistor import-back keeps the Opt pair");
  check(patchedText.contains(QLatin1String("<R R3 1 250 250")),
        "resistor R3 line stays untouched");

  // ---- the patched schematic re-exports with the patched resistance -----
  const QString patchedSchPath = dir.filePath("r_opt_patched.sch");
  {
    QFile out(patchedSchPath);
    check(out.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "patched resistor file opens for writing");
    out.write(patchedText.toUtf8());
    out.flush();
  }
  const QString patchedJsonPath = dir.filePath("r_opt_patched.altawr.json");
  error = altawrBridgeExportCanonicalJson(patchedSchPath, patchedJsonPath);
  check(error.isEmpty(),
        QStringLiteral("re-export of the patched resistor succeeds (error: %1)")
            .arg(error));
  bool reOk = false;
  checkNear(elementParameterSi(readFileOrDie(patchedJsonPath),
                               QLatin1String("R1"), QLatin1String("R"), &reOk),
            30.0, "re-exported R1 R equals the patched resistance");
  check(reOk, "re-exported resistor JSON has R1");
  checkNear(elementParameterSi(readFileOrDie(patchedJsonPath),
                               QLatin1String("R2"), QLatin1String("R"), &reOk),
            60.0, "re-exported R2 R equals the patched resistance");
  checkNear(elementParameterSi(readFileOrDie(patchedJsonPath),
                               QLatin1String("R3"), QLatin1String("R"), &reOk),
            50.0, "re-exported R3 R is unchanged");

  // the re-exported R1 metadata follows the new current value (nominal rule)
  const QJsonObject r1Re = namedMetadata(
      elementMetadata(readFileOrDie(patchedJsonPath),
                      QLatin1String("R1"), &metaOk),
      QLatin1String("R"));
  check(metaOk && !r1Re.isEmpty(), "re-exported R1 keeps R metadata");
  checkNear(r1Re.value(QLatin1String("display")).toObject()
                .value(QLatin1String("value")).toDouble(),
            30.0, "re-exported R1 metadata follows the new current value");
  checkEqString(r1Re.value(QLatin1String("display")).toObject()
                    .value(QLatin1String("unit")).toString(),
                QLatin1String("Ohm"), "re-exported R1 display unit");
  checkNear(r1Re.value(QLatin1String("optimization")).toObject()
                .value(QLatin1String("minimum")).toObject()
                .value(QLatin1String("value")).toDouble(),
            10.0, "re-exported R1 bounds stay at the Opt text");

  // ---- unusable R values go to the not-matched list ---------------------
  {
    const QString negative = patchCanonicalParameter(
        jsonText, QLatin1String("R1"), QLatin1String("R"), -5.0);
    QList<AltawrCanonicalElement> negativeElements;
    check(altawrParseCanonicalElements(negative, &negativeElements, &error),
          "negative R JSON parses");
    const AltawrImportPlan negativePlan =
        altawrPlanCanonicalImport(negativeElements, components);
    checkEqInt(negativePlan.updates.size(), 0,
               "negative R produces no update");
    check(hasUnmatched(negativePlan, QLatin1String("R1")),
          "negative R is not matched");
  }
}

// MLIN length scenarios on the msub_mlin_lopt fixture: the "OptL" marking
// exports L metadata next to the W metadata, the import-back of a patched L
// touches only the L property token, and the re-export confirms the new
// length while W and both Opt pairs stay untouched.
void runMlinLengthScenarios(const QString& schPath)
{
  QTemporaryDir dir;
  if(!dir.isValid()) {
    std::fprintf(stderr, "FAIL: cannot create temporary directory\n");
    std::exit(2);
  }
  const QString schText = readFileOrDie(schPath);

  const QString jsonPath = dir.filePath("msub_mlin_lopt.altawr.json");
  QString error = altawrBridgeExportCanonicalJson(schPath, jsonPath);
  check(error.isEmpty(),
        QStringLiteral("export of the W+L-marked msub succeeds (error: %1)")
            .arg(error));
  const QString jsonText = readFileOrDie(jsonPath);

  bool metaOk = false;
  const QJsonArray tlMeta =
      elementMetadata(jsonText, QLatin1String("TL1"), &metaOk);
  check(metaOk, "TL1 carries parameter_metadata");
  checkEqInt(tlMeta.size(), 2, "TL1 metadata has W and L entries");
  const QJsonObject tlW = namedMetadata(tlMeta, QLatin1String("W"));
  const QJsonObject tlL = namedMetadata(tlMeta, QLatin1String("L"));
  check(!tlW.isEmpty(), "TL1 metadata names the \"W\" parameter");
  check(!tlL.isEmpty(), "TL1 metadata names the \"L\" parameter");
  checkNear(tlL.value(QLatin1String("display")).toObject()
                .value(QLatin1String("value")).toDouble(),
            5.0, "TL1 L metadata display value");
  checkEqString(tlL.value(QLatin1String("display")).toObject()
                    .value(QLatin1String("unit")).toString(),
                QLatin1String("mm"), "TL1 L metadata display unit");
  checkEqString(tlL.value(QLatin1String("optimization")).toObject()
                    .value(QLatin1String("minimum")).toObject()
                    .value(QLatin1String("unit")).toString(),
                QLatin1String("meter"), "TL1 L minimum unit");
  checkNear(tlL.value(QLatin1String("optimization")).toObject()
                .value(QLatin1String("minimum")).toObject()
                .value(QLatin1String("value")).toDouble(),
            1e-3, "TL1 L minimum value");
  checkNear(tlL.value(QLatin1String("optimization")).toObject()
                .value(QLatin1String("maximum")).toObject()
                .value(QLatin1String("value")).toDouble(),
            2e-2, "TL1 L maximum value");
  checkNear(tlW.value(QLatin1String("optimization")).toObject()
                .value(QLatin1String("minimum")).toObject()
                .value(QLatin1String("value")).toDouble(),
            2e-3, "TL1 W minimum stays at the Opt text");

  // ---- snapshots recover the Opt and OptL texts -------------------------
  QList<AltawrComponentSnapshot> components;
  error.clear();
  check(altawrSnapshotsFromSchematicText(schText, &components, &error),
        QStringLiteral("snapshots parse the W+L-marked msub (%1)").arg(error));
  const AltawrComponentSnapshot* tlSnap = nullptr;
  for (const AltawrComponentSnapshot& snapshot : components) {
    if (snapshot.name == QLatin1String("TL1")) tlSnap = &snapshot;
  }
  check(tlSnap != nullptr, "snapshots contain TL1");
  if(tlSnap) {
    checkEqString(tlSnap->properties.value(QLatin1String("Opt")),
                  QLatin1String("#2mm 6mm 12mm"), "TL1 Opt text round trip");
    checkEqString(tlSnap->properties.value(QLatin1String("OptL")),
                  QLatin1String("#1mm 5mm 20mm"), "TL1 OptL text round trip");
    checkEqString(tlSnap->properties.value(QLatin1String("L")),
                  QLatin1String("5 mm"), "TL1 L survives the round trip");
  }

  // ---- patched L import-back touches only the L token -------------------
  const QString patchedJson = patchCanonicalParameter(
      jsonText, QLatin1String("TL1"), QLatin1String("L"), 8e-3);
  QList<AltawrCanonicalElement> patchedElements;
  check(altawrParseCanonicalElements(patchedJson, &patchedElements, &error),
        "patched W+L msub JSON parses");
  const AltawrImportPlan plan =
      altawrPlanCanonicalImport(patchedElements, components);
  checkEqInt(plan.updates.size(), 1, "patched W+L msub plan has 1 update");
  checkEqInt(plan.unmatched.size(), 0,
             "patched W+L msub plan has no unmatched elements");
  if(!plan.updates.isEmpty()) {
    const AltawrValueUpdate& update = plan.updates.first();
    checkEqString(update.propertyName, QLatin1String("L"),
                  "msub L update property");
    checkEqInt(update.propertyIndex, 2, "msub L sits at property index 2");
    checkEqString(update.expectedModel, QLatin1String("MLIN"),
                  "msub L update expected model (not the inductor L)");
    checkEqString(update.oldValue, QLatin1String("5 mm"),
                  "msub L update old value");
    checkEqString(update.newValue,
                  altawrFormatCanonicalSiValue(8e-3, QStringLiteral("m")),
                  "msub L update new value");
  }

  QString patchedText;
  check(altawrApplyPlanToSchematicText(schText, plan, &patchedText, &error),
        "patched W+L msub apply succeeds");
  check(patchedText.contains(QLatin1String("\"6 mm\" 1 \"8 mm\" 1")),
        "msub import-back replaces only the L token");
  check(patchedText.contains(QLatin1String("\"#2mm 6mm 12mm\" 0 "
                                          "\"#1mm 5mm 20mm\" 0>")),
        "msub import-back keeps both Opt pairs");

  // ---- the patched schematic re-exports with the patched length --------
  const QString patchedSchPath = dir.filePath("msub_mlin_lopt_patched.sch");
  {
    QFile out(patchedSchPath);
    check(out.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "patched W+L msub file opens for writing");
    out.write(patchedText.toUtf8());
    out.flush();
  }
  const QString patchedJsonPath =
      dir.filePath("msub_mlin_lopt_patched.altawr.json");
  error = altawrBridgeExportCanonicalJson(patchedSchPath, patchedJsonPath);
  check(error.isEmpty(),
        QStringLiteral("re-export of the patched W+L msub succeeds "
                       "(error: %1)").arg(error));
  const QString reJson = readFileOrDie(patchedJsonPath);
  bool reOk = false;
  checkNear(elementParameterSi(reJson, QLatin1String("TL1"),
                               QLatin1String("L"), &reOk),
            8e-3, "re-exported TL1 L equals the patched length");
  check(reOk, "re-exported W+L JSON has TL1 L");
  checkNear(elementParameterSi(reJson, QLatin1String("TL1"),
                               QLatin1String("W"), &reOk),
            6e-3, "re-exported TL1 W is unchanged");
  const QJsonObject tlLRe = namedMetadata(
      elementMetadata(reJson, QLatin1String("TL1"), &metaOk),
      QLatin1String("L"));
  check(metaOk && !tlLRe.isEmpty(), "re-exported TL1 keeps L metadata");
  checkNear(tlLRe.value(QLatin1String("display")).toObject()
                .value(QLatin1String("value")).toDouble(),
            8.0, "re-exported TL1 L metadata follows the new current value");
  checkEqString(tlLRe.value(QLatin1String("display")).toObject()
                    .value(QLatin1String("unit")).toString(),
                QLatin1String("mm"), "re-exported TL1 L display unit");
}

// ---- W-O: the project tree + named graphs round trip -----------------------

// The <Qucs Dataset ...> text of one S-curve dataset (the certified
// appendDepBlock shape of qucs-altawr-resultplot.cpp, reduced to one
// variable over a fixed frequency grid).
QString sampleDatasetText()
{
  QString out = QStringLiteral("<Qucs Dataset 0.0.18>\n");
  out += QStringLiteral("<indep frequency 3>\n");
  out += QStringLiteral("  1e+09\n  1.5e+09\n  2e+09\n");
  out += QStringLiteral("</indep>\n");
  out += QStringLiteral("<dep S[1,1] frequency>\n");
  out += QStringLiteral("  0.3 -0.4\n  0.1 -0.2\n  -0.05 -0.1\n");
  out += QStringLiteral("</dep>\n");
  return out;
}

// The <Diagrams> section of the sample display page: one rectangular graph
// with a manual log y axis and two traces (one bound to a second dataset
// by name), one Smith graph on the page default dataset.
QString sampleDiagramsSection()
{
  return QStringLiteral(
      "<Rect 0 0 600 400 3 #c0c0c0 1 010 1 1e+09 1e+08 2e+09 "
      "0 -20 5 0 1 0 0 0 0 0 0 1 \"\" \"\" \"\">\n"
      "\t<\"S[1,1]\" #cc0000 1 3 0 0 0 0>\n"
      "\t<\"lpf_opt:S[2,1]\" #0000cc 1 3 0 0 0 0>\n"
      "  </Rect>\n"
      "<Smith 0 0 400 400 3 #c0c0c0 1 000 1 0 0 0 1 0 0 0 1 0 0 0 "
      "315 0 225 \"\" \"\" \"\">\n"
      "\t<\"S[1,1]\" #006600 1 3 0 0 0 0>\n"
      "  </Smith>\n");
}

QString sampleDisplayPageText()
{
  QString out = QStringLiteral("<Qucs Schematic 26.1.1>\n");
  out += QStringLiteral("<Properties>\n");
  out += QStringLiteral("  <View=0,0,800,600,1,0,0>\n");
  out += QStringLiteral("  <Grid=10,10,0>\n");
  out += QStringLiteral("  <DataSet=lpf_graphs.dat>\n");
  out += QStringLiteral("  <DataDisplay=lpf_graphs.sch>\n");
  out += QStringLiteral("  <OpenDisplay=1>\n");
  out += QStringLiteral("  <showFrame=0>\n");
  out += QStringLiteral("</Properties>\n");
  out += QStringLiteral("<Symbol>\n</Symbol>\n");
  out += QStringLiteral("<Components>\n</Components>\n");
  out += QStringLiteral("<Wires>\n</Wires>\n");
  out += QStringLiteral("<Diagrams>\n");
  out += sampleDiagramsSection();
  out += QStringLiteral("</Diagrams>\n");
  out += QStringLiteral("<Paintings>\n</Paintings>\n");
  return out;
}

// The display text builder of the import direction must re-parse into the
// same named-graph model (the semantic equality the round trip asserts).
void checkSameGraphs(const QList<AltawrNamedGraph>& expected,
                     const QList<AltawrNamedGraph>& actual,
                     const QString& what)
{
  checkEqInt(actual.size(), expected.size(),
             what + " — graph count");
  const int count = qMin(expected.size(), actual.size());
  for (int i = 0; i < count; ++i) {
    const AltawrNamedGraph& lhs = expected.at(i);
    const AltawrNamedGraph& rhs = actual.at(i);
    const QString label = QStringLiteral("%1[%2]").arg(what).arg(i);
    checkEqString(rhs.name, lhs.name, label + " — name");
    checkEqString(rhs.graphType, lhs.graphType, label + " — type");
    checkEqString(rhs.dataset, lhs.dataset, label + " — dataset");
    checkEqInt(static_cast<long long>(rhs.axes.size()),
               static_cast<long long>(lhs.axes.size()),
               label + " — axis count");
    for (int a = 0; a < qMin(lhs.axes.size(), rhs.axes.size()); ++a) {
      const QString axisLabel = QStringLiteral("%1 axis %2")
                                    .arg(label).arg(lhs.axes.at(a).name);
      checkEqString(rhs.axes.at(a).name, lhs.axes.at(a).name,
                    axisLabel + " — name");
      check(rhs.axes.at(a).log == lhs.axes.at(a).log,
            axisLabel + " — log");
      check(rhs.axes.at(a).autoScale == lhs.axes.at(a).autoScale,
            axisLabel + " — auto");
      checkNear(rhs.axes.at(a).minimum, lhs.axes.at(a).minimum,
                axisLabel + " — minimum");
      checkNear(rhs.axes.at(a).maximum, lhs.axes.at(a).maximum,
                axisLabel + " — maximum");
      checkNear(rhs.axes.at(a).step, lhs.axes.at(a).step,
                axisLabel + " — step");
      checkEqString(rhs.axes.at(a).label, lhs.axes.at(a).label,
                    axisLabel + " — label");
    }
    checkEqInt(static_cast<long long>(rhs.traces.size()),
               static_cast<long long>(lhs.traces.size()),
               label + " — trace count");
    for (int t = 0; t < qMin(lhs.traces.size(), rhs.traces.size()); ++t) {
      checkEqString(rhs.traces.at(t).expression, lhs.traces.at(t).expression,
                    QStringLiteral("%1 trace %2 — expression")
                        .arg(label).arg(t));
      checkEqString(rhs.traces.at(t).dataset, lhs.traces.at(t).dataset,
                    QStringLiteral("%1 trace %2 — dataset")
                        .arg(label).arg(t));
    }
  }
}

// The project tree items of one round (sorted file enumeration plus the
// synthesized dataset entries) — the equality the round trip asserts.
void checkSameItems(const QList<AltawrProjectItem>& expected,
                    const QList<AltawrProjectItem>& actual,
                    const QString& what)
{
  checkEqInt(static_cast<long long>(actual.size()),
             static_cast<long long>(expected.size()),
             what + " — item count");
  for (int i = 0; i < qMin(expected.size(), actual.size()); ++i) {
    checkEqString(actual.at(i).name, expected.at(i).name,
                  QStringLiteral("%1[%2] — name").arg(what).arg(i));
    checkEqString(actual.at(i).file, expected.at(i).file,
                  QStringLiteral("%1[%2] — file").arg(what).arg(i));
  }
}

void runProjectTreeScenarios(const QString& lpfSchPath)
{
  // The project the export reads: <tmp>/myproj_prj with the certified
  // lumped LPF schematic, two datasets and a display page with two named
  // graphs (the '#'-prefix naming convention).
  QTemporaryDir scratch;
  check(scratch.isValid(), "project scenario scratch dir is valid");
  const QString projectDir = scratch.path() + QStringLiteral("/myproj_prj");
  check(QDir().mkpath(projectDir), "project dir created");
  const QString schPath = projectDir + QStringLiteral("/lpf.sch");
  {
    QFile out(schPath);
    check(out.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "project lpf.sch opens for writing");
    out.write(readFileOrDie(lpfSchPath).toUtf8());
  }
  for (const QString& dataset : (QStringList{QStringLiteral("lpf.dat"),
                                             QStringLiteral("lpf_opt.dat")})) {
    QFile out(projectDir + QLatin1Char('/') + dataset);
    check(out.open(QIODevice::WriteOnly | QIODevice::Truncate),
          QStringLiteral("%1 opens for writing").arg(dataset));
    out.write(sampleDatasetText().toUtf8());
  }
  {
    QFile out(projectDir + QStringLiteral("/lpf_graphs.dpl"));
    check(out.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "project lpf_graphs.dpl opens for writing");
    out.write(sampleDisplayPageText().toUtf8());
  }

  // ---- export: the canonical JSON carries the project tree --------------
  const QString exportPath = projectDir + QStringLiteral("/lpf.sch.altawr.json");
  QString error = altawrBridgeExportCanonicalJson(schPath, exportPath);
  check(error.isEmpty(),
        QStringLiteral("project export succeeds (error: %1)").arg(error));
  if (!error.isEmpty()) return;
  const QString exportText = readFileOrDie(exportPath);

  AltawrCanonicalProject project;
  bool present = false;
  error.clear();
  check(altawrParseCanonicalProject(exportText, &project, &present, &error),
        QStringLiteral("fork parser reads the export (error: %1)")
            .arg(error));
  check(present, "export carries the project member");
  checkEqString(project.name, QLatin1String("myproj"),
                "project name is the _prj-stripped directory name");
  checkSameItems(QList<AltawrProjectItem>{
                     AltawrProjectItem{QLatin1String("lpf"),
                                       QLatin1String("lpf.sch")}},
                 project.schematics, "exported schematics");
  checkSameItems(QList<AltawrProjectItem>{
                     AltawrProjectItem{QLatin1String("lpf"),
                                       QLatin1String("lpf.dat")},
                     AltawrProjectItem{QLatin1String("lpf_opt"),
                                       QLatin1String("lpf_opt.dat")},
                     AltawrProjectItem{QLatin1String("lpf_graphs"),
                                       QLatin1String("lpf_graphs.dat")},
                 },
                 project.datasets, "exported datasets (synthesis appended)");

  // The core contract: the fork-written member loads through the strict
  // core importer and re-writes byte-identically.
  altawr::core::Schematic coreSchematic;
  bool coreOk = false;
  try {
    coreSchematic = altawr::core::parseCanonicalSchematic(
        exportText.toStdString());
    coreOk = true;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL: core parse of the fork export: %s\n",
                 e.what());
    ++failures;
  }
  check(coreOk, "core importer accepts the fork export");
  if (coreOk) {
    check(coreSchematic.project.has_value(),
          "core importer sees the project member");
    checkEqString(QString::fromStdString(coreSchematic.project->name),
                  QLatin1String("myproj"), "core project name");
    checkEqInt(static_cast<long long>(coreSchematic.project->graphs.size()),
               2, "core project carries both graphs");
    if (coreSchematic.project.has_value()) {
      try {
        checkEqString(
            QString::fromStdString(altawr::core::canonical(coreSchematic)),
            exportText, "core writer re-writes the fork export byte-stable");
      } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL: core canonical write: %s\n", e.what());
        ++failures;
        ++checks;
      }
    }
  }

  // ---- import: display pages rebuilt from the parsed project -----------
  QStringList pageNames;
  const QStringList pageTexts = altawrBuildDisplayTexts(project, &pageNames);
  checkEqInt(static_cast<long long>(pageTexts.size()), 1,
             "the sample project restores one display page");
  checkEqInt(static_cast<long long>(pageNames.size()), 1,
             "restored page name count");
  if (pageTexts.isEmpty()) return;
  checkEqString(pageNames.first(), QLatin1String("lpf_graphs"),
                "restored page is the '#' prefix");

  // Round trip: a fresh project directory with the restored page re-exports
  // into the same tree and graph signatures.
  const QString roundDir = scratch.path() + QStringLiteral("/myproj_prj");
  check(QDir().mkpath(roundDir), "round dir created");
  {
    QFile out(roundDir + QStringLiteral("/lpf.sch"));
    check(out.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "round lpf.sch opens for writing");
    out.write(readFileOrDie(lpfSchPath).toUtf8());
  }
  for (const QString& dataset : (QStringList{QStringLiteral("lpf.dat"),
                                             QStringLiteral("lpf_opt.dat")})) {
    QFile out(roundDir + QLatin1Char('/') + dataset);
    check(out.open(QIODevice::WriteOnly | QIODevice::Truncate),
          QStringLiteral("round %1 opens for writing").arg(dataset));
    out.write(sampleDatasetText().toUtf8());
  }
  {
    QFile out(roundDir + QStringLiteral("/lpf_graphs.dpl"));
    check(out.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "restored lpf_graphs.dpl opens for writing");
    out.write(pageTexts.first().toUtf8());
  }
  const QString roundExportPath =
      roundDir + QStringLiteral("/lpf.sch.altawr.json");
  error = altawrBridgeExportCanonicalJson(
      roundDir + QStringLiteral("/lpf.sch"), roundExportPath);
  check(error.isEmpty(),
        QStringLiteral("round-trip re-export succeeds (error: %1)")
            .arg(error));
  if (!error.isEmpty()) return;
  AltawrCanonicalProject round;
  bool roundPresent = false;
  check(altawrParseCanonicalProject(readFileOrDie(roundExportPath), &round,
                                    &roundPresent, &error),
        QStringLiteral("fork parser reads the re-export (error: %1)")
            .arg(error));
  check(roundPresent, "re-export carries the project member");

  // Semantic equality of the tree: name, schematics, datasets, graphs
  // (names/types/datasets/axes/traces) all survive export -> import ->
  // export; the graph data itself never leaves the .dat files.
  checkEqString(round.name, project.name, "round-trip project name");
  checkSameItems(project.schematics, round.schematics,
                 "round-trip schematics");
  checkSameItems(project.datasets, round.datasets, "round-trip datasets");
  checkSameGraphs(project.graphs, round.graphs, "round-trip graphs");
  checkEqInt(static_cast<long long>(project.graphs.size()), 2,
             "both sample graphs survive the round trip");

  // ---- fail-fast: the fork parser names broken project members ---------
  const int memberPosition = exportText.indexOf(QStringLiteral(",\"project\":"));
  check(memberPosition > 0, "export text contains the project member marker");
  if (memberPosition > 0) {
    bool brokenPresent = true;
    AltawrCanonicalProject broken;
    error.clear();
    const QString brokenText =
        exportText.left(memberPosition) + QLatin1Char('}');
    check(altawrParseCanonicalProject(brokenText, &broken, &brokenPresent,
                                      &error) && !brokenPresent,
          "a legacy file without the member parses with present=false");
    error.clear();
    const QString badType = QString(exportText).replace(
        QStringLiteral("\"graph_type\":\"rectangular\""),
        QStringLiteral("\"graph_type\":\"bode\""));
    check(!altawrParseCanonicalProject(badType, &broken, &brokenPresent,
                                       &error) &&
              error.contains(QLatin1String("unknown graph type")),
          QStringLiteral("unknown graph type fails fast (%1)").arg(error));
  }
}

// The COAX -> COAXI2 scenarios (Filt6resT2 slice): the core importer
// translates the Qucs-S COAX cross-section into the certified COAXI2 element
// (the mapping and its golden values live in the altawr repository,
// core/qucs_s_importer.hpp). The bridge itself carries no COAX logic: the
// export passes the element through, the fork snapshot layer treats COAX
// like any other non-editable model, and the optimizer update plan reports
// the kind read-only ("unmatched") while the schematic round trip stays
// byte-identical.
// ---- acceptance wave-2 regression guards ------------------------------
// (a) display-page builder: unique diagram placement (no two diagrams on
//     one page may share coordinates — the stage-4 overlap FAIL), the top
//     label margin (the Smith/Rect top labels clipped at page y=0), the
//     canonical trace axis_side "right" routed onto the qucs right axis
//     (yAxisNo = 1) and the canonical trace color verbatim;
// (b) the display-text reader round-trips the right axis and the color;
// (c) the canonical schematic-page resolution (the tree row reopening a
//     closed imported page) picks the sidecar-bearing .sch.
void runWave2DisplayPageGuards()
{
  AltawrCanonicalProject project;
  project.name = QStringLiteral("wave2");
  AltawrNamedGraph first;
  first.name = QStringLiteral("Page#1");
  first.graphType = QStringLiteral("rectangular");
  first.dataset = QStringLiteral("ds");
  AltawrGraphTrace left;
  left.expression = QStringLiteral("VSWR(1)");
  left.dataset = QStringLiteral("ds");
  first.traces.append(left);
  AltawrNamedGraph second;
  second.name = QStringLiteral("Page#2");
  second.graphType = QStringLiteral("rectangular");
  second.dataset = QStringLiteral("ds");
  AltawrGraphTrace right;
  right.expression = QStringLiteral("dB21");
  right.dataset = QStringLiteral("ds");
  right.axisSide = QStringLiteral("right");
  right.color = QStringLiteral("#800000");
  second.traces.append(right);
  project.graphs.append(first);
  project.graphs.append(second);

  QStringList pageNames;
  const QStringList texts = altawrBuildDisplayTexts(project, &pageNames);
  checkEqInt(static_cast<long long>(texts.size()), 1,
             "wave2: both '#' graphs land on one display page");
  checkEqInt(static_cast<long long>(pageNames.size()), 1, "wave2: page name");
  if (texts.isEmpty()) return;
  const QString& text = texts.first();

  // Unique placement: the two diagram records sit at (0,40) and (0,480) —
  // never the same coordinates, always below the label margin.
  const int firstPos = text.indexOf(QStringLiteral("<Rect 0 40 600 400 "));
  const int secondPos = text.indexOf(QStringLiteral("<Rect 0 480 600 400 "));
  check(firstPos >= 0, "wave2: the first diagram is placed at y=40 "
                       "(the top label margin, not the clipped y=0)");
  check(secondPos >= 0, "wave2: the second diagram is placed at y=480");
  check(firstPos != secondPos && secondPos > firstPos,
        "wave2: the two diagrams never share coordinates");

  // The <View> window covers the whole stack (the first open shows every
  // diagram of the AWR window; the AWR geometry itself may exceed any
  // screen — the reflow is the deterministic substitute).
  check(text.contains(QStringLiteral("<View=0,0,800,920,1,0,0>")),
        "wave2: the View window covers both stacked diagrams");

  // The qucs-canonical 2-character log field (Diagram::save spelling).
  check(text.contains(QStringLiteral("#c0c0c0 1 00 ")),
        "wave2: the log field matches the qucs save spelling");

  // The right-axis trace: canonical color verbatim, yAxisNo = 1; the left
  // trace keeps the default color and axis.
  check(text.contains(
            QStringLiteral("\t<\"ds:dB21\" #800000 1 3 0 0 1 0>")),
        "wave2: the axis_side=right trace rides the right axis (yAxisNo=1) "
        "in the canonical color");
  check(text.contains(
            QStringLiteral("\t<\"ds:VSWR(1)\" #cc0000 1 3 0 0 0 0>")),
        "wave2: the left-axis trace keeps the default color and axis");

  // The reader round trip: yAxisNo reads back as axis_side=right, the
  // color round-trips.
  QList<AltawrNamedGraph> graphs;
  QString error;
  check(altawrGraphsFromDisplayText(text, QStringLiteral("Page"),
                                    QStringLiteral("ds"), &graphs, &error),
        QStringLiteral("wave2: the built page re-parses (error: %1)")
            .arg(error));
  checkEqInt(static_cast<long long>(graphs.size()), 2,
             "wave2: both graphs re-parse");
  bool rightRoundTrip = false;
  bool colorRoundTrip = false;
  for (const AltawrNamedGraph& graph : graphs) {
    for (const AltawrGraphTrace& trace : graph.traces) {
      if (trace.expression == QStringLiteral("dB21")) {
        rightRoundTrip = trace.axisSide == QStringLiteral("right");
        colorRoundTrip = trace.color == QStringLiteral("#800000");
      }
    }
  }
  check(rightRoundTrip, "wave2: the right axis reads back as axis_side");
  check(colorRoundTrip, "wave2: the trace color round-trips");
}

void runWave2CanonicalPageResolve()
{
  QTemporaryDir scratch;
  check(scratch.isValid(), "wave2 resolve: scratch dir is valid");
  const QString dir = scratch.path() + QStringLiteral("/proj");
  check(QDir().mkpath(dir), "wave2 resolve: project dir created");
  const QString plain = dir + QStringLiteral("/a_plain.sch");
  const QString sidecar = dir + QStringLiteral("/b_canonical.sch");
  {
    QFile out(plain);
    check(out.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "wave2 resolve: the plain .sch opens");
    out.write(QString::fromLatin1(
                  "<Qucs Schematic 26.1.1>\n<Properties>\n"
                  "</Properties>\n").toUtf8());
  }
  {
    QFile out(sidecar);
    check(out.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "wave2 resolve: the sidecar .sch opens");
    out.write(QString::fromLatin1(
                  "<Qucs Schematic 26.1.1>\n<Properties>\n"
                  "  <AltawrCanonical=proj.altawr.json>\n"
                  "</Properties>\n").toUtf8());
  }
  // The directory scan alone finds the sidecar-bearing page.
  checkEqString(altawrResolveCanonicalSchematicPage(dir, QStringList()),
                sidecar,
                "wave2 resolve: the scan finds the sidecar-bearing page");
  // A known path wins even against the alphabetical scan order.
  checkEqString(
      altawrResolveCanonicalSchematicPage(dir, QStringList() << sidecar),
      sidecar,
      "wave2 resolve: the known import path resolves first");
  // A directory without sidecar pages resolves to nothing (the caller
  // then names the miss in the status line — never silent).
  QTemporaryDir empty;
  check(empty.isValid(), "wave2 resolve: empty scratch dir is valid");
  checkEqString(
      altawrResolveCanonicalSchematicPage(empty.path(), QStringList()),
      QString(),
      "wave2 resolve: no sidecar page resolves to empty");
}

void runCoaxScenarios(const QString& schPath)
{
  QTemporaryDir dir;
  if(!dir.isValid()) {
    std::fprintf(stderr, "FAIL: cannot create temporary directory\n");
    std::exit(2);
  }

  // ---- export: the COAX arrives as coaxi2 with the solved electrical
  // parameters (golden values er=2.29, D=2.95 mm, d=0.9 mm, rho=0.022e-6,
  // L=1500 mm: Z=47.03750664095813, A=0.12559810210205452, F=1e8) ---------
  const QString jsonPath = dir.filePath("coax.altawr.json");
  QString error = altawrBridgeExportCanonicalJson(schPath, jsonPath);
  check(error.isEmpty(),
        QStringLiteral("coax export succeeds (error: %1)").arg(error));
  if (!error.isEmpty()) return;
  const QString jsonText = readFileOrDie(jsonPath);
  check(jsonText.contains(QLatin1String("\"coaxi2\"")),
        "exported JSON names the coaxi2 kind");

  bool ok = false;
  checkNear(elementParameterSi(jsonText, QLatin1String("TL1"),
                               QLatin1String("Z"), &ok),
            47.03750664095813, "coax Z golden value (ohm)");
  check(ok, "exported JSON has the coaxi2 Z parameter");
  ok = false;
  checkNear(elementParameterSi(jsonText, QLatin1String("TL1"),
                               QLatin1String("A"), &ok),
            0.12559810210205452, "coax A golden value (dB/m)");
  ok = false;
  checkNear(elementParameterSi(jsonText, QLatin1String("TL1"),
                               QLatin1String("K"), &ok),
            2.29, "coax K mirrors er");
  ok = false;
  checkNear(elementParameterSi(jsonText, QLatin1String("TL1"),
                               QLatin1String("L"), &ok),
            1.5, "coax L travels as saved (meter)");
  ok = false;
  checkNear(elementParameterSi(jsonText, QLatin1String("TL1"),
                               QLatin1String("F"), &ok),
            1e8, "coax F is the AWR default spec frequency");

  // ---- the core contract: the fork export loads through the strict core
  // canonical importer and re-writes byte-identically ----------------------
  altawr::core::Schematic coreSchematic;
  bool coreOk = false;
  try {
    coreSchematic = altawr::core::parseCanonicalSchematic(
        jsonText.toStdString());
    coreOk = true;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL: core parse of the coax export: %s\n",
                 e.what());
    ++failures;
    ++checks;
  }
  check(coreOk, "core importer accepts the coax export");
  if (coreOk) {
    try {
      checkEqString(
          QString::fromStdString(altawr::core::canonical(coreSchematic)),
          jsonText, "core writer re-writes the coax export byte-stable");
    } catch (const std::exception& e) {
      std::fprintf(stderr, "FAIL: core canonical write: %s\n", e.what());
      ++failures;
      ++checks;
    }
  }

  // ---- the optimizer update plan: coaxi2 is read-only pass-through -------
  const QString schText = readFileOrDie(schPath);
  QList<AltawrComponentSnapshot> components;
  error.clear();
  check(altawrSnapshotsFromSchematicText(schText, &components, &error),
        "coax snapshots parse the schematic");
  const AltawrComponentSnapshot* coax = nullptr;
  for (const AltawrComponentSnapshot& snapshot : components) {
    if (snapshot.name == QLatin1String("TL1")) coax = &snapshot;
  }
  check(coax != nullptr, "snapshots contain the COAX record");
  if (coax != nullptr) {
    checkEqString(coax->model, QLatin1String("COAX"), "TL1 model is COAX");
  }
  QList<AltawrCanonicalElement> elements;
  check(altawrParseCanonicalElements(jsonText, &elements, &error),
        "coax export parses into canonical elements");
  const AltawrImportPlan plainPlan =
      altawrPlanCanonicalImport(elements, components);
  checkEqInt(plainPlan.updates.size(), 0,
             "coax plan has no updates");
  checkEqInt(plainPlan.unmatched.size(), 1,
             "the coaxi2 element is reported read-only (unmatched)");
  check(hasUnmatched(plainPlan, QLatin1String("TL1")),
        "TL1 lands in the not-matched list");
  QString roundTripText;
  check(altawrApplyPlanToSchematicText(schText, plainPlan, &roundTripText,
                                       &error),
        "coax apply succeeds");
  check(roundTripText == schText,
        "coax round trip keeps the schematic byte-identical");

  // A patched coaxi2 value does NOT become an update: the kind stays
  // read-only until a certified edit path exists.
  const QString patchedJson = patchCanonicalParameter(
      jsonText, QLatin1String("TL1"), QLatin1String("Z"), 50.0);
  QList<AltawrCanonicalElement> patchedElements;
  check(altawrParseCanonicalElements(patchedJson, &patchedElements, &error),
        "patched coax JSON parses");
  const AltawrImportPlan patchedPlan =
      altawrPlanCanonicalImport(patchedElements, components);
  checkEqInt(patchedPlan.updates.size(), 0,
             "a patched coaxi2 Z yields no schematic update");
  check(hasUnmatched(patchedPlan, QLatin1String("TL1")),
        "the patched coaxi2 element stays in the not-matched list");
}

// The RCCOAX scenarios (core PR #110, altawr main d83751e): the shielded
// coupled-line element enters the AltAWR world through the canonical JSON
// schema and the AWR netlist importer, NOT through a Qucs-S component —
// the core Qucs-S importer has no RCCOAX mapping yet (only COAX -> COAXI2),
// so a raw RCCOAX schematic record must fail the export fast (no silent
// drop), while a canonical element of kind "rccoax" round-trips byte-stable
// through the strict core importer/writer and the fork plan layer keeps the
// kind read-only ("unmatched", no Qucs-S component counterpart), exactly
// like coaxi2.
void runRccoaxScenarios(const QString& schPath, const QString& coaxSchPath)
{
  QTemporaryDir dir;
  if(!dir.isValid()) {
    std::fprintf(stderr, "FAIL: cannot create temporary directory\n");
    std::exit(2);
  }

  // ---- the raw Qucs-S RCCOAX component: the snapshot layer sees it like
  // any other component record, the core importer refuses the unknown model
  // and the export fails fast ------------------------------------------
  const QString schText = readFileOrDie(schPath);
  QList<AltawrComponentSnapshot> components;
  QString error;
  check(altawrSnapshotsFromSchematicText(schText, &components, &error),
        "rccoax snapshots parse the schematic");
  const AltawrComponentSnapshot* rccoax = nullptr;
  for (const AltawrComponentSnapshot& snapshot : components) {
    if (snapshot.name == QLatin1String("RC1")) rccoax = &snapshot;
  }
  check(rccoax != nullptr, "snapshots contain the RCCOAX record");
  if (rccoax != nullptr) {
    checkEqString(rccoax->model, QLatin1String("RCCOAX"),
                  "RC1 model is RCCOAX");
  }

  // The import-editability slice: RCCOAX is a SUPPORTED certified model
  // with its 19-property profile. The OLD experimental fixture record
  // (12 properties, the pre-certification profile) still fails the export
  // fast -- a property-count format error, never a silent drop.
  const QString refusedPath = dir.filePath("rccoax.altawr.json");
  error.clear();
  const QString exportError =
      altawrBridgeExportCanonicalJson(schPath, refusedPath);
  check(!exportError.isEmpty(),
        QStringLiteral("the legacy-profile RCCOAX record fails the export "
                       "fast (error: %1)").arg(exportError));

  // A certified-profile RCCOAX record exports as a real rccoax element
  // (the editable certified symbol): swap the RC1 line for the
  // 19-property profile and re-export.
  QString certified = schText;
  const QString oldRecord = QStringLiteral(
      "<RCCOAX RC1 1 130 250 -26 -61 0 0 \"1\" 1 \"1500 mm\" 1 \"3\" 1 "
      "\"0.02 mm\" 0 \"4.4\" 0 \"1\" 0 \"0\" 0 \"0.5 mm\" 0 "
      "\"1.1 mm\" 0 \"1.2 mm\" 0 \"0\" 0 \"26.85\" 0>");
  const QString newRecord = QStringLiteral(
      "<RCCOAX RC1 1 130 250 -26 -61 0 0 \"2\" 1 \"10 mm\" 1 \"48 mm\" 0 "
      "\"12 mm\" 0 \"46 mm\" 0 \"74 mm\" 0 \"74 mm\" 0 \"148 mm\" 0 "
      "\"148 mm\" 0 \"1\" 0 \"1\" 0 \"1.26\" 0 \"0\" 0 \"0\" 0 "
      "\"0\" 0 \"1\" 0 \"0\" 0 \"0\" 0 \"RCCOAX.TXT\" 0>");
  check(certified.contains(oldRecord), "the legacy RC1 record matches");
  certified.replace(oldRecord, newRecord);
  const QString certifiedPath = dir.filePath("rccoax_certified.sch");
  QFile certifiedFile(certifiedPath);
  check(certifiedFile.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
            certifiedFile.write(certified.toUtf8()) ==
                certified.toUtf8().size(),
        "the certified-profile schematic written");
  certifiedFile.close();
  error.clear();
  const QString certifiedError =
      altawrBridgeExportCanonicalJson(certifiedPath, refusedPath);
  check(certifiedError.isEmpty(),
        QStringLiteral("the certified-profile RCCOAX exports (error: %1)")
            .arg(certifiedError));
  try {
    const auto exported = altawr::core::parseCanonicalSchematic(
        readFileOrDie(refusedPath).toStdString());
    bool rccoaxSeen = false;
    for (const auto& element : exported.circuit.elements)
      if (element.kind == altawr::core::ElementKind::rccoax) rccoaxSeen = true;
    check(rccoaxSeen, "the exported circuit carries the rccoax element");
  } catch (const std::exception& e) {
    check(false, QStringLiteral("the rccoax export parses: %1")
                     .arg(QString::fromUtf8(e.what())));
  }

  // ---- the canonical rccoax element: grown on the certified coax export
  // (the fixture has no Qucs-S RCCOAX component to export), the kind
  // round-trips byte-stable through the core --------------------------
  const QString coaxJsonPath = dir.filePath("coax.altawr.json");
  error.clear();
  check(altawrBridgeExportCanonicalJson(coaxSchPath, coaxJsonPath).isEmpty(),
        "the coax fixture exports (rccoax scenario base)");
  const QString coaxJson = readFileOrDie(coaxJsonPath);
  altawr::core::Schematic schematic;
  bool coreOk = false;
  try {
    schematic = altawr::core::parseCanonicalSchematic(coaxJson.toStdString());
    coreOk = true;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL: core parse of the coax base: %s\n", e.what());
    ++failures;
    ++checks;
  }
  check(coreOk, "the coax base parses as the core Schematic");
  if (!coreOk) return;

  altawr::core::Element rccoaxElement;
  rccoaxElement.id = altawr::core::ElementId{std::string("RC1")};
  rccoaxElement.kind = altawr::core::ElementKind::rccoax;
  // The AWR RCCOAX record shape (core awr_netlist_importer): N is an
  // integer count, L is a meter length.
  rccoaxElement.parameters.push_back(
      altawr::core::Parameter{std::string("N"),
                              altawr::core::Value{altawr::core::Integer{1}}});
  rccoaxElement.parameters.push_back(
      altawr::core::Parameter{std::string("L"),
                              altawr::core::Value{altawr::core::Real{
                                  1.5, altawr::core::Unit::meter}}});

  // Wire RC1 onto TL1's two nodes. The canonical circuit invariant demands
  // one circuit.ports record per element port (validate(Circuit) fails on
  // an "incomplete port list" otherwise), so the new element carries its
  // own Port records with unique ids and the nodes shared with the coax
  // line.
  const altawr::core::Element* coax = nullptr;
  for (const altawr::core::Element& candidate : schematic.circuit.elements) {
    if (candidate.id.value == std::string("TL1")) coax = &candidate;
  }
  check(coax != nullptr && coax->ports.size() == 2,
        "the coax base carries the two-port TL1");
  if (coax == nullptr || coax->ports.size() != 2) return;
  const auto portNode = [&](const std::string& portId) -> std::string {
    for (const altawr::core::Port& port : schematic.circuit.ports) {
      if (port.id.value == portId) return port.node.value;
    }
    return std::string();
  };
  const std::string nodeA = portNode(coax->ports[0].value);
  const std::string nodeB = portNode(coax->ports[1].value);
  check(!nodeA.empty() && !nodeB.empty(),
        "the TL1 port records resolve to nodes");
  if (nodeA.empty() || nodeB.empty()) return;
  const char* rccoaxPortIds[2] = {"rcp1", "rcp2"};
  for (int index = 0; index < 2; ++index) {
    altawr::core::Port port;
    port.id = altawr::core::PortId{std::string(rccoaxPortIds[index])};
    port.element = altawr::core::ElementId{std::string("RC1")};
    port.name = std::string(index == 0 ? "1" : "2");
    port.node =
        altawr::core::NodeId{std::string(index == 0 ? nodeA : nodeB)};
    schematic.circuit.ports.push_back(port);
    rccoaxElement.ports.push_back(
        altawr::core::PortId{std::string(rccoaxPortIds[index])});
  }
  schematic.circuit.elements.push_back(rccoaxElement);

  QString rccoaxJson;
  try {
    rccoaxJson =
        QString::fromStdString(altawr::core::canonical(schematic));
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL: core canonical write of RC1: %s\n", e.what());
    ++failures;
    ++checks;
  }
  check(!rccoaxJson.isEmpty(), "the rccoax canonical builds");
  if (rccoaxJson.isEmpty()) return;
  check(rccoaxJson.contains(QLatin1String("\"rccoax\"")),
        "the built canonical names the rccoax kind");
  check(rccoaxJson.contains(QLatin1String("\"RC1\"")),
        "the built canonical carries the RC1 element");

  // ---- the core contract: the rccoax canonical loads through the strict
  // core importer and re-writes byte-identically --------------------------
  altawr::core::Schematic back;
  coreOk = false;
  try {
    back = altawr::core::parseCanonicalSchematic(rccoaxJson.toStdString());
    coreOk = true;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL: core parse of the rccoax canonical: %s\n",
                 e.what());
    ++failures;
    ++checks;
  }
  check(coreOk, "core importer accepts the rccoax canonical");
  if (coreOk) {
    try {
      checkEqString(
          QString::fromStdString(altawr::core::canonical(back)),
          rccoaxJson,
          "core writer re-writes the rccoax canonical byte-stable");
    } catch (const std::exception& e) {
      std::fprintf(stderr, "FAIL: core canonical re-write: %s\n", e.what());
      ++failures;
      ++checks;
    }
  }

  // ---- the optimizer update plan: rccoax is read-only pass-through ------
  QList<AltawrCanonicalElement> elements;
  error.clear();
  check(altawrParseCanonicalElements(rccoaxJson, &elements, &error),
        "rccoax canonical parses into canonical elements");
  const AltawrImportPlan plainPlan =
      altawrPlanCanonicalImport(elements, components);
  checkEqInt(plainPlan.updates.size(), 0,
             "the rccoax plan has no updates");
  // TL1 (coaxi2) and RC1 (rccoax) both have no editable Qucs-S counterpart.
  checkEqInt(plainPlan.unmatched.size(), 2,
             "the coaxi2 and rccoax elements are reported read-only");
  check(hasUnmatched(plainPlan, QLatin1String("RC1")),
        "RC1 lands in the not-matched list");
  QString roundTripText;
  error.clear();
  check(altawrApplyPlanToSchematicText(schText, plainPlan, &roundTripText,
                                       &error),
        "rccoax apply succeeds");
  check(roundTripText == schText,
        "rccoax round trip keeps the schematic byte-identical");

  // A patched rccoax value does NOT become an update: the kind stays
  // read-only until a certified edit path exists.
  const QString patchedJson = patchCanonicalParameter(
      rccoaxJson, QLatin1String("RC1"), QLatin1String("L"), 2.0);
  QList<AltawrCanonicalElement> patchedElements;
  check(altawrParseCanonicalElements(patchedJson, &patchedElements, &error),
        "patched rccoax JSON parses");
  const AltawrImportPlan patchedPlan =
      altawrPlanCanonicalImport(patchedElements, components);
  checkEqInt(patchedPlan.updates.size(), 0,
             "a patched rccoax L yields no schematic update");
  check(hasUnmatched(patchedPlan, QLatin1String("RC1")),
        "the patched rccoax element stays in the not-matched list");
}

int main(int argc, char *argv[])
{
  QCoreApplication app(argc, argv);
  if(argc < 10) {
    std::fprintf(stderr, "usage: altawr_bridge_test <lumped.sch> "
                         "<msub_mlin.sch> <lpf_opt.sch> <msub_mlin_opt.sch> "
                         "<lpf_opt_bad.sch> <r_opt.sch> "
                         "<msub_mlin_lopt.sch> <coax_coaxi2.sch> "
                         "<rccoax_rlgc.sch>\n");
    return 2;
  }
  runLumpedScenarios(QString::fromLocal8Bit(argv[1]));
  runMsubScenarios(QString::fromLocal8Bit(argv[2]));
  runOptScenarios(QString::fromLocal8Bit(argv[3]),
                  QString::fromLocal8Bit(argv[4]),
                  QString::fromLocal8Bit(argv[5]));
  runResistorScenarios(QString::fromLocal8Bit(argv[6]));
  runMlinLengthScenarios(QString::fromLocal8Bit(argv[7]));
  runCoaxScenarios(QString::fromLocal8Bit(argv[8]));
  runRccoaxScenarios(QString::fromLocal8Bit(argv[9]),
                     QString::fromLocal8Bit(argv[8]));
  runProjectTreeScenarios(QString::fromLocal8Bit(argv[1]));
  runWave2DisplayPageGuards();
  runWave2CanonicalPageResolve();
  runVariableDrivenScenarios(QString::fromLocal8Bit(argv[1]));

  if(failures != 0) {
    std::printf("altawr_bridge_test: %d/%d checks FAILED\n", failures,
                checks);
    return 1;
  }
  std::printf("altawr_bridge_test: OK — %d checks passed "
              "(lumped export/snapshots/round trip/patch/re-export, "
              "formatting, malformed JSON, schema violations, not-matched "
              "list; microstrip substrate export, W import-back, re-export; "
              "Opt markings: bounded/unbounded metadata, unmarked components, "
              "text round trip, import-back on marked files, malformed and "
              "out-of-bounds fail-fast; resistor export with ohm metadata, "
              "R import-back and re-export; MLIN OptL length marking export, "
              "L import-back and re-export; COAX->coaxi2 pass-through: "
              "export golden values, core byte-stable round trip, read-only "
              "update plan, byte-identical schematic round trip; RCCOAX "
              "pass-through: raw component export fails fast, core "
              "byte-stable canonical round trip, read-only update plan, "
              "byte-identical schematic round trip; project tree + named graphs: "
              "export carries the tree, core importer accepts and re-writes "
              "byte-stable, display-page restore round trip, fail-fasts; "
              "variable-driven passthrough: fork export stays member-free, "
              "core round trip keeps variables/Opt bounds/equations "
              "byte-stable, the value-apply plan is unchanged by the "
              "members)\n",
              checks);
  return 0;
}

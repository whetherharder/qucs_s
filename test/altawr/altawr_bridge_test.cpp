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

#include <QCoreApplication>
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

} // namespace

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

int main(int argc, char *argv[])
{
  QCoreApplication app(argc, argv);
  if(argc < 3) {
    std::fprintf(stderr,
                 "usage: altawr_bridge_test <lumped.sch> <msub_mlin.sch>\n");
    return 2;
  }
  runLumpedScenarios(QString::fromLocal8Bit(argv[1]));
  runMsubScenarios(QString::fromLocal8Bit(argv[2]));

  if(failures != 0) {
    std::printf("altawr_bridge_test: %d/%d checks FAILED\n", failures,
                checks);
    return 1;
  }
  std::printf("altawr_bridge_test: OK — %d checks passed "
              "(lumped export/snapshots/round trip/patch/re-export, "
              "formatting, malformed JSON, schema violations, not-matched "
              "list; microstrip substrate export, W import-back, re-export)\n",
              checks);
  return 0;
}

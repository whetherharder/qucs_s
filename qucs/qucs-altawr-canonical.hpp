/***************************************************************************
                           qucs-altawr-canonical.hpp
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

// Pure QtCore logic for the other half of the AltAWR bridge: reading a
// (patched) AltAWR canonical JSON — the file written by the AltAWR optimizer
// next to the schematic after optimizing the export of
// "File -> Export AltAWR canonical JSON..." — and planning which schematic
// component gets which value. GUI-free on purpose: altawr_bridge_test
// exercises parse/plan/apply headless; only the thin QAction/dialog wiring in
// QucsApp touches widgets.
//
// Identity with the export side (qucs_s_importer of the altawr core): a
// canonical element id is exactly the Qucs-S component Name ("L1", "C2",
// "R1", "TL1"), kind "inductor" corresponds to component Model "L" with
// parameter "L" (unit henry), kind "capacitor" to Model "C" with parameter
// "C" (unit farad), kind "resistor" to Model "R" with parameter "R"
// (unit ohm) and kind "mlin" to Model "MLIN" with parameters "W" and "L"
// (unit meter; the Subst substrate reference is read-only here — the
// microstrip substrate itself is not editable through this import). Pac
// ports, GND, SUBST and .SP analyses produce no editable circuit values, so
// only L/C/R/W/MLIN-L components receive updates. Element parameters carry
// the SI value (schema field value with unit henry/farad/ohm/meter); the
// optional parameter_metadata display block is presentation-only and is
// ignored here.

#ifndef QUCS_ALTAWR_CANONICAL_HPP
#define QUCS_ALTAWR_CANONICAL_HPP

#include <QList>
#include <QMap>
#include <QString>

// One parameter of one canonical JSON element as written by the export.
struct AltawrCanonicalParameter {
  QString name;        // "L" / "C" / ...
  QString valueType;   // schema "type": "real" / "integer" / "boolean" / "text"
  QString unit;        // schema "unit": "none" / "henry" / "farad" / ...
  double siValue = 0.0;
  bool siValid = false; // numeric, finite
};

struct AltawrCanonicalElement {
  QString id;    // the Qucs-S component Name the export wrote
  QString kind;  // "inductor" / "capacitor" / "resistor" / ...
  QList<AltawrCanonicalParameter> parameters;
};

// Parses the "circuit"."elements" array out of a canonical JSON text.
// Malformed JSON fails with *error naming the byte offset (QJsonParseError);
// missing or mistyped required fields fail with *error naming the JSON path
// (AltAWR importer style, e.g. "canonical JSON path circuit.elements[2]").
// Unknown extra keys are tolerated everywhere so that files carrying the
// optimizer's "canonical_patch" summary block still load.
bool altawrParseCanonicalElements(const QString& jsonText,
                                  QList<AltawrCanonicalElement>* elements,
                                  QString* error);

// Minimal view of one Qucs-S component. The GUI builds these from the live
// document (Component::Name/Model and its Property values); the headless test
// builds them from schematic file text via altawrSnapshotsFromSchematicText.
struct AltawrComponentSnapshot {
  QString name;                      // Component::Name, e.g. "L1"
  QString model;                     // Component::Model, e.g. "L", "C", "Pac"
  QMap<QString, QString> properties; // Property::Name -> Property::Value
};

struct AltawrValueUpdate {
  QString componentName; // matched by the export identity: element id == Name
  QString propertyName;  // "L" / "C" / "R" / "W" (MLIN length updates use "L")
  int propertyIndex = 0; // 0-based position in the component property list
                         // (L/C/R are first; MLIN W is second and MLIN L
                         // third, after Subst)
  QString expectedModel; // component Model the update applies to ("L", "C",
                         // "R", "MLIN"); disambiguates the MLIN "L" property
                         // from the inductor "L" property
  QString oldValue;
  QString newValue;
  double siValue = 0.0;
};

struct AltawrUnmatchedElement {
  QString id;
  QString kind;
  QString reason;
};

struct AltawrImportPlan {
  QList<AltawrValueUpdate> updates; // only values that differ
  QList<AltawrUnmatchedElement> unmatched;
};

// Plans the import: matches canonical elements to components by the export's
// identity and produces value updates for the SI values that differ from the
// current property value. Elements that cannot be applied (unknown id, kind
// without a Qucs-S counterpart, model/parameter mismatch) land in "unmatched"
// with a reason instead of aborting; only structural JSON damage aborts (in
// altawrParseCanonicalElements).
AltawrImportPlan altawrPlanCanonicalImport(
    const QList<AltawrCanonicalElement>& elements,
    const QList<AltawrComponentSnapshot>& components);

// Exact double comparison used to decide whether a value differs.
bool altawrCanonicalSiValueEquals(double a, double b);

// Formats an SI value for a schematic property string, e.g. 1.553e-8 H ->
// "15.53 nH" (engineering prefix letters as in misc::num2str, one space
// before the unit suffix). Keeps enough digits to round-trip the double.
QString altawrFormatCanonicalSiValue(double siValue, const QString& unitSuffix);

// ---- schematic file text level (reference semantics; used by the headless
// altawr_bridge_test to close the export -> patch -> import loop; the GUI
// applies the same plan to the live Component objects instead) ----

// Snapshots the Components section of Qucs-S schematic file text. Property
// names are recovered from the certified profile's component models
// (L -> "L","I"; C -> "C","V","Symbol"; R -> "R","Temp","Tc1","Tc2","Tnom",
// "Symbol"; MLIN -> "Subst","W","L","Model","DispModel","Temp"[,"TranModel"]),
// exactly as the altawr core importer does; other models are snapshotted with
// an empty property map. Extra trailing property pairs on L/C/R/MLIN records
// — the fork-native "Opt" optimization marking (plus "OptL" on MLIN) — are
// tolerated and land in the property map under their names.
bool altawrSnapshotsFromSchematicText(const QString& schText,
                                      QList<AltawrComponentSnapshot>* out,
                                      QString* error);

// Applies a plan to schematic file text by replacing only the planned quoted
// property value tokens; every other byte stays identical. Fails when a
// planned component is not present in the text.
bool altawrApplyPlanToSchematicText(const QString& schText,
                                    const AltawrImportPlan& plan,
                                    QString* outText, QString* error);

// ---- AltAWR "Opt" optimization marking (export side) ----

// One Opt marking recovered from schematic file text.
struct AltawrOptMark {
  QString componentName; // component Name, e.g. "L1"
  QString model;         // "L" / "C" / "R" / "MLIN"
  QString parameterName; // canonical parameter the marking applies to:
                         // "L" / "C" / "R" / "W" / "L" (MLIN "Opt" marks the
                         // width, MLIN "OptL" the length)
  QString propertyText;  // current parameter property text, e.g. "15.53 nH"
  QString optText;       // Opt property text; "" when not marked
};

// Walks the Components section of schematic file text and recovers the "Opt"
// optimization marking properties from L/C/R/MLIN records saved by this fork
// (the marking pairs are the trailing property pairs: "Opt" always; MLIN
// carries "OptL" after it). *strippedText is schText with those trailing
// marking pairs removed, so it matches the upstream property profile the
// altawr core importer requires; every other byte stays identical. Lines of
// other models (and L/C/R/MLIN lines in the legacy profile without the
// marking pairs) pass through untouched.
bool altawrExtractOptMarks(const QString& schText, QString* strippedText,
                           QList<AltawrOptMark>* marks, QString* error);

#endif // QUCS_ALTAWR_CANONICAL_HPP

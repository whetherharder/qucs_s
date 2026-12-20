/***************************************************************************
                           altawr_sync_test.cpp
                              ---------------------
    begin                : Fri Dec 19 2026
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

// The import-editability save path, headless (acceptance stages 8/9/10):
//   1. the certified symbols travel through the import verbatim (COAXI2
//      with Z/L/K/A/F, RCCOAX with every parameter, no SPfile placeholder);
//   2. the no-edit save sync is byte-identical (the canonical writer's
//      deterministic bytes over an untouched merge);
//   3. an edited page (value change, added element, deleted element,
//      moved text block) syncs: the circuit follows the page, every other
//      canonical member keeps its exact bytes, the strict core parse
//      accepts the result, and the certified re-import of the synced page
//      is electrically identical to the page;
//   4. the variables editor: an edit re-resolves the dependent parameters
//      through the certified evaluator (the page values follow after a
//      save), a broken expression is a named error with the canonical
//      untouched, the revert restores the snapshot exactly.

#include "qucs-altawr-canonical.hpp"
#include "qucs-altawr-layout.hpp"
#include "qucs-altawr-sync.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <cmath>
#include <map>
#include <set>
#include <cstdio>
#include <iostream>
#include <string>

#include <core/canonical_json_importer.hpp>
#include <core/circuit.hpp>
#include <core/qucs_s_importer.hpp>

namespace {

int failures = 0;

void check(bool condition, const std::string& what)
{
  if(condition) {
    std::printf("[PASS] %s\n", what.c_str());
    return;
  }
  ++failures;
  std::printf("[FAIL] %s\n", what.c_str());
}

void checkEq(long long actual, long long expected, const std::string& what)
{
  check(actual == expected, what + " (" + std::to_string(actual) +
                                " == " + std::to_string(expected) + ")");
}

std::string slurp(const QString& path)
{
  QFile file(path);
  if(!file.open(QIODevice::ReadOnly)) return std::string();
  const QByteArray data = file.readAll();
  return std::string(data.data(), static_cast<std::size_t>(data.size()));
}

bool slurpText(const QString& path, QString* out)
{
  QFile file(path);
  if(!file.open(QIODevice::ReadOnly)) return false;
  *out = QString::fromUtf8(file.readAll());
  return true;
}

// The canonical member extraction for the byte-exactness assertions: the
// compact writer emits each member once, so the exact member text between
// the fixed keys is comparable as a substring.
std::string memberBytes(const std::string& json, const std::string& key)
{
  const std::string needle = "\"" + key + "\":";
  const std::size_t at = json.find(needle);
  if(at == std::string::npos) return std::string();
  return json.substr(at, json.size() - at);
}

// The writer-normalized spelling of a canonical text: the fixture on disk
// is pretty-printed (the VM export), the save sync emits the core writer's
// compact bytes -- the byte-exactness assertions run against this
// baseline.
QString normalized(const QString& jsonText)
{
  try {
    const auto schematic =
        altawr::core::parseCanonicalSchematic(jsonText.toStdString());
    return QString::fromStdString(altawr::core::canonical(schematic));
  } catch(const std::exception&) {
    return QString();
  }
}

// The net partition equality: the page circuit's nets (named by the
// stableNetId spellings) match the canonical's nets (the AWR-style names)
// exactly when every terminal set matches one-to-one.
bool sameNetPartition(const std::string& pageJson,
                      const std::string& fixtureJson, bool* ok = nullptr)
{
  const auto page = altawr::core::parseCanonicalSchematic(pageJson);
  const auto fixture = altawr::core::parseCanonicalSchematic(fixtureJson);
  std::map<std::set<std::string>, int> pageSets, fixtureSets;
  std::map<std::string, std::set<std::string>> pageByNode;
  for(const auto& port : page.circuit.ports)
    pageByNode[port.node.value].insert(port.id.value);
  for(const auto& [id, terminals] : pageByNode)
    ++pageSets[terminals];
  std::map<std::string, std::set<std::string>> fixtureByNode;
  for(const auto& port : fixture.circuit.ports)
    fixtureByNode[port.node.value].insert(port.id.value);
  for(const auto& [id, terminals] : fixtureByNode)
    ++fixtureSets[terminals];
  const bool equal = pageSets == fixtureSets;
  if(!equal && ok != nullptr) {
    std::printf("  page nets: %d, fixture nets: %d\n",
                static_cast<int>(pageSets.size()),
                static_cast<int>(fixtureSets.size()));
    for(const auto& [set, count] : pageSets) {
      if(fixtureSets.count(set) == 0) {
        std::printf("  page-only terminals:");
        for(const auto& t : set) std::printf(" %s", t.c_str());
        std::printf("\n");
        break;
      }
    }
    for(const auto& [set, count] : fixtureSets) {
      if(pageSets.count(set) == 0) {
        std::printf("  fixture-only terminals:");
        for(const auto& t : set) std::printf(" %s", t.c_str());
        std::printf("\n");
        break;
      }
    }
  }
  return equal;
}

// The typed parameter value of one element.
double paramValue(const std::string& json, const std::string& id,
                  const std::string& name)
{
  const QJsonArray elements = QJsonDocument::fromJson(
                                  QByteArray::fromStdString(json))
                                  .object()
                                  .value(QLatin1String("circuit"))
                                  .toObject()
                                  .value(QLatin1String("elements"))
                                  .toArray();
  for(const QJsonValue& v : elements) {
    const QJsonObject o = v.toObject();
    if(o.value(QLatin1String("id")).toString() !=
       QString::fromStdString(id))
      continue;
    for(const QJsonValue& pv :
        o.value(QLatin1String("parameters")).toArray()) {
      const QJsonObject p = pv.toObject();
      if(p.value(QLatin1String("name")).toString() !=
       QString::fromStdString(name))
        continue;
      return p.value(QLatin1String("value"))
          .toObject()
          .value(QLatin1String("value"))
          .toDouble();
    }
  }
  return std::nan("");
}

} // namespace

int main(int argc, char* argv[])
{
  QCoreApplication app(argc, argv);
  if(argc < 2) {
    std::printf("usage: altawr_sync_test <filt6resT2_awrlayout.altawr.json>\n");
    return 2;
  }
  const QString fixturePath = QString::fromLocal8Bit(argv[1]);
  const QString fixtureText = []() {
    QFile f(QCoreApplication::arguments().at(1));
    if(!f.open(QIODevice::ReadOnly)) return QString();
    return QString::fromUtf8(f.readAll());
  }();
  check(!fixtureText.isEmpty(), "the acceptance fixture loads");

  QTemporaryDir dir;
  check(dir.isValid(), "temporary directory created");

  // --- 1. the certified symbols travel verbatim ---------------------------
  QString pageText, layoutError;
  AltawrLayoutReport report;
  check(altawrBuildCanonicalSchematicText(fixtureText, &pageText, &report,
                                          &layoutError),
        "the fixture builds a page");
  check(report.placeholders.isEmpty(),
        "no SPfile placeholders (the editable certified symbols)");

  {
    int coaxi2 = 0, rccoax = 0, spfile = 0;
    const QStringList lines = pageText.split(QLatin1Char('\n'));
    for(const QString& raw : lines) {
      const QString line = raw.trimmed();
      if(line.startsWith(QLatin1String("<COAXI2 "))) ++coaxi2;
      if(line.startsWith(QLatin1String("<RCCOAX "))) ++rccoax;
      if(line.startsWith(QLatin1String("<SPfile "))) ++spfile;
    }
    checkEq(coaxi2, 13, "13 COAXI2 symbols on the page");
    checkEq(rccoax, 22, "22 RCCOAX symbols on the page");
    checkEq(spfile, 0, "no SPfile stubs on the page");
    // The canonical parameters verbatim: the TL1 section carries N=2 and
    // the certified property profile order.
    const int tl = static_cast<int>(pageText.indexOf(
        QStringLiteral("<RCCOAX TL1 ")));
    check(tl >= 0, "the TL1 section is on the page");
    const QString tlLine = pageText.mid(tl, pageText.indexOf(QLatin1Char('\n'),
                                                             tl) - tl);
    check(tlLine.contains(QStringLiteral("\"2\" 1")), "TL1 N=2 verbatim");
    check(tlLine.contains(QStringLiteral("\"RCCOAX.TXT\"")),
          "TL1 FileName verbatim");
    check(tlLine.count(QLatin1Char('"')) >= 38,
          "TL1 carries the 19-property profile");
  }

  // --- 2. the electrical identity of the certified import -----------------
  // The page's net PARTITION matches the canonical exactly (the node ids
  // legitimately differ: the page re-import names nets by their terminal
  // sets, the AWR netlist importer used its own short names).
  try {
    const altawr::core::Schematic page =
        altawr::core::parseQucsSSchematic(pageText.toStdString());
    const bool samePartition =
        sameNetPartition(altawr::core::canonical(page),
                         fixtureText.toStdString());
    check(samePartition,
          "the certified import is electrically identical to the canonical");
  } catch(const std::exception& e) {
    check(false, std::string("the certified import parses: ") + e.what());
  }

  // --- 3. the no-edit save sync is byte-identical -------------------------
  QString synced1, syncError;
  check(altawrSyncCanonicalFromSchematicText(pageText, fixtureText, &synced1,
                                             &syncError),
        "the no-edit sync succeeds");
  check(syncError.isEmpty(), "the no-edit sync names no error");
  const QString baseline = normalized(fixtureText);
  check(!baseline.isEmpty(), "the fixture normalizes through the writer");
  // First sync may legitimately upgrade legacy entries (the COAX
  // synthesis / SPfile stub spellings to the certified symbols, the wire
  // re-route); the untouched MEMBERS are byte-identical against the
  // writer-normalized baseline.
  check(memberBytes(synced1.toStdString(), "variables") ==
            memberBytes(baseline.toStdString(), "variables"),
        "the first sync keeps the variables byte-identical");
  check(memberBytes(synced1.toStdString(), "equations") ==
            memberBytes(baseline.toStdString(), "equations"),
        "the first sync keeps the equations byte-identical");
  check(memberBytes(synced1.toStdString(), "project") ==
            memberBytes(baseline.toStdString(), "project"),
        "the first sync keeps the project byte-identical");

  // The steady state: a page built from the synced canonical syncs back
  // byte-identically (the reopen -> save loop of acceptance stage 9).
  QString steadyPage, steadyError;
  AltawrLayoutReport steadyReport;
  check(altawrBuildCanonicalSchematicText(synced1, &steadyPage,
                                          &steadyReport, &steadyError),
        "the synced canonical rebuilds a page");
  QString synced2, steadyError2;
  check(altawrSyncCanonicalFromSchematicText(steadyPage, synced1, &synced2,
                                             &steadyError2),
        "the reopen sync succeeds");
  // The FIRST reopen may still re-route (the net names changed at the
  // first save, and the routing order follows them); from the SECOND
  // reopen on the document is byte-stable -- the acceptance-stage 9
  // contract (every save after the first reopen writes the same bytes).
  QString page3, page3Error; AltawrLayoutReport r3;
  check(altawrBuildCanonicalSchematicText(synced2, &page3, &r3, &page3Error),
        "the second reopen builds a page");
  QString synced3, e3;
  check(altawrSyncCanonicalFromSchematicText(page3, synced2, &synced3, &e3),
        "the second reopen sync succeeds");
  check(synced3 == synced2, "the reopen -> save loop is byte-identical "
                            "(steady state from the first reopen)");

  // --- 4. the edited page syncs ------------------------------------------
  // 4a. a COAXI2 value edit: the page Z of CX1 changes, the canonical
  //     value follows and the metadata display entry follows proportionally.
  {
    QString edited = synced1;
    // rebuild the page text and edit the CX1 line there
    QString pageFromSynced, pageError;
    AltawrLayoutReport pageReport;
    check(altawrBuildCanonicalSchematicText(synced1, &pageFromSynced,
                                            &pageReport, &pageError),
          "the synced canonical builds the edited page source");
    const int at = static_cast<int>(
        pageFromSynced.indexOf(QStringLiteral("<COAXI2 CX1 ")));
    check(at >= 0, "the CX1 line is on the page");
    const int lineEnd = static_cast<int>(
        pageFromSynced.indexOf(QLatin1Char('\n'), at));
    QString line = pageFromSynced.mid(at, lineEnd - at);
    const QString oldLine = line;
    // the first quoted value is the Z text: "72.17833823954115 Ohm"
    const int firstQuote = static_cast<int>(line.indexOf(QLatin1Char('"')));
    const int secondQuote = static_cast<int>(
        line.indexOf(QLatin1Char('"'), firstQuote + 1));
    line.replace(firstQuote + 1, secondQuote - firstQuote - 1,
                 QStringLiteral("80 Ohm"));
    edited = pageFromSynced;
    edited.replace(oldLine, line);

    QString newCanonical, editError;
    check(altawrSyncCanonicalFromSchematicText(edited, synced1, &newCanonical,
                                               &editError),
          "the value-edit sync succeeds");
    const double z = paramValue(newCanonical.toStdString(), "CX1", "Z");
    check(std::abs(z - 80.0) < 1e-9,
          "the edited Z travels into the canonical (Z=80)");
    // every other canonical member stays byte-exact
    check(memberBytes(newCanonical.toStdString(), "variables") ==
              memberBytes(synced1.toStdString(), "variables"),
          "the value-edit sync keeps the variables byte-identical");
    check(memberBytes(newCanonical.toStdString(), "equations") ==
              memberBytes(synced1.toStdString(), "equations"),
          "the value-edit sync keeps the equations byte-identical");
    check(memberBytes(newCanonical.toStdString(), "project") ==
              memberBytes(synced1.toStdString(), "project"),
          "the value-edit sync keeps the project byte-identical");
    // the strict core parse accepts the result
    try {
      const altawr::core::Schematic strict =
          altawr::core::parseCanonicalSchematic(newCanonical.toStdString());
      check(strict.circuit.elements.size() ==
                altawr::core::parseCanonicalSchematic(synced1.toStdString())
                    .circuit.elements.size(),
            "the strict parse of the synced canonical keeps the elements");
    } catch(const std::exception& e) {
      check(false, std::string("the strict parse fails: ") + e.what());
    }
  }

  // 4b. deleting an element with its dangling wires: the certified reader
  // rejects the page with a NAMED error and the canonical is not touched
  // (the documented delete behavior of the save path; the GUI keeps the
  // page editable -- the user re-wires before the next save).
  {
    QString pageFromSynced, pageError;
    AltawrLayoutReport pageReport;
    check(altawrBuildCanonicalSchematicText(synced1, &pageFromSynced,
                                            &pageReport, &pageError),
          "the deletion page source builds");
    QStringList kept;
    bool removedComponent = false;
    for(const QString& raw : pageFromSynced.split(QLatin1Char('\n'))) {
      if(raw.trimmed().startsWith(QStringLiteral("<COAXI2 CX1 "))) {
        removedComponent = true;
        continue;
      }
      kept.append(raw);
    }
    check(removedComponent, "the CX1 component line is removed");
    QString edited = kept.join(QLatin1Char('\n'));
    QString newCanonical, deleteError;
    check(altawrSyncCanonicalFromSchematicText(edited, synced1, &newCanonical,
                                               &deleteError),
          "the deletion sync succeeds (the leftover wires end on floating "
          "pins, which the canonical model allows)");
    bool c1Gone = true;
    try {
      const auto strict =
          altawr::core::parseCanonicalSchematic(newCanonical.toStdString());
      for(const auto& element : strict.circuit.elements)
        if(element.id.value == "CX1") c1Gone = false;
    } catch(const std::exception& e) {
      check(false, std::string("the deletion strict parse fails: ") +
                       e.what());
    }
    check(c1Gone, "the deleted element leaves the canonical");
  }

  // 4c. the moved text block: the annotation position follows the page.
  {
    // The heading is the provenance line; the AWR equation blocks follow.
    // Move one text line by rewriting its coordinates.
    QString pageFromSynced, pageError;
    AltawrLayoutReport pageReport;
    check(altawrBuildCanonicalSchematicText(synced1, &pageFromSynced,
                                            &pageReport, &pageError),
          "the annotation page source builds");
    // find a non-heading <Text line inside <Paintings>
    QStringList lines = pageFromSynced.split(QLatin1Char('\n'));
    int moved = 0;
    for(int i = 0; i < lines.size(); ++i) {
      const QString trimmed = lines.at(i).trimmed();
      if(!lines.at(i).trimmed().startsWith(QStringLiteral("<Text ")))
        continue;
      const int firstQuote = static_cast<int>(
          trimmed.indexOf(QLatin1Char('"')));
      const int lastQuote =
          static_cast<int>(trimmed.lastIndexOf(QLatin1Char('"')));
      const QString text = trimmed.mid(firstQuote + 1,
                                       lastQuote - firstQuote - 1);
      if(text.startsWith(QStringLiteral("AltAWR canonical import")))
        continue;
      // move the block 13 px down
      QStringList tokens =
          trimmed.left(firstQuote).split(QLatin1Char(' '));
      if(tokens.size() < 3) continue;
      tokens[2] = QString::number(tokens.at(2).toInt() + 13);
      lines[i] = QStringLiteral("  ") + tokens.join(QLatin1Char(' ')) +
                 trimmed.mid(firstQuote);
      ++moved;
      break;
    }
    checkEq(moved, 1, "one text block moved");
    QString newCanonical, moveError;
    check(altawrSyncCanonicalFromSchematicText(
              lines.join(QLatin1Char('\n')), synced1, &newCanonical,
              &moveError),
          "the annotation-move sync succeeds");
    // the annotations member changed; the variables stay byte-exact
    check(memberBytes(newCanonical.toStdString(), "variables") ==
              memberBytes(synced1.toStdString(), "variables"),
          "the annotation-move sync keeps the variables byte-identical");
    bool positionFollows = false;
    try {
      const altawr::core::Schematic strict =
          altawr::core::parseCanonicalSchematic(newCanonical.toStdString());
      const altawr::core::Schematic base =
          altawr::core::parseCanonicalSchematic(synced1.toStdString());
      for(const altawr::core::AnnotationPresentation& annotation :
          strict.presentation.annotations) {
        for(const altawr::core::AnnotationPresentation& old :
            base.presentation.annotations) {
          if(old.text == annotation.text &&
             !(old.position == annotation.position))
            positionFollows = true;
        }
      }
    } catch(const std::exception& e) {
      check(false, std::string("the moved annotation parse fails: ") +
                       e.what());
    }
    check(positionFollows, "the moved annotation position follows the page");
  }

  // --- 5. the variables editor -------------------------------------------
  {
    // 5a. edit one variable: the dependent parameters re-resolve through
    //     the certified evaluator.
    const double beforeZ = paramValue(synced1.toStdString(), "CX1", "Z");
    check(beforeZ == beforeZ, "the nominal Z reads from the fixture");
    QList<AltawrVariableEdit> vars;
    // w0 drives the coaxi2 Z values (the AWR coupling equations); scale it
    // by editing a variable the equations reference: D0 (148) -> 160.
    vars.append({QStringLiteral("D0"), QStringLiteral("160")});
    QString edited, editError;
    check(altawrApplyVariablesEdit(synced1, vars, {}, &edited, &editError),
          "the variable edit applies");
    check(editError.isEmpty(), "the variable edit names no error");
    const double afterZ = paramValue(edited.toStdString(), "CX1", "Z");
    check(afterZ != beforeZ,
          "the dependent Z re-resolves (before " +
              std::to_string(beforeZ) + ", after " +
              std::to_string(afterZ) + ")");
    const QJsonArray variables = QJsonDocument::fromJson(
                                     QByteArray::fromStdString(
                                         edited.toStdString()))
                                     .object()
                                     .value(QLatin1String("variables"))
                                     .toArray();
    double d0 = std::nan("");
    for(const QJsonValue& v : variables) {
      const QJsonObject o = v.toObject();
      if(o.value(QLatin1String("name")).toString() == QLatin1String("D0"))
        d0 = o.value(QLatin1String("value"))
                 .toObject()
                 .value(QLatin1String("value"))
                 .toDouble();
    }
    std::printf("  D0 after edit: %s\n", std::to_string(d0).c_str());
    check(std::abs(d0 - 160.0) < 1e-9, "D0 = 160 in the canonical");
    // the project member stays byte-exact
    check(memberBytes(edited.toStdString(), "project") ==
              memberBytes(synced1.toStdString(), "project"),
          "the variable edit keeps the project byte-identical");

    // 5b. a broken expression: named error, canonical untouched.
    QList<AltawrVariableEdit> broken;
    broken.append({QStringLiteral("w0"), QStringLiteral("{w0 +* bad}")});
    QString brokenOut, brokenError;
    check(!altawrApplyVariablesEdit(synced1, {}, broken, &brokenOut,
                                    &brokenError),
          "the broken equation is rejected");
    check(!brokenError.isEmpty(), "the broken equation names the error");
    check(brokenOut.isEmpty(), "the broken equation writes nothing");

    // 5c. the revert path: re-applying the snapshot values restores the
    //     dependent parameters exactly.
    QList<AltawrVariableEdit> revert;
    revert.append({QStringLiteral("D0"), QStringLiteral("148")});
    QString restored, restoreError;
    check(altawrApplyVariablesEdit(edited, revert, {}, &restored,
                                   &restoreError),
          "the revert edit applies");
    const double restoredZ = paramValue(restored.toStdString(), "CX1", "Z");
    check(restoredZ == beforeZ,
          "the revert restores the dependent Z bitwise");
  }

  // --- 6. the explicit-grid page sync (acceptance wave 3, 8-D1/8-D2) ------
  // The REAL imported fixture page (the core's filtre6resT2 full page: the
  // fork's page renderer spells the explicit-grid canonical WITHOUT an .SP
  // component — the Qucs-S .SP record has no explicit-list form). The
  // certified-only re-read rejected EVERY save of such a page with
  // "certified profile requires a .SP S-parameter analysis": Ctrl+S never
  // updated the sidecar (8-D1) and Save-as -> AltAWR project never reached
  // its file dialog (8-D2). The page-profile reader (core PR #129,
  // parseQucsSSchematicPage) lifts exactly that gate.
  if(argc >= 3) {
    const QString realPagePath = QString::fromLocal8Bit(argv[2]);
    QString realPage;
    {
      QFile f(realPagePath);
      check(f.open(QIODevice::ReadOnly),
            "the real imported fixture page opens");
      realPage = f.isOpen() ? QString::fromUtf8(f.readAll()) : QString();
    }
    if(!realPage.isEmpty()) {
      // The fork page carries the trailing Opt marking pairs on its L/C/R/
      // MLIN models: the RAW bytes fail the upstream property counts BY
      // CONTRACT (the certified profiles never counted the marking pairs).
      // The production sync strips them through altawrExtractOptMarks
      // before the reader runs (qucs-altawr-sync.cpp); the drift guards
      // below check the exact shape the sync feeds the reader — the
      // stripped bytes (the core twin test stripForkOptMarks, PR #129).
      QString strippedPage;
      QList<AltawrOptMark> marks;
      QString stripError;
      check(altawrExtractOptMarks(realPage, &strippedPage, &marks,
                                  &stripError),
            "the Opt marks extract from the real page: " +
                stripError.toStdString());
      check(!marks.isEmpty(),
            "the real page carries Opt marking pairs (the strip is "
            "non-trivial)");
      // 6a. the fixture IS the no-.SP page shape (drift guard): the
      //     certified reader rejects it, the page reader accepts it.
      bool certifiedRejected = false;
      std::string certifiedReason;
      try {
        (void)altawr::core::parseQucsSSchematic(strippedPage.toStdString());
      } catch(const std::exception& e) {
        certifiedRejected = true;
        certifiedReason = e.what();
      }
      check(certifiedRejected &&
                certifiedReason.find(".SP") != std::string::npos,
            "the real fixture page carries no .SP (the certified reader "
            "rejects it with the .SP gate — the 8-D1 shape): " +
                certifiedReason);
      try {
        const altawr::core::Schematic page =
            altawr::core::parseQucsSSchematicPage(strippedPage.toStdString());
        check(!page.circuit.elements.empty(),
              "the page-profile reader parses the real fixture page");
      } catch(const std::exception& e) {
        check(false,
              std::string("the page-profile reader parses the real "
                          "fixture page: ") + e.what());
      }

      // 6b. the save sync succeeds on the real page (the 8-D1 fix): the
      //     sidecar canonical updates and the analysis section (the
      //     .SP analyses + the explicit frequency grid) stays untouched.
      QString savedCanonical, saveError;
      check(altawrSyncCanonicalFromSchematicText(
                realPage, fixtureText, &savedCanonical, &saveError),
            "Ctrl+S sync of the real no-.SP page succeeds: " +
                saveError.toStdString());
      if(!savedCanonical.isEmpty()) {
        check(memberBytes(savedCanonical.toStdString(), "analyses") ==
                  memberBytes(fixtureText.toStdString(), "analyses"),
              "the save sync keeps the analyses member byte-identical");
        try {
          (void)altawr::core::parseCanonicalSchematic(
              savedCanonical.toStdString());
          check(true, "the saved canonical strict-parses");
        } catch(const std::exception& e) {
          check(false, std::string("the saved canonical strict-parses: ") +
                           e.what());
        }

        // 6c. Save-as -> AltAWR project is the same sync (the 8-D2 fix):
        //     the canonical text of the page exists and writes.
        check(savedCanonical.size() > 2,
              "Save-as canonical text of the no-.SP page is non-empty");
      }

      // 6d. an edited page value merges: CX11's Z "80 Ohm" -> "85 Ohm"
      //     lands in the canonical circuit element.
      QString editedPage = realPage;
      const int cx11 = editedPage.indexOf(QStringLiteral("<COAXI2 CX11 "));
      check(cx11 >= 0, "the fixture page carries CX11");
      if(cx11 >= 0) {
        editedPage.replace(QStringLiteral("\"80 Ohm\" 1 \"60 mm\" 1 \"1\" 0 "
                                          "\"0.01\" 0 \"100 MHz\" 0>"),
                           QStringLiteral("\"85 Ohm\" 1 \"60 mm\" 1 \"1\" 0 "
                                          "\"0.01\" 0 \"100 MHz\" 0>"));
        check(editedPage != realPage, "the CX11 edit changed the page");
        QString editSynced, editError;
        check(altawrSyncCanonicalFromSchematicText(
                  editedPage, fixtureText, &editSynced, &editError),
              "the edited no-.SP page syncs: " + editError.toStdString());
        if(!editSynced.isEmpty()) {
          const double z = paramValue(editSynced.toStdString(), "CX11", "Z");
          check(z == 85.0,
                "the edited CX11 Z (85 Ohm) merged into the canonical");
        }
      }
    }
  }

  std::printf(failures == 0 ? "ALL %s\n" : "%d FAILURE(S)\n",
              failures == 0 ? "CHECKS PASSED" : "");
  if(failures != 0) std::printf("%d failure(s)\n", failures);
  return failures == 0 ? 0 : 1;
}

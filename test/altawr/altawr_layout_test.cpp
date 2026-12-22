/***************************************************************************
                          altawr_layout_test.cpp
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

// GUI-free verification of the readable AltAWR import
// (qucs-altawr-layout): the canonical-layout passthrough round trip, the
// deterministic auto-layout of the real Filt6resT2 document and its
// readability contract (no bounding-box overlaps, wires stay out of the
// element bodies, the port chain progresses left-to-right), plus the
// named fail-fasts. The schematic text is verified at the file-text level;
// the electrical identity of the passthrough round trip goes through the
// certified altawr core importer.

#include "qucs-altawr-bridge.hpp"
#include "qucs-altawr-layout.hpp"
#include "qucs-altawr-project.hpp"

#include <core/canonical_json_importer.hpp>
#include <core/circuit.hpp>
#include <core/qucs_s_importer.hpp>

#include <QCoreApplication>
#include <QFile>
#include <QPoint>
#include <QRect>
#include <QStringList>
#include <QTemporaryDir>

#include <algorithm>
#include <cstdio>
#include <map>
#include <set>

namespace {

int failures = 0;
int checks = 0;

void check(bool condition, const std::string& what)
{
  ++checks;
  if(!condition) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}

void checkEqInt(long long actual, long long expected, const std::string& what)
{
  ++checks;
  if(actual != expected) {
    ++failures;
    std::printf("FAIL: %s (got %lld, expected %lld)\n", what.c_str(), actual,
                expected);
  }
}

std::string slurp(const QString& path)
{
  QFile file(path);
  if(!file.open(QIODevice::ReadOnly)) return std::string();
  const QByteArray all = file.readAll();
  return std::string(all.constData(), static_cast<std::size_t>(all.size()));
}

// The <Text> painting lines of the built page (the Paintings section
// records, verbatim from the file text).
QStringList textPaintings(const QString& schText)
{
  QStringList out;
  bool inPaintings = false;
  const QStringList lines = schText.split(QLatin1Char('\n'));
  for(const QString& raw : lines) {
    const QString line = raw.trimmed();
    if(line == QLatin1String("<Paintings>")) { inPaintings = true; continue; }
    if(line == QLatin1String("</Paintings>")) { inPaintings = false; continue; }
    if(inPaintings && line.startsWith(QLatin1String("<Text")))
      out << line;
  }
  return out;
}

// A minimal canonical document template with room for the display members
// under test (variables/equations/annotations are optional top-level and
// presentation members; the circuit stays empty).
QString displayDocJson(const QString& variables, const QString& equations,
                       const QString& annotations)
{
  QString json = QStringLiteral(R"({
  "type": "schematic",
  "circuit": {"elements": [], "ports": [], "external_ports": []},
  "analysis": {"frequency_grid": {"type": "linear", "start_hz": 1000000,
                                  "stop_hz": 2000000, "points": 11}},
  "variables": %1,
  "equations": %2,
  "presentation": {"components": [], "wires": [], "annotations": %3}
})")
                      .arg(variables, equations, annotations);
  return json;
}


// ---- .sch text parsing (independent of the module under test) ------------

struct SchComponent
{
  QString model;
  QString name;
  int x = 0, y = 0;
  int rotation = 0;
  int pinCount = 2;
};

// Splits one .sch line into tokens (whitespace outside double quotes).
QStringList tokenize(const QString& line)
{
  QStringList out;
  QString current;
  bool quoted = false;
  bool started = false;
  for(int i = 0; i < line.size(); ++i) {
    const QChar c = line.at(i);
    if(quoted) {
      current += c;
      if(c == QLatin1Char('"')) quoted = false;
      continue;
    }
    if(c == QLatin1Char('"')) {
      current += c;
      quoted = true;
      started = true;
      continue;
    }
    if(c.isSpace()) {
      if(started) out << current;
      current.clear();
      started = false;
      continue;
    }
    current += c;
    started = true;
  }
  if(started) out << current;
  return out;
}

// The symbol pin coordinates (the documented qucs geometry the import
// uses: two-port components at (+-30,0), Pac pin 1 at (+30,0) / pin 2 at
// (-30,0), SPfile ports alternating left/right with distance 40, GND at
// (0,0)), rotated by the file rotation.
QPoint rotateStep(QPoint p) { return QPoint(p.y(), -p.x()); }

QList<QPoint> pinsOf(const SchComponent& c)
{
  QList<QPoint> pins;
  if(c.model == QLatin1String("GND")) {
    pins << QPoint(0, 0);
  } else if(c.model == QLatin1String("Pac")) {
    pins << QPoint(30, 0) << QPoint(-30, 0);
  } else if(c.model == QLatin1String("SPfile") ||
            c.model == QLatin1String("RCCOAX")) {
    const int n = std::max(1, c.pinCount);
    const int h = 20 * ((n - 1) / 2) + 15;
    int y = 15 - h;
    for(int i = 0; i < n; ++i) {
      pins << QPoint(i % 2 == 0 ? -30 : 30, y);
      if(i % 2 == 1) y += 40;
    }
  } else {
    pins << QPoint(-30, 0) << QPoint(30, 0);
  }
  for(int step = 0; step < ((c.rotation % 4) + 4) % 4; ++step)
    for(QPoint& pin : pins)
      pin = rotateStep(pin);
  for(QPoint& pin : pins)
    pin += QPoint(c.x, c.y);
  return pins;
}

QRect boxOf(const SchComponent& c)
{
  int halfW = 30, top = -15, bottom = 15;
  if(c.model == QLatin1String("Pac")) {
    top = -14; bottom = 14;
  } else if(c.model == QLatin1String("SPfile")) {
    const int n = std::max(1, c.pinCount);
    const int h = 20 * ((n - 1) / 2) + 15;
    top = -h - 2; bottom = h + 15;
  } else if(c.model == QLatin1String("RCCOAX")) {
    const int n = std::max(1, c.pinCount);
    const int h = 20 * ((n - 1) / 2) + 15;
    top = -h - 2; bottom = h + 2;
  } else if(c.model == QLatin1String("GND")) {
    return QRect(QPoint(c.x - 12, c.y), QPoint(c.x + 12, c.y + 25));
  }
  if(c.rotation % 2 == 0)
    return QRect(QPoint(c.x - halfW, c.y + top),
                 QPoint(c.x + halfW, c.y + bottom));
  return QRect(QPoint(c.x + top, c.y - halfW),
               QPoint(c.x + bottom, c.y + halfW));
}

struct SchDoc
{
  QList<SchComponent> components;
  QList<QRect> boxes;
  struct Wire { int x1 = 0, y1 = 0, x2 = 0, y2 = 0; };
  QList<Wire> wires;
  QList<QPoint> wireEndpoints;
};

// Parses the generated schematic text: component lines spell
// <Model Name Active X Y Tx Ty Mirrored Rotation props...>, wire lines
// <x1 y1 x2 y2 "label" lx ly delta "value"> inside their sections.
SchDoc parseSch(const QString& text)
{
  SchDoc doc;
  bool inComponents = false, inWires = false;
  const QStringList lines = text.split(QLatin1Char('\n'));
  for(const QString& raw : lines) {
    const QString line = raw.trimmed();
    if(line == QLatin1String("<Components>")) { inComponents = true; continue; }
    if(line == QLatin1String("</Components>")) { inComponents = false; continue; }
    if(line == QLatin1String("<Wires>")) { inWires = true; continue; }
    if(line == QLatin1String("</Wires>")) { inWires = false; continue; }
    if(line.isEmpty() || !line.startsWith(QLatin1Char('<'))) continue;
    const QStringList tokens = tokenize(line);
    if(tokens.isEmpty()) continue;
    QString head = tokens.first();
    head.remove(0, 1); // the leading '<'
    if(inComponents) {
      if(head == QLatin1String("Text") || head == QLatin1String(".SP"))
        continue;
      if(tokens.size() < 9) continue;
      SchComponent c;
      c.model = head;
      c.name = tokens.at(1);
      c.x = tokens.at(3).toInt();
      c.y = tokens.at(4).toInt();
      c.rotation = tokens.at(8).toInt();
      c.pinCount = c.model == QLatin1String("Pac") ? 2
                   : c.model == QLatin1String("GND") ? 1
                                                     : 2;
      if(c.model == QLatin1String("SPfile")) {
        // props are ("value", flag) pairs from index 9; SPfile Ports is
        // the last property value (the token carries its quotes)
        const int valueCount = tokens.size() - 9;
        if(valueCount >= 2) {
          QString ports = tokens.at(tokens.size() - 2);
          ports.remove(QLatin1Char('"'));
          c.pinCount = std::max(1, ports.toInt());
        }
      } else if(c.model == QLatin1String("RCCOAX")) {
        // the certified profile orders N first: 2N pins
        if(tokens.size() >= 10) {
          QString n = tokens.at(9);
          n.remove(QLatin1Char('"'));
          c.pinCount = std::max(1, n.toInt()) * 2;
        }
      }
      doc.components.append(c);
      doc.boxes.append(boxOf(c));
      continue;
    }
    if(inWires && tokens.size() >= 9) {
      bool ok1 = false, ok2 = false, ok3 = false, ok4 = false;
      SchDoc::Wire w;
      w.x1 = head.toInt(&ok1);
      w.y1 = tokens.at(1).toInt(&ok2);
      w.x2 = tokens.at(2).toInt(&ok3);
      w.y2 = tokens.at(3).toInt(&ok4);
      if(ok1 && ok2 && ok3 && ok4) {
        doc.wires.append(w);
        doc.wireEndpoints << QPoint(w.x1, w.y1) << QPoint(w.x2, w.y2);
      }
    }
  }
  return doc;
}

// ---- the readability contract -------------------------------------------

bool boxOverlap(const QRect& a, const QRect& b)
{
  // interiors only: boundary touches are the normal pin-adjacent case
  return a.left() < b.right() && b.left() < a.right() &&
         a.top() < b.bottom() && b.top() < a.bottom();
}

bool segmentCrossesBox(int x1, int y1, int x2, int y2, const QRect& box)
{
  // Trim one pixel off both ends: a wire touching its own element's
  // boundary pin is the normal case, an interior run is a crossing.
  int lo = std::min(x1, x2), hi = std::max(x1, x2);
  int vlo = std::min(y1, y2), vhi = std::max(y1, y2);
  if(y1 == y2) { ++lo; --hi; }
  if(x1 == x2) { ++vlo; --vhi; }
  if(lo > hi || vlo > vhi) return false;
  if(y1 == y2)
    return y1 > box.top() && y1 < box.bottom() && hi > box.left() &&
           lo < box.right();
  return x1 > box.left() && x1 < box.right() && vhi > box.top() &&
         vlo < box.bottom();
}

void verifyReadable(const SchDoc& doc, const std::string& what)
{
  // 1. no bounding-box overlaps
  int overlaps = 0;
  for(int i = 0; i < doc.boxes.size(); ++i)
    for(int j = i + 1; j < doc.boxes.size(); ++j)
      if(boxOverlap(doc.boxes.at(i), doc.boxes.at(j))) ++overlaps;
  checkEqInt(overlaps, 0, what + ": boxes disjoint");
  // 2. every wire stays orthogonal and out of the element bodies
  int crooked = 0, crossings = 0;
  for(const SchDoc::Wire& w : doc.wires) {
    if(w.x1 != w.x2 && w.y1 != w.y2) ++crooked;
    for(const QRect& box : doc.boxes) {
      // skip boxes owning a wire endpoint (the pin-adjacent boundary case)
      const QPoint a(w.x1, w.y1), b(w.x2, w.y2);
      if(box.adjusted(-1, -1, 1, 1).contains(a) ||
         box.adjusted(-1, -1, 1, 1).contains(b))
        continue;
      if(segmentCrossesBox(w.x1, w.y1, w.x2, w.y2, box)) ++crossings;
    }
  }
  checkEqInt(crooked, 0, what + ": wires orthogonal");
  checkEqInt(crossings, 0, what + ": wires stay out of element bodies");
  // 3. every wire endpoint lands on a pin or joins another wire (the
  //    route junctions)
  std::map<std::pair<int, int>, int> endpointCount;
  for(const QPoint& p : doc.wireEndpoints)
    ++endpointCount[{p.x(), p.y()}];
  std::set<std::pair<int, int>> pins;
  for(const SchComponent& c : doc.components)
    for(const QPoint& pin : pinsOf(c))
      pins.insert({pin.x(), pin.y()});
  int loose = 0;
  for(const auto& e : endpointCount)
    if(pins.count(e.first) == 0 && e.second < 2) ++loose;
  checkEqInt(loose, 0, what + ": wire endpoints join pins or wires");
}

void verifyChain(const SchDoc& doc, const std::string& what)
{
  const SchComponent* port1 = nullptr;
  const SchComponent* port2 = nullptr;
  for(const SchComponent& c : doc.components) {
    if(c.name == QLatin1String("PORT1")) port1 = &c;
    if(c.name == QLatin1String("PORT2")) port2 = &c;
  }
  check(port1 != nullptr && port2 != nullptr, what + ": both ports placed");
  if(port1 == nullptr || port2 == nullptr) return;
  int outOfOrder = 0;
  for(const SchComponent& c : doc.components) {
    if(c.model == QLatin1String("GND")) continue;
    if(c.name.startsWith(QLatin1String("PORT"))) continue;
    if(!(port1->x < c.x && c.x < port2->x)) ++outOfOrder;
  }
  checkEqInt(outOfOrder, 0,
             what + ": PORT1 -> elements -> PORT2 runs left-to-right");
}

} // namespace

int main(int argc, char* argv[])
{
  QCoreApplication app(argc, argv);
  if(argc < 3) {
    std::printf("usage: altawr_layout_test <coax_coaxi2.sch> "
                "<filt6resT2_mean.altawr.json>\n");
    return 2;
  }
  const QString coaxSchPath = QString::fromLocal8Bit(argv[1]);
  const QString filterJsonPath = QString::fromLocal8Bit(argv[2]);

  // --- 1. the canonical-layout passthrough round trip ----------------------
  {
    QTemporaryDir dir;
    const QString canonicalPath = dir.filePath(QStringLiteral("coax.json"));
    const QString exportError =
        altawrBridgeExportCanonicalJson(coaxSchPath, canonicalPath);
    check(exportError.isEmpty(), "bridge export of coax_coaxi2.sch succeeds");
    const std::string canonicalBytes = slurp(canonicalPath);
    const QString canonicalText =
        QString::fromStdString(canonicalBytes);
    check(!canonicalText.isEmpty(), "exported canonical text is non-empty");

    QString schText, error;
    AltawrLayoutReport report;
    check(altawrBuildCanonicalSchematicText(canonicalText, &schText, &report,
                                            &error),
          "import of the canonical layout succeeds");
    check(error.isEmpty(), "import of the canonical layout names no error");
    check(report.layoutFromCanonical,
          "the canonical layout takes the passthrough route");
    checkEqInt(report.componentsPlaced, 1,
               "passthrough places the one circuit element (COAXI2)");

    const SchDoc built = parseSch(schText);
    const std::string original = slurp(coaxSchPath);
    const SchDoc source = parseSch(QString::fromStdString(original));

    // The same component set, and every placement survives the round trip
    // (id, center, rotation) — the layout travels through the canonical
    // presentation unchanged.
    checkEqInt(static_cast<long long>(built.components.size()),
               static_cast<long long>(source.components.size()),
               "passthrough keeps the component count");
    for(const SchComponent& c : source.components) {
      if(c.name == QLatin1String("*")) continue; // grounds share one name
      const SchComponent* twin = nullptr;
      for(const SchComponent& candidate : built.components)
        if(candidate.name == c.name) twin = &candidate;
      check(twin != nullptr,
            "passthrough keeps " + c.name.toStdString());
      if(twin == nullptr) continue;
      checkEqInt(twin->x, c.x, "passthrough keeps the x of " +
                                    c.name.toStdString());
      checkEqInt(twin->y, c.y, "passthrough keeps the y of " +
                                    c.name.toStdString());
      checkEqInt(twin->rotation, c.rotation,
                 "passthrough keeps the rotation of " +
                     c.name.toStdString());
    }

    // Electrical identity: the certified core importer reads the built
    // text into the same typed circuit as the original schematic.
    try {
      const altawr::core::Schematic rebuilt =
          altawr::core::parseQucsSSchematic(schText.toStdString());
      const altawr::core::Schematic originalSch =
          altawr::core::parseQucsSSchematic(original);
      checkEqInt(
          static_cast<long long>(rebuilt.circuit.elements.size()),
          static_cast<long long>(originalSch.circuit.elements.size()),
          "core re-import of the passthrough page keeps the element count");
      checkEqInt(
          static_cast<long long>(rebuilt.circuit.external_ports.size()),
          static_cast<long long>(originalSch.circuit.external_ports.size()),
          "core re-import of the passthrough page keeps the ports");
      // The electrical document (circuit + analysis) must be identical;
      // the presentation block legitimately differs (the rebuilt page
      // carries its own view grid and heading line).
      check(altawr::core::canonical(rebuilt.circuit) ==
                altawr::core::canonical(originalSch.circuit) &&
                altawr::core::canonical(rebuilt.analysis) ==
                    altawr::core::canonical(originalSch.analysis),
            "passthrough round trip is electrically identical through the "
            "core canonical writer");
    } catch(const std::exception& e) {
      check(false, std::string("core re-import failed: ") + e.what());
    }
  }

  // --- 2. the deterministic auto-layout of the real Filt6resT2 document ----
  {
    const std::string jsonBytes = slurp(filterJsonPath);
    const QString jsonText = QString::fromStdString(jsonBytes);
    check(!jsonText.isEmpty(), "the Filt6resT2 document loads");

    QString schText, error;
    AltawrLayoutReport report;
    check(altawrBuildCanonicalSchematicText(jsonText, &schText, &report,
                                            &error),
          "auto-layout of the Filt6resT2 document succeeds");
    check(error.isEmpty(), "auto-layout names no error");
    check(!report.layoutFromCanonical,
          "the layout-less document takes the auto-layout fallback");
    checkEqInt(report.componentsPlaced, 48,
               "auto-layout places all 48 elements");
    checkEqInt(report.portsPlaced, 2, "auto-layout places both ports");
    check(report.groundsPlaced > 0, "auto-layout places grounds");
    check(report.wiresDrawn > 0, "auto-layout draws wires");
    checkEqInt(static_cast<long long>(report.placeholders.size()), 0,
               "the editable-certified route has no SPfile placeholders");

    const SchDoc built = parseSch(schText);
    checkEqInt(static_cast<long long>(built.components.size()),
               48 + 2 + static_cast<long long>(report.groundsPlaced),
               "the page carries 48 elements + 2 ports + the grounds");
    verifyReadable(built, "Filt6resT2 auto-layout");
    verifyChain(built, "Filt6resT2 auto-layout");

    // Determinism: the same document builds to byte-identical text.
    QString again, againError;
    AltawrLayoutReport againReport;
    check(altawrBuildCanonicalSchematicText(jsonText, &again, &againReport,
                                            &againError),
          "the second auto-layout build succeeds");
    check(schText == again, "auto-layout is deterministic (byte-identical)");
  }

  // --- 3. named fail-fasts --------------------------------------------------
  {
    QString schText, error;
    AltawrLayoutReport report;
    check(!altawrBuildCanonicalSchematicText(QStringLiteral("not json"),
                                             &schText, &report, &error),
          "garbage input fails");
    check(error.contains(QStringLiteral("canonical JSON")),
          "garbage input names the canonical JSON problem");

    QString jsonText = QString::fromStdString(slurp(filterJsonPath));
    if(!jsonText.contains(QStringLiteral("\"kind\":\"capacitor\"")))
      jsonText.replace(QStringLiteral("\"kind\": \"capacitor\""),
                       QStringLiteral("\"kind\":\"capacitor\""));
    jsonText.replace(QStringLiteral("\"kind\":\"capacitor\""),
                     QStringLiteral("\"kind\":\"mystery\""));
    error = QString();
    check(!altawrBuildCanonicalSchematicText(jsonText, &schText, &report,
                                             &error),
          "an unknown kind fails fast");
    check(error.contains(QStringLiteral("mystery")),
          "the unknown-kind error names the kind");
  }

  // --- 4. the display members: annotations round trip + fallback block ------
  {
    // 4a. annotations present: verbatim <Text> paintings at the canonical
    //     coordinates, the multi-line text with the qucs "\n" escape.
    const QString jsonText = displayDocJson(
        QStringLiteral("[{\"name\":\"Vm\",\"value\":{\"type\":\"real\","
                       "\"unit\":\"none\",\"value\":6}}]"),
        QStringLiteral("[{\"name\":\"L0\",\"expression\":\"{1000*75/F0}\"}]"),
        QStringLiteral("[{\"id\":\"eq1\",\"x\":100,\"y\":200,\"text\":"
                       "\"line1\\nline2\",\"kind\":\"equation\"},"
                       "{\"id\":\"t1\",\"x\":300,\"y\":400,\"text\":"
                       "\"plain note\"}]"));
    QString schText, error;
    AltawrLayoutReport report;
    check(altawrBuildCanonicalSchematicText(jsonText, &schText, &report,
                                            &error),
          "the annotated display document builds");
    check(error.isEmpty(), "the annotated display document names no error");
    const QStringList paintings = textPaintings(schText);
    checkEqInt(static_cast<long long>(paintings.size()), 3,
               "two annotations + the heading on the page");
    check(paintings.contains(QStringLiteral(
              "<Text 100 200 12 #000000 0 \"line1\\nline2\">")),
          "the equation annotation paints verbatim at (100,200) with the "
          "multi-line escape");
    check(paintings.contains(QStringLiteral(
              "<Text 300 400 12 #000000 0 \"plain note\">")),
          "the text annotation paints verbatim at (300,400)");
    bool hasFallback = false;
    for(const QString& line : paintings)
      if(line.contains(QStringLiteral("AWR equations"))) hasFallback = true;
    check(!hasFallback,
          "annotations present: no combined fallback block is emitted");

    // 4b. no annotations: ONE combined block below the heading, one line
    //     per variable/equation.
    const QString fallbackJson = displayDocJson(
        QStringLiteral("[{\"name\":\"Vm\",\"value\":{\"type\":\"real\","
                       "\"unit\":\"none\",\"value\":6}}]"),
        QStringLiteral("[{\"name\":\"L0\",\"expression\":\"{1000*75/F0}\"}]"),
        QStringLiteral("[]"));
    error = QString();
    check(altawrBuildCanonicalSchematicText(fallbackJson, &schText, &report,
                                            &error),
          "the fallback display document builds");
    const QStringList fallbackPaintings = textPaintings(schText);
    bool blockFound = false;
    for(const QString& line : fallbackPaintings) {
      if(line.contains(QStringLiteral(
             "AWR equations (1 vars, 1 eqns)"))) {
        check(line.contains(QStringLiteral("Vm = 6")),
              "the fallback block lists the variable");
        check(line.contains(QStringLiteral("L0 = {1000*75/F0}")),
              "the fallback block lists the equation");
        blockFound = true;
      }
    }
    check(blockFound,
          "annotations absent: the combined AWR equations block is emitted");

    // 4c. named fail-fasts of the display members. member: 0 = the
    //     presentation.annotations argument, 1 = variables, 2 = equations.
    struct FailCase {
      const char* json;
      const char* needle;
      const char* what;
      int member;
    };
    const FailCase failCases[] = {
        {"[{\"id\":\"\",\"x\":1,\"y\":2,\"text\":\"t\"}]",
         "non-empty string", "an empty annotation id fails fast", 0},
        {"[{\"id\":\"a\",\"x\":1,\"y\":2,\"text\":\"\"}]",
         "non-empty string", "an empty annotation text fails fast", 0},
        {"[{\"id\":\"a\",\"x\":1.5,\"y\":2,\"text\":\"t\"}]",
         "must be an int32", "a fractional annotation x fails fast", 0},
        {"[{\"id\":\"a\",\"x\":1,\"y\":\"2\",\"text\":\"t\"}]",
         "must be a number", "a string annotation y fails fast", 0},
        {"[{\"id\":\"a\",\"x\":1,\"y\":2,\"text\":\"t\","
         "\"kind\":\"margin\"}]",
         "margin", "an unknown annotation kind fails fast by name", 0},
        {"[{\"name\":\"\",\"value\":{\"type\":\"real\",\"unit\":\"none\","
         "\"value\":1}}]",
         "non-empty string", "an empty variable name fails fast", 1},
        {"[{\"name\":\"V\",\"value\":{\"type\":\"mystery\",\"value\":1}}]",
         "mystery", "an unsupported variable value type fails fast", 1},
        {"[{\"name\":\"V\",\"value\":{\"type\":\"real\",\"unit\":\"none\","
         "\"value\":1}},{\"name\":\"V\",\"value\":{\"type\":\"real\","
         "\"unit\":\"none\",\"value\":2}}]",
         "duplicate variable name", "a duplicate variable name fails fast",
         1},
        {"[{\"name\":\"E\",\"expression\":\"\"}]",
         "non-empty string", "an empty equation expression fails fast", 2}};
    for(const FailCase& failCase : failCases) {
      const QString broken = QString::fromUtf8(failCase.json);
      const QString annotations = failCase.member == 0
                                      ? broken
                                      : QStringLiteral("[]");
      const QString variables = failCase.member == 1
                                    ? broken
                                    : QStringLiteral("[]");
      const QString equations = failCase.member == 2
                                    ? broken
                                    : QStringLiteral("[]");
      QString badError;
      QString badText;
      AltawrLayoutReport badReport;
      const bool ok = altawrBuildCanonicalSchematicText(
          displayDocJson(variables, equations, annotations), &badText,
          &badReport, &badError);
      check(!ok, std::string(failCase.what) + " (build fails)");
      check(badError.contains(QString::fromUtf8(failCase.needle)),
            std::string(failCase.what) + " (named error)");
    }
  }

  // --- 5. the project tree of the fixture (the wiring's unit-testable part)
  {
    const QString jsonText =
        QString::fromStdString(slurp(filterJsonPath));
    AltawrCanonicalProject project;
    bool present = false;
    QString projectError;
    check(altawrParseCanonicalProject(jsonText, &project, &present,
                                      &projectError) && present,
          "the Filt6resT2 document carries a canonical project member");
    checkEqInt(static_cast<long long>(project.schematics.size()), 7,
               "the project tree names 7 schematics");
    checkEqInt(static_cast<long long>(project.datasets.size()), 4,
               "the project tree names 4 datasets");
    checkEqInt(static_cast<long long>(project.graphs.size()), 9,
               "the project tree names 9 graphs");
    int emptyGraphs = 0, boundGraphs = 0;
    for(const AltawrNamedGraph& graph : project.graphs) {
      check(!graph.dataset.isEmpty(),
            "the graph '" + graph.name.toStdString() +
                "' stays bound to its dataset");
      if(graph.axes.isEmpty() && graph.traces.isEmpty())
        ++emptyGraphs;
      else
        ++boundGraphs;
    }
    checkEqInt(static_cast<long long>(emptyGraphs), 7,
               "the empty graphs restore with empty axes/traces "
               "(schema-compatible with the AWR export)");
    checkEqInt(static_cast<long long>(boundGraphs), 2,
               "the populated graph keeps its axes and traces");

    // The display pages: 8 distinct '#' prefixes; the empty graphs become
    // typed diagram frames with auto-scale placeholders and no traces,
    // the populated page keeps its "expression:dataset" bindings.
    QStringList pageNames;
    const QStringList texts = altawrBuildDisplayTexts(project, &pageNames);
    checkEqInt(static_cast<long long>(texts.size()), 8,
               "the graphs regroup into 8 display pages");
    checkEqInt(static_cast<long long>(pageNames.size()), 8,
               "the page names travel with the texts");
    int emptyFramePages = 0;
    bool populatedPage = false;
    for(const QString& text : texts) {
      const bool hasFrame =
          text.contains(QLatin1String("<Rect")) ||
          text.contains(QLatin1String("<Smith"));
      const bool hasPlaceholder = text.contains(QLatin1String(" 1 0 0 0"));
      bool hasTrace = false;
      for(const QString& line : text.split(QLatin1Char('\n')))
        if(line.trimmed().startsWith(QLatin1String("<\""))) hasTrace = true;
      if(hasFrame && hasPlaceholder && !hasTrace) ++emptyFramePages;
      // The qucs dataset-binding spelling "<dataset>:<expression>" (the
      // DiagramDialog order Graph::loadDatFile resolves).
      if(hasTrace && text.contains(
                         QLatin1String("<\"Filt554Res6sqT_CL:VSWR1")) &&
         text.contains(QLatin1String("Filt554Res6sqT_CL_AWR_nominal:dB21")))
        populatedPage = true;
    }
    checkEqInt(static_cast<long long>(emptyFramePages), 7,
               "every empty graph renders a named empty plot frame (no "
               "crash surface, the plot frame and legend stay)");
    check(populatedPage,
          "the populated page keeps its named trace bindings");
  }

  // --- 6. the auto-fit policy of the imported pages -------------------------
  check(altawrImportAutoFitDefault(),
        "the imported pages default to the fit-to-window auto-fit");

  // --- 7. the canonical unit spelling of the AWR display literals (final
  //        acceptance 10-D2): a page property text taken from a DISPLAY entry
  //        of the canonical metadata must parse by the certified .sch reader
  //        on the next save.
  check(altawrCanonicalUnitSpelling(QStringLiteral("OH")) ==
             QStringLiteral("Ohm") &&
            altawrCanonicalUnitSpelling(QStringLiteral("MM")) ==
             QStringLiteral("mm") &&
            altawrCanonicalUnitSpelling(QStringLiteral("KHZ")) ==
             QStringLiteral("kHz") &&
            altawrCanonicalUnitSpelling(QStringLiteral(" OH ")) ==
             QStringLiteral("Ohm"),
        "the AWR display literals OH/MM/KHZ spell the canonical units");
  check(altawrCanonicalUnitSpelling(QStringLiteral("pF")) ==
             QStringLiteral("pF") &&
            altawrCanonicalUnitSpelling(QStringLiteral("MHz")) ==
             QStringLiteral("MHz") &&
            altawrCanonicalUnitSpelling(QStringLiteral("Ohm")) ==
             QStringLiteral("Ohm") &&
            altawrCanonicalUnitSpelling(QStringLiteral("none")) ==
             QStringLiteral("none") &&
            altawrCanonicalUnitSpelling(QString()).isEmpty(),
        "an already canonical, unitless or empty spelling comes back "
        "unchanged");

  std::printf("altawr_layout_test: %d checks, %d failures\n", checks,
              failures);
  return failures == 0 ? 0 : 1;
}

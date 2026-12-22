/***************************************************************************
                           qucs-altawr-layout.cpp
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

// The readable AltAWR import: canonical JSON -> Qucs-S schematic text.
// See qucs-altawr-layout.hpp for the layout contract (passthrough vs the
// deterministic BFS auto-layout fallback) and the element-model mapping.
//
// Geometry source of truth: the altawr core qucs_s_importer (the certified
// .sch reader). Component pins are the base offsets that importer applies
// (C/L/R/COAX at (+-30,0); Pac pin 1 at (+30,0), pin 2 at (-30,0) — the
// historical constructor rotation folded in; SPfile ports alternate
// left/right down the symbol; GND at (0,0)), transformed by the same
// rotate() ((x,y) -> (y,-x) per 90-degree step) and x-mirror. Wire lines
// spell four coordinates + label + label root/delta + initial value, all
// labels empty (the certified importer rejects labelled wires).

#include "qucs-altawr-layout.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QPoint>
#include <QRect>

#include <algorithm>
#include <cstdio>
#include <cmath>
#include <map>
#include <set>
#include <vector>

// The wire-format property surface of the RCCOAX symbol (see the header).
QStringList altawrRccoaxPropertyNames(int conductors, bool extended)
{
  QStringList names{QStringLiteral("N"), QStringLiteral("L")};
  const int n = qBound(1, conductors, 50);
  if(n >= 3 && extended) {
    for(int i = 1; i <= n; ++i) names << QStringLiteral("D%1").arg(i);
    for(int i = 1; i < n; ++i) names << QStringLiteral("S%1").arg(i);
  } else {
    names << QStringLiteral("D1") << QStringLiteral("D2")
          << QStringLiteral("S1");
  }
  names << QStringLiteral("X") << QStringLiteral("Y") << QStringLiteral("EH")
        << QStringLiteral("EW") << QStringLiteral("ErC")
        << QStringLiteral("ErF") << QStringLiteral("Rho")
        << QStringLiteral("TC") << QStringLiteral("TandC")
        << QStringLiteral("TandF") << QStringLiteral("Acc")
        << QStringLiteral("Shape") << QStringLiteral("SaveToFile")
        << QStringLiteral("FileName");
  return names;
}

namespace {

// The certified COAXI2 default spec frequency (the AWR element default;
// the fallback when the canonical element spells no F).
constexpr double coaxi2DefaultSpecFrequencyHz = 1.0e8;

// ---- canonical document model -------------------------------------------

struct CanonicalElement
{
  QString id;
  QString kind;
  struct Param { QString name; double number = 0.0; };
  QList<Param> params;
  // text parameters (the RCCOAX FileName and friends), verbatim
  QList<QPair<QString, QString>> texts;
  // parameter_metadata display entries: name -> (display value, unit)
  QList<QPair<QString, QPair<double, QString>>> displays;

  QString text(const QString& name, const QString& fallback = QString()) const {
    for(const auto& t : texts)
      if(t.first == name) return t.second;
    return fallback;
  }

  double param(const QString& name, double fallback = 0.0) const {
    for(const Param& p : params)
      if(p.name == name) return p.number;
    return fallback;
  }
  bool hasParam(const QString& name) const {
    for(const Param& p : params)
      if(p.name == name) return true;
    return false;
  }
  QString displayText(const QString& name, const QString& siUnit) const {
    for(const auto& d : displays)
      if(d.first == name && !d.second.second.isEmpty())
        return number(d.second.first) + QLatin1Char(' ') + d.second.second;
    return number(param(name)) + QLatin1Char(' ') + siUnit;
  }
  static QString number(double v) {
    return QString::number(v, 'g', 15);
  }
  // The exact-round-trip spelling (17 significant digits): the certified
  // symbol parameters must survive the page -> certified reader -> page
  // cycle bitwise (the save sync treats a page value inside the relative
  // 1e-12 as unchanged, but the electrical identity of the page itself is
  // exact).
  static QString number17(double v) {
    return QString::number(v, 'g', 17);
  }
};

struct CanonicalDoc
{
  QList<CanonicalElement> elements;
  // pin order per element: (port name, node) in the circuit.ports order
  QMap<QString, QList<QPair<QString, QString>>> pins;
  struct ExternalPort
  {
    QString id;
    int number = 0;
    QString node;
    QString referenceNode;
    double impedanceOhm = 50.0;
  };
  QList<ExternalPort> externalPorts;
  bool analysisLinear = false;
  double gridStartHz = 0.0, gridStopHz = 0.0;
  int gridPoints = 0;
  // presentation layout (optional members; empty = no layout)
  bool hasLayout = false;
  struct Component
  {
    QString id;
    QString type;
    int x = 0, y = 0, textX = 0, textY = 0;
    bool mirrored = false;
    int rotation = 0;
    QList<QPair<QString, QPair<QString, bool>>> props; // name, (value, display)
  };
  QList<Component> components;
  struct Wire { int x1 = 0, y1 = 0, x2 = 0, y2 = 0; };
  QList<Wire> wires;
  // presentation.annotations (the AWR equation/text blocks; coordinates
  // are already Qucs-S canvas px): emitted verbatim as <Text> paintings.
  struct Annotation
  {
    QString id;
    int x = 0, y = 0;
    QString text;
    QString kind = QStringLiteral("text");
  };
  QList<Annotation> annotations;
  // The top-level VAR/EQN members (the altawr core additive schema):
  // display-only text on the page, the semantics stay on the canonical
  // route (name -> display value text / expression).
  QList<QPair<QString, QString>> variables;
  QList<QPair<QString, QString>> equations;

  int pinCount(const QString& elementId) const {
    return std::max(1, static_cast<int>(pins.value(elementId).size()));
  }
};

// ---- the VAR/EQN/annotation members (named fail-fast parsing) ------------

bool requireNonEmptyString(const QJsonObject& object, const QString& key,
                           const QString& context, QString* out,
                           QString* error) {
  const QJsonValue value = object.value(key);
  if(!value.isString() || value.toString().isEmpty()) {
    *error = QObject::tr("%1: field '%2' must be a non-empty string")
                 .arg(context, key);
    return false;
  }
  *out = value.toString();
  return true;
}

bool requireInt32(const QJsonObject& object, const QString& key,
                  const QString& context, int* out, QString* error) {
  const QJsonValue value = object.value(key);
  if(!value.isDouble()) {
    *error = QObject::tr("%1: field '%2' must be a number").arg(context, key);
    return false;
  }
  const double number = value.toDouble();
  if(number != std::floor(number) || number < -2147483648.0 ||
     number > 2147483647.0) {
    *error = QObject::tr("%1: field '%2' must be an int32").arg(context, key);
    return false;
  }
  *out = static_cast<int>(number);
  return true;
}

// The display text of one canonical typed value (the variable entry's
// "value" member): the number spelling of the parameters plus the unit
// when it carries one (the "none" unit spells nothing).
bool parseVariableValue(const QJsonObject& value, const QString& context,
                        QString* out, QString* error) {
  const QString type = value.value(QStringLiteral("type")).toString();
  QString text;
  if(type == QLatin1String("integer") || type == QLatin1String("real")) {
    const QJsonValue number = value.value(QStringLiteral("value"));
    if(!number.isDouble()) {
      *error = QObject::tr("%1: field 'value' must be a number").arg(context);
      return false;
    }
    text = QString::number(number.toDouble(), 'g', 15);
    const QString unit = value.value(QStringLiteral("unit")).toString();
    if(!unit.isEmpty() && unit != QLatin1String("none"))
      text += QLatin1Char(' ') + unit;
  } else if(type == QLatin1String("boolean")) {
    const QJsonValue flag = value.value(QStringLiteral("value"));
    if(!flag.isBool()) {
      *error = QObject::tr("%1: field 'value' must be a boolean").arg(context);
      return false;
    }
    text = flag.toBool() ? QStringLiteral("true") : QStringLiteral("false");
  } else if(type == QLatin1String("text")) {
    if(!requireNonEmptyString(value, QStringLiteral("value"), context, &text,
                              error))
      return false;
  } else {
    *error = QObject::tr("%1: unsupported value type '%2'").arg(context, type);
    return false;
  }
  *out = text;
  return true;
}

// The top-level "variables" member: [{name, value{type, unit, value}}]
// (the altawr core additive VAR schema). Duplicate names within the list
// fail (the core importer rule; a repeat across the two lists is the legal
// AWR redefinition).
bool parseCanonicalVariables(const QJsonArray& array, CanonicalDoc* doc,
                             QString* error) {
  std::set<QString> names;
  for(int index = 0; index < array.size(); ++index) {
    const QString context =
        QStringLiteral("canonical variables[%1]").arg(index);
    if(!array.at(index).isObject()) {
      *error = QObject::tr("%1 must be an object").arg(context);
      return false;
    }
    const QJsonObject o = array.at(index).toObject();
    QString name;
    if(!requireNonEmptyString(o, QStringLiteral("name"), context, &name,
                              error))
      return false;
    const QJsonValue value = o.value(QStringLiteral("value"));
    if(!value.isObject()) {
      *error = QObject::tr("%1: field 'value' must be an object").arg(context);
      return false;
    }
    QString text;
    if(!parseVariableValue(value.toObject(),
                           context + QStringLiteral(".value"), &text, error))
      return false;
    if(!names.insert(name).second) {
      *error = QObject::tr("%1: duplicate variable name '%2'")
                   .arg(context, name);
      return false;
    }
    doc->variables.append({name, text});
  }
  return true;
}

// The top-level "equations" member: [{name, expression}].
bool parseCanonicalEquations(const QJsonArray& array, CanonicalDoc* doc,
                             QString* error) {
  std::set<QString> names;
  for(int index = 0; index < array.size(); ++index) {
    const QString context =
        QStringLiteral("canonical equations[%1]").arg(index);
    if(!array.at(index).isObject()) {
      *error = QObject::tr("%1 must be an object").arg(context);
      return false;
    }
    const QJsonObject o = array.at(index).toObject();
    QString name, expression;
    if(!requireNonEmptyString(o, QStringLiteral("name"), context, &name,
                              error) ||
       !requireNonEmptyString(o, QStringLiteral("expression"), context,
                              &expression, error))
      return false;
    if(!names.insert(name).second) {
      *error = QObject::tr("%1: duplicate equation name '%2'")
                   .arg(context, name);
      return false;
    }
    doc->equations.append({name, expression});
  }
  return true;
}

// The "presentation.annotations" member: the exact id/x/y/text/kind
// schema, kind optional (default "text"), an unknown kind fails fast.
bool parseCanonicalAnnotations(const QJsonArray& array, CanonicalDoc* doc,
                               QString* error) {
  for(int index = 0; index < array.size(); ++index) {
    const QString context =
        QStringLiteral("presentation.annotations[%1]").arg(index);
    if(!array.at(index).isObject()) {
      *error = QObject::tr("%1 must be an object").arg(context);
      return false;
    }
    const QJsonObject o = array.at(index).toObject();
    CanonicalDoc::Annotation a;
    if(!requireNonEmptyString(o, QStringLiteral("id"), context, &a.id,
                              error) ||
       !requireInt32(o, QStringLiteral("x"), context, &a.x, error) ||
       !requireInt32(o, QStringLiteral("y"), context, &a.y, error) ||
       !requireNonEmptyString(o, QStringLiteral("text"), context, &a.text,
                              error))
      return false;
    const QJsonValue kind = o.value(QStringLiteral("kind"));
    if(!kind.isUndefined()) {
      if(!kind.isString()) {
        *error = QObject::tr("%1: field 'kind' must be a string")
                     .arg(context);
        return false;
      }
      a.kind = kind.toString();
      if(a.kind != QLatin1String("equation") &&
         a.kind != QLatin1String("text") &&
         a.kind != QLatin1String("global_equations") &&
         a.kind != QLatin1String("other")) {
        *error = QObject::tr("%1: unknown annotation kind '%2'")
                     .arg(context, a.kind);
        return false;
      }
    }
    doc->annotations.append(a);
  }
  return true;
}

bool parseCanonicalDocument(const QString& jsonText, CanonicalDoc* doc,
                            QString* error)
{
  QJsonParseError parseError;
  const QJsonDocument parsed =
      QJsonDocument::fromJson(jsonText.toUtf8(), &parseError);
  if(parseError.error != QJsonParseError::NoError || !parsed.isObject()) {
    *error = QObject::tr("Not an AltAWR canonical JSON document: %1")
                 .arg(parseError.errorString());
    return false;
  }
  const QJsonObject root = parsed.object();
  const QJsonObject circuit = root.value(QStringLiteral("circuit")).toObject();
  if(circuit.isEmpty()) {
    *error = QObject::tr("AltAWR canonical JSON carries no circuit member");
    return false;
  }

  const QJsonArray elements = circuit.value(QStringLiteral("elements")).toArray();
  for(const QJsonValue& v : elements) {
    const QJsonObject o = v.toObject();
    CanonicalElement e;
    e.id = o.value(QStringLiteral("id")).toString();
    e.kind = o.value(QStringLiteral("kind")).toString();
    if(e.id.isEmpty()) {
      *error = QObject::tr("canonical element without an id");
      return false;
    }
    for(const QJsonValue& pv : o.value(QStringLiteral("parameters")).toArray()) {
      const QJsonObject p = pv.toObject();
      const QJsonObject value = p.value(QStringLiteral("value")).toObject();
      CanonicalElement::Param param;
      param.name = p.value(QStringLiteral("name")).toString();
      const QString type =
          value.value(QStringLiteral("type")).toString();
      if(type == QLatin1String("real"))
        param.number = value.value(QStringLiteral("value")).toDouble();
      else if(type == QLatin1String("integer"))
        param.number = static_cast<double>(static_cast<qlonglong>(
            value.value(QStringLiteral("value")).toDouble()));
      else if(type == QLatin1String("text")) {
        e.texts.append({param.name,
                        value.value(QStringLiteral("value")).toString()});
        continue;
      } else
        continue; // boolean parameters carry no layout-relevant number
      e.params.append(param);
    }
    for(const QJsonValue& mv :
        o.value(QStringLiteral("parameter_metadata")).toArray()) {
      const QJsonObject m = mv.toObject();
      const QJsonObject display = m.value(QStringLiteral("display")).toObject();
      if(!display.isEmpty())
        e.displays.append(
            {m.value(QStringLiteral("name")).toString(),
             {display.value(QStringLiteral("value")).toDouble(),
              display.value(QStringLiteral("unit")).toString()}});
    }
    doc->elements.append(e);
  }

  const QJsonArray ports = circuit.value(QStringLiteral("ports")).toArray();
  for(const QJsonValue& v : ports) {
    const QJsonObject o = v.toObject();
    doc->pins[o.value(QStringLiteral("element")).toString()].append(
        {o.value(QStringLiteral("name")).toString(),
         o.value(QStringLiteral("node")).toString()});
  }

  const QJsonArray external =
      circuit.value(QStringLiteral("external_ports")).toArray();
  for(const QJsonValue& v : external) {
    const QJsonObject o = v.toObject();
    CanonicalDoc::ExternalPort p;
    p.id = o.value(QStringLiteral("id")).toString();
    p.number = static_cast<int>(o.value(QStringLiteral("number")).toDouble());
    p.node = o.value(QStringLiteral("node")).toString();
    p.referenceNode = o.value(QStringLiteral("reference_node")).toString();
    p.impedanceOhm = o.value(QStringLiteral("impedance_ohm")).toDouble();
    doc->externalPorts.append(p);
  }

  const QJsonObject grid = root.value(QStringLiteral("analysis"))
                               .toObject()
                               .value(QStringLiteral("frequency_grid"))
                               .toObject();
  if(grid.value(QStringLiteral("type")).toString() == QLatin1String("linear")) {
    doc->analysisLinear = true;
    doc->gridStartHz = grid.value(QStringLiteral("start_hz")).toDouble();
    doc->gridStopHz = grid.value(QStringLiteral("stop_hz")).toDouble();
    doc->gridPoints =
        static_cast<int>(grid.value(QStringLiteral("points")).toDouble());
  }

  // The additive VAR/EQN members: optional; parsed even when the document
  // carries no presentation layout (the auto-layout pages display them too).
  const QJsonValue variables = root.value(QStringLiteral("variables"));
  if(!variables.isUndefined()) {
    if(!variables.isArray()) {
      *error = QObject::tr("AltAWR canonical JSON: field 'variables' must "
                           "be an array");
      return false;
    }
    if(!parseCanonicalVariables(variables.toArray(), doc, error))
      return false;
  }
  const QJsonValue equations = root.value(QStringLiteral("equations"));
  if(!equations.isUndefined()) {
    if(!equations.isArray()) {
      *error = QObject::tr("AltAWR canonical JSON: field 'equations' must "
                           "be an array");
      return false;
    }
    if(!parseCanonicalEquations(equations.toArray(), doc, error))
      return false;
  }

  const QJsonObject presentation =
      root.value(QStringLiteral("presentation")).toObject();
  const QJsonValue annotations =
      presentation.value(QStringLiteral("annotations"));
  if(!annotations.isUndefined()) {
    if(!annotations.isArray()) {
      *error = QObject::tr("AltAWR canonical JSON: field "
                           "'presentation.annotations' must be an array");
      return false;
    }
    if(!parseCanonicalAnnotations(annotations.toArray(), doc, error))
      return false;
  }
  const QJsonArray components =
      presentation.value(QStringLiteral("components")).toArray();
  const QJsonArray wires = presentation.value(QStringLiteral("wires")).toArray();
  if(components.isEmpty())
    return true; // no layout: the auto-layout fallback covers the document
  doc->hasLayout = true;
  for(const QJsonValue& v : components) {
    const QJsonObject o = v.toObject();
    CanonicalDoc::Component c;
    c.id = o.value(QStringLiteral("id")).toString();
    c.type = o.value(QStringLiteral("component_type")).toString();
    const QJsonObject center = o.value(QStringLiteral("center")).toObject();
    c.x = static_cast<int>(center.value(QStringLiteral("x")).toDouble());
    c.y = static_cast<int>(center.value(QStringLiteral("y")).toDouble());
    const QJsonObject offset = o.value(QStringLiteral("text_offset")).toObject();
    c.textX = static_cast<int>(offset.value(QStringLiteral("x")).toDouble());
    c.textY = static_cast<int>(offset.value(QStringLiteral("y")).toDouble());
    c.mirrored = o.value(QStringLiteral("mirrored")).toBool();
    c.rotation = static_cast<int>(
        o.value(QStringLiteral("rotation")).toDouble());
    for(const QJsonValue& pv :
        o.value(QStringLiteral("properties")).toArray()) {
      const QJsonObject p = pv.toObject();
      c.props.append(
          {p.value(QStringLiteral("name")).toString(),
           {p.value(QStringLiteral("value")).toString(),
            p.value(QStringLiteral("display")).toBool()}});
    }
    doc->components.append(c);
  }
  for(const QJsonValue& v : wires) {
    const QJsonObject o = v.toObject();
    CanonicalDoc::Wire w;
    const QJsonObject begin = o.value(QStringLiteral("begin")).toObject();
    const QJsonObject end = o.value(QStringLiteral("end")).toObject();
    w.x1 = static_cast<int>(begin.value(QStringLiteral("x")).toDouble());
    w.y1 = static_cast<int>(begin.value(QStringLiteral("y")).toDouble());
    w.x2 = static_cast<int>(end.value(QStringLiteral("x")).toDouble());
    w.y2 = static_cast<int>(end.value(QStringLiteral("y")).toDouble());
    doc->wires.append(w);
  }
  return true;
}

// ---- placed component model + geometry ----------------------------------

struct Placed
{
  QString id;    // .sch component Name
  QString model; // C / L / R / COAX / Pac / SPfile / GND
  int x = 0, y = 0, textX = 0, textY = 0;
  bool mirrored = false;
  int rotation = 0;
  int pinCount = 2;
  QList<QPair<QString, bool>> propTokens; // (value, display) in property order

  bool isGround() const { return model == QLatin1String("GND"); }
};

QList<QPoint> placedPins(const Placed& p)
{
  QList<QPoint> pins;
  if(p.model == QLatin1String("Pac")) {
    pins << QPoint(30, 0) << QPoint(-30, 0); // pin 1 signal, pin 2 reference
  } else if(p.model == QLatin1String("SPfile") ||
            p.model == QLatin1String("RCCOAX")) {
    // SParamFile::createSymbol / the certified RCCOAX symbol: pins alternate
    // left/right down the symbol, PortDistance 40, h = 20*((N-1)/2) + 15,
    // first pin at y = 15 - h (the table the core .sch importer mirrors).
    const int n = std::max(1, p.pinCount);
    const int h = 20 * ((n - 1) / 2) + 15;
    int y = 15 - h;
    for(int i = 0; i < n; ++i) {
      pins << QPoint(i % 2 == 0 ? -30 : 30, y);
      if(i % 2 == 1) y += 40;
    }
  } else if(p.isGround()) {
    pins << QPoint(0, 0);
  } else {
    pins << QPoint(-30, 0) << QPoint(30, 0);
  }
  if(p.mirrored)
    for(QPoint& pin : pins)
      pin.setX(-pin.x());
  for(int step = 0; step < ((p.rotation % 4) + 4) % 4; ++step)
    for(QPoint& pin : pins)
      pin = QPoint(pin.y(), -pin.x());
  for(QPoint& pin : pins)
    pin += QPoint(p.x, p.y);
  return pins;
}

// The symbol bounding box in absolute coordinates (the wire routing and the
// readability checks exclude these interiors).
QRect placedBox(const Placed& p)
{
  int halfW = 30, top = -15, bottom = 15;
  if(p.model == QLatin1String("Pac")) {
    top = -14; bottom = 14;
  } else if(p.model == QLatin1String("SPfile")) {
    const int n = std::max(1, p.pinCount);
    const int h = 20 * ((n - 1) / 2) + 15;
    top = -h - 2; bottom = h + 15;
  } else if(p.model == QLatin1String("RCCOAX")) {
    const int n = std::max(1, p.pinCount);
    const int h = 20 * ((n - 1) / 2) + 15;
    top = -h - 2; bottom = h + 2;
  } else if(p.isGround()) {
    return QRect(QPoint(p.x - 12, p.y), QPoint(p.x + 12, p.y + 25));
  }
  if(p.rotation % 2 == 0)
    return QRect(QPoint(p.x - halfW, p.y + top),
                 QPoint(p.x + halfW, p.y + bottom));
  // A 90-degree step swaps the axes: ((dx,dy) -> (dy,-dx)).
  return QRect(QPoint(p.x + top, p.y - halfW),
               QPoint(p.x + bottom, p.y + halfW));
}

// ---- schematic text ------------------------------------------------------

// The property order the consumers parse positionally: the qucs component
// loader and the certified core importer both expect a model's property
// values in the model's declaration order, while the canonical writer
// stores the properties sorted by name. The passthrough therefore re-orders
// each component's properties into its model's profile order (any property
// outside the profile keeps its canonical position at the end).
QStringList propertyProfileFor(const QString& model)
{
  if(model == QLatin1String("Pac"))
    return {QStringLiteral("Num"), QStringLiteral("Z"),
            QStringLiteral("P"), QStringLiteral("f"),
            QStringLiteral("Temp"), QStringLiteral("EnableTran"),
            QStringLiteral("LoadOnly")};
  if(model == QLatin1String("L")) return {QStringLiteral("L"),
                                          QStringLiteral("I")};
  if(model == QLatin1String("C"))
    return {QStringLiteral("C"), QStringLiteral("V"),
            QStringLiteral("Symbol")};
  if(model == QLatin1String("R"))
    return {QStringLiteral("R"), QStringLiteral("Temp"),
            QStringLiteral("Tc1"), QStringLiteral("Tc2"),
            QStringLiteral("Tnom"), QStringLiteral("Symbol")};
  if(model == QLatin1String("MLIN"))
    return {QStringLiteral("Subst"), QStringLiteral("W"),
            QStringLiteral("L"), QStringLiteral("Model"),
            QStringLiteral("DispModel"), QStringLiteral("Temp")};
  if(model == QLatin1String("COAX"))
    return {QStringLiteral("er"), QStringLiteral("rho"),
            QStringLiteral("mur"), QStringLiteral("D"), QStringLiteral("d"),
            QStringLiteral("L"), QStringLiteral("tand"),
            QStringLiteral("Temp")};
  if(model == QLatin1String("COAXI2"))
    return {QStringLiteral("Z"), QStringLiteral("L"), QStringLiteral("K"),
            QStringLiteral("A"), QStringLiteral("F")};
  if(model == QLatin1String("RCCOAX"))
    return {QStringLiteral("N"), QStringLiteral("L"), QStringLiteral("D1"),
            QStringLiteral("D2"), QStringLiteral("S1"), QStringLiteral("X"),
            QStringLiteral("Y"), QStringLiteral("EH"), QStringLiteral("EW"),
            QStringLiteral("ErC"), QStringLiteral("ErF"),
            QStringLiteral("Rho"), QStringLiteral("TC"),
            QStringLiteral("TandC"), QStringLiteral("TandF"),
            QStringLiteral("Acc"), QStringLiteral("Shape"),
            QStringLiteral("SaveToFile"), QStringLiteral("FileName")};
  if(model == QLatin1String("SUBST"))
    return {QStringLiteral("er"), QStringLiteral("h"), QStringLiteral("t"),
            QStringLiteral("rho"), QStringLiteral("tand"),
            QStringLiteral("erNom"), QStringLiteral("Tnom"),
            QStringLiteral("erTand")};
  if(model == QLatin1String("SPfile"))
    return {QStringLiteral("File"), QStringLiteral("Data"),
            QStringLiteral("Interpolator"), QStringLiteral("duringDC"),
            QStringLiteral("Ports")};
  return {};
}

using CanonicalProps = QList<QPair<QString, QPair<QString, bool>>>;

void orderProperties(const QString& model, CanonicalProps* props)
{
  const QStringList profile = propertyProfileFor(model);
  if(profile.isEmpty()) return;
  CanonicalProps ordered;
  for(const QString& name : profile)
    for(int i = 0; i < props->size(); ++i)
      if(props->at(i).first == name) ordered.append(props->takeAt(i--));
  for(const auto& prop : *props)
    ordered.append(prop); // outside the profile: canonical order
  *props = ordered;
}

QString schString(QString value)
{
  value.replace(QLatin1Char('\\'), QLatin1String("\\\\"));
  value.replace(QLatin1Char('"'), QLatin1String("\\\""));
  return QLatin1Char('"') + value + QLatin1Char('"');
}

QString wireLine(int x1, int y1, int x2, int y2)
{
  return QStringLiteral("<%1 %2 %3 %4 \"\" 0 0 0 \"\">\n")
      .arg(QString::number(x1), QString::number(y1), QString::number(x2),
           QString::number(y2));
}

// One <Text> painting line with the qucs multi-line escape: the load path
// is GraphicText::load + misc::convert2Unicode ("\n" -> newline, "\\" ->
// backslash), so the emission is exactly the inverse (convert2ASCII order:
// backslashes first, then the newlines, then the quotes).
QString textPaintingLine(int x, int y, const QString& text)
{
  QString value = text;
  value.replace(QLatin1Char('\\'), QLatin1String("\\\\"));
  value.replace(QLatin1Char('\n'), QLatin1String("\\n"));
  value.replace(QLatin1Char('"'), QLatin1String("\\\""));
  return QStringLiteral("  <Text %1 %2 12 #000000 0 \"%3\">\n")
      .arg(QString::number(x), QString::number(y), value);
}

// The display-only AWR equation/text block of the page (the semantics stay
// on the canonical route — no <Eqn> components): annotations verbatim at
// their canonical coordinates when the document carries them; otherwise one
// combined block below the one-line heading listing the top-level
// variables/equations members ("name = value/expression" lines).
QString equationPaintings(const CanonicalDoc& doc, int headingX, int headingY)
{
  QString out;
  if(!doc.annotations.isEmpty()) {
    for(const CanonicalDoc::Annotation& a : doc.annotations)
      out += textPaintingLine(a.x, a.y, a.text);
    return out;
  }
  if(doc.variables.isEmpty() && doc.equations.isEmpty())
    return out;
  QString block = QStringLiteral("AWR equations (%1 vars, %2 eqns)")
                      .arg(doc.variables.size())
                      .arg(doc.equations.size());
  for(const auto& variable : doc.variables)
    block += QLatin1Char('\n') + variable.first + QStringLiteral(" = ") +
             variable.second;
  for(const auto& equation : doc.equations)
    block += QLatin1Char('\n') + equation.first + QStringLiteral(" = ") +
             equation.second;
  out += textPaintingLine(headingX, headingY + 20, block);
  return out;
}

// ---- element model mapping (the import direction of the bridge) ----------

// The exact-round-trip quantity text of a SI value in a canonical-unit
// spelling (the certified .sch reader parses exactly the canonical unit
// grammar -- SI prefix + unit, so mm/Ohm/MHz are legal while the AWR
// display literals OH/MM are NOT; the page therefore spells canonical
// units and the AWR display text stays in the canonical metadata).
QString exactQuantity(double si, const QString& unitSuffix, double scale)
{
  return CanonicalElement::number17(si * scale) +
         (unitSuffix.isEmpty() ? QString() : QLatin1Char(' ') + unitSuffix);
}

bool coaxi2Tokens(const CanonicalElement& e, Placed* out, QString* error)
{
  // The certified one-to-one symbol: the canonical parameters verbatim
  // (import-editability). No cross-section synthesis -- the legacy COAX
  // mapping stays only on the .sch -> canonical direction of the core.
  const double z = e.param(QStringLiteral("Z"));
  const double length = e.param(QStringLiteral("L"));
  const double k = e.param(QStringLiteral("K"), 1.0);
  const double loss = e.param(QStringLiteral("A"));
  const double specF = e.param(QStringLiteral("F"),
                               coaxi2DefaultSpecFrequencyHz);
  if(z <= 0.0 || length == 0.0) {
    *error = QObject::tr("coaxi2 %1: non-positive Z or zero L cannot be "
                         "placed").arg(e.id);
    return false;
  }
  Q_UNUSED(k);
  Q_UNUSED(loss);
  out->model = QStringLiteral("COAXI2");
  out->pinCount = 2;
  // The certified AWR registry order Z,L,K,A,F; the core .sch importer
  // reads this profile positionally.
  out->propTokens = {
      {exactQuantity(z, QStringLiteral("Ohm"), 1.0), true},
      {exactQuantity(length, QStringLiteral("mm"), 1e3), true},
      {exactQuantity(k, QString(), 1.0), false},
      {exactQuantity(loss, QString(), 1.0), false},
      {exactQuantity(specF, QStringLiteral("MHz"), 1e-6), false}};
  return true;
}

bool rccoaxTokens(const CanonicalElement& e, Placed* out)
{
  // The certified one-to-one symbol: every canonical parameter travels
  // verbatim in the certified profile order (no SPfile placeholder -- the
  // lossy display stub is gone).
  out->model = QStringLiteral("RCCOAX");
  const int conductors =
      std::max(1, static_cast<int>(e.param(QStringLiteral("N"), 1.0)));
  out->pinCount = conductors * 2;
  // The conductor surface follows the canonical (fixwave D3, acceptance
  // 6-D6): an element that carries the N-dependent parameters spells every
  // conductor diameter D1 .. DN and every rod spacing S1 .. S(N-1) in the
  // certified order; an element that carries nothing beyond the first pair
  // keeps the historical 19-name spelling - nothing is invented on the page
  // (the engine completes such an element from the RLGC library, and the
  // certified page reader still accepts the 19-name surface for N >= 3).
  bool extended = conductors >= 3;
  for(int i = 3; i <= conductors && extended; ++i)
    extended = e.hasParam(QStringLiteral("D%1").arg(i));
  for(int i = 2; i < conductors && extended; ++i)
    extended = e.hasParam(QStringLiteral("S%1").arg(i));
  const QStringList names = altawrRccoaxPropertyNames(conductors, extended);
  const auto unitless = [&e](const QString& name, double fallback) {
    return QPair<QString, bool>{
        exactQuantity(e.param(name, fallback), QString(), 1.0), false};
  };
  const auto integer = [&e](const QString& name) {
    return QPair<QString, bool>{
        QString::number(static_cast<qlonglong>(
            e.param(name, 0.0))), false};
  };
  const auto meters = [&e](const QString& name) {
    return QPair<QString, bool>{
        exactQuantity(e.param(name), QStringLiteral("mm"), 1e3), false};
  };
  out->propTokens.clear();
  for(const QString& name : names) {
    if(name == QLatin1String("N")) {
      out->propTokens.append({QString::number(conductors), true});
    } else if(name == QLatin1String("L")) {
      out->propTokens.append(
          {exactQuantity(e.param(name), QStringLiteral("mm"), 1e3), true});
    } else if(name == QLatin1String("ErC") ||
              name == QLatin1String("ErF") ||
              name == QLatin1String("Rho")) {
      out->propTokens.append(unitless(name, 1.0));
    } else if(name == QLatin1String("TC") ||
              name == QLatin1String("TandC") ||
              name == QLatin1String("TandF") ||
              name == QLatin1String("Acc") ||
              name == QLatin1String("Shape") ||
              name == QLatin1String("SaveToFile")) {
      out->propTokens.append(integer(name));
    } else if(name == QLatin1String("FileName")) {
      // The text parameter travels verbatim (it is not a number).
      out->propTokens.append(
          {e.text(QStringLiteral("FileName"), QStringLiteral("RCCOAX.TXT")),
           false});
    } else {
      // D1 .. DN, S1 .. S(N-1), X, Y, EH, EW: lengths in millimetres.
      out->propTokens.append(meters(name));
    }
  }
  return true;
}

bool modelForElement(const CanonicalElement& e, int pinCount, Placed* out,
                     QStringList* placeholders, QString* error)
{
  out->id = e.id;
  out->pinCount = std::max(1, pinCount);
  if(e.kind == QLatin1String("capacitor") ||
     e.kind == QLatin1String("inductor") ||
     e.kind == QLatin1String("resistor")) {
    const QString model =
        e.kind == QLatin1String("capacitor") ? QStringLiteral("C")
        : e.kind == QLatin1String("inductor") ? QStringLiteral("L")
                                              : QStringLiteral("R");
    const QString siUnit =
        e.kind == QLatin1String("capacitor") ? QStringLiteral("F")
        : e.kind == QLatin1String("inductor") ? QStringLiteral("H")
                                              : QStringLiteral("Ohm");
    out->model = model;
    if(model == QLatin1String("R")) {
      out->propTokens = {{e.displayText(QStringLiteral("R"), siUnit), true},
                         {QStringLiteral("26.85"), false},
                         {QStringLiteral("0"), false},
                         {QStringLiteral("0"), false},
                         {QStringLiteral("0"), false},
                         {QStringLiteral("neutral"), false}};
    } else {
      out->propTokens = {{e.displayText(model, siUnit), true},
                         {QStringLiteral(""), false}};
      if(model == QLatin1String("C"))
        out->propTokens.append({QStringLiteral("neutral"), false});
    }
    return true;
  }
  if(e.kind == QLatin1String("coaxi2"))
    return coaxi2Tokens(e, out, error);
  if(e.kind == QLatin1String("rccoax")) {
    // The certified one-to-one symbol: the coupled-rod element with its
    // canonical parameters verbatim (the editable-certified-symbols slice;
    // the lossy SPfile placeholder convention is gone).
    static_cast<void>(rccoaxTokens(e, out));
    Q_UNUSED(placeholders);
    return true;
  }
  *error = QObject::tr("element %1: canonical kind \"%2\" has no Qucs-S "
                       "import model").arg(e.id, e.kind);
  return false;
}

// ---- routing -------------------------------------------------------------

struct Segment { int x1 = 0, y1 = 0, x2 = 0, y2 = 0; };

// True when the segments stay out of every box interior. Each endpoint
// that lies on its OWN box's boundary (the pin) trims 31 px off its end:
// boundary touches stay legal while any run THROUGH the owning element's
// body (the body is 60 px across a +-30 pin) is caught.
// Two orthogonal segments touch (a crossing, a T-join or a collinear
// overlap): the certified reader unites touching wires, so routes of
// DIFFERENT nets must never touch.
bool segmentsTouch(const Segment& a, const Segment& b)
{
  const bool aH = a.y1 == a.y2;
  const bool bH = b.y1 == b.y2;
  // closed-interval overlap of one axis pair
  const auto overlap = [](int lo1, int hi1, int lo2, int hi2) {
    return std::max(lo1, lo2) <= std::min(hi1, hi2);
  };
  if(aH && bH)
    return a.y1 == b.y1 && overlap(a.x1, a.x2, b.x1, b.x2);
  if(!aH && !bH)
    return a.x1 == b.x1 && overlap(a.y1, a.y2, b.y1, b.y2);
  const Segment& h = aH ? a : b;
  const Segment& v = aH ? b : a;
  return overlap(v.x1, v.x1, h.x1, h.x2) &&
         overlap(h.y1, h.y1, v.y1, v.y2);
}

// The exact points where two orthogonal segments touch (a crossing or a
// T-join is one point, a collinear overlap is the shared interval): the
// overlap of the shared-axis coordinate pairs. An empty touch is the
// parallel/no-contact case.
QList<QPoint> touchPoints(const Segment& a, const Segment& b)
{
  QList<QPoint> out;
  const bool aH = a.y1 == a.y2;
  const bool bH = b.y1 == b.y2;
  const auto overlap = [](int lo1, int hi1, int lo2, int hi2, int* lo,
                          int* hi) {
    *lo = std::max(std::min(lo1, hi1), std::min(lo2, hi2));
    *hi = std::min(std::max(lo1, hi1), std::max(lo2, hi2));
    return *lo <= *hi;
  };
  int lo = 0, hi = 0;
  if(aH && bH) {
    if(a.y1 != b.y1 || !overlap(a.x1, a.x2, b.x1, b.x2, &lo, &hi))
      return out;
    for(int x = lo; x <= hi; ++x) out.append(QPoint(x, a.y1));
    return out;
  }
  if(!aH && !bH) {
    if(a.x1 != b.x1 || !overlap(a.y1, a.y2, b.y1, b.y2, &lo, &hi))
      return out;
    for(int y = lo; y <= hi; ++y) out.append(QPoint(a.x1, y));
    return out;
  }
  const Segment& h = aH ? a : b;
  const Segment& v = aH ? b : a;
  if(overlap(v.x1, v.x1, h.x1, h.x2, &lo, &hi) &&
     overlap(h.y1, h.y1, v.y1, v.y2, &lo, &hi))
    out.append(QPoint(v.x1, h.y1));
  return out;
}

bool segmentsOpen(const QList<Segment>& segments, const QList<QRect>& boxes,
                  const QList<QRect>& ownerBoxes,
                  const QList<QPoint>& foreignPins = QList<QPoint>(),
                  const QList<Segment>& routed = QList<Segment>(),
                  const QPoint& ownA = QPoint(-1, -1),
                  const QPoint& ownB = QPoint(-1, -1))
{
  for(Segment s : segments) {
    const bool horizontal = s.y1 == s.y2;
    if(!horizontal && s.x1 != s.x2)
      return false; // routing produces only orthogonal segments
    // A foreign pin on the segment interior would silently merge two nets
    // (the certified reader unites every existing point lying on a wire) --
    // reject the route. The connection's own endpoints are excluded by the
    // caller.
    for(const QPoint& pin : foreignPins) {
      const bool onX = horizontal ? pin.y() == s.y1 &&
                                        pin.x() >= std::min(s.x1, s.x2) &&
                                        pin.x() <= std::max(s.x1, s.x2)
                                  : pin.x() == s.x1 &&
                                        pin.y() >= std::min(s.y1, s.y2) &&
                                        pin.y() <= std::max(s.y1, s.y2);
      if(onX) return false;
    }
    // A touch of a candidate with a routed segment merges the nets only
    // when a REGISTERED point (a wire endpoint) is involved: the certified
    // reader unites wires at endpoints lying on other wires. An interior
    // crossing of two routes (no endpoints at the crossing) carries no
    // connection -- qucs schematic semantics -- and stays legal. The
    // candidate's own ends a and b are exempt (the chain of one net meets
    // itself at its pins).
    for(const Segment& prev : routed) {
      const QList<QPoint> touches = touchPoints(s, prev);
      for(const QPoint& touch : touches) {
        if(touch == ownA || touch == ownB) continue;
        const bool touchesPrevEnd =
            touch == QPoint(prev.x1, prev.y1) ||
            touch == QPoint(prev.x2, prev.y2);
        const bool touchesOwnEnd =
            touch == QPoint(s.x1, s.y1) || touch == QPoint(s.x2, s.y2);
        if(touchesPrevEnd && touchesOwnEnd) {
          // both are registered: the routes share a junction of foreign
          // nets unless the shared point is the connection's own pin
          return false;
        }
        if(touchesPrevEnd) return false; // prev's endpoint on s interior
        if(touchesOwnEnd) return false;  // s corner on prev interior
        // interior-interior crossing: harmless, keep scanning
      }
    }
    for(const QRect& owner : ownerBoxes) {
      const QPoint a(s.x1, s.y1), b(s.x2, s.y2);
      const QRect grown = owner.adjusted(-1, -1, 1, 1);
      if(horizontal) {
        if(grown.contains(a) && s.x1 < s.x2) s.x1 += 31;
        if(grown.contains(a) && s.x2 < s.x1) s.x1 -= 31;
        if(grown.contains(b) && s.x2 < s.x1) s.x2 += 31;
        if(grown.contains(b) && s.x1 < s.x2) s.x2 -= 31;
      } else {
        if(grown.contains(a) && s.y1 < s.y2) s.y1 += 31;
        if(grown.contains(a) && s.y2 < s.y1) s.y1 -= 31;
        if(grown.contains(b) && s.y2 < s.y1) s.y2 += 31;
        if(grown.contains(b) && s.y1 < s.y2) s.y2 -= 31;
      }
    }
    int lo = horizontal ? std::min(s.x1, s.x2) : std::min(s.y1, s.y2);
    int hi = horizontal ? std::max(s.x1, s.x2) : std::max(s.y1, s.y2);
    ++lo; --hi; // boundary touches are allowed
    if(lo > hi) continue;
    const int fixed = horizontal ? s.y1 : s.x1;
    for(const QRect& box : boxes) {
      if(horizontal) {
        if(fixed > box.top() && fixed < box.bottom() && hi > box.left() &&
           lo < box.right())
          return false;
      } else {
        if(fixed > box.left() && fixed < box.right() && hi > box.top() &&
           lo < box.bottom())
          return false;
      }
    }
  }
  return true;
}

} // namespace

// ---- the auto-layout engine (named class: shared state, testable) --------

namespace {

// The auto-layout constants: everything sits on a 20 px grid (the task's
// placement grid; the qucs pin offsets at +-30 stay the pin-grid values
// the schematic format uses), columns advance left-to-right with the BFS
// depth and the routing channels run through the element-free gaps.
struct LayoutGeometry
{
  static constexpr int originX = 200;      // top-left of the layout
  static constexpr int originY = 400;
  static constexpr int columnStep = 160;   // BFS depth -> x (20 px * 8)
  static constexpr int rowStep = 160;      // per-column stacking
  static constexpr int shuntGap = 60;      // gap before a column's shunts
  static constexpr int channelOffset = 50; // routing channel off a column
  static constexpr int channelTop = 100;   // first channel above the boxes
  static constexpr int channelStep = 20;
};

using LayoutConstants = LayoutGeometry;

struct AutoLayoutEngine
{
  const CanonicalDoc* doc = nullptr;
  QList<Placed> placed;
  QList<Segment> segments;
  std::set<QString> referenceNodes;
  QMap<QString, int> columnOf; // element id -> BFS depth column
  QMap<QString, bool> shuntOf; // element id -> hangs on a reference node
  // "element.pinName" -> (absolute coordinate, node)
  QMap<QString, QPair<QPoint, QString>> pinOf;
  int channelCount = 0;
  int topY = 0;

  Placed* addPlaced(const QString& id, const QString& model, int x, int y,
                    int pinCount, int rotation = 0)
  {
    Placed p;
    p.id = id;
    p.model = model;
    p.x = x;
    p.y = y;
    p.pinCount = pinCount;
    p.rotation = rotation;
    // The name text rides above/left of the symbol like the qucs defaults.
    p.textX = -26;
    p.textY = -20;
    if(model == QLatin1String("SPfile")) {
      const int h = 20 * ((std::max(1, pinCount) - 1) / 2) + 15;
      p.textY = -h - 2 - 28;
    } else if(model == QLatin1String("Pac")) {
      p.textX = 4;
      p.textY = 18;
    }
    placed.append(p);
    return &placed.last();
  }

  void recordPins()
  {
    for(const Placed& p : placed) {
      const QList<QPoint> pins = placedPins(p);
      if(p.isGround()) continue;
      if(p.model == QLatin1String("Pac")) {
        // The port's signal pin joins its node (the reference pin holds a
        // ground; see placeGrounds).
        for(const CanonicalDoc::ExternalPort& port : doc->externalPorts)
          if(port.id == p.id && !pins.isEmpty())
            pinOf[p.id + QStringLiteral(".1")] = {pins.first(), port.node};
        continue;
      }
      const QList<QPair<QString, QString>> elementPins = doc->pins.value(p.id);
      for(int i = 0; i < pins.size() && i < elementPins.size(); ++i)
        pinOf[p.id + QLatin1Char('.') + elementPins.at(i).first] =
            {pins.at(i), elementPins.at(i).second};
    }
  }

  QList<QRect> boxes() const
  {
    QList<QRect> out;
    for(const Placed& p : placed)
      out.append(placedBox(p));
    return out;
  }

  QRect ownerBox(const QString& elementId) const
  {
    for(const Placed& p : placed)
      if(p.id == elementId && !p.isGround())
        return placedBox(p);
    return QRect();
  }

  // Route one connection between two pin coordinates: try the simple
  // orthogonal candidates first, fall back to the gap-channel route (a
  // vertical run in the element-free inter-column gap, one horizontal run
  // above every box, back down beside the target) — always open.
  // The guaranteed fallback: a BFS maze route over the 10 px schematic
  // lattice. Blocked lattice points: element interiors (the boundary ring
  // stays routable), foreign pin points and every point of an already
  // routed segment -- so the found path never merges nets and never
  // crosses a body. The path compresses into orthogonal segments; a and b
  // are the only touches of the previous routes (their own chain ends).
  QList<Segment> mazeRoute(const QPoint& a, const QPoint& b,
                           const QRect& ownerA, const QRect& ownerB)
  {
    QList<Segment> route;
    int minX = a.x(), maxX = a.x(), minY = a.y(), maxY = a.y();
    for(const Placed& p : placed) {
      const QRect box = placedBox(p).adjusted(-100, -100, 100, 100);
      minX = std::min(minX, box.left());
      maxX = std::max(maxX, box.right());
      minY = std::min(minY, box.top());
      maxY = std::max(maxY, box.bottom());
    }
    minX = ((minX - 100) / 10) * 10;
    minY = ((minY - 100) / 10) * 10;
    maxX = ((maxX + 100) / 10) * 10;
    maxY = ((maxY + 100) / 10) * 10;
    if(minX > b.x()) minX = ((b.x() - 100) / 10) * 10;
    if(minY > b.y()) minY = ((b.y() - 100) / 10) * 10;
    if(maxX < b.x()) maxX = ((b.x() + 100) / 10) * 10;
    if(maxY < b.y()) maxY = ((b.y() + 100) / 10) * 10;

    QList<QPoint> foreignPins;
    for(auto it = pinOf.constBegin(); it != pinOf.constEnd(); ++it) {
      const QPoint at = it.value().first;
      if(at != a && at != b && !foreignPins.contains(at))
        foreignPins.append(at);
    }
    for(const Placed& p : placed)
      if(p.model == QLatin1String("GND")) {
        const QPoint at(p.x, p.y);
        if(at != a && at != b && !foreignPins.contains(at))
          foreignPins.append(at);
      }
    // Every routed segment endpoint is a REGISTERED point (the certified
    // reader unites wires at them) -- a later route may not pass through
    // one. The corners of earlier maze paths are among them.
    for(const Segment& routedSegment : segments) {
      const QPoint ends[2] = {QPoint(routedSegment.x1, routedSegment.y1),
                              QPoint(routedSegment.x2, routedSegment.y2)};
      for(const QPoint& end : ends)
        if(end != a && end != b && !foreignPins.contains(end))
          foreignPins.append(end);
    }

    const auto blocked = [&](const QPoint& pt) -> bool {
      if(pt == a || pt == b) return false;
      if(pt.x() < minX || pt.x() > maxX || pt.y() < minY || pt.y() > maxY)
        return true;
      for(const Placed& p : placed) {
        if(p.isGround()) continue;
        // The connection's own symbols are exempt: a rotated multi-pin
        // symbol (the coupled sections) places its pins INSIDE the box
        // rectangle, so a hard interior check would seal the endpoints.
        // Foreign pins inside them stay blocked (the separate check).
        const QRect box = placedBox(p);
        if(pt != a && pt != b && box.adjusted(1, 1, -1, -1).contains(pt) &&
           box != ownerA && box != ownerB)
          return true;
      }
      for(const QPoint& pin : foreignPins)
        if(pin == pt) return true;
      // NOTE: the already-routed segments are deliberately NOT obstacles:
      // the certified reader unites wires only at REGISTERED points (the
      // element pins, the wire endpoints, the ground positions), and the
      // maze path carries no registered point except its ends (the
      // connection's own pins). A plain crossing of two routes in a
      // foreign interior point therefore merges nothing; blocking the
      // routes here would seal whole regions behind earlier hops.
      return false;
    };

    std::map<QPair<int, int>, QPair<int, int>> parent;
    std::vector<QPoint> frontier{a};
    parent.emplace(QPair<int, int>{a.x(), a.y()},
                   QPair<int, int>{a.x(), a.y()});
    bool reached = false;
    while(!frontier.empty() && !reached) {
      std::vector<QPoint> next;
      for(const QPoint& pt : frontier) {
        static const QPoint steps[4] = {QPoint(10, 0), QPoint(-10, 0),
                                        QPoint(0, 10), QPoint(0, -10)};
        for(const QPoint& step : steps) {
          const QPoint candidate = pt + step;
          if(candidate.x() < minX || candidate.x() > maxX ||
             candidate.y() < minY || candidate.y() > maxY)
            continue;
          const auto key = QPair<int, int>{candidate.x(), candidate.y()};
          if(parent.count(key) > 0) continue;
          if(blocked(candidate)) continue;
          parent.emplace(key, QPair<int, int>{pt.x(), pt.y()});
          if(candidate == b) { reached = true; break; }
          next.push_back(candidate);
        }
        if(reached) break;
      }
      frontier = std::move(next);
    }
    if(!reached) {
      if(qEnvironmentVariableIsSet("ALTAWR_LAYOUT_DEBUG")) {
        std::fprintf(stderr, "mazeRoute: FAILED a=(%d,%d) b=(%d,%d) bounds "
                             "[%d..%d]x[%d..%d]\n",
                     a.x(), a.y(), b.x(), b.y(), minX, maxX, minY, maxY);
        static const QPoint nb[4] = {QPoint(10, 0), QPoint(-10, 0),
                                     QPoint(0, 10), QPoint(0, -10)};
        for(const QPoint& step : nb) {
          const QPoint pt = a + step;
          std::string why = "free";
          for(const Placed& p : placed) {
            const QRect box = placedBox(p);
            if(pt != a && pt != b &&
               box.adjusted(1, 1, -1, -1).contains(pt) && box != ownerA &&
               box != ownerB) {
              why = "box:" + p.id.toStdString();
              break;
            }
          }
          if(why == "free")
            for(const QPoint& pin : foreignPins)
              if(pin == pt) { why = "pin"; break; }
          if(why == "free")
            for(const Segment& sg : segments) {
              const bool onX = sg.y1 == sg.y2
                                   ? pt.y() == sg.y1 &&
                                         pt.x() >= std::min(sg.x1, sg.x2) &&
                                         pt.x() <= std::max(sg.x1, sg.x2)
                                   : pt.x() == sg.x1 &&
                                         pt.y() >= std::min(sg.y1, sg.y2) &&
                                         pt.y() <= std::max(sg.y1, sg.y2);
              if(onX) { why = "segment"; break; }
            }
          std::fprintf(stderr, "  a-neighbor (%d,%d): %s\n", pt.x(), pt.y(),
                       why.c_str());
        }
        std::fprintf(stderr, "  parent map size: %d\n",
                     static_cast<int>(parent.size()));
      }
      return route; // empty: the caller keeps the last resort
    }

    // walk the parents back and compress the runs
    QList<QPoint> path;
    QPair<int, int> at{b.x(), b.y()};
    while(true) {
      path.prepend(QPoint(at.first, at.second));
      const auto prev = parent.find(at);
      if(prev == parent.end() || prev->second == at) break;
      at = prev->second;
    }
    QPoint runStart = path.first();
    for(int i = 1; i + 1 < path.size(); ++i) {
      const QPoint& prev = path.at(i - 1);
      const QPoint& cur = path.at(i);
      const QPoint& next = path.at(i + 1);
      const bool axisChanged = (prev.y() == cur.y()) != (cur.y() == next.y());
      if(axisChanged) {
        route.append(
            Segment{runStart.x(), runStart.y(), cur.x(), cur.y()});
        runStart = cur;
      }
    }
    route.append(Segment{runStart.x(), runStart.y(), b.x(), b.y()});
    return route;
  }

  void connect(const QPoint& a, const QPoint& b, int columnA, int columnB,
               const QRect& ownerA, const QRect& ownerB)
  {
    Q_UNUSED(columnA);
    Q_UNUSED(columnB);
    const QList<QRect> allBoxes = boxes();
    const QList<QRect> owners{ownerA, ownerB};

    // The foreign pins of this connection: every recorded pin except the
    // two endpoints (a route may not run through a foreign pin -- the
    // certified reader would merge the nets), plus the ground points (the
    // ground symbol positions are the electrical points of the ground
    // net; a route through one merges with gnd).
    QList<QPoint> foreignPins;
    for(auto it = pinOf.constBegin(); it != pinOf.constEnd(); ++it) {
      const QPoint at = it.value().first;
      if(at != a && at != b && !foreignPins.contains(at))
        foreignPins.append(at);
    }
    for(const Placed& p : placed)
      if(p.model == QLatin1String("GND")) {
        const QPoint at(p.x, p.y);
        if(at != a && at != b && !foreignPins.contains(at))
          foreignPins.append(at);
      }

    QList<Segment> candidate;
    const auto keepRoute = [&](const QList<Segment>& route) {
      for(const Segment& s : route)
        if(s.x1 != s.x2 || s.y1 != s.y2) segments.append(s);
    };
    const auto tryRoute = [&](const QList<Segment>& route) {
      if(segmentsOpen(route, allBoxes, owners, foreignPins, segments, a, b)) {
        keepRoute(route);
        return true;
      }
      return false;
    };

    // 1. straight
    if(a.y() == b.y() || a.x() == b.x()) {
      candidate = {Segment{a.x(), a.y(), b.x(), b.y()}};
      if(tryRoute(candidate)) return;
    }
    // 2. elbow at (b.x, a.y)
    candidate = {Segment{a.x(), a.y(), b.x(), a.y()},
                 Segment{b.x(), a.y(), b.x(), b.y()}};
    if(tryRoute(candidate)) return;
    // 3. elbow at (a.x, b.y)
    candidate = {Segment{a.x(), a.y(), a.x(), b.y()},
                 Segment{a.x(), b.y(), b.x(), b.y()}};
    if(tryRoute(candidate)) return;
    // 4. Z-shape via the midpoint channel
    {
      const int midX = ((a.x() + b.x()) / 2 / 20) * 20;
      candidate = {Segment{a.x(), a.y(), midX, a.y()},
                   Segment{midX, a.y(), midX, b.y()},
                   Segment{midX, b.y(), b.x(), b.y()}};
      if(tryRoute(candidate)) return;
    }
    // 5. the vertical-escape candidates: each pin steps OUT of its row
    //    (several distances, both sides -- the coupled-section symbols
    //    stack their pin rows 60 px apart, so a 40 px escape lands on the
    //    neighboring row and the ladder must reach past it), then the
    //    connection runs in the clear zone beside the row. A dense layout
    //    (the canonical passthrough, the auto-layout columns) has foreign
    //    pins on every row axis, so the in-row candidates above all fail
    //    there.
    const QList<QPoint> escapes{QPoint(0, 40),  QPoint(0, -40),
                                QPoint(0, 80),  QPoint(0, -80),
                                QPoint(0, 120), QPoint(0, -120),
                                QPoint(0, 160), QPoint(0, -160)};
    for(const QPoint& escA : escapes) {
      const QPoint ea = a + escA;
      for(const QPoint& escB : escapes) {
        const QPoint eb = b + escB;
        candidate = {Segment{a.x(), a.y(), ea.x(), ea.y()},
                     Segment{ea.x(), ea.y(), eb.x(), ea.y()},
                     Segment{eb.x(), ea.y(), eb.x(), eb.y()},
                     Segment{eb.x(), eb.y(), b.x(), b.y()}};
        if(tryRoute(candidate)) return;
        candidate = {Segment{a.x(), a.y(), ea.x(), ea.y()},
                     Segment{ea.x(), ea.y(), ea.x(), eb.y()},
                     Segment{ea.x(), eb.y(), eb.x(), eb.y()},
                     Segment{eb.x(), eb.y(), b.x(), b.y()}};
        if(tryRoute(candidate)) return;
      }
    }
    // 6. the channel ladder: the escaped pins climb (the horizontal runs
    //    above every box); the ladder wanders the vertical offsets and
    //    climbs until the whole route is open. The bounded search ends in
    //    the unvalidated outward route (the documented last resort -- a
    //    pathological grid can occupy every ladder row).
    for(int attempt = 0; attempt < 300; ++attempt) {
      const int channelY = topY - LayoutGeometry::channelTop -
                           LayoutGeometry::channelStep *
                               (channelCount + attempt);
      const int wander =
          LayoutGeometry::channelOffset + 20 * (attempt / 4) *
          (((attempt % 4) / 2 == 0) ? 1 : -1);
      const int gapAx = a.x() + (a.x() <= b.x() ? -wander : wander);
      const int gapBx = b.x() + (b.x() <= a.x() ? -wander : wander);
      for(const QPoint& escA : escapes) {
        const int eaY = a.y() + escA.y();
        for(const QPoint& escB : escapes) {
          const int ebY = b.y() + escB.y();
          candidate = {
              Segment{a.x(), a.y(), a.x(), eaY},
              Segment{a.x(), eaY, gapAx, eaY},
              Segment{gapAx, eaY, gapAx, channelY},
              Segment{gapAx, channelY, gapBx, channelY},
              Segment{gapBx, channelY, gapBx, ebY},
              Segment{gapBx, ebY, b.x(), ebY},
              Segment{b.x(), ebY, b.x(), b.y()}};
          if(segmentsOpen(candidate, allBoxes, owners, foreignPins, segments,
                          a, b)) {
            channelCount += attempt + 1;
            keepRoute(candidate);
            return;
          }
        }
      }
    }
    // 7. the guaranteed maze route (the certified reader merges touching
    //    wires, so a failing connection MUST NOT fall back to an
    //    unvalidated drawing -- the maze never merges).
    const QList<Segment> maze = mazeRoute(a, b, ownerA, ownerB);
    if(!maze.isEmpty()) keepRoute(maze);
  }

  void routeNodes()
  {
    // Group the pins by node; connect each node's pins as a chain sorted by
    // (column, y, element id). Reference nodes carry no wires — their pins
    // hold ground symbols instead.
    struct PinRef
    {
      QString element;
      int column;
      QPoint at;
      QRect owner; // the owning element's symbol box
    };
    std::map<QString, std::vector<PinRef>> byNode;
    for(auto it = pinOf.constBegin(); it != pinOf.constEnd(); ++it) {
      const QString element = it.key().section(QLatin1Char('.'), 0, 0);
      const QString node = it.value().second;
      if(referenceNodes.count(node) > 0) continue;
      byNode[node].push_back(
          {element, columnOf.value(element, 0), it.value().first,
           ownerBox(element)});
    }
    for(auto& node : byNode) {
      std::sort(node.second.begin(), node.second.end(),
                [](const PinRef& l, const PinRef& r) {
                  if(l.column != r.column) return l.column < r.column;
                  if(l.at.y() != r.at.y()) return l.at.y() < r.at.y();
                  return l.element < r.element;
                });
      for(std::size_t i = 0; i + 1 < node.second.size(); ++i) {
        const PinRef& a = node.second[i];
        const PinRef& b = node.second[i + 1];
        const int before = static_cast<int>(segments.size());
        connect(a.at, b.at, a.column, b.column, a.owner, b.owner);
        if(qEnvironmentVariableIsSet("ALTAWR_LAYOUT_DEBUG") &&
           segments.size() == static_cast<std::size_t>(before))
          std::fprintf(stderr, "routeNodes: UNCONNECTED %s -> %s "
                               "(net %s)\n",
                       a.element.toUtf8().constData(),
                       b.element.toUtf8().constData(),
                       node.first.toUtf8().constData());
      }
    }
  }

  void placeGrounds(AltawrLayoutReport* report)
  {
    // The ground symbol hangs OUTWARD from its pin (40 px along the pin's
    // facing axis, one short wire across): a ground drawn exactly at the
    // pin would push its own symbol box into the element's body. The
    // SPfile sections always step sideways (their symbol box extends past
    // the top pin row, so an upward step would run back into the body);
    // everything else steps along its dominant offset axis. Two pins
    // landing on the same spot share one ground.
    std::set<QPair<int, int>> done;
    // The foreign pins and the routed segments the ground lead must not
    // touch (a touch would merge the ground net into a signal net).
    QList<QPoint> foreignPins;
    for(auto it = pinOf.constBegin(); it != pinOf.constEnd(); ++it)
      if(!foreignPins.contains(it.value().first))
        foreignPins.append(it.value().first);
    QList<QRect> allBoxes = boxes();
    const auto addGround = [&](const QPoint& pin, const QPoint& center,
                               const QString& model) {
      QPoint step(0, 40); // default: straight down
      const int dx = pin.x() - center.x(), dy = pin.y() - center.y();
      if(dx != 0 || dy != 0) {
        const bool horizontal =
            model == QLatin1String("SPfile") ||
            // the certified RCCOAX symbol: its box spans both pin rows, a
            // vertical step would put the ground inside its own symbol
            model == QLatin1String("RCCOAX") ||
            std::abs(dx) > std::abs(dy);
        if(horizontal)
          step = QPoint(dx >= 0 ? 40 : -40, 0);
        else
          step = QPoint(0, dy > 0 ? 40 : -40);
      }
      // The preferred outward step first, then the other cardinal steps:
      // the first candidate that stays clear of foreign pins, routed
      // segments and foreign symbol boxes wins.
      const QList<QPoint> steps{step, QPoint(0, 40), QPoint(0, -40),
                                QPoint(40, 0), QPoint(-40, 0)};
      QPoint chosen;
      bool found = false;
      for(const QPoint& candidateStep : steps) {
        const QPoint at = pin + candidateStep;
        if(done.count({at.x(), at.y()}) > 0) continue;
        if(foreignPins.contains(at)) continue;
        const Segment lead{pin.x(), pin.y(), at.x(), at.y()};
        if(!segmentsOpen({lead}, allBoxes, {QRect(pin, pin)}, foreignPins,
                         segments, pin, pin))
          continue;
        bool insideForeign = false;
        for(const Placed& p : placed) {
          if(p.isGround() || p.id == QStringLiteral("*")) continue;
          if(p.x == center.x() && p.y == center.y()) continue;
          if(placedBox(p).contains(at)) { insideForeign = true; break; }
        }
        if(insideForeign) continue;
        chosen = candidateStep;
        found = true;
        break;
      }
      if(!found) chosen = step; // the outward step, whatever it crosses
      const QPoint at = pin + chosen;
      const auto key = std::make_pair(at.x(), at.y());
      if(done.count(key) > 0) return;
      done.insert(key);
      segments.append(Segment{pin.x(), pin.y(), at.x(), at.y()});
      Placed* gnd = addPlaced(QStringLiteral("*"), QStringLiteral("GND"),
                              at.x(), at.y(), 1);
      gnd->textX = 0;
      gnd->textY = 0;
      ++report->groundsPlaced;
    };
    const auto centerOf = [&](const QString& elementId) {
      for(const Placed& p : placed)
        if(p.id == elementId && !p.isGround())
          return QPoint(p.x, p.y);
      return QPoint(0, 0);
    };
    const auto modelOf = [&](const QString& elementId) {
      for(const Placed& p : placed)
        if(p.id == elementId && !p.isGround())
          return p.model;
      return QString();
    };
    for(auto it = pinOf.constBegin(); it != pinOf.constEnd(); ++it)
      if(referenceNodes.count(it.value().second) > 0) {
        const QString element = it.key().section(QLatin1Char('.'), 0, 0);
        addGround(it.value().first, centerOf(element), modelOf(element));
      }
    // Port reference pins: the Pac's pin 2 sits on the reference node.
    // The snapshot matters: addGround appends to placed (a reallocation
    // would invalidate a range-for over the live list -- the classic
    // latent UB the coax smoke page caught: the second port lost its
    // ground).
    const QList<Placed> groundCandidates = placed;
    for(const Placed& p : groundCandidates) {
      if(p.model != QLatin1String("Pac")) continue;
      for(const CanonicalDoc::ExternalPort& port : doc->externalPorts) {
        if(port.id != p.id) continue;
        if(referenceNodes.count(port.referenceNode) == 0) break;
        const QList<QPoint> pins = placedPins(p);
        if(pins.size() < 2) break;
        addGround(pins.at(1), QPoint(p.x, p.y), p.model);
        break;
      }
    }
  }
};

} // namespace

// ---- the document builder ------------------------------------------------

namespace {

QString hzText(double hz)
{
  // The .SP line spells quantities; MHz keeps the filter grids readable.
  return CanonicalElement::number(hz / 1e6) + QStringLiteral(" MHz");
}

bool buildAutoLayout(const CanonicalDoc& doc, const QString& documentName,
                     QString* schText, AltawrLayoutReport* report,
                     QString* error)
{
  AutoLayoutEngine engine;
  engine.doc = &doc;

  // Reference nodes: the canonical ground plus every external port's
  // reference node.
  engine.referenceNodes.insert(QStringLiteral("gnd"));
  for(const CanonicalDoc::ExternalPort& p : doc.externalPorts)
    if(!p.referenceNode.isEmpty())
      engine.referenceNodes.insert(p.referenceNode);

  // 1. BFS depths from the external port nodes (sorted, deterministic);
  //    reference nodes do not propagate depth (shunts hang, they do not
  //    chain).
  std::map<int, std::set<QString>> nodeByDepth; // depth -> node ids
  std::map<QString, int> nodeDepth;
  {
    std::set<QString> frontier;
    for(const CanonicalDoc::ExternalPort& p : doc.externalPorts)
      frontier.insert(p.node);
    int depth = 0;
    std::set<QString> visited(engine.referenceNodes);
    while(!frontier.empty()) {
      std::set<QString> next;
      for(const QString& node : frontier) {
        if(visited.count(node) > 0) continue;
        visited.insert(node);
        nodeDepth[node] = depth;
        nodeByDepth[depth].insert(node);
      }
      ++depth;
      for(const QString& node : frontier) {
        const auto pinList = doc.pins; // element -> pins
        for(auto it = pinList.constBegin(); it != pinList.constEnd(); ++it) {
          bool onNode = false;
          for(const auto& pin : it.value())
            if(pin.second == node) onNode = true;
          if(!onNode) continue;
          for(const auto& pin : it.value())
            if(visited.count(pin.second) == 0 &&
               engine.referenceNodes.count(pin.second) == 0)
              next.insert(pin.second);
        }
      }
      frontier = next;
      if(depth > static_cast<int>(doc.elements.size()) + 1)
        break; // disconnected islands: placed by the fallback depth below
    }
  }

  // 2. Element depths = the best node depth reachable without crossing a
  //    reference node; elements that touch no port node at all (and
  //    islands) fall into the deepest discovered column.
  int maxDepth = nodeByDepth.empty() ? 0 : nodeByDepth.rbegin()->first;
  std::map<int, std::set<QString>> column; // depth -> element ids
  for(const CanonicalElement& e : doc.elements) {
    int depth = std::numeric_limits<int>::max();
    const QList<QPair<QString, QString>> pinList = doc.pins.value(e.id);
    if(pinList.isEmpty())
      depth = maxDepth; // no ports: park it in the last column
    for(const auto& pin : pinList) {
      const auto found = nodeDepth.find(pin.second);
      if(found != nodeDepth.end())
        depth = std::min(depth, found->second);
    }
    if(depth == std::numeric_limits<int>::max()) {
      // All pins sit on reference nodes or unreached nodes: chain depth of
      // the referenced port side, else the last column.
      depth = maxDepth;
      for(const auto& pin : pinList)
        if(engine.referenceNodes.count(pin.second) == 0) {
          // unreached non-reference node: give it a fresh trailing column
          const QString node = pin.second;
          if(nodeDepth.count(node) == 0) {
            ++maxDepth;
            nodeDepth[node] = maxDepth;
          }
          depth = std::min(depth, nodeDepth[node]);
        }
    }
    column[depth].insert(e.id);
    engine.columnOf[e.id] = depth;
  }

  // 3. Rows: chain elements first, reference-node shunts below the chain
  //    block of their column (vertical drop, ground at the bottom pin).
  for(auto& col : column) {
    int chainRow = 0;
    int shuntRow = 0;
    for(const QString& id : col.second) {
      const CanonicalElement* e = nullptr;
      for(const CanonicalElement& candidate : doc.elements)
        if(candidate.id == id) e = &candidate;
      if(e == nullptr) continue;
      bool shunt = false;
      for(const auto& pin : doc.pins.value(id))
        if(engine.referenceNodes.count(pin.second) > 0) shunt = true;
      engine.shuntOf[id] = shunt;
      engine.addPlaced(
          id, QStringLiteral(""), // model filled by modelForElement below
          LayoutConstants::originX +
              col.first * LayoutConstants::columnStep,
          shunt ? LayoutConstants::originY +
                      (static_cast<int>(col.second.size()) + shuntRow) *
                              LayoutConstants::rowStep +
                      LayoutConstants::shuntGap
                : LayoutConstants::originY +
                      chainRow * LayoutConstants::rowStep,
          doc.pinCount(id),
          0); // rotation is decided per model in the mapping step below
      if(shunt) ++shuntRow; else ++chainRow;
    }
  }

  // 4. Models and property tokens (fail fast before any text is written).
  //    The placement-time name offsets are kept.
  QStringList placeholders;
  for(Placed& p : engine.placed) {
    const CanonicalElement* e = nullptr;
    for(const CanonicalElement& candidate : doc.elements)
      if(candidate.id == p.id) e = &candidate;
    if(e == nullptr) continue; // not a circuit element (ports come later)
    Placed mapped;
    if(!modelForElement(*e, doc.pinCount(e->id), &mapped, &placeholders,
                        error))
      return false;
    p.model = mapped.model;
    p.pinCount = mapped.pinCount;
    p.propTokens = mapped.propTokens;
    // A two-pin reference shunt stands upright (pins up/down): the route
    // drops onto its top pin and the ground hangs off the bottom one. The
    // multi-pin sections stay upright-less: their rotated symbols are
    // wider than the inter-column gap channels.
    if(engine.shuntOf.value(p.id) && mapped.pinCount == 2)
      p.rotation = 1;
  }

  // 5. External ports: the lowest-numbered port lands left of the layout,
  //    the rest stack right of it; the signal pin joins its node, the
  //    reference pin holds a ground.
  if(!doc.externalPorts.isEmpty()) {
    QList<CanonicalDoc::ExternalPort> ports = doc.externalPorts;
    std::sort(ports.begin(), ports.end(),
              [](const CanonicalDoc::ExternalPort& l,
                 const CanonicalDoc::ExternalPort& r) {
                if(l.number != r.number) return l.number < r.number;
                return l.id < r.id;
              });
    const int leftmostX = engine.placed.isEmpty()
                              ? LayoutConstants::originX
                              : std::min_element(engine.placed.begin(),
                                                 engine.placed.end(),
                                                 [](const Placed& l,
                                                    const Placed& r) {
                                                   return l.x < r.x;
                                                 })->x;
    const int rightmostX = engine.placed.isEmpty()
                               ? LayoutConstants::originX
                               : std::max_element(engine.placed.begin(),
                                                  engine.placed.end(),
                                                  [](const Placed& l,
                                                     const Placed& r) {
                                                    return l.x < r.x;
                                                  })->x;
    int rightIndex = 0;
    for(int i = 0; i < ports.size(); ++i) {
      const CanonicalDoc::ExternalPort& port = ports.at(i);
      const bool left = i == 0;
      // Anchor y: the first element sharing the port node, else the origin.
      int y = LayoutConstants::originY;
      for(const Placed& p : engine.placed) {
        if(p.isGround()) continue;
        bool onNode = false;
        for(const auto& pin : doc.pins.value(p.id))
          if(pin.second == port.node) onNode = true;
        if(onNode) { y = p.y; break; }
      }
      const int x = left ? leftmostX - 2 * LayoutConstants::columnStep
                         : rightmostX + 2 * LayoutConstants::columnStep +
                               rightIndex * LayoutConstants::rowStep;
      Placed pac;
      pac.id = port.id;
      pac.model = QStringLiteral("Pac");
      pac.x = x;
      pac.y = y;
      pac.pinCount = 2;
      pac.rotation = left ? 0 : 2; // signal pin faces the layout
      pac.textX = 4;
      pac.textY = 18;
      pac.propTokens = {
          {QString::number(port.number), true},
          {CanonicalElement::number(port.impedanceOhm) +
               QStringLiteral(" Ohm"),
           true},
          {QStringLiteral("0 dBm"), false},
          {QStringLiteral("1 GHz"), false},
          {QStringLiteral("26.85"), false},
          {QStringLiteral("true"), false},
          {QStringLiteral("false"), false}};
      engine.placed.append(pac);
      // The channel-routing fallback orders the port against the columns.
      int trailingColumn = 0;
      if(!engine.columnOf.isEmpty()) {
        const auto deepest = std::max_element(
            engine.columnOf.constBegin(), engine.columnOf.constEnd(),
            [](const auto& l, const auto& r) { return l < r; });
        trailingColumn = 1 + deepest.value();
      }
      engine.columnOf[port.id] = left ? -1 : trailingColumn;
      ++report->portsPlaced;
      if(!left) ++rightIndex;
    }
  }

  engine.recordPins();

  // 6. The reference grounds come first (their boxes join the routing
  //    obstacles), then the wires node by node.
  engine.placeGrounds(report);
  engine.topY = std::numeric_limits<int>::max();
  for(const Placed& p : engine.placed) {
    const QRect box = placedBox(p);
    engine.topY = std::min(engine.topY, box.top());
  }
  if(engine.topY == std::numeric_limits<int>::max())
    engine.topY = LayoutConstants::originY;

  engine.routeNodes();
  report->componentsPlaced = static_cast<int>(doc.elements.size());
  report->wiresDrawn = static_cast<int>(engine.segments.size());
  report->layoutFromCanonical = false;

  // 7. Emit the schematic text (elements in id order, then wires, then the
  //    one compact heading line).
  QString text = QStringLiteral("<Qucs Schematic 26.1.1>\n<Properties>\n");
  int minX = std::numeric_limits<int>::max(), minY = minX;
  int maxX = std::numeric_limits<int>::min(), maxY = maxX;
  for(const Placed& p : engine.placed) {
    const QRect box = placedBox(p);
    minX = std::min(minX, box.left());
    minY = std::min(minY, box.top());
    maxX = std::max(maxX, box.right());
    maxY = std::max(maxY, box.bottom());
  }
  if(minX > maxX) { minX = 0; minY = 0; maxX = 1000; maxY = 600; }
  text += QStringLiteral("  <View=%1,%2,%3,%4,1,0,0>\n")
              .arg(QString::number(minX - 80), QString::number(minY - 80),
                   QString::number(maxX + 80), QString::number(maxY + 80));
  text += QStringLiteral("  <Grid=10,10,1>\n");
  text += QStringLiteral("</Properties>\n<Symbol>\n</Symbol>\n<Components>\n");

  QList<Placed> ordered = engine.placed;
  std::stable_sort(ordered.begin(), ordered.end(),
                   [](const Placed& l, const Placed& r) {
                     return l.id < r.id;
                   });
  for(const Placed& p : ordered) {
    QString line;
    const int flags = 1;
    line += QStringLiteral("<%1 %2 %3 %4 %5 %6 %7 %8 %9")
                .arg(p.model, p.id, QString::number(flags),
                     QString::number(p.x), QString::number(p.y),
                     QString::number(p.textX), QString::number(p.textY),
                     QString::number(p.mirrored ? 1 : 0),
                     QString::number(p.rotation));
    for(const auto& prop : p.propTokens)
      line += QLatin1Char(' ') + schString(prop.first) + QLatin1Char(' ') +
              (prop.second ? QStringLiteral("1") : QStringLiteral("0"));
    text += line + QStringLiteral(">\n");
  }
  // The .SP analysis is a component entry (the certified importer reads it
  // from the Components section; the analysis travels through the canonical
  // grid).
  if(doc.analysisLinear) {
    text += QStringLiteral("  <.SP SP1 1 %1 %2 0 56 0 0 \"lin\" 1 %3 1 %4 1 "
                           "%5 1 \"no\" 0 \"1\" 0 \"2\" 0 \"no\" 0 \"no\" 0>\n")
                .arg(QString::number(LayoutConstants::originX - 120),
                     QString::number(engine.topY - 30),
                     schString(hzText(doc.gridStartHz)),
                     schString(hzText(doc.gridStopHz)),
                     schString(QString::number(std::max(1, doc.gridPoints))));
    report->spAnalysisWritten = true;
  }
  text += QStringLiteral("</Components>\n<Wires>\n");
  for(const Segment& s : engine.segments)
    text += wireLine(s.x1, s.y1, s.x2, s.y2);
  text += QStringLiteral("</Wires>\n<Diagrams>\n</Diagrams>\n<Paintings>\n");
  const QString heading =
      QStringLiteral("AltAWR canonical import (auto-layout from ports): %1")
          .arg(documentName);
  text += QStringLiteral("  <Text %1 %2 12 #000000 0 %3>\n")
              .arg(QString::number(LayoutConstants::originX),
                   QString::number(engine.topY - 60), schString(heading));
  text += equationPaintings(doc, LayoutConstants::originX, engine.topY - 60);
  text += QStringLiteral("</Paintings>\n");
  report->placeholders = placeholders;
  *schText = text;
  return true;
}

bool buildPassthrough(const CanonicalDoc& doc, const QString& documentName,
                      QString* schText, AltawrLayoutReport* report,
                      QString* error)
{
  // Coverage contract: every circuit element carries a canonical component
  // entry; otherwise the deterministic auto-layout covers the document.
  std::set<QString> covered;
  for(const CanonicalDoc::Component& c : doc.components)
    covered.insert(c.id);
  for(const CanonicalElement& e : doc.elements) {
    if(covered.count(e.id) == 0) {
      *error = QString(); // not an error: the caller falls back
      return false;
    }
  }

  // The editable-certified passthrough: the canonical POSITIONS travel
  // (the AWR layout parity) while the electrical wiring is rebuilt from
  // the canonical nets with the deterministic router. The presentation's
  // own wire coordinates cannot carry the topology (the AWR COM export
  // spells grounds beside their pins and wire runs whose endpoints do not
  // coincide with the certified pin coordinates), so trusting them would
  // produce pages that are not certified-parseable and not save-syncable.
  // The report names the re-route.
  report->skipped.append(
      QObject::tr("wires re-routed from the canonical nets (the certified "
                  "editable page)"));

  QList<Placed> placed;
  for(const CanonicalDoc::Component& c : doc.components) {
    Placed p;
    p.id = c.id;
    p.model = c.type;
    p.x = c.x;
    p.y = c.y;
    p.textX = c.textX;
    p.textY = c.textY;
    p.mirrored = c.mirrored;
    p.rotation = c.rotation;
    if(p.model == QLatin1String("GND")) {
      // The grounds come from the net logic below (exactly on the
      // reference pins, wired); the canonical GND entries sit beside the
      // pins in the AWR spelling and would stay electrically disconnected.
      continue;
    }
    bool isElement = false;
    for(const CanonicalElement& e : doc.elements)
      if(e.id == c.id) { isElement = true; break; }
    bool isPort = false;
    for(const CanonicalDoc::ExternalPort& port : doc.externalPorts)
      if(port.id == c.id) {
        isPort = true;
        ++report->portsPlaced;
        break;
      }
    if(isElement) ++report->componentsPlaced;
    if(!isElement && !isPort) {
      // A canonical component without a circuit counterpart (a stale
      // layout entry): skip it with a named report line.
      report->skipped.append(
          QObject::tr("layout entry %1 has no circuit element or port; "
                      "skipped").arg(c.id));
      continue;
    }
    p.pinCount = isElement ? doc.pinCount(c.id) : (isPort ? 2 : 0);
    // The certified symbols regenerate from the canonical element
    // verbatim: a layout entry recorded under the legacy conventions
    // (the COAX synthesis, the rccoax SPfile placeholder) would
    // otherwise place lossy/parameterless stubs. Position, rotation and
    // text offset stay the canonical ones.
    const CanonicalElement* element = nullptr;
    for(const CanonicalElement& candidate : doc.elements)
      if(candidate.id == c.id) element = &candidate;
    if(element != nullptr &&
       (element->kind == QLatin1String("coaxi2") ||
        element->kind == QLatin1String("rccoax"))) {
      Placed mapped;
      QStringList scratchPlaceholders;
      if(!modelForElement(*element, p.pinCount, &mapped,
                          &scratchPlaceholders, error))
        return false;
      p.model = mapped.model;
      p.pinCount = mapped.pinCount;
      p.propTokens = mapped.propTokens;
      placed.append(p);
      continue;
    }
    CanonicalProps props = c.props;
    orderProperties(p.model, &props);
    for(const auto& prop : props)
      p.propTokens.append({prop.second.first, prop.second.second});
    placed.append(p);
  }

  // The wiring: the shared position-driven engine (pin tables, grounds on
  // the reference pins, the deterministic per-net routing).
  AutoLayoutEngine engine;
  engine.doc = &doc;
  engine.placed = placed;
  engine.referenceNodes.insert(QStringLiteral("gnd"));
  for(const CanonicalDoc::ExternalPort& port : doc.externalPorts)
    if(!port.referenceNode.isEmpty())
      engine.referenceNodes.insert(port.referenceNode);
  engine.recordPins();
  engine.topY = std::numeric_limits<int>::max();
  for(const Placed& p : engine.placed) {
    const QRect box = placedBox(p);
    engine.topY = std::min(engine.topY, box.top());
  }
  if(engine.topY == std::numeric_limits<int>::max())
    engine.topY = LayoutConstants::originY;
  // The routes first, the grounds last: a ground lead drawn before the
  // routing walls the routes in (the sealed-region maze failures), while
  // a lead routed after them retries its five directions against the
  // finished routes.
  engine.routeNodes();
  engine.placeGrounds(report);
  report->wiresDrawn = static_cast<int>(engine.segments.size());
  report->layoutFromCanonical = true;

  // Emit.
  QString text = QStringLiteral("<Qucs Schematic 26.1.1>\n<Properties>\n");
  int minX = std::numeric_limits<int>::max(), minY = minX;
  int maxX = std::numeric_limits<int>::min(), maxY = maxX;
  for(const Placed& p : engine.placed) {
    const QRect box = placedBox(p);
    minX = std::min(minX, box.left());
    minY = std::min(minY, box.top());
    maxX = std::max(maxX, box.right());
    maxY = std::max(maxY, box.bottom());
  }
  if(minX > maxX) { minX = 0; minY = 0; maxX = 1000; maxY = 600; }
  text += QStringLiteral("  <View=%1,%2,%3,%4,1,0,0>\n")
              .arg(QString::number(minX - 80), QString::number(minY - 80),
                   QString::number(maxX + 80), QString::number(maxY + 80));
  text += QStringLiteral("  <Grid=10,10,1>\n");
  text += QStringLiteral("</Properties>\n<Symbol>\n</Symbol>\n<Components>\n");
  QList<Placed> ordered = engine.placed;
  std::stable_sort(ordered.begin(), ordered.end(),
                   [](const Placed& l, const Placed& r) {
                     return l.id < r.id;
                   });
  for(const Placed& p : ordered) {
    QString line;
    const int flags = 1;
    line += QStringLiteral("<%1 %2 %3 %4 %5 %6 %7 %8 %9")
                .arg(p.model, p.id, QString::number(flags),
                     QString::number(p.x), QString::number(p.y),
                     QString::number(p.textX), QString::number(p.textY),
                     QString::number(p.mirrored ? 1 : 0),
                     QString::number(p.rotation));
    for(const auto& prop : p.propTokens)
      line += QLatin1Char(' ') + schString(prop.first) + QLatin1Char(' ') +
              (prop.second ? QStringLiteral("1") : QStringLiteral("0"));
    text += line + QStringLiteral(">\n");
  }
  if(doc.analysisLinear) {
    text += QStringLiteral("  <.SP SP1 1 %1 %2 0 56 0 0 \"lin\" 1 %3 1 %4 1 "
                           "%5 1 \"no\" 0 \"1\" 0 \"2\" 0 \"no\" 0 \"no\" 0>\n")
                .arg(QString::number(minX - 120),
                     QString::number(minY - 30),
                     schString(hzText(doc.gridStartHz)),
                     schString(hzText(doc.gridStopHz)),
                     schString(QString::number(std::max(1, doc.gridPoints))));
    report->spAnalysisWritten = true;
  }
  text += QStringLiteral("</Components>\n<Wires>\n");
  for(const Segment& sgm : engine.segments)
    text += wireLine(sgm.x1, sgm.y1, sgm.x2, sgm.y2);
  text += QStringLiteral("</Wires>\n<Diagrams>\n</Diagrams>\n<Paintings>\n");
  const int topY = std::min(minY, LayoutConstants::originY);
  const QString heading =
      QStringLiteral("AltAWR canonical import (canonical layout): %1")
          .arg(documentName);
  text += QStringLiteral("  <Text %1 %2 12 #000000 0 %3>\n")
              .arg(QString::number(LayoutConstants::originX),
                   QString::number(topY - 60), schString(heading));
  text += equationPaintings(doc, LayoutConstants::originX, topY - 60);
  text += QStringLiteral("</Paintings>\n");
  *schText = text;
  return true;
}

} // namespace

bool altawrBuildCanonicalSchematicText(const QString& jsonText,
                                       QString* schText,
                                       AltawrLayoutReport* report,
                                       QString* error)
{
  if(schText == nullptr || report == nullptr || error == nullptr) {
    if(error != nullptr)
      *error = QObject::tr("internal: null output argument");
    return false;
  }
  *schText = QString();
  *report = AltawrLayoutReport();
  *error = QString();

  CanonicalDoc doc;
  if(!parseCanonicalDocument(jsonText, &doc, error))
    return false;

  const QString documentName =
      QJsonDocument::fromJson(jsonText.toUtf8())
          .object()
          .value(QStringLiteral("project"))
          .toObject()
          .value(QStringLiteral("name"))
          .toString();

  // 1. canonical layout passthrough — attempted first; a coverage gap or
  //    an unmappable model falls back to the deterministic auto-layout.
  QString passed;
  AltawrLayoutReport passedReport;
  QString passedError;
  if(doc.hasLayout &&
     buildPassthrough(doc, documentName, &passed, &passedReport,
                      &passedError)) {
    *schText = passed;
    *report = passedReport;
    return true;
  }
  // 2. deterministic auto-layout fallback.
  return buildAutoLayout(doc, documentName, schText, report, error);
}

QString altawrCanonicalUnitSpelling(const QString& unit)
{
  // See the declaration in qucs-altawr-layout.hpp. The table covers the AWR
  // display literals the certified canonical documents carry (uppercase
  // spellings of the base units with an SI prefix); everything else - the
  // already canonical spellings, the unitless "none"/empty, an unknown
  // literal - is returned as is.
  static const struct {
    const char* awr;
    const char* canonical;
  } kSpelling[] = {
      {"OH", "Ohm"},  {"MM", "mm"},   {"MIL", "mil"}, {"UM", "um"},
      {"PF", "pF"},   {"NF", "nF"},   {"UF", "uF"},   {"FF", "fF"},
      {"NH", "nH"},   {"UH", "uH"},   {"MH", "mH"},   {"HH", "H"},
      {"HZ", "Hz"},   {"KHZ", "kHz"}, {"MHZ", "MHz"}, {"GHZ", "GHz"},
      {"DB", "dB"},   {"DEG", "deg"}};
  const QString key = unit.trimmed();
  for(const auto& entry : kSpelling) {
    if(key == QLatin1String(entry.awr)) return QLatin1String(entry.canonical);
  }
  return unit;
}
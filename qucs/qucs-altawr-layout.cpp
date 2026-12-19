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
#include <cmath>
#include <map>
#include <set>
#include <vector>

namespace {

// The certified COAX -> COAXI2 mapping constants (altawr core
// qucs_s_importer.cpp; qucsator_rf constants.h Z0/MU0, AWR ele_defs
// dB-per-Np). The import computes the inverse: a canonical coaxi2 (Z, K, L,
// A @F) becomes a COAX whose re-import reproduces Z and A exactly.
constexpr double qucsVacuumImpedance = 376.73031346958504364963;
constexpr double qucsVacuumPermeability = 12.566370614e-7;
constexpr double coaxi2DbPerNeper = 8.686;
constexpr double coaxi2DefaultSpecFrequencyHz = 1.0e8;
// The synthesized geometry base when the canonical element spells no D/d
// (the netlist-spelled coaxi2 carries none): the qucs COAX default inner
// conductor diameter; the outer diameter follows from Z exactly.
constexpr double synthesizedInnerDiameterM = 0.9e-3;

// ---- canonical document model -------------------------------------------

struct CanonicalElement
{
  QString id;
  QString kind;
  struct Param { QString name; double number = 0.0; };
  QList<Param> params;
  // parameter_metadata display entries: name -> (display value, unit)
  QList<QPair<QString, QPair<double, QString>>> displays;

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
      else
        continue; // text/bool parameters carry no layout-relevant number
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
  } else if(p.model == QLatin1String("SPfile")) {
    // SParamFile::createSymbol: ports alternate left/right down the symbol,
    // PortDistance 40, h = 20*((N-1)/2) + 15, first pin at y = 15 - h.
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

bool coaxTokens(const CanonicalElement& e, Placed* out, QString* error)
{
  const double z = e.param(QStringLiteral("Z"));
  const double k = std::max(e.param(QStringLiteral("K"), 1.0), 1e-12);
  const double length = e.param(QStringLiteral("L"));
  const double loss = e.param(QStringLiteral("A"));
  const double specF = e.hasParam(QStringLiteral("F"))
                           ? e.param(QStringLiteral("F"))
                           : coaxi2DefaultSpecFrequencyHz;
  if(z <= 0.0 || length == 0.0) {
    *error = QObject::tr("coaxi2 %1: non-positive Z or zero L cannot be "
                         "transcribed").arg(e.id);
    return false;
  }
  // A negative length (the AWR phase-inverter sections the coupled-rod
  // filters spell with L < 0) transcribes as a negative-length COAX: the
  // page displays the element faithfully; qucsator does not define it and
  // the certified evaluation stays on the canonical route (the certified
  // COAX -> COAXI2 re-import requires L > 0, so such a page is a display
  // artifact by design). The loss mapping below is per meter and
  // sign-independent.
  if(loss < 0.0) {
    *error = QObject::tr("coaxi2 %1: negative loss A cannot be transcribed")
                 .arg(e.id);
    return false;
  }
  // Geometry: explicit D/d parameters (a full AWR COM export carries them)
  // win; otherwise the inner diameter is the qucs default and the outer
  // follows from Z exactly (Z = Z0/(2*pi*sqrt(er)) * ln(D/d)).
  double inner = 0.0, outer = 0.0;
  if(e.hasParam(QStringLiteral("D")) && e.hasParam(QStringLiteral("d"))) {
    outer = e.param(QStringLiteral("D"));
    inner = e.param(QStringLiteral("d"));
    if(inner <= 0.0 || outer <= inner) {
      *error = QObject::tr("coaxi2 %1: geometry D=%2 d=%3 cannot be "
                           "transcribed").arg(e.id)
                   .arg(CanonicalElement::number(outer),
                        CanonicalElement::number(inner));
      return false;
    }
  } else {
    inner = synthesizedInnerDiameterM;
    outer = inner * std::exp(z * 2.0 * M_PI * std::sqrt(k) /
                             qucsVacuumImpedance);
  }
  // Loss: rho from the mapped A (A = 8.686*sqrt(F)*sqrt(er)*(1/d+1/D)/
  // ln(D/d)*sqrt(pi*MU0*rho)/Z0, solved for rho); A == 0 is lossless.
  double rho = 0.0;
  if(loss > 0.0) {
    const double lnRatio = std::log(outer / inner);
    const double base = coaxi2DbPerNeper * std::sqrt(specF) * std::sqrt(k) *
                        (1.0 / inner + 1.0 / outer) / lnRatio;
    const double root = loss * qucsVacuumImpedance /
                        (base * std::sqrt(M_PI * qucsVacuumPermeability));
    rho = root * root;
  }
  out->model = QStringLiteral("COAX");
  out->pinCount = 2;
  const QString mm = QStringLiteral(" mm");
  out->propTokens = {
      {CanonicalElement::number(k), true},                   // er
      {CanonicalElement::number(rho), false},                // rho
      {QStringLiteral("1"), false},                          // mur
      {CanonicalElement::number(outer * 1e3) + mm, false},   // D
      {CanonicalElement::number(inner * 1e3) + mm, false},   // d
      {CanonicalElement::number(length * 1e3) + mm, true},   // L
      {QStringLiteral("0"), false},                          // tand
      {QStringLiteral("26.85"), false}};                     // Temp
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
    return coaxTokens(e, out, error);
  if(e.kind == QLatin1String("rccoax")) {
    // The frozen-section convention of the qucsator transcription: qucs-s
    // has no coupled-rod model, so the element shows as an SPfile section
    // placeholder with the element's port count. The section file is NOT
    // created; the certified evaluation path for rccoax stays the canonical
    // route (the optimizer / evaluateCanonicalS), not this display page.
    out->model = QStringLiteral("SPfile");
    const int n = out->pinCount;
    out->propTokens = {{e.id + QStringLiteral(".s") + QString::number(n) +
                            QStringLiteral("p"),
                        true},
                       {QStringLiteral("rectangular"), false},
                       {QStringLiteral("linear"), false},
                       {QStringLiteral("open"), false},
                       {QString::number(n), false}};
    placeholders->append(e.id);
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
bool segmentsOpen(const QList<Segment>& segments, const QList<QRect>& boxes,
                  const QList<QRect>& ownerBoxes)
{
  for(Segment s : segments) {
    const bool horizontal = s.y1 == s.y2;
    if(!horizontal && s.x1 != s.x2)
      return false; // routing produces only orthogonal segments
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
  void connect(const QPoint& a, const QPoint& b, int columnA, int columnB,
               const QRect& ownerA, const QRect& ownerB)
  {
    const QList<QRect> allBoxes = boxes();
    const QList<QRect> owners{ownerA, ownerB};

    // A route candidate may carry zero-length segments (an elbow that
    // collapses onto its endpoint); they carry nothing and the schematic
    // format rejects them, so they drop out of every accepted route.
    QList<Segment> candidate;
    const auto keepRoute = [&](const QList<Segment>& route) {
      for(const Segment& s : route)
        if(s.x1 != s.x2 || s.y1 != s.y2) segments.append(s);
    };
    const auto tryRoute = [&](const QList<Segment>& route) {
      if(segmentsOpen(route, allBoxes, owners)) {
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
    // 5. the channel route through the inter-column gaps and above the
    //    boxes; each pin approaches its own gap from the side it faces.
    const int channelY = topY - LayoutGeometry::channelTop -
                         LayoutGeometry::channelStep * channelCount++;
    const auto gapX = [&](int column, const QPoint& pin) {
      const int columnX = LayoutGeometry::originX +
                          column * LayoutGeometry::columnStep;
      return pin.x() < columnX ? columnX - LayoutGeometry::channelOffset
                               : columnX + LayoutGeometry::channelOffset;
    };
    const int gapA = gapX(columnA, a);
    const int gapB = gapX(columnB, b);
    candidate = {Segment{a.x(), a.y(), gapA, a.y()},
                 Segment{gapA, a.y(), gapA, channelY},
                 Segment{gapA, channelY, gapB, channelY},
                 Segment{gapB, channelY, gapB, b.y()},
                 Segment{gapB, b.y(), b.x(), b.y()}};
    keepRoute(candidate); // the guaranteed route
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
        connect(a.at, b.at, a.column, b.column, a.owner, b.owner);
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
    const auto addGround = [&](const QPoint& pin, const QPoint& center,
                               const QString& model) {
      QPoint step(0, 40); // default: straight down
      const int dx = pin.x() - center.x(), dy = pin.y() - center.y();
      if(dx != 0 || dy != 0) {
        const bool horizontal = model == QLatin1String("SPfile") ||
                                std::abs(dx) > std::abs(dy);
        if(horizontal)
          step = QPoint(dx >= 0 ? 40 : -40, 0);
        else
          step = QPoint(0, dy > 0 ? 40 : -40);
      }
      const QPoint at = pin + step;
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
    for(const Placed& p : placed) {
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
      p.pinCount = 1;
      p.id = QStringLiteral("*");
      ++report->groundsPlaced;
    } else {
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
      if(!isElement && !isPort && p.model != QLatin1String("GND")) {
        // A canonical component without a circuit counterpart (a stale
        // layout entry): skip it with a named report line.
        report->skipped.append(
            QObject::tr("layout entry %1 has no circuit element or port; "
                        "skipped").arg(c.id));
        continue;
      }
      p.pinCount = isElement ? doc.pinCount(c.id) : (isPort ? 2 : 0);
    }
    CanonicalProps props = c.props;
    orderProperties(p.model, &props);
    for(const auto& prop : props)
      p.propTokens.append({prop.second.first, prop.second.second});
    placed.append(p);
  }

  // Auto grounds: every pin on a reference node without a GND entry at that
  // exact position (the AWR COM export carries no ground symbols).
  std::set<QPair<int, int>> groundAt;
  QList<QPoint> canonicalGrounds;
  for(const CanonicalDoc::Component& c : doc.components)
    if(c.type == QLatin1String("GND"))
      canonicalGrounds.append({c.x, c.y});
  // A canonical ground covering a pin (within one symbol width) takes its
  // place — the AWR ground symbols sit beside their pins, so the exact
  // position rarely coincides and the auto ground would double the symbol.
  const auto canonicalGroundCovers = [&](const QPoint& pin) {
    for(const QPoint& g : canonicalGrounds)
      if(std::abs(g.x() - pin.x()) <= 60 && std::abs(g.y() - pin.y()) <= 60)
        return true;
    return false;
  };
  std::set<QString> referenceNodes;
  referenceNodes.insert(QStringLiteral("gnd"));
  for(const CanonicalDoc::ExternalPort& port : doc.externalPorts)
    if(!port.referenceNode.isEmpty())
      referenceNodes.insert(port.referenceNode);
  for(const CanonicalElement& e : doc.elements) {
    Placed p;
    p.id = e.id;
    p.model = QStringLiteral(""); // geometry only
    const CanonicalDoc::Component* entry = nullptr;
    for(const CanonicalDoc::Component& c : doc.components)
      if(c.id == e.id) entry = &c;
    if(entry == nullptr) continue;
    p.x = entry->x; p.y = entry->y;
    p.mirrored = entry->mirrored;
    p.rotation = entry->rotation;
    p.pinCount = doc.pinCount(e.id);
    // The model map (for pin geometry only); a failed mapping here means
    // the layout entry names a model the pin table does not know — the
    // pins then default to the two-port offsets.
    Placed mapped;
    QStringList placeholders;
    if(modelForElement(e, doc.pinCount(e.id), &mapped, &placeholders, error))
      p.model = mapped.model;
    else
      *error = QString(); // pin geometry falls back to the two-port shape
    const QList<QPoint> pins = placedPins(p);
    const QList<QPair<QString, QString>> pinList = doc.pins.value(e.id);
    for(int i = 0; i < pins.size() && i < pinList.size(); ++i) {
      if(referenceNodes.count(pinList.at(i).second) == 0) continue;
      const QPoint at = pins.at(i);
      if(canonicalGroundCovers(at)) continue;
      if(groundAt.count({at.x(), at.y()}) > 0) continue;
      groundAt.insert({at.x(), at.y()});
      Placed gnd;
      gnd.id = QStringLiteral("*");
      gnd.model = QStringLiteral("GND");
      gnd.x = at.x();
      gnd.y = at.y();
      gnd.pinCount = 1;
      placed.append(gnd);
      ++report->groundsPlaced;
    }
  }
  // Port reference pins (the Pac's pin 2) hold grounds the same way.
  for(const CanonicalDoc::ExternalPort& port : doc.externalPorts) {
    if(referenceNodes.count(port.referenceNode) == 0) continue;
    const CanonicalDoc::Component* entry = nullptr;
    for(const CanonicalDoc::Component& c : doc.components)
      if(c.id == port.id) entry = &c;
    if(entry == nullptr) continue; // auto-layout places the port itself
    Placed p;
    p.id = port.id;
    p.model = QStringLiteral("Pac");
    p.x = entry->x;
    p.y = entry->y;
    p.mirrored = entry->mirrored;
    p.rotation = entry->rotation;
    p.pinCount = 2;
    const QList<QPoint> pins = placedPins(p);
    if(pins.size() < 2) continue;
    const QPoint at = pins.at(1);
    if(canonicalGroundCovers(at)) continue;
    if(groundAt.count({at.x(), at.y()}) > 0) continue;
    groundAt.insert({at.x(), at.y()});
    Placed gnd;
    gnd.id = QStringLiteral("*");
    gnd.model = QStringLiteral("GND");
    gnd.x = at.x();
    gnd.y = at.y();
    gnd.pinCount = 1;
    placed.append(gnd);
    ++report->groundsPlaced;
  }
  report->wiresDrawn = static_cast<int>(doc.wires.size());
  report->layoutFromCanonical = true;

  // Emit.
  QString text = QStringLiteral("<Qucs Schematic 26.1.1>\n<Properties>\n");
  int minX = std::numeric_limits<int>::max(), minY = minX;
  int maxX = std::numeric_limits<int>::min(), maxY = maxX;
  for(const Placed& p : placed) {
    const QRect box = placedBox(p);
    minX = std::min(minX, box.left());
    minY = std::min(minY, box.top());
    maxX = std::max(maxX, box.right());
    maxY = std::max(maxY, box.bottom());
  }
  for(const CanonicalDoc::Wire& w : doc.wires) {
    minX = std::min({minX, w.x1, w.x2});
    minY = std::min({minY, w.y1, w.y2});
    maxX = std::max({maxX, w.x1, w.x2});
    maxY = std::max({maxY, w.y1, w.y2});
  }
  if(minX > maxX) { minX = 0; minY = 0; maxX = 1000; maxY = 600; }
  text += QStringLiteral("  <View=%1,%2,%3,%4,1,0,0>\n")
              .arg(QString::number(minX - 80), QString::number(minY - 80),
                   QString::number(maxX + 80), QString::number(maxY + 80));
  text += QStringLiteral("  <Grid=10,10,1>\n");
  text += QStringLiteral("</Properties>\n<Symbol>\n</Symbol>\n<Components>\n");
  QList<Placed> ordered = placed;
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
  for(const CanonicalDoc::Wire& w : doc.wires)
    text += wireLine(w.x1, w.y1, w.x2, w.y2);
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

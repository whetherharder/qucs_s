/***************************************************************************
                           qucs-altawr-canonical.cpp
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

// Pure QtCore counterpart of the AltAWR canonical JSON bridge; see the
// header for the identity contract with the export side. JSON reading uses
// QJsonDocument (QtCore) so the GUI import stays dependency-light, matching
// the export which only adds QFile I/O around the altawr core writer.

#include "qucs-altawr-canonical.hpp"

#include <QChar>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QtGlobal>

#include <cmath>

namespace {

constexpr char InductorModel[] = "L";
constexpr char CapacitorModel[] = "C";
constexpr char ResistorModel[] = "R";
constexpr char MlinModel[] = "MLIN";
constexpr char InductorParameter[] = "L";
constexpr char CapacitorParameter[] = "C";
constexpr char ResistorParameter[] = "R";
constexpr char MlinParameter[] = "W";
constexpr char MlinLengthParameter[] = "L";
constexpr char CoaxModel[] = "COAX";
constexpr char CoaxDiameterParameter[] = "D";

// ---- AltAWR Opt-marking registration (the single table) ----
//
// A Qucs-S schematic file stores a component record as positional
// "value display" pairs, so a fork-native optimization marking is
// recognized by POSITION: the pairs that follow the model's upstream
// property profile, in save order. One AltawrOptMarking names one marking
// property of one model: marking is the property name the component
// declares in its constructor ("Opt", or "Opt<Property>" — the suffix
// names the marked property), parameter the marked property, unitSuffix
// its base unit. certified marks the models of the certified AltAWR core
// profile: the bridge export and the awr_core engine accept no other
// marking (a named fail-fast); the qucsator engine accepts the whole table
// (every model qucsator simulates). Adding a model = its property profile
// in optProfilePropertyNames() + its markings here + the declared marking
// properties in qucs/components/<model>.cpp; existing fixtures and files
// are untouched (the certified entries keep their exact former order).
struct AltawrOptMarking {
  const char* marking;
  const char* parameter;
  const char* unitSuffix;
  bool certified;
};

// The upstream (unmarked) property profile of one Opt-capable model in
// save order, or empty for a model that carries no markings.
QStringList optProfilePropertyNames(const QString& model)
{
  if (model == QLatin1String(InductorModel)) {
    return QStringList{QLatin1String(InductorParameter), QStringLiteral("I")};
  }
  if (model == QLatin1String(CapacitorModel)) {
    return QStringList{QLatin1String(CapacitorParameter), QStringLiteral("V"),
                       QStringLiteral("Symbol")};
  }
  if (model == QLatin1String(ResistorModel)) {
    // resistor.cpp: R, Temp, Tc1, Tc2, Tnom, Symbol (Symbol keeps its
    // name-based lookup, the AltAWR "Opt" pair is appended last).
    return QStringList{QLatin1String(ResistorParameter), QStringLiteral("Temp"),
                       QStringLiteral("Tc1"), QStringLiteral("Tc2"),
                       QStringLiteral("Tnom"), QStringLiteral("Symbol")};
  }
  if (model == QLatin1String(MlinModel)) {
    // msline.cpp: Subst, W, L, Model, DispModel, Temp, TranModel (legacy
    // files stop at Temp; callers drop TranModel for those).
    return QStringList{QStringLiteral("Subst"), QLatin1String(MlinParameter),
                       QLatin1String(MlinLengthParameter), QStringLiteral("Model"),
                       QStringLiteral("DispModel"), QStringLiteral("Temp"),
                       QStringLiteral("TranModel")};
  }
  if (model == QLatin1String(CoaxModel)) {
    // coaxialline.cpp: er, rho, mur, D, d, L, tand, Temp.
    return QStringList{QStringLiteral("er"), QStringLiteral("rho"),
                       QStringLiteral("mur"),
                       QLatin1String(CoaxDiameterParameter),
                       QStringLiteral("d"), QStringLiteral("L"),
                       QStringLiteral("tand"), QStringLiteral("Temp")};
  }
  return QStringList();
}

// The markings of each Opt-capable model in save order.
const QList<AltawrOptMarking>& optMarkingsOf(const QString& model)
{
  static const QHash<QString, QList<AltawrOptMarking>> table = {
      {QLatin1String(InductorModel),
       {{"Opt", InductorParameter, "H", true}}},
      {QLatin1String(CapacitorModel),
       {{"Opt", CapacitorParameter, "F", true}}},
      {QLatin1String(ResistorModel),
       {{"Opt", ResistorParameter, "Ohm", true}}},
      {QLatin1String(MlinModel),
       {{"Opt", MlinParameter, "m", true},      // the width marking
        {"OptL", MlinLengthParameter, "m", true}}}, // the length marking
      // The qucsator engine's models (outside the certified profile).
      {QLatin1String(CoaxModel),
       {{"Opt", "L", "m", false},               // the mechanical length
        {"OptD", CoaxDiameterParameter, "m", false}}}, // the shield diameter
  };
  static const QList<AltawrOptMarking> none;
  const auto found = table.constFind(model);
  return found == table.constEnd() ? none : *found;
}
constexpr char HenryUnit[] = "henry";
constexpr char FaradUnit[] = "farad";
constexpr char OhmUnit[] = "ohm";
constexpr char MeterUnit[] = "meter";

// One editable parameter of one canonical element kind: the canonical
// parameter name, the 0-based property position in the component record and
// the units (schema unit of the consumed value, schematic spelling suffix).
struct ParameterMapping {
  const char* parameter;
  int propertyIndex;
  const char* unit;          // canonical schema unit of the consumed value
  const char* unitSuffix;    // schematic spelling suffix ("15.53 nH", "6 mm")
};

// The editable mapping table: canonical element kind -> Qucs-S component
// model and its editable properties (by name and 0-based property position).
// Substrate records and every other kind are read-only in this bridge.
struct KindMapping {
  const char* kind;
  const char* model;
  QList<ParameterMapping> parameters;
};

const KindMapping* kindMapping(const QString& kind)
{
  static const QList<KindMapping> mappings = {
      {"inductor", InductorModel,
       {{InductorParameter, 0, HenryUnit, "H"}}},
      {"capacitor", CapacitorModel,
       {{CapacitorParameter, 0, FaradUnit, "F"}}},
      {"resistor", ResistorModel,
       {{ResistorParameter, 0, OhmUnit, "Ohm"}}},
      {"mlin", MlinModel,
       {{MlinParameter, 1, MeterUnit, "m"},
        {MlinLengthParameter, 2, MeterUnit, "m"}}},
  };
  for (const KindMapping& mapping : mappings) {
    if (kind == QLatin1String(mapping.kind)) return &mapping;
  }
  return nullptr;
}

} // namespace

// Tokenizes one angle-bracket record of a Qucs-S schematic file, tracking
// token spans so a single quoted value can be replaced without touching any
// other byte. Quoting discipline mirrors the altawr core importer; quoted
// values are unescaped like QucsApp's Component::load does. Exported via the
// header: the Run AltAWR optimization pre-flight consumes the same tokenizer.
bool altawrTokenizeRecordLine(const QString& line, QList<AltawrTextToken>* tokens,
                              QString* error)
{
  int start = 0;
  while (start < line.size() && line.at(start).isSpace()) ++start;
  int end = line.size();
  while (end > start && line.at(end - 1).isSpace()) --end;
  if (end - start < 2 || line.at(start) != QLatin1Char('<') ||
      line.at(end - 1) != QLatin1Char('>')) {
    *error = QObject::tr("expected an angle-bracket delimited record");
    return false;
  }
  const int bodyEnd = end - 1;
  int position = start + 1;
  while (position < bodyEnd) {
    while (position < bodyEnd && line.at(position).isSpace()) ++position;
    if (position >= bodyEnd) break;
    if (line.at(position) == QLatin1Char('"')) {
      ++position;
      const int valueBegin = position;
      QString value;
      bool closed = false;
      while (position < bodyEnd) {
        const QChar character = line.at(position++);
        if (character == QLatin1Char('"')) {
          closed = true;
          break;
        }
        if (character == QLatin1Char('\n') || character == QLatin1Char('\r')) {
          *error = QObject::tr("control character in quoted property");
          return false;
        }
        value.append(character);
      }
      if (!closed) {
        *error = QObject::tr("unterminated quoted property");
        return false;
      }
      if (position < bodyEnd && !line.at(position).isSpace()) {
        *error = QObject::tr("quoted property must be followed by whitespace");
        return false;
      }
      value.replace(QLatin1String("\\n"), QLatin1String("\n"));
      value.replace(QLatin1String("''"), QLatin1String("\""));
      tokens->append(AltawrTextToken{value, true, valueBegin - 1, position});
    } else {
      const int tokenBegin = position;
      while (position < bodyEnd && !line.at(position).isSpace()) {
        if (line.at(position) == QLatin1Char('"')) {
          *error = QObject::tr("unexpected quote in unquoted field");
          return false;
        }
        ++position;
      }
      tokens->append(AltawrTextToken{line.mid(tokenBegin, position - tokenBegin),
                               false, tokenBegin, position});
    }
  }
  return true;
}

namespace {

// Escapes a property value like Component::save does before quoting it.
QString quotedPropertyValue(const QString& value)
{
  QString escaped = value;
  escaped.replace(QLatin1String("\n"), QLatin1String("\\n"));
  escaped.replace(QLatin1String("\""), QLatin1String("''"));
  return QLatin1Char('"') + escaped + QLatin1Char('"');
}

} // namespace

// Parses a Qucs-S quantity string such as "15.53 nH", "9.596 pF" or "1e-08"
// into SI (the same grammar misc::str2num accepts: number, optional SI prefix
// letter, arbitrary unit tail). Exported via the header: the Run AltAWR
// optimization pre-flight parses .SP and live property values with it.
double altawrParseQucsQuantity(const QString& raw, bool* ok)
{
  *ok = false;
  const QString text = raw.trimmed();

  int position = 0;
  if (position < text.size() &&
      (text.at(position) == QLatin1Char('+') ||
       text.at(position) == QLatin1Char('-'))) {
    ++position;
  }
  int digits = 0;
  while (position < text.size() && text.at(position).isDigit()) {
    ++position;
    ++digits;
  }
  if (position < text.size() && text.at(position) == QLatin1Char('.')) {
    ++position;
    while (position < text.size() && text.at(position).isDigit()) {
      ++position;
      ++digits;
    }
  }
  if (digits == 0) return 0.0;
  if (position < text.size() &&
      (text.at(position) == QLatin1Char('e') ||
       text.at(position) == QLatin1Char('E'))) {
    int exponentEnd = position + 1;
    if (exponentEnd < text.size() &&
        (text.at(exponentEnd) == QLatin1Char('+') ||
         text.at(exponentEnd) == QLatin1Char('-'))) {
      ++exponentEnd;
    }
    int exponentDigits = 0;
    while (exponentEnd < text.size() && text.at(exponentEnd).isDigit()) {
      ++exponentEnd;
      ++exponentDigits;
    }
    if (exponentDigits > 0) position = exponentEnd;
  }

  const double number = text.left(position).toDouble();
  const QString tail = text.mid(position).trimmed();
  double factor = 1.0;
  if (!tail.isEmpty()) {
    switch (tail.at(0).toLatin1()) {
    case 'T': factor = 1e12; break;
    case 'G': factor = 1e9; break;
    case 'M': factor = 1e6; break;
    case 'k': factor = 1e3; break;
    case 'c': factor = 1e-2; break;
    case 'm': factor = 1e-3; break;
    case 'u': factor = 1e-6; break;
    case 'n': factor = 1e-9; break;
    case 'p': factor = 1e-12; break;
    case 'f': factor = 1e-15; break;
    default: factor = 1.0; break;
    }
  }
  const double value = number * factor;
  if (!qIsFinite(value)) return 0.0;
  *ok = true;
  return value;
}

bool altawrParseOptQuantity(const QString& rawToken, const QString& baseSuffix,
                            AltawrOptQuantity* out, QString* errorDetail)
{
  QString token = rawToken;
  token.remove(QLatin1Char(' '));

  int position = 0;
  if (position < token.size() &&
      (token.at(position) == QLatin1Char('+') ||
       token.at(position) == QLatin1Char('-'))) {
    ++position;
  }
  int digits = 0;
  while (position < token.size() && token.at(position).isDigit()) {
    ++position;
    ++digits;
  }
  if (position < token.size() && token.at(position) == QLatin1Char('.')) {
    ++position;
    while (position < token.size() && token.at(position).isDigit()) {
      ++position;
      ++digits;
    }
  }
  if (digits == 0) {
    *errorDetail = QObject::tr("'%1' is not a number").arg(rawToken.trimmed());
    return false;
  }
  if (position < token.size() &&
      (token.at(position) == QLatin1Char('e') ||
       token.at(position) == QLatin1Char('E'))) {
    int exponentEnd = position + 1;
    if (exponentEnd < token.size() &&
        (token.at(exponentEnd) == QLatin1Char('+') ||
         token.at(exponentEnd) == QLatin1Char('-'))) {
      ++exponentEnd;
    }
    int exponentDigits = 0;
    while (exponentEnd < token.size() && token.at(exponentEnd).isDigit()) {
      ++exponentEnd;
      ++exponentDigits;
    }
    if (exponentDigits > 0) position = exponentEnd;
  }

  bool numberOk = false;
  const double number = token.left(position).toDouble(&numberOk);
  const QString tail = token.mid(position);
  double factor = 1.0;
  QString prefix;
  if (!tail.isEmpty()) {
    switch (tail.at(0).toLatin1()) {
    case 'T': factor = 1e12; break;
    case 'G': factor = 1e9; break;
    case 'M': factor = 1e6; break;
    case 'k': factor = 1e3; break;
    case 'c': factor = 1e-2; break;
    case 'm': factor = 1e-3; break;
    case 'u': factor = 1e-6; break;
    case 'n': factor = 1e-9; break;
    case 'p': factor = 1e-12; break;
    case 'f': factor = 1e-15; break;
    default:
      *errorDetail = QObject::tr("'%1' does not start with a known SI prefix")
                         .arg(rawToken.trimmed());
      return false;
    }
    prefix = tail.at(0);
    const QString unitTail = tail.mid(1);
    if (!unitTail.isEmpty() &&
        unitTail.compare(baseSuffix, Qt::CaseInsensitive) != 0) {
      *errorDetail = QObject::tr("'%1' carries unit \"%2\", but the parameter "
                                 "unit is \"%3\"")
                         .arg(rawToken.trimmed(), unitTail, baseSuffix);
      return false;
    }
  }
  const double si = number * factor;
  if (!qIsFinite(number) || !qIsFinite(si)) {
    *errorDetail = QObject::tr("'%1' is not a finite quantity")
                       .arg(rawToken.trimmed());
    return false;
  }
  out->displayValue = number;
  out->prefixFactor = factor;
  out->siValue = si;
  out->prefix = prefix;
  return true;
}

namespace {
// Defined below (after the snapshot helpers): the table lookup shared by
// the certified and the qucsator target lookups.
const AltawrOptTarget* optTargetForMark(const QString& model,
                                        const QString& parameter,
                                        bool certifiedOnly);
} // namespace

const AltawrOptTarget* altawrOptTargetForMark(const QString& model,
                                              const QString& parameter)
{
  return optTargetForMark(model, parameter, true);
}

// The qucsator engine's lookup: every registered marking, certified or not.
const AltawrOptTarget* altawrQucsatorOptTargetForMark(const QString& model,
                                                       const QString& parameter)
{
  return optTargetForMark(model, parameter, false);
}

QStringList altawrOptProfilePropertyNames(const QString& model)
{
  return optProfilePropertyNames(model);
}

namespace {

// The registered marking target of a (model, parameter) pair — every entry
// of the marking table, certified or not — or nullptr when the pair names
// no marking. certifiedOnly restricts the lookup to the certified profile.
const AltawrOptTarget* optTargetForMark(const QString& model,
                                        const QString& parameter,
                                        bool certifiedOnly)
{
  static const QList<AltawrOptTarget> targets = [] {
    QList<AltawrOptTarget> list;
    for (const QString& key : QStringList{QLatin1String(InductorModel),
                                          QLatin1String(CapacitorModel),
                                          QLatin1String(ResistorModel),
                                          QLatin1String(MlinModel),
                                          QLatin1String(CoaxModel)}) {
      for (const AltawrOptMarking& marking : optMarkingsOf(key)) {
        list.append(AltawrOptTarget{key, QLatin1String(marking.parameter),
                                    QLatin1String(marking.unitSuffix),
                                    marking.certified});
      }
    }
    return list;
  }();
  for (const AltawrOptTarget& candidate : targets) {
    if (candidate.model == model && candidate.parameter == parameter &&
        (!certifiedOnly || candidate.certified)) {
      return &candidate;
    }
  }
  return nullptr;
}

} // namespace

bool altawrParseCanonicalElements(const QString& jsonText,
                                  QList<AltawrCanonicalElement>* elements,
                                  QString* error)
{
  const QByteArray utf8 = jsonText.toUtf8();
  QJsonParseError jsonError{};
  const QJsonDocument document = QJsonDocument::fromJson(utf8, &jsonError);
  if (document.isNull()) {
    *error = QObject::tr("JSON parse error at offset %1: %2")
                 .arg(jsonError.offset)
                 .arg(jsonError.errorString());
    return false;
  }
  if (!document.isObject()) {
    *error = QObject::tr("JSON top level must be an object");
    return false;
  }
  const QJsonValue circuitValue = document.object().value(QLatin1String("circuit"));
  if (!circuitValue.isObject()) {
    *error = QObject::tr("canonical JSON path circuit: expected an object");
    return false;
  }
  const QJsonValue elementsValue =
      circuitValue.toObject().value(QLatin1String("elements"));
  if (!elementsValue.isArray()) {
    *error = QObject::tr("canonical JSON path circuit.elements: expected an array");
    return false;
  }
  const QJsonArray elementArray = elementsValue.toArray();

  for (int index = 0; index < elementArray.size(); ++index) {
    const QString elementPath =
        QStringLiteral("circuit.elements[%1]").arg(index);
    const QJsonValue item = elementArray.at(index);
    if (!item.isObject()) {
      *error = QObject::tr("canonical JSON path %1: expected an object")
                   .arg(elementPath);
      return false;
    }
    const QJsonObject object = item.toObject();

    AltawrCanonicalElement element;
    const QJsonValue id = object.value(QLatin1String("id"));
    if (!id.isString() || id.toString().isEmpty()) {
      *error = QObject::tr("canonical JSON path %1.id: expected a non-empty string")
                   .arg(elementPath);
      return false;
    }
    element.id = id.toString();
    const QJsonValue kind = object.value(QLatin1String("kind"));
    if (!kind.isString() || kind.toString().isEmpty()) {
      *error = QObject::tr("canonical JSON path %1.kind: expected a non-empty string")
                   .arg(elementPath);
      return false;
    }
    element.kind = kind.toString();

    const QJsonValue parameters = object.value(QLatin1String("parameters"));
    if (!parameters.isArray()) {
      *error = QObject::tr("canonical JSON path %1.parameters: expected an array")
                   .arg(elementPath);
      return false;
    }
    const QJsonArray parameterArray = parameters.toArray();
    for (int j = 0; j < parameterArray.size(); ++j) {
      const QString parameterPath =
          QStringLiteral("%1.parameters[%2]").arg(elementPath).arg(j);
      const QJsonValue parameterValue = parameterArray.at(j);
      if (!parameterValue.isObject()) {
        *error = QObject::tr("canonical JSON path %1: expected an object")
                     .arg(parameterPath);
        return false;
      }
      const QJsonObject parameterObject = parameterValue.toObject();
      AltawrCanonicalParameter parameter;
      const QJsonValue name = parameterObject.value(QLatin1String("name"));
      if (!name.isString() || name.toString().isEmpty()) {
        *error = QObject::tr("canonical JSON path %1.name: expected a non-empty string")
                     .arg(parameterPath);
        return false;
      }
      parameter.name = name.toString();
      const QJsonValue value = parameterObject.value(QLatin1String("value"));
      if (!value.isObject()) {
        *error = QObject::tr("canonical JSON path %1.value: expected an object")
                     .arg(parameterPath);
        return false;
      }
      const QJsonObject valueObject = value.toObject();
      const QJsonValue type = valueObject.value(QLatin1String("type"));
      if (!type.isString()) {
        *error = QObject::tr("canonical JSON path %1.type: expected a string")
                     .arg(parameterPath);
        return false;
      }
      parameter.valueType = type.toString();
      // The schema unit belongs to the numeric spellings only: integer and
      // real values carry a unit, text and boolean values do not (e.g. the
      // MLIN MSUB substrate reference). Unknown extra keys stay tolerated.
      if (parameter.valueType == QLatin1String("real") ||
          parameter.valueType == QLatin1String("integer")) {
        const QJsonValue unit = valueObject.value(QLatin1String("unit"));
        if (!unit.isString()) {
          *error = QObject::tr("canonical JSON path %1.unit: expected a string")
                       .arg(parameterPath);
          return false;
        }
        parameter.unit = unit.toString();
      }
      const QJsonValue number = valueObject.value(QLatin1String("value"));
      if (number.isDouble()) {
        parameter.siValue = number.toDouble();
        parameter.siValid = qIsFinite(parameter.siValue);
      }

      // The values this import consumes (the L/C/R parameters of an
      // inductor/capacitor/resistor element and the W/L parameters of an
      // mlin element) must be finite SI reals in the schema unit, exactly as
      // the export writes them. Anything else is structural damage and fails
      // fast, naming the JSON path.
      const KindMapping* mapping = kindMapping(element.kind);
      if (mapping != nullptr) {
        for (const ParameterMapping& consumed : mapping->parameters) {
          if (parameter.name != QLatin1String(consumed.parameter)) continue;
          if (parameter.valueType != QLatin1String("real") || !parameter.siValid) {
            *error = QObject::tr("canonical JSON path %1.value: expected a finite "
                                 "real number for the \"%2\" parameter of a %3")
                         .arg(parameterPath, parameter.name, element.kind);
            return false;
          }
          if (parameter.unit != QLatin1String(consumed.unit)) {
            *error = QObject::tr("canonical JSON path %1.value: unit \"%2\" is not "
                                 "valid for the \"%3\" parameter of a %4 (expected "
                                 "\"%5\")")
                         .arg(parameterPath, parameter.unit, parameter.name,
                              element.kind, QLatin1String(consumed.unit));
            return false;
          }
        }
      }
      element.parameters.append(parameter);
    }
    elements->append(element);
  }
  return true;
}

bool altawrCanonicalSiValueEquals(double a, double b)
{
  return a == b;
}

AltawrImportPlan altawrPlanCanonicalImport(
    const QList<AltawrCanonicalElement>& elements,
    const QList<AltawrComponentSnapshot>& components)
{
  QHash<QString, const AltawrComponentSnapshot*> byName;
  byName.reserve(components.size());
  for (const AltawrComponentSnapshot& component : components) {
    if (!byName.contains(component.name)) {
      byName.insert(component.name, &component);
    }
  }

  AltawrImportPlan plan;
  for (const AltawrCanonicalElement& element : elements) {
    const KindMapping* mapping = kindMapping(element.kind);
    if (!mapping) {
      plan.unmatched.append(
          {element.id, element.kind,
           QObject::tr("element kind \"%1\" has no Qucs-S component counterpart")
               .arg(element.kind)});
      continue;
    }
    const QString expectedModel = QLatin1String(mapping->model);

    const AltawrComponentSnapshot* component = byName.value(element.id, nullptr);
    if (!component) {
      plan.unmatched.append(
          {element.id, element.kind,
           QObject::tr("no schematic component named \"%1\"").arg(element.id)});
      continue;
    }
    if (component->model != expectedModel) {
      plan.unmatched.append(
          {element.id, element.kind,
           QObject::tr("component \"%1\" has model \"%2\", but element kind "
                       "\"%3\" requires model \"%4\"")
               .arg(component->name, component->model, element.kind,
                    expectedModel)});
      continue;
    }

    for (const ParameterMapping& mappingParameter : mapping->parameters) {
      const QString propertyName = QLatin1String(mappingParameter.parameter);
      const QString unitSuffix = QLatin1String(mappingParameter.unitSuffix);
      const AltawrCanonicalParameter* target = nullptr;
      for (const AltawrCanonicalParameter& parameter : element.parameters) {
        if (parameter.name == propertyName) {
          target = &parameter;
          break;
        }
      }
      const auto notMatched = [&](const QString& reason) {
        plan.unmatched.append({element.id, element.kind, reason});
      };
      if (!target) {
        notMatched(QObject::tr("element carries no \"%1\" parameter")
                       .arg(propertyName));
        break;
      }
      // The parser already guarantees a finite SI real for the consumed
      // parameter; the certified importer additionally demands positivity.
      if (!qIsFinite(target->siValue) || target->siValue <= 0.0) {
        notMatched(QObject::tr("\"%1\" value must be positive and finite")
                       .arg(propertyName));
        break;
      }
      bool parseOk = false;
      const double oldSi =
          altawrParseQucsQuantity(component->properties.value(propertyName), &parseOk);
      if (parseOk && altawrCanonicalSiValueEquals(oldSi, target->siValue)) {
        continue; // value is identical; leave the property string untouched
      }
      AltawrValueUpdate update;
      update.componentName = component->name;
      update.propertyName = propertyName;
      update.propertyIndex = mappingParameter.propertyIndex;
      update.expectedModel = expectedModel;
      update.oldValue = component->properties.value(propertyName);
      update.siValue = target->siValue;
      update.newValue = altawrFormatCanonicalSiValue(target->siValue, unitSuffix);
      plan.updates.append(update);
    }
  }
  return plan;
}

QString altawrFormatCanonicalSiValue(double siValue, const QString& unitSuffix)
{
  double mantissa = siValue;
  double prefixFactor = 1.0;
  QChar prefix;
  const double absValue = std::fabs(siValue);
  if (absValue > 1e-20) {
    double calibration = std::log10(absValue) / 3.0;
    if (calibration < -0.2) calibration -= 0.98;
    const int exponent = static_cast<int>(calibration);
    if (exponent >= -5 && exponent <= 4) {
      static const char letters[10] = {'f', 'p', 'n', 'u', 'm',
                                       '\0', 'k', 'M', 'G', 'T'};
      const char letter = letters[exponent + 5];
      if (letter != '\0') {
        prefix = QLatin1Char(letter);
        prefixFactor = std::pow(10.0, 3.0 * exponent);
        mantissa = siValue / prefixFactor;
      }
    }
  }
  // Shortest human-readable mantissa whose parse-back (mantissa string
  // times the prefix factor, exactly the way Qucs-S misc::str2num and the
  // altawr core parseQuantity read a property value) reproduces siValue, so
  // an optimized value never shifts on its way through the schematic file.
  QString number;
  for (int precision = 6; precision <= 17; ++precision) {
    const QString candidate = QString::number(mantissa, 'g', precision);
    if (candidate.toDouble() * prefixFactor == siValue) {
      number = candidate;
      break;
    }
  }
  if (number.isEmpty()) {
    // Round-trip the mantissa itself (guaranteed by 17 significant digits);
    // re-parsing may then differ from siValue by at most one ulp.
    for (int precision = 1; precision <= 17; ++precision) {
      number = QString::number(mantissa, 'g', precision);
      if (number.toDouble() == mantissa) break;
    }
  }
  QString result = number;
  result += QLatin1Char(' ');
  if (!prefix.isNull()) result += prefix;
  result += unitSuffix;
  return result;
}

bool altawrSnapshotsFromSchematicText(const QString& schText,
                                      QList<AltawrComponentSnapshot>* out,
                                      QString* error)
{
  const QStringList lines = schText.split(QLatin1Char('\n'));
  bool insideComponents = false;
  int lineNumber = 0;
  for (const QString& line : lines) {
    ++lineNumber;
    const QString trimmed = line.trimmed();
    if (!insideComponents) {
      if (trimmed == QLatin1String("<Components>")) insideComponents = true;
      continue;
    }
    if (trimmed == QLatin1String("</Components>")) break;
    if (trimmed.isEmpty()) continue;

    QList<AltawrTextToken> tokens;
    QString tokenError;
    if (!altawrTokenizeRecordLine(line, &tokens, &tokenError)) {
      *error = QObject::tr("schematic line %1: %2")
                   .arg(lineNumber)
                   .arg(tokenError);
      return false;
    }
    if (tokens.size() < 9) {
      *error = QObject::tr("schematic line %1: component record has fewer "
                           "than nine common fields")
                   .arg(lineNumber);
      return false;
    }

    AltawrComponentSnapshot snapshot;
    snapshot.model = tokens.at(0).value;
    snapshot.name = tokens.at(1).value;

    QList<QString> names;
    int markingPairs = 0; // trailing AltAWR marking pairs saved by this fork
    // The registered Opt-capable models (the marking table): their upstream
    // property profile names the positional pairs; other models are
    // snapshotted with an empty property map.
    names = optProfilePropertyNames(snapshot.model);
    if (!names.isEmpty()) {
      markingPairs = optMarkingsOf(snapshot.model).size();
      if (snapshot.model == QLatin1String(MlinModel) && tokens.size() - 9 < 14) {
        // TranModel is saved only by versions that know the property
        // (Component::save writes all of Props, legacy files stop at Temp).
        names.removeLast();
      }
    }
    if (!names.isEmpty()) {
      const int propertyTokens = tokens.size() - 9;
      const int expectedTokens = names.size() * 2;
      const int extraTokens = propertyTokens - expectedTokens;
      const QList<AltawrOptMarking>& markings = optMarkingsOf(snapshot.model);
      if (extraTokens == 2) {
        // One trailing extra pair: the first AltAWR marking property ("Opt").
        names.append(QLatin1String(markings.at(0).marking));
      } else if (extraTokens == 4 && markingPairs == 2) {
        // Two trailing extra pairs, in save order (MLIN: "Opt" (W) and
        // "OptL" (L); COAX: "Opt" (L) and "OptD" (D)).
        names.append(QLatin1String(markings.at(0).marking));
        names.append(QLatin1String(markings.at(1).marking));
      } else if (extraTokens != 0) {
        *error = QObject::tr("schematic line %1: component \"%2\" has %3 "
                             "property tokens, expected %4")
                     .arg(lineNumber)
                     .arg(snapshot.name)
                     .arg(propertyTokens)
                     .arg(expectedTokens);
        return false;
      }
      for (int k = 0; k < names.size(); ++k) {
        snapshot.properties.insert(names.at(k),
                                   tokens.at(9 + 2 * k).value);
      }
    }
    out->append(snapshot);
  }
  if (!insideComponents) {
    *error = QObject::tr("schematic text has no <Components> section");
    return false;
  }
  return true;
}

bool altawrApplyPlanToSchematicText(const QString& schText,
                                    const AltawrImportPlan& plan,
                                    QString* outText, QString* error)
{
  if (plan.updates.isEmpty()) {
    *outText = schText;
    return true;
  }

  QHash<QString, const AltawrValueUpdate*> pending;
  pending.reserve(plan.updates.size());
  for (const AltawrValueUpdate& update : plan.updates) {
    if (!pending.contains(update.componentName)) {
      pending.insert(update.componentName, &update);
    }
  }

  QStringList lines = schText.split(QLatin1Char('\n'));
  bool insideComponents = false;
  int lineNumber = 0;
  for (QString& line : lines) {
    ++lineNumber;
    const QString trimmed = line.trimmed();
    if (!insideComponents) {
      if (trimmed == QLatin1String("<Components>")) insideComponents = true;
      continue;
    }
    if (trimmed == QLatin1String("</Components>")) break;
    if (trimmed.isEmpty()) continue;

    QList<AltawrTextToken> tokens;
    QString tokenError;
    if (!altawrTokenizeRecordLine(line, &tokens, &tokenError)) {
      *error = QObject::tr("schematic line %1: %2")
                   .arg(lineNumber)
                   .arg(tokenError);
      return false;
    }
    if (tokens.size() < 9) continue;
    const QString name = tokens.at(1).value;
    if (!pending.contains(name)) continue;

    const AltawrValueUpdate* update = pending.value(name);
    // The plan carries the expected component model (the identity contract of
    // the export), so the "L" property of an MLIN no longer collides with the
    // "L" property of an inductor: the value token sits at the property's own
    // position (9 + 2*index) in the record and the model must match exactly.
    if (tokens.at(0).value != update->expectedModel) {
      *error = QObject::tr("schematic line %1: component \"%2\" has model "
                           "\"%3\", planned model \"%4\"")
                   .arg(lineNumber)
                   .arg(name)
                   .arg(tokens.at(0).value)
                   .arg(update->expectedModel);
      return false;
    }
    const int valueTokenIndex = 9 + 2 * update->propertyIndex;
    if (tokens.size() < valueTokenIndex + 1 ||
        !tokens.at(valueTokenIndex).quoted) {
      *error = QObject::tr("schematic line %1: component \"%2\" has no quoted "
                           "\"%3\" property value to replace")
                   .arg(lineNumber)
                   .arg(name)
                   .arg(update->propertyName);
      return false;
    }
    const AltawrTextToken valueToken = tokens.at(valueTokenIndex);
    line.remove(valueToken.begin, valueToken.end - valueToken.begin);
    line.insert(valueToken.begin, quotedPropertyValue(update->newValue));
    pending.remove(name);
  }

  if (!pending.isEmpty()) {
    *error = QObject::tr("component \"%1\" from the import plan is not "
                         "present in the schematic")
                 .arg(pending.constBegin().key());
    return false;
  }
  *outText = lines.join(QLatin1Char('\n'));
  return true;
}

// ---- AltAWR "Opt" optimization marking (export side) ----

bool altawrExtractOptMarks(const QString& schText, QString* strippedText,
                           QList<AltawrOptMark>* marks, QString* error)
{
  // The marking table is the single registry: the pairs after the model's
  // upstream property profile (profilePairs = the profile's size) are the
  // AltAWR marking properties in save order, each naming the parameter it
  // marks (the 0-based index of that parameter's pair in the profile).
  // Models outside the table pass through untouched.
  QStringList outLines = schText.split(QLatin1Char('\n'));
  bool insideComponents = false;
  int lineNumber = 0;
  for (QString& line : outLines) {
    ++lineNumber;
    const QString trimmed = line.trimmed();
    if (!insideComponents) {
      if (trimmed == QLatin1String("<Components>")) insideComponents = true;
      continue;
    }
    if (trimmed == QLatin1String("</Components>")) break;
    if (trimmed.isEmpty()) continue;

    QList<AltawrTextToken> tokens;
    QString tokenError;
    if (!altawrTokenizeRecordLine(line, &tokens, &tokenError)) {
      *error = QObject::tr("schematic line %1: %2")
                   .arg(lineNumber)
                   .arg(tokenError);
      return false;
    }
    if (tokens.size() < 9) continue;
    const QString model = tokens.at(0).value;
    const QStringList profile = optProfilePropertyNames(model);
    const QList<AltawrOptMarking>& markings = optMarkingsOf(model);
    if (profile.isEmpty() || markings.isEmpty()) continue;
    const int profilePairs = profile.size();
    const int extraTokens = tokens.size() - 9 - 2 * profilePairs;
    if (extraTokens <= 0 || extraTokens % 2 != 0) continue; // no marking pair
    const int markingPairs = extraTokens / 2;
    if (markingPairs > markings.size()) continue;

    for (int index = 0; index < markingPairs; ++index) {
      const AltawrOptMarking& marking = markings.at(index);
      AltawrOptMark mark;
      mark.componentName = tokens.at(1).value;
      mark.model = model;
      mark.parameterName = QLatin1String(marking.parameter);
      mark.propertyText =
          tokens.at(9 + 2 * profile.indexOf(mark.parameterName)).value;
      mark.optText = tokens.at(9 + 2 * (profilePairs + index)).value;
      marks->append(mark);
    }

    // Strip the trailing marking pairs so the text matches the upstream
    // property profile; then trim the separator space that preceded them.
    const AltawrTextToken& firstValueToken = tokens.at(9 + 2 * profilePairs);
    const AltawrTextToken& lastDisplayToken = tokens.at(tokens.size() - 1);
    line.remove(firstValueToken.begin,
                lastDisplayToken.end - firstValueToken.begin);
    int cut = firstValueToken.begin;
    while (cut > 0 && line.at(cut - 1).isSpace()) --cut;
    line.remove(cut, firstValueToken.begin - cut);
  }
  if (!insideComponents) {
    *error = QObject::tr("schematic text has no <Components> section");
    return false;
  }
  *strippedText = outLines.join(QLatin1Char('\n'));
  return true;
}

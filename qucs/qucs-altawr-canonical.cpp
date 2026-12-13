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
constexpr char InductorParameter[] = "L";
constexpr char CapacitorParameter[] = "C";
constexpr char HenryUnit[] = "henry";
constexpr char FaradUnit[] = "farad";

struct TextToken {
  QString value;
  bool quoted = false;
  int begin = 0; // token span in the line, including the quotes when quoted
  int end = 0;
};

// Tokenizes one angle-bracket record of a Qucs-S schematic file, tracking
// token spans so a single quoted value can be replaced without touching any
// other byte. Quoting discipline mirrors the altawr core importer; quoted
// values are unescaped like QucsApp's Component::load does.
bool tokenizeRecordLine(const QString& line, QList<TextToken>* tokens,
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
      tokens->append(TextToken{value, true, valueBegin - 1, position});
    } else {
      const int tokenBegin = position;
      while (position < bodyEnd && !line.at(position).isSpace()) {
        if (line.at(position) == QLatin1Char('"')) {
          *error = QObject::tr("unexpected quote in unquoted field");
          return false;
        }
        ++position;
      }
      tokens->append(TextToken{line.mid(tokenBegin, position - tokenBegin),
                               false, tokenBegin, position});
    }
  }
  return true;
}

// Escapes a property value like Component::save does before quoting it.
QString quotedPropertyValue(const QString& value)
{
  QString escaped = value;
  escaped.replace(QLatin1String("\n"), QLatin1String("\\n"));
  escaped.replace(QLatin1String("\""), QLatin1String("''"));
  return QLatin1Char('"') + escaped + QLatin1Char('"');
}

// Parses a Qucs-S quantity string such as "15.53 nH", "9.596 pF" or "1e-08"
// into SI (the same grammar misc::str2num accepts: number, optional SI prefix
// letter, arbitrary unit tail).
double parseQucsQuantity(const QString& raw, bool* ok)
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

QString expectedUnitForKind(const QString& kind)
{
  if (kind == QLatin1String("inductor")) return QLatin1String(HenryUnit);
  if (kind == QLatin1String("capacitor")) return QLatin1String(FaradUnit);
  return QString();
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
    const QString expectedUnit = expectedUnitForKind(element.kind);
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
      const QJsonValue unit = valueObject.value(QLatin1String("unit"));
      if (!unit.isString()) {
        *error = QObject::tr("canonical JSON path %1.unit: expected a string")
                     .arg(parameterPath);
        return false;
      }
      parameter.unit = unit.toString();
      const QJsonValue number = valueObject.value(QLatin1String("value"));
      if (number.isDouble()) {
        parameter.siValue = number.toDouble();
        parameter.siValid = qIsFinite(parameter.siValue);
      }

      // The value this import consumes (the L/C parameter of an
      // inductor/capacitor element) must be a finite SI real in the schema
      // unit, exactly as the export writes it. Anything else is structural
      // damage and fails fast, naming the JSON path.
      const bool isConsumed =
          !expectedUnit.isEmpty() &&
          parameter.name ==
              QLatin1String(element.kind == QLatin1String("inductor")
                                ? InductorParameter
                                : CapacitorParameter);
      if (isConsumed) {
        if (parameter.valueType != QLatin1String("real") || !parameter.siValid) {
          *error = QObject::tr("canonical JSON path %1.value: expected a finite "
                               "real number for the \"%2\" parameter of a %3")
                       .arg(parameterPath, parameter.name, element.kind);
          return false;
        }
        if (parameter.unit != expectedUnit) {
          *error = QObject::tr("canonical JSON path %1.value: unit \"%2\" is not "
                               "valid for the \"%3\" parameter of a %4 (expected "
                               "\"%5\")")
                       .arg(parameterPath, parameter.unit, parameter.name,
                            element.kind, expectedUnit);
          return false;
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
    const QString expectedUnit = expectedUnitForKind(element.kind);
    if (expectedUnit.isEmpty()) {
      plan.unmatched.append(
          {element.id, element.kind,
           QObject::tr("element kind \"%1\" has no Qucs-S component counterpart")
               .arg(element.kind)});
      continue;
    }
    const bool inductor = element.kind == QLatin1String("inductor");
    const QString propertyName =
        QLatin1String(inductor ? InductorParameter : CapacitorParameter);
    const QString expectedModel =
        QLatin1String(inductor ? InductorModel : CapacitorModel);
    const QString unitSuffix = inductor ? QStringLiteral("H")
                                        : QStringLiteral("F");

    const AltawrCanonicalParameter* target = nullptr;
    for (const AltawrCanonicalParameter& parameter : element.parameters) {
      if (parameter.name == propertyName) {
        target = &parameter;
        break;
      }
    }
    if (!target) {
      plan.unmatched.append(
          {element.id, element.kind,
           QObject::tr("element carries no \"%1\" parameter").arg(propertyName)});
      continue;
    }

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

    // The parser already guarantees a finite SI real for the consumed
    // parameter; the certified importer additionally demands positivity.
    if (!qIsFinite(target->siValue) || target->siValue <= 0.0) {
      plan.unmatched.append(
          {element.id, element.kind,
           QObject::tr("\"%1\" value must be positive and finite")
               .arg(propertyName)});
      continue;
    }

    bool parseOk = false;
    const double oldSi =
        parseQucsQuantity(component->properties.value(propertyName), &parseOk);
    if (parseOk && altawrCanonicalSiValueEquals(oldSi, target->siValue)) {
      continue; // value is identical; leave the property string untouched
    }
    AltawrValueUpdate update;
    update.componentName = component->name;
    update.propertyName = propertyName;
    update.oldValue = component->properties.value(propertyName);
    update.siValue = target->siValue;
    update.newValue = altawrFormatCanonicalSiValue(target->siValue, unitSuffix);
    plan.updates.append(update);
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

    QList<TextToken> tokens;
    QString tokenError;
    if (!tokenizeRecordLine(line, &tokens, &tokenError)) {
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
    if (snapshot.model == QLatin1String(InductorModel)) {
      names = {QLatin1String(InductorParameter), QStringLiteral("I")};
    } else if (snapshot.model == QLatin1String(CapacitorModel)) {
      names = {QLatin1String(CapacitorParameter), QStringLiteral("V"),
               QStringLiteral("Symbol")};
    }
    if (!names.isEmpty()) {
      const int propertyTokens = tokens.size() - 9;
      if (propertyTokens != names.size() * 2) {
        *error = QObject::tr("schematic line %1: component \"%2\" has %3 "
                             "property tokens, expected %4")
                     .arg(lineNumber)
                     .arg(snapshot.name)
                     .arg(propertyTokens)
                     .arg(names.size() * 2);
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

    QList<TextToken> tokens;
    QString tokenError;
    if (!tokenizeRecordLine(line, &tokens, &tokenError)) {
      *error = QObject::tr("schematic line %1: %2")
                   .arg(lineNumber)
                   .arg(tokenError);
      return false;
    }
    if (tokens.size() < 9) continue;
    const QString name = tokens.at(1).value;
    if (!pending.contains(name)) continue;

    const AltawrValueUpdate* update = pending.value(name);
    const QString plannedModel = update->propertyName == QLatin1String("L")
                                     ? QLatin1String(InductorModel)
                                     : QLatin1String(CapacitorModel);
    if (tokens.at(0).value != plannedModel) {
      *error = QObject::tr("schematic line %1: component \"%2\" has model "
                           "\"%3\", planned model \"%4\"")
                   .arg(lineNumber)
                   .arg(name)
                   .arg(tokens.at(0).value)
                   .arg(plannedModel);
      return false;
    }
    if (tokens.size() < 11 || !tokens.at(9).quoted) {
      *error = QObject::tr("schematic line %1: component \"%2\" has no quoted "
                           "\"%3\" property value to replace")
                   .arg(lineNumber)
                   .arg(name)
                   .arg(update->propertyName);
      return false;
    }
    const TextToken valueToken = tokens.at(9);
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

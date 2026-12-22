/***************************************************************************
                           qucs-altawr-sync.cpp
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

// See qucs-altawr-sync.hpp for the design. Implementation notes:
// - The merge keeps the canonical members the page does not own (variables,
//   equations, project, analysis, reference impedance) untouched, so the
//   fixed-order core writer reproduces their exact bytes.
// - The value comparison is relative 1e-12: the page text carries ~15
//   significant digits of a full-precision canonical value, so a pure
//   save round-trip never rewrites the canonical (the "no-edit sync is
//   byte-identical" contract of altawr_sync_test).
// - The expression-driven re-resolution follows the certified e2e spelling:
//   display = evaluateExpression(metadata.expression, scope),
//   si = display * (currentSi / currentDisplay).

#include "qucs-altawr-sync.hpp"
#include "qucs-altawr-canonical.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QtGlobal>

#include <algorithm>
#include <cmath>
#include <map>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include <core/canonical_json_importer.hpp>
#include <core/circuit.hpp>
#include <core/expression.hpp>
#include <core/qucs_s_importer.hpp>

namespace {

// The qucs multi-line escape decode (misc::convert2Unicode's exact order:
// the hex forms, then the newline escapes, then the backslashes) --
// inlined because the GUI-free sync module links without the qucs misc
// object.
void decodeQucsText(QString& text)
{
  int i = 0;
  while((i = text.indexOf(QStringLiteral("\\x"), i)) >= 0) {
    const QString n = text.mid(i, 6);
    bool ok = false;
    const ushort ch = n.mid(2).toUShort(&ok, 16);
    if(ok) text.replace(n, QChar(ch));
    i++;
  }
  text.replace(QStringLiteral("\\n"), QStringLiteral("\n"));
  text.replace(QStringLiteral("\\\\"),
               QStringLiteral("\\"));
}

// The core vocabulary (the fork's own Schematic and Equation component
// class keep their bare names; those two spellings stay qualified).
using namespace altawr::core;

// The base value of one parameter (a Text fallback when the name is absent;
// the caller only uses it when the element carries the parameter).
altawr::core::Value baseParameterValue(const Element& element, const std::string& name)
{
  for (const Parameter& parameter : element.parameters)
    if (parameter.name == name) return parameter.value;
  return altawr::core::Value{altawr::core::Text{}};
}

// The page value vs the canonical value: equal when both are the same typed
// number inside a relative 1e-12 (the ~15-digit page spelling of a
// full-precision canonical value never counts as an edit); text and
// booleans compare exactly.
bool sameValue(const altawr::core::Value& lhs, const altawr::core::Value& rhs)
{
  if (const auto* l = std::get_if<altawr::core::Real>(&lhs)) {
    const auto* r = std::get_if<altawr::core::Real>(&rhs);
    if (r == nullptr || l->unit != r->unit) return false;
    if (l->value == r->value) return true;
    // The tolerance is RELATIVE to the compared values. The scale used to be
    // floored at 1.0, which turned it into an absolute 1e-12 in the unit of
    // the value: every capacitor of a pF-scale canonical (SI farads) compared
    // "equal" to any other within 1 pF, so a re-edit of an already literal
    // value (3.5 pF -> 4.5 pF) was taken for the unchanged base value and
    // never reached the circuit (final acceptance 8-D3).
    const double scale = std::max(std::abs(l->value), std::abs(r->value));
    return std::abs(l->value - r->value) <= 1e-12 * scale;
  }
  if (const auto* l = std::get_if<altawr::core::Integer>(&lhs)) {
    const auto* r = std::get_if<altawr::core::Integer>(&rhs);
    return r != nullptr && l->value == r->value && l->unit == r->unit;
  }
  if (const auto* l = std::get_if<altawr::core::Text>(&lhs)) {
    const auto* r = std::get_if<altawr::core::Text>(&rhs);
    return r != nullptr && l->value == r->value;
  }
  if (const auto* l = std::get_if<altawr::core::Boolean>(&lhs)) {
    const auto* r = std::get_if<altawr::core::Boolean>(&rhs);
    return r != nullptr && l->value == r->value;
  }
  return false;
}

void updateDisplayValue(altawr::core::DisplayReal& display, double oldSi, double newSi)
{
  if (display.value != 0.0 && oldSi != 0.0)
    display.value *= newSi / oldSi;
  else {
    display.value = newSi;
    display.unit.clear();
  }
}

// Carries the base metadata of one element over to the re-parsed page
// element (which re-parses with empty metadata): verbatim for unchanged
// values, proportionally updated display for changed ones; the expression
// provenance always stays.
void carryMetadata(const altawr::core::Element& baseElement, altawr::core::Element* pageElement)
{
  for (Parameter& parameter : pageElement->parameters) {
    // The certified page reader re-parses with EMPTY metadata; the base
    // metadata APPENDS here (the carrier of the display entries and the
    // expression provenance).
    if (pageElement->parameter_metadata.size() <
        baseElement.parameter_metadata.size())
      pageElement->parameter_metadata.push_back(
          altawr::core::ParameterMetadata{parameter.name, {}, std::nullopt,
                                          std::nullopt});
    altawr::core::ParameterMetadata* target = nullptr;
    for (altawr::core::ParameterMetadata& metadata : pageElement->parameter_metadata)
      if (metadata.name == parameter.name) target = &metadata;
    const altawr::core::ParameterMetadata* baseMetadata = nullptr;
    for (const altawr::core::ParameterMetadata& metadata : baseElement.parameter_metadata)
      if (metadata.name == parameter.name) baseMetadata = &metadata;
    if (target == nullptr || baseMetadata == nullptr) continue;

    const altawr::core::Value baseValue = baseParameterValue(baseElement, parameter.name);
    if (sameValue(parameter.value, baseValue)) {
      // Unchanged: the canonical keeps BOTH its full-precision value (the
      // page spelling carries ~15-17 digits and a save round-trip would
      // otherwise drift the last bits) and its metadata verbatim.
      parameter.value = baseValue;
      *target = *baseMetadata;
      continue;
    }
    const auto* real = std::get_if<altawr::core::Real>(&parameter.value);
    const auto* baseReal = std::get_if<altawr::core::Real>(&baseValue);
    if (real == nullptr || baseReal == nullptr) continue;
    *target = *baseMetadata;
    // The page now spells a literal in place of the base value (an edit
    // through the property dialog / inspector): the base expression
    // provenance no longer describes this parameter. Kept, it regenerates
    // the OLD value on the way back to AWR - the netlist exporter and the
    // re-render resolve `Param={expression}` from the metadata whenever it
    // is present (fixwave B, acceptance 8-D1: the edit landed only in the
    // presentation while the circuit kept the old expression).
    target->expression.reset();
    updateDisplayValue(target->display, baseReal->value, real->value);
  }
}

// The re-resolved scope builder (see altawrApplyVariablesEdit).
bool buildEditedScope(altawr::core::Schematic& base,
                      const QList<AltawrVariableEdit>& variables,
                      const QList<AltawrVariableEdit>& equations,
                      ExpressionScope* scope, QString* error)
{
  std::vector<altawr::core::Variable> editedVariables = base.variables;
  for (const AltawrVariableEdit& edit : variables) {
    altawr::core::Variable* target = nullptr;
    for (altawr::core::Variable& candidate : editedVariables)
      if (candidate.name == edit.name.toStdString()) target = &candidate;
    if (target == nullptr) {
      *error = QObject::tr("no variable named '%1' in the canonical "
                           "document")
                   .arg(edit.name);
      return false;
    }
    bool ok = false;
    const double number = edit.text.toDouble(&ok);
    if (!ok) {
      *error = QObject::tr("variable '%1': \"%2\" is not a number")
                   .arg(edit.name, edit.text);
      return false;
    }
    if (std::holds_alternative<altawr::core::Real>(target->value)) {
      target->value = altawr::core::Real{number, std::get<altawr::core::Real>(target->value).unit};
    } else if (std::holds_alternative<altawr::core::Integer>(target->value)) {
      target->value =
          altawr::core::Integer{static_cast<std::int64_t>(std::llround(number)),
                                std::get<altawr::core::Integer>(target->value)
                                    .unit};
    } else {
      *error = QObject::tr("variable '%1' is not a number; the text \"%2\" "
                           "cannot replace it")
                   .arg(edit.name, edit.text);
      return false;
    }
  }
  std::vector<altawr::core::Equation> editedEquations = base.equations;
  for (const AltawrVariableEdit& edit : equations) {
    altawr::core::Equation* target = nullptr;
    for (altawr::core::Equation& candidate : editedEquations)
      if (candidate.name == edit.name.toStdString()) target = &candidate;
    if (target == nullptr) {
      *error = QObject::tr("no equation named '%1' in the canonical "
                           "document")
                   .arg(edit.name);
      return false;
    }
    QString expression = edit.text.trimmed();
    if (!expression.isEmpty() && !expression.startsWith(QLatin1Char('{')))
      expression = QLatin1Char('{') + expression + QLatin1Char('}');
    target->expression = expression.toStdString();
  }
  *scope = altawr::core::buildExpressionScope(editedVariables, editedEquations);
  // The edited lists REPLACE the model members (the caller writes the
  // canonical from this model).
  base.variables = std::move(editedVariables);
  base.equations = std::move(editedEquations);
  return true;
}

// Re-resolves every expression-driven parameter against the scope; a
// referenced failure (or any evaluator error) is a named error -- the
// caller leaves the canonical untouched.
bool resolveDriven(altawr::core::Schematic* model, const altawr::core::ExpressionScope& scope,
                   QString* error)
{
  for (altawr::core::Element& element : model->circuit.elements) {
    for (altawr::core::ParameterMetadata& metadata : element.parameter_metadata) {
      if (!metadata.expression) continue;
      for (altawr::core::Parameter& parameter : element.parameters) {
        if (parameter.name != metadata.name) continue;
        auto* real = std::get_if<altawr::core::Real>(&parameter.value);
        if (real == nullptr) break;
        try {
          const double evaluated =
              altawr::core::evaluateExpression(*metadata.expression, scope);
          const double perDisplay = metadata.display.value != 0.0
                                        ? real->value / metadata.display.value
                                        : 1.0;
          real->value = evaluated * perDisplay;
          metadata.display.value = evaluated;
        } catch (const std::exception& e) {
          *error = QObject::tr("parameter '%1' of element '%2' does not "
                               "re-resolve: %3")
                       .arg(QString::fromStdString(metadata.name),
                            QString::fromStdString(element.id.value),
                            QString::fromUtf8(e.what()));
          return false;
        }
        break;
      }
    }
  }
  for (altawr::core::ExternalPort& port : model->circuit.external_ports) {
    for (ParameterMetadata& metadata : port.parameter_metadata) {
      if (!metadata.expression) continue;
      try {
        const double evaluated =
            altawr::core::evaluateExpression(*metadata.expression, scope);
        const double perDisplay = metadata.display.value != 0.0
                                      ? port.impedance_ohm /
                                            metadata.display.value
                                      : 1.0;
        port.impedance_ohm = evaluated * perDisplay;
        metadata.display.value = evaluated;
      } catch (const std::exception& e) {
        *error = QObject::tr("parameter '%1' of port '%2' does not "
                             "re-resolve: %3")
                     .arg(QString::fromStdString(metadata.name),
                          QString::fromStdString(port.id.value),
                          QString::fromUtf8(e.what()));
        return false;
      }
      break;
    }
  }
  return true;
}

bool canonicalText(const altawr::core::Schematic& model, QString* outJson, QString* error)
{
  try {
    *outJson = QString::fromStdString(canonical(model));
    return true;
  } catch (const std::exception& e) {
    *error = QObject::tr("cannot write the canonical document: %1")
                 .arg(QString::fromUtf8(e.what()));
    return false;
  }
}

bool parseCanonical(const QString& sidecarText, altawr::core::Schematic* model,
                    QString* error)
{
  try {
    *model = altawr::core::parseCanonicalSchematic(sidecarText.toStdString());
    return true;
  } catch (const std::exception& e) {
    *error = QObject::tr("cannot parse the canonical document: %1")
                 .arg(QString::fromUtf8(e.what()));
    return false;
  }
}

} // namespace

// ---- the page <Text> paintings -------------------------------------------

bool altawrPageTextsFromSchematicText(const QString& schText,
                                      QList<AltawrPageText>* texts,
                                      QString* error)
{
  *texts = QList<AltawrPageText>();

  const QStringList lines = schText.split(QLatin1Char('\n'));
  bool inPaintings = false;
  int index = 0;
  for (const QString& rawLine : lines) {
    ++index;
    const QString line = rawLine.trimmed();
    if (line == QLatin1String("<Paintings>")) {
      inPaintings = true;
      continue;
    }
    if (line == QLatin1String("</Paintings>")) {
      inPaintings = false;
      continue;
    }
    if (!inPaintings) continue;
    if (!line.startsWith(QLatin1String("<Text "))) continue;
    // <Text x y size color rot "text">
    const int firstQuote = line.indexOf(QLatin1Char('"'));
    const int lastQuote = line.lastIndexOf(QLatin1Char('"'));
    if (firstQuote < 0 || lastQuote <= firstQuote) {
      *error = QObject::tr("page line %1: a text painting without text")
                   .arg(index);
      return false;
    }
    const QStringList head =
        line.left(firstQuote).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (head.size() < 6) {
      *error = QObject::tr("page line %1: a malformed text painting")
                   .arg(index);
      return false;
    }
    AltawrPageText pageText;
    pageText.x = head.at(1).toInt();
    pageText.y = head.at(2).toInt();
    pageText.text = line.mid(firstQuote + 1, lastQuote - firstQuote - 1);
    decodeQucsText(pageText.text);
    texts->append(pageText);
  }
  return true;
}

// ---- the project tree rows -------------------------------------------------

// The display text of one canonical typed value (the variables editor's
// spelling: the number plus the unit when it carries one).
namespace {
QString variableValueText(const QJsonObject& value)
{
  const QString type = value.value(QStringLiteral("type")).toString();
  if(type == QLatin1String("integer") || type == QLatin1String("real")) {
    const QJsonValue number = value.value(QStringLiteral("value"));
    if(!number.isDouble()) return QString();
    QString text = QString::number(number.toDouble(), 'g', 15);
    const QString unit = value.value(QStringLiteral("unit")).toString();
    if(!unit.isEmpty() && unit != QLatin1String("none"))
      text += QLatin1Char(' ') + unit;
    return text;
  }
  if(type == QLatin1String("boolean"))
    return value.value(QStringLiteral("value")).toBool()
               ? QStringLiteral("true")
               : QStringLiteral("false");
  if(type == QLatin1String("text"))
    return value.value(QStringLiteral("value")).toString();
  return QString();
}
} // namespace

bool altawrParseVariablesEquations(
    const QString& jsonText, QList<QPair<QString, QString>>* variables,
    QList<QPair<QString, QString>>* equations, QString* error)
{
  *variables = QList<QPair<QString, QString>>();
  *equations = QList<QPair<QString, QString>>();

  QJsonParseError parseError;
  const QJsonDocument document =
      QJsonDocument::fromJson(jsonText.toUtf8(), &parseError);
  if(parseError.error != QJsonParseError::NoError || !document.isObject()) {
    *error = QObject::tr("malformed canonical JSON: %1")
                 .arg(parseError.errorString());
    return false;
  }
  const QJsonObject root = document.object();
  const QJsonArray variablesArray = root.value(QStringLiteral("variables")).toArray();
  for(const QJsonValue& entry : variablesArray) {
    const QJsonObject object = entry.toObject();
    variables->append(
        {object.value(QStringLiteral("name")).toString(),
         variableValueText(
             object.value(QStringLiteral("value")).toObject())});
  }
  const QJsonArray equationsArray = root.value(QStringLiteral("equations")).toArray();
  for(const QJsonValue& entry : equationsArray) {
    const QJsonObject object = entry.toObject();
    equations->append(
        {object.value(QStringLiteral("name")).toString(),
         object.value(QStringLiteral("expression")).toString()});
  }
  return true;
}

// ---- the save sync --------------------------------------------------------

bool altawrSyncCanonicalFromSchematicText(const QString& schText,
                                          const QString& sidecarText,
                                          QString* outJson, QString* error)
{
  altawr::core::Schematic base;
  if (!parseCanonical(sidecarText, &base, error)) return false;
  altawr::core::Schematic page;
  try {
    // The fork-native "Opt" trailing property pairs (R/L/C/MLIN, the
    // element-level optimization marking) must be stripped before the
    // certified reader — the same rule the bridge export applies
    // (altawrCanonicalJsonFromSchematic). The sync path skipped the
    // strip, so ANY save of a page carrying R/L/C elements failed with
    // "wrong number of component properties" and the sidecar silently
    // stayed stale (the acceptance Ctrl+S defect). The extracted marks
    // live in the element properties of the page text; the sync's
    // metadata contract (carry-over from the base document) stays
    // authoritative for parameter_metadata.
    QString strippedText;
    QList<AltawrOptMark> marks;
    QString extractError;
    if (!altawrExtractOptMarks(schText, &strippedText, &marks,
                               &extractError)) {
      *error = extractError;
      return false;
    }
    // The PAGE profile of the certified reader (core PR #129,
    // parseQucsSSchematicPage): the certified reader with ONE lifted gate —
    // a page may carry no .SP record at all. The fork's page renderer spells
    // the explicit-grid canonical (the AWR project sweep, e.g. the
    // 151-point Filt6resT2 list) without an .SP component — the Qucs-S .SP
    // record has no explicit-list form — so the certified-only re-read
    // failed EVERY save of an imported page with "certified profile
    // requires a .SP S-parameter analysis" and the sidecar canonical never
    // updated (the acceptance 8-D1/8-D2 defects, both runs). The page
    // without .SP binds no grid; the sync merge below keeps the sidecar
    // canonical's analysis section (the .SP analyses + the explicit
    // frequency grid) untouched — the page edits merge into the circuit,
    // presentation and annotations exactly as before.
    page = altawr::core::parseQucsSSchematicPage(strippedText.toStdString());
  } catch (const std::exception& e) {
    *error = QObject::tr("the edited page cannot be re-imported by the "
                         "certified page reader: %1")
                 .arg(QString::fromUtf8(e.what()));
    return false;
  }

  // The circuit comes from the page; the parameter metadata of a matching
  // element (same id, same kind) carries over. The page substrate wins when
  // the page carries one.
  std::map<std::string, const Element*> baseElements;
  for (const Element& element : base.circuit.elements)
    baseElements.emplace(element.id.value, &element);
  for (Element& element : page.circuit.elements) {
    const auto found = baseElements.find(element.id.value);
    if (found == baseElements.end() || found->second->kind != element.kind)
      continue;
    carryMetadata(*found->second, &element);
  }
  const std::optional<altawr::core::Substrate> baseSubstrate = base.circuit.substrate;
  base.circuit = page.circuit;
  if (!base.circuit.substrate.has_value())
    base.circuit.substrate = baseSubstrate;

  // The layout comes from the page; the annotations follow the page's text
  // blocks. The provenance heading never becomes one.
  QList<AltawrPageText> pageTexts;
  QString textsError;
  if (!altawrPageTextsFromSchematicText(schText, &pageTexts, &textsError)) {
    *error = textsError;
    return false;
  }
  QList<AltawrPageText> visible;
  for (const AltawrPageText& text : pageTexts)
    if (!text.text.startsWith(QLatin1String("AltAWR canonical import")))
      visible.append(text);

  std::vector<altawr::core::AnnotationPresentation> annotations;
  std::vector<bool> used(static_cast<std::size_t>(visible.size()), false);
  for (const altawr::core::AnnotationPresentation& annotation :
       base.presentation.annotations) {
    const QString baseText = QString::fromStdString(annotation.text);
    int match = -1;
    if (annotation.enabled) {
      for (int i = 0; i < visible.size(); ++i) {
        if (!used[static_cast<std::size_t>(i)] &&
            visible.at(i).text == baseText) {
          match = i;
          break;
        }
      }
    }
    if (match >= 0) {
      used[static_cast<std::size_t>(match)] = true;
      altawr::core::AnnotationPresentation updated = annotation;
      updated.position = altawr::core::Point{visible.at(match).x, visible.at(match).y};
      annotations.push_back(std::move(updated));
    } else if (!annotation.enabled) {
      // The disabled blocks are the alternative saved states; the page
      // never draws them, so their absence from the page is not a deletion.
      annotations.push_back(annotation);
    }
    // an enabled annotation whose text is nowhere on the page: deleted.
  }
  // New text blocks (user-added or text-edited) become new annotations.
  int nextNew = 1;
  for (int i = 0; i < visible.size(); ++i) {
    if (used[static_cast<std::size_t>(i)]) continue;
    altawr::core::AnnotationPresentation added;
    added.id = "text:" + std::to_string(nextNew++);
    added.position = altawr::core::Point{visible.at(i).x, visible.at(i).y};
    added.text = visible.at(i).text.toStdString();
    annotations.push_back(std::move(added));
  }
  // The page layout wins (positions, display flags, the wire re-route), but
  // the AWR-side class of a component is base data: the page reader spells
  // the Qucs-S symbol it re-read (COAXI2 for the legacy COAX class, RCCOAX
  // for the legacy SPfile placeholder), and the exporter back to AWR plus
  // the next page build key on the canonical component_type. For an
  // id-matched component the base type wins (fixwave D2: the wholesale
  // `base.presentation = page.presentation` used to overwrite it).
  std::map<std::string, std::string> baseComponentTypes;
  for (const altawr::core::ComponentPresentation& component :
       base.presentation.components)
    baseComponentTypes.emplace(component.id, component.type);
  base.presentation = page.presentation;
  for (const altawr::core::ComponentPresentation& component :
       page.presentation.components) {
    const auto found = baseComponentTypes.find(component.id);
    if (found == baseComponentTypes.end()) continue;
    // the page component list is already in base.presentation; restore in place
    for (altawr::core::ComponentPresentation& merged :
         base.presentation.components)
      if (merged.id == component.id) merged.type = found->second;
  }
  base.presentation.annotations = std::move(annotations);

  // Everything else (variables/equations/project/analysis/reference
  // impedance) stays in the base model untouched.
  return canonicalText(base, outJson, error);
}

// ---- the variables edit + the dependent re-resolution ---------------------

bool altawrApplyVariablesEdit(const QString& sidecarText,
                              const QList<AltawrVariableEdit>& variables,
                              const QList<AltawrVariableEdit>& equations,
                              QString* outJson, QString* error)
{
  altawr::core::Schematic base;
  if (!parseCanonical(sidecarText, &base, error)) return false;
  altawr::core::ExpressionScope scope;
  if (!buildEditedScope(base, variables, equations, &scope, error))
    return false;
  // The edited entries must evaluate: a broken expression is a named error
  // and the canonical stays untouched.
  for (const AltawrVariableEdit& edit : equations) {
    const auto failure = scope.failures.find(edit.name.toStdString());
    if (failure != scope.failures.end()) {
      *error = QObject::tr("equation '%1' does not evaluate: %2")
                   .arg(edit.name, QString::fromStdString(failure->second));
      return false;
    }
  }
  if (!resolveDriven(&base, scope, error))
    return false;
  return canonicalText(base, outJson, error);
}

bool altawrReresolveDrivenParameters(const QString& sidecarText,
                                     QString* outJson, QString* error)
{
  altawr::core::Schematic base;
  if (!parseCanonical(sidecarText, &base, error)) return false;
  const altawr::core::ExpressionScope scope =
      buildExpressionScope(base.variables, base.equations);
  if (!resolveDriven(&base, scope, error))
    return false;
  return canonicalText(base, outJson, error);
}

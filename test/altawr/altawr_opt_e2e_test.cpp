/***************************************************************************
                          altawr_opt_e2e_test.cpp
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

// Headless end-to-end proof of the AltAWR optimization loop, GUI-free:
//   schematic text with "Opt" marks
//   -> altawrBridgeExportCanonicalJson (canonical JSON carrying
//      parameter_metadata)
//   -> the real altawr core canonical JSON importer (loadCanonicalSchematic,
//      the exact consumer of the optimizer/e2e chain)
//   -> OptimizationVariable::fromCircuit
//   -> assertions on the derived variable count and bounds.
// This proves the GUI -> core loop (mark in the schematic survives into the
// optimizer domain) without running any GUI.

#include "qucs-altawr-bridge.hpp"

#include <QCoreApplication>
#include <QTemporaryDir>

#include <core/canonical_json_importer.hpp>
#include <core/circuit.hpp>
#include <optimizer/optimization.hpp>

#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

int failures = 0;
int checks = 0;

void check(bool condition, const std::string& what)
{
  ++checks;
  if(!condition) {
    ++failures;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
  }
}

void checkNear(double actual, double expected, const std::string& what)
{
  ++checks;
  if(std::fabs(actual - expected) > 1e-12 * std::fabs(expected)) {
    ++failures;
    std::fprintf(stderr, "FAIL: %s — expected %.17g, got %.17g\n",
                 what.c_str(), expected, actual);
  }
}

void checkEqInt(long long actual, long long expected, const std::string& what)
{
  ++checks;
  if(actual != expected) {
    ++failures;
    std::fprintf(stderr, "FAIL: %s — expected %lld, got %lld\n",
                 what.c_str(), expected, actual);
  }
}

// The generic analogue of the AltAWR e2e driver's deriveCanonicalTargets:
// one OptimizationVariable per parameter carrying bounded optimize metadata,
// bound in SI through OptimizationVariable::fromCircuit.
std::vector<altawr::optimizer::OptimizationVariable> deriveVariables(
    const altawr::core::Circuit& circuit, std::size_t* metadataElements)
{
  std::vector<altawr::optimizer::OptimizationVariable> variables;
  *metadataElements = 0;
  for (const altawr::core::Element& element : circuit.elements) {
    if (element.parameter_metadata.empty()) continue;
    ++*metadataElements;
    for (const altawr::core::Parameter& parameter : element.parameters) {
      const auto metadata = std::find_if(
          element.parameter_metadata.begin(), element.parameter_metadata.end(),
          [&](const altawr::core::ParameterMetadata& candidate) {
            return candidate.name == parameter.name;
          });
      if (metadata == element.parameter_metadata.end() ||
          !metadata->optimization || !metadata->optimization->optimize ||
          !metadata->optimization->bounded) {
        continue;
      }
      variables.push_back(altawr::optimizer::OptimizationVariable::fromCircuit(
          circuit, element.id.value + "." + parameter.name, element.id,
          parameter.name));
    }
  }
  return variables;
}

const altawr::core::Element* findElement(const altawr::core::Circuit& circuit,
                                         const std::string& id)
{
  for (const altawr::core::Element& element : circuit.elements) {
    if (element.id.value == id) return &element;
  }
  return nullptr;
}

const altawr::core::ParameterMetadata* findMetadata(
    const altawr::core::Element& element, const std::string& name)
{
  for (const altawr::core::ParameterMetadata& candidate :
       element.parameter_metadata) {
    if (candidate.name == name) return &candidate;
  }
  return nullptr;
}

void runLpfScenario(const QString& schPath)
{
  QTemporaryDir dir;
  if(!dir.isValid()) {
    std::fprintf(stderr, "FAIL: cannot create temporary directory\n");
    std::exit(2);
  }
  const QString jsonPath = dir.filePath("e2e_lpf.altawr.json");
  const QString error = altawrBridgeExportCanonicalJson(schPath, jsonPath);
  check(error.isEmpty(),
        "export of the Opt-marked LPF returns no error: " +
            error.toStdString());

  // the real altawr core importer is the exact consumer
  const altawr::core::Schematic schematic =
      altawr::core::loadCanonicalSchematic(jsonPath.toStdString());

  std::size_t metadataElements = 0;
  const std::vector<altawr::optimizer::OptimizationVariable> variables =
      deriveVariables(schematic.circuit, &metadataElements);
  checkEqInt(static_cast<long long>(metadataElements), 3,
             "LPF: exactly 3 elements carry metadata (L1, C1, L3)");
  checkEqInt(static_cast<long long>(variables.size()), 2,
             "LPF: exactly 2 bounded optimization variables (L1.L, C1.C)");

  const altawr::optimizer::OptimizationVariable* l1 = nullptr;
  const altawr::optimizer::OptimizationVariable* c1 = nullptr;
  for (const altawr::optimizer::OptimizationVariable& variable : variables) {
    if (variable.id == "L1.L") l1 = &variable;
    if (variable.id == "C1.C") c1 = &variable;
  }
  check(l1 != nullptr && c1 != nullptr,
        "LPF: the variables bind L1.L and C1.C");
  if(l1) {
    check(l1->type == altawr::optimizer::VariableType::real,
          "L1.L is a real variable");
    check(l1->element_id.value == "L1" && l1->parameter_name == "L",
          "L1.L binds element L1 parameter L");
    checkNear(l1->minimum, 8e-9, "L1.L minimum is 8 nH in SI");
    checkNear(l1->maximum, 30e-9, "L1.L maximum is 30 nH in SI");
    check(l1->start.has_value(), "L1.L start is set");
    if(l1->start) {
      checkNear(*l1->start, 15.53e-9, "L1.L start is the current 15.53 nH");
    }
  }
  if(c1) {
    check(c1->type == altawr::optimizer::VariableType::real,
          "C1.C is a real variable");
    checkNear(c1->minimum, 7e-12, "C1.C minimum is 7 pF in SI");
    checkNear(c1->maximum, 14e-12, "C1.C maximum is 14 pF in SI");
    check(c1->start.has_value(), "C1.C start is set");
    if(c1->start) {
      checkNear(*c1->start, 9.596e-12, "C1.C start is the current 9.596 pF");
    }
  }

  // the unbounded marking stays metadata but is not an optimizer variable:
  // fromCircuit rejects it (bounds carry no information)
  const altawr::core::Element* l3 =
      findElement(schematic.circuit, "L3");
  check(l3 != nullptr, "LPF: L3 exists");
  if(l3) {
    const altawr::core::ParameterMetadata* metadata =
        findMetadata(*l3, "L");
    check(metadata != nullptr && metadata->optimization.has_value(),
          "L3 carries optimization metadata");
    if(metadata && metadata->optimization) {
      check(metadata->optimization->optimize,
            "L3 metadata optimize=true");
      check(!metadata->optimization->bounded,
            "L3 metadata is unbounded");
      bool threw = false;
      try {
        altawr::optimizer::OptimizationVariable::fromCircuit(
            schematic.circuit, "L3.L", l3->id, "L");
      } catch (const std::exception&) {
        threw = true;
      }
      check(threw,
            "fromCircuit rejects the unbounded L3 metadata");
    }
  }

  // an unmarked component derives the degenerate variable (bounds = value)
  const altawr::core::Element* l2 =
      findElement(schematic.circuit, "L2");
  check(l2 != nullptr, "LPF: L2 exists");
  if(l2) {
    check(l2->parameter_metadata.empty(),
          "L2 has no parameter_metadata");
    const altawr::optimizer::OptimizationVariable variable =
        altawr::optimizer::OptimizationVariable::fromCircuit(
            schematic.circuit, "L2.L", l2->id, "L");
    checkNear(variable.minimum, 31.94e-9, "L2.L degenerate minimum");
    checkNear(variable.maximum, 31.94e-9, "L2.L degenerate maximum");
    checkNear(*variable.start, 31.94e-9, "L2.L degenerate start");
  }
}

void runMsubScenario(const QString& schPath)
{
  QTemporaryDir dir;
  if(!dir.isValid()) {
    std::fprintf(stderr, "FAIL: cannot create temporary directory\n");
    std::exit(2);
  }
  const QString jsonPath = dir.filePath("e2e_msub.altawr.json");
  const QString error = altawrBridgeExportCanonicalJson(schPath, jsonPath);
  check(error.isEmpty(),
        "export of the Opt-marked msub returns no error: " +
            error.toStdString());

  const altawr::core::Schematic schematic =
      altawr::core::loadCanonicalSchematic(jsonPath.toStdString());

  std::size_t metadataElements = 0;
  const std::vector<altawr::optimizer::OptimizationVariable> variables =
      deriveVariables(schematic.circuit, &metadataElements);
  checkEqInt(static_cast<long long>(metadataElements), 1,
             "msub: exactly 1 element carries metadata (TL1)");
  checkEqInt(static_cast<long long>(variables.size()), 1,
             "msub: exactly 1 bounded optimization variable (TL1.W)");
  if(!variables.empty()) {
    const altawr::optimizer::OptimizationVariable& variable = variables.front();
    check(variable.id == "TL1.W" &&
              variable.element_id.value == "TL1" &&
              variable.parameter_name == "W",
          "msub variable binds TL1.W");
    checkNear(variable.minimum, 2e-3, "TL1.W minimum is 2 mm in SI");
    checkNear(variable.maximum, 12e-3, "TL1.W maximum is 12 mm in SI");
    check(variable.start.has_value(), "TL1.W start is set");
    if(variable.start) {
      checkNear(*variable.start, 6e-3, "TL1.W start is the current 6 mm");
    }
  }

  // the unmarked MLIN length stays a plain parameter
  const altawr::core::Element* tl1 =
      findElement(schematic.circuit, "TL1");
  check(tl1 != nullptr, "msub: TL1 exists");
  if(tl1) {
    check(findMetadata(*tl1, "L") == nullptr,
          "TL1.L carries no metadata");
  }
}

// Resistor scenario: the marked R flows through the real core importer and
// binds one real optimization variable in SI ohms; the unmarked resistors
// stay metadata-free.
void runResistorScenario(const QString& schPath)
{
  QTemporaryDir dir;
  if(!dir.isValid()) {
    std::fprintf(stderr, "FAIL: cannot create temporary directory\n");
    std::exit(2);
  }
  const QString jsonPath = dir.filePath("e2e_resistor.altawr.json");
  const QString error = altawrBridgeExportCanonicalJson(schPath, jsonPath);
  check(error.isEmpty(),
        "export of the Opt-marked resistor returns no error: " +
            error.toStdString());

  const altawr::core::Schematic schematic =
      altawr::core::loadCanonicalSchematic(jsonPath.toStdString());

  std::size_t metadataElements = 0;
  const std::vector<altawr::optimizer::OptimizationVariable> variables =
      deriveVariables(schematic.circuit, &metadataElements);
  checkEqInt(static_cast<long long>(metadataElements), 1,
             "resistor: exactly 1 element carries metadata (R1)");
  checkEqInt(static_cast<long long>(variables.size()), 1,
             "resistor: exactly 1 bounded optimization variable (R1.R)");
  if(!variables.empty()) {
    const altawr::optimizer::OptimizationVariable& variable = variables.front();
    check(variable.id == "R1.R" &&
              variable.element_id.value == "R1" &&
              variable.parameter_name == "R",
          "resistor variable binds R1.R");
    check(variable.type == altawr::optimizer::VariableType::real,
          "R1.R is a real variable");
    checkNear(variable.minimum, 10.0, "R1.R minimum is 10 Ohm in SI");
    checkNear(variable.maximum, 100.0, "R1.R maximum is 100 Ohm in SI");
    check(variable.start.has_value(), "R1.R start is set");
    if(variable.start) {
      checkNear(*variable.start, 50.0, "R1.R start is the current 50 Ohm");
    }
  }

  // the resistor element carries the AWR RES shape: one R parameter in ohm
  const altawr::core::Element* r1 =
      findElement(schematic.circuit, "R1");
  check(r1 != nullptr && r1->kind == altawr::core::ElementKind::resistor,
        "R1 imports as the canonical resistor kind");
  if(r1) {
    check(r1->parameters.size() == 1 &&
              r1->parameters.front().name == "R" &&
              std::get<altawr::core::Real>(r1->parameters.front().value).unit ==
                  altawr::core::Unit::ohm,
          "R1 carries exactly one R parameter in ohm");
  }
  const altawr::core::Element* r3 =
      findElement(schematic.circuit, "R3");
  check(r3 != nullptr && r3->kind == altawr::core::ElementKind::resistor,
        "legacy R3 imports as the canonical resistor kind too");
  if(r3) {
    check(r3->parameter_metadata.empty(),
          "legacy R3 carries no parameter_metadata");
  }
}

// MLIN length scenario: both markings (W via "Opt", L via "OptL") flow
// through the real core importer into two bounded optimization variables.
void runMlinLengthScenario(const QString& schPath)
{
  QTemporaryDir dir;
  if(!dir.isValid()) {
    std::fprintf(stderr, "FAIL: cannot create temporary directory\n");
    std::exit(2);
  }
  const QString jsonPath = dir.filePath("e2e_msub_l.altawr.json");
  const QString error = altawrBridgeExportCanonicalJson(schPath, jsonPath);
  check(error.isEmpty(),
        "export of the W+L-marked msub returns no error: " +
            error.toStdString());

  const altawr::core::Schematic schematic =
      altawr::core::loadCanonicalSchematic(jsonPath.toStdString());

  std::size_t metadataElements = 0;
  const std::vector<altawr::optimizer::OptimizationVariable> variables =
      deriveVariables(schematic.circuit, &metadataElements);
  checkEqInt(static_cast<long long>(metadataElements), 1,
             "msub-L: exactly 1 element carries metadata (TL1)");
  checkEqInt(static_cast<long long>(variables.size()), 2,
             "msub-L: exactly 2 bounded optimization variables (TL1.L, TL1.W)");

  const altawr::optimizer::OptimizationVariable* l = nullptr;
  const altawr::optimizer::OptimizationVariable* w = nullptr;
  for (const altawr::optimizer::OptimizationVariable& variable : variables) {
    if (variable.id == "TL1.L") l = &variable;
    if (variable.id == "TL1.W") w = &variable;
  }
  check(l != nullptr && w != nullptr,
        "msub-L: the variables bind TL1.L and TL1.W");
  if(l) {
    check(l->element_id.value == "TL1" && l->parameter_name == "L",
          "TL1.L binds element TL1 parameter L");
    checkNear(l->minimum, 1e-3, "TL1.L minimum is 1 mm in SI");
    checkNear(l->maximum, 2e-2, "TL1.L maximum is 20 mm in SI");
    check(l->start.has_value(), "TL1.L start is set");
    if(l->start) {
      checkNear(*l->start, 5e-3, "TL1.L start is the current 5 mm");
    }
  }
  if(w) {
    checkNear(w->minimum, 2e-3, "TL1.W minimum stays 2 mm in SI");
    checkNear(w->maximum, 12e-3, "TL1.W maximum stays 12 mm in SI");
    if(w->start) {
      checkNear(*w->start, 6e-3, "TL1.W start stays the current 6 mm");
    }
  }
}

} // namespace

int main(int argc, char *argv[])
{
  QCoreApplication app(argc, argv);
  if(argc < 5) {
    std::fprintf(stderr, "usage: altawr_opt_e2e_test <lpf_opt.sch> "
                         "<msub_mlin_opt.sch> <r_opt.sch> "
                         "<msub_mlin_lopt.sch>\n");
    return 2;
  }
  runLpfScenario(QString::fromLocal8Bit(argv[1]));
  runMsubScenario(QString::fromLocal8Bit(argv[2]));
  runResistorScenario(QString::fromLocal8Bit(argv[3]));
  runMlinLengthScenario(QString::fromLocal8Bit(argv[4]));

  if(failures != 0) {
    std::printf("altawr_opt_e2e_test: %d/%d checks FAILED\n", failures,
                checks);
    return 1;
  }
  std::printf("altawr_opt_e2e_test: OK — %d checks passed "
              "(.sch Opt marks -> bridge export -> real altawr canonical "
              "importer -> OptimizationVariable count/bounds; resistor R in "
              "ohm, MLIN L via OptL)\n",
              checks);
  return 0;
}

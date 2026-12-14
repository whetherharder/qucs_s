/***************************************************************************
                          altawr_runopt_test.cpp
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

// Headless proof of the "File -> Run AltAWR optimization..." orchestration
// (no widgets): the pure qucs-altawr-runopt layer against real fixtures.
//
//   happy path   pre-flight of lpf_runopt.sch (.SP grid + L1.L/C1.C bounded
//                variables) -> in-process e2e run (Grid, deterministic) ->
//                the patched JSON plans onto the schematic text (closed
//                loop: applying the planned values and re-planning is a
//                no-op) -> costs do not increase, report data is complete
//                with the per-goal cost list;
//   multi-goal   a three-row goal collection (|S(1,1)| equal + VSWR(1)
//                less_than + DB(|S(2,1)|) greater_than) runs headless and
//                the report lists the per-goal costs summing into the
//                total;
//   budget       a one-evaluation budget terminates cleanly with
//                budget_exhausted;
//   fail-fasts   no Opt markings, no .SP analysis, non-linear sweep, too few
//                points, an unbounded marking (names the component), a
//                malformed marking (names the component), and per-row goal
//                validation (empty list, zero ports, non-positive weight,
//                non-finite target — each names the row);
//   dialog       the goals table edits rows (add/remove, kind-dependent dB
//                and column-port enablement) and maps the rows onto the
//                request;
//   algorithms   the build's algorithm list matches the compiled-in NLopt
//                state.

#include "qucs-altawr-rundialog.hpp"
#include "qucs-altawr-runopt.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QFile>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QTemporaryDir>

#include <cstdio>
#include <cmath>
#include <string>

namespace {

constexpr char RunoptFixtureName[] = "lpf_runopt.sch";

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

// The historical single-goal default the dialog starts with: the certified
// |S(1,1)| goal, equal at target 0, weight 1.
AltawrRunoptGoal defaultGoal()
{
  return AltawrRunoptGoal();
}

void checkContains(const QString& error, const std::string& needle,
                   const std::string& what)
{
  ++checks;
  if(!error.contains(QLatin1String(needle.c_str()))) {
    ++failures;
    std::fprintf(stderr, "FAIL: %s — error \"%s\" does not mention \"%s\"\n",
                 what.c_str(), error.toStdString().c_str(), needle.c_str());
  }
}

QString readText(const QString& path)
{
  QFile file(path);
  if(!file.open(QIODevice::ReadOnly)) {
    std::fprintf(stderr, "FAIL: cannot read %s\n", path.toStdString().c_str());
    std::exit(2);
  }
  return QString::fromUtf8(file.readAll());
}

// The happy path: pre-flight -> run (Grid) -> import-back plan closes the
// loop on the schematic text, costs do not increase, report data complete.
void runHappyPath(const QString& schPath)
{
  const QString schText = readText(schPath);


  AltawrRunoptPreflight preflight;
  QString error;
  check(altawrPreflightRunopt(schText, QStringLiteral("lpf_runopt.sch"),
                              &preflight, &error),
        "pre-flight of lpf_runopt.sch succeeds: " + error.toStdString());
  if(failures != 0) return;

  check(preflight.gridStartHz == 100e6, "pre-flight grid start is 100 MHz");
  check(preflight.gridStopHz == 1e9, "pre-flight grid stop is 1000 MHz");
  check(preflight.gridPoints == 91, "pre-flight grid has 91 points");
  check(preflight.variables.size() == 2,
        "pre-flight enumerates exactly 2 variables (L1.L, C1.C)");
  if(preflight.variables.size() == 2) {
    const AltawrRunoptVariable& first = preflight.variables.at(0);
    check(first.componentName == QLatin1String("L1") &&
              first.parameter == QLatin1String("L"),
          "the first variable binds L1.L");
    check(first.valueText == QLatin1String("15.53 nH"),
          "L1.L value text is the property spelling");
    check(first.minimumText == QLatin1String("8 nH") &&
              first.maximumText == QLatin1String("30 nH"),
          "L1.L bounds display spellings are 8 nH / 30 nH");
    check(first.valueSiValid && first.valueSi == 15.53e-9,
          "L1.L live value parses to 15.53 nH in SI");
    const AltawrRunoptVariable& second = preflight.variables.at(1);
    check(second.componentName == QLatin1String("C1") &&
              second.parameter == QLatin1String("C"),
          "the second variable binds C1.C");
    check(second.minimumSi == 7e-12 && second.maximumSi == 14e-12,
          "C1.C bounds are 7..14 pF in SI");
  }

  AltawrRunoptRequest request;
  request.schematicPath = schPath;
  request.schematicText = schText;
  request.gridStartHz = preflight.gridStartHz;
  request.gridStopHz = preflight.gridStopHz;
  request.gridPoints = preflight.gridPoints;
  request.goals.append(defaultGoal());
  request.algorithm = AltawrRunoptAlgorithm::Grid; // deterministic

  AltawrRunoptReport report;
  check(altawrRunOptimization(request, &report, &error),
        "the one-click run succeeds: " + error.toStdString());
  if(failures != 0) return;

  check(report.engine == QLatin1String("AwrClosedFormEngine"),
        "the run selected the closed-form engine");
  check(report.algorithm == QLatin1String("grid"), "the algorithm is grid");
  check(report.evaluations >= 4,
        "the grid evaluated at least the four corners");
  check(std::isfinite(report.initialCost) && report.initialCost > 0.0,
        "the initial cost is finite and positive");
  check(report.bestCost < report.initialCost,
        "the best cost strictly improves on the initial cost");
  check(!report.termination.isEmpty(), "the termination reason is present");
  check(report.goalCosts.size() == 1,
        "the single-goal run reports exactly one goal cost");
  if(report.goalCosts.size() == 1) {
    check(report.goalCosts.at(0).measurement == QLatin1String("|S(1,1)|"),
          "the goal cost names the |S(1,1)| measurement");
    check(report.goalCosts.at(0).rule == QLatin1String("equal"),
          "the goal cost names the equal rule");
    check(report.goalCosts.at(0).cost == report.bestCost,
          "the single goal cost equals the total best cost");
  }

  // the import-back plan targets exactly the marked parameters: the fixture
  // C1 nominal is deliberately off-optimal, so the run changes values
  check(report.unmatched.isEmpty(), "no patched element is unmatched");
  check(!report.changes.isEmpty(),
        "the run plans at least one schematic value change");
  check(report.changes.size() <= 2, "at most the 2 marked parameters change");

  // closed loop: apply the planned values to the schematic text and
  // re-plan against the patched JSON — nothing may differ anymore
  AltawrImportPlan plan;
  plan.updates = report.changes;
  QString applyError;
  QString updatedText;
  check(altawrApplyPlanToSchematicText(schText, plan, &updatedText,
                                       &applyError),
        "the planned values apply to the schematic text: " +
            applyError.toStdString());
  if(failures != 0) return;

  // closed loop: a second full run on the UPDATED schematic must plan no
  // further changes — the optimized values are already in the schematic and
  // the deterministic grid restarts from (at least) the optimum.
  QTemporaryDir dir;
  check(dir.isValid(), "temporary directory for the closed loop");
  {
    AltawrRunoptReport secondReport;
    AltawrRunoptRequest second = request;
    second.schematicPath = dir.filePath(QStringLiteral("updated.sch"));
    QFile out(second.schematicPath);
    check(out.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "write the updated schematic into the temporary directory");
    out.write(updatedText.toUtf8());
    out.close();
    second.schematicText = updatedText;
    check(altawrRunOptimization(second, &secondReport, &error),
          "the re-run on the updated schematic succeeds: " +
              error.toStdString());
    check(secondReport.changes.isEmpty(),
          "the re-run plans no further changes (the optimized values are "
          "already in the schematic)");
    check(secondReport.bestCost <= secondReport.initialCost,
          "the re-run cost does not increase");
  }

  std::printf("  happy path: evaluations=%llu, cost %.6g -> %.6g, "
              "termination=%s, changes=%lld\n",
              static_cast<unsigned long long>(report.evaluations),
              report.initialCost, report.bestCost,
              report.termination.toStdString().c_str(),
              static_cast<long long>(report.changes.size()));
}

// A one-evaluation budget terminates cleanly with budget_exhausted.
void runBudgetTerminated(const QString& schPath)
{
  AltawrRunoptPreflight preflight;
  QString error;
  const QString schText = readText(schPath);
  check(altawrPreflightRunopt(schText, QStringLiteral("lpf_runopt.sch"),
                              &preflight, &error),
        "budget: pre-flight succeeds");
  if(failures != 0) return;

  AltawrRunoptRequest request;
  request.schematicPath = schPath;
  request.schematicText = schText;
  request.gridStartHz = preflight.gridStartHz;
  request.gridStopHz = preflight.gridStopHz;
  request.gridPoints = preflight.gridPoints;
  request.goals.append(defaultGoal());
  request.algorithm = AltawrRunoptAlgorithm::Grid;
  request.maxEvals = 1;

  AltawrRunoptReport report;
  check(altawrRunOptimization(request, &report, &error),
        "the budget-terminated run returns cleanly: " +
            error.toStdString());
  check(report.evaluations == 1, "exactly one evaluation was made");
  check(report.termination == QLatin1String("budget_exhausted"),
        "the termination reason is budget_exhausted");
}

void runFailFasts(const QString& unboundedPath, const QString& badPath,
                  const QString& unmarkedPath, const QString& runoptPath)
{
  // unbounded Opt marking on L3 (names the component)
  const QString unboundedText = readText(unboundedPath);
  AltawrRunoptPreflight preflight;
  QString error;
  check(!altawrPreflightRunopt(unboundedText, QStringLiteral("lpf_opt.sch"),
                               &preflight, &error),
        "the unbounded marking fails the pre-flight");
  checkContains(error, "L3", "the unbounded error names the component");
  checkContains(error, "lpf_opt.sch", "the unbounded error names the schematic");

  // malformed Opt marking "#ab" on L1 (names the component)
  const QString badText = readText(badPath);
  error.clear();
  check(!altawrPreflightRunopt(badText, QStringLiteral("lpf_opt_bad.sch"),
                               &preflight, &error),
        "the malformed marking fails the pre-flight");
  checkContains(error, "L1", "the malformed error names the component");

  // no Opt markings at all
  const QString unmarkedText = readText(unmarkedPath);
  error.clear();
  check(!altawrPreflightRunopt(unmarkedText,
                               QStringLiteral("lpf_lumped_ideal.sch"),
                               &preflight, &error),
        "the unmarked schematic fails the pre-flight");
  checkContains(error, "no component carries an AltAWR Opt marking",
                "the unmarked error explains the missing markings");

  // no .SP analysis (the .SP record removed from the happy fixture)
  const QString happyText = readText(runoptPath);
  QString noSpText = happyText;
  const int spLine = noSpText.indexOf(QLatin1String("<.SP "));
  check(spLine >= 0, "the happy fixture carries a .SP record");
  const int spLineEnd =
      noSpText.indexOf(QLatin1Char('\n'), spLine);
  noSpText.remove(spLine, spLineEnd - spLine + 1);
  error.clear();
  check(!altawrPreflightRunopt(noSpText, QLatin1String(RunoptFixtureName),
                               &preflight, &error),
        "the schematic without .SP fails the pre-flight");
  checkContains(error, ".SP", "the no-.SP error names the analysis");
  checkContains(error, RunoptFixtureName,
                "the no-.SP error names the schematic");

  // non-linear sweep
  QString logText = happyText;
  logText.replace(QLatin1String("\"lin\" 1"), QLatin1String("\"log\" 1"));
  check(logText != happyText, "the log-sweep variant differs");
  error.clear();
  check(!altawrPreflightRunopt(logText, QLatin1String(RunoptFixtureName),
                               &preflight, &error),
        "the non-linear sweep fails the pre-flight");
  checkContains(error, "linear", "the non-linear error names the sweep type");

  // degenerate grid (a single point)
  QString onePointText = happyText;
  onePointText.replace(QLatin1String("\"91\" 1"), QLatin1String("\"1\" 1"));
  check(onePointText != happyText, "the one-point variant differs");
  error.clear();
  check(!altawrPreflightRunopt(onePointText, QLatin1String(RunoptFixtureName),
                               &preflight, &error),
        "the one-point grid fails the pre-flight");
  checkContains(error, "degenerate", "the degenerate error names the grid");
}

// Headless dialog smoke, goals-table part: the table starts with the
// historical default row, add/remove work (never below one row), the kind
// combo drives the dB and column-port enablement, and the rows map onto the
// request.
void runGoalsDialogSmoke(AltawrRunDialog& dialog)
{
  auto* table = dialog.findChild<QTableWidget*>(QStringLiteral("altawrGoalsTable"));
  check(table != nullptr, "the dialog has the goals table");
  if(!table) return;
  check(table->rowCount() == 1, "the goals table starts with one row");

  AltawrRunoptRequest request;
  dialog.fillRequest(&request);
  check(request.goals.size() == 1, "the default request carries one goal");
  if(request.goals.size() == 1) {
    const AltawrRunoptGoal& goal = request.goals.at(0);
    check(goal.kind == AltawrRunoptGoalKind::SMagnitude && !goal.db &&
              goal.rowPort == 1 && goal.columnPort == 1 &&
              goal.rule == AltawrRunoptRule::Equal && goal.target == 0.0 &&
              goal.weight == 1.0,
          "the default goal row is |S(1,1)| equal 0 dB-off weight 1");
  }

  auto* add = dialog.findChild<QPushButton*>(QStringLiteral("altawrGoalAdd"));
  auto* remove = dialog.findChild<QPushButton*>(QStringLiteral("altawrGoalRemove"));
  check(add != nullptr && remove != nullptr, "the dialog has add/remove buttons");
  if(add && remove) {
    add->click();
    add->click();
    check(table->rowCount() == 3, "two Add clicks produce three rows");
    request = AltawrRunoptRequest();
    dialog.fillRequest(&request);
    check(request.goals.size() == 3,
          "three table rows map onto three request goals");

    table->setCurrentCell(2, 0);
    remove->click();
    check(table->rowCount() == 2, "Remove deletes the current row");
    table->setCurrentCell(0, 0);
    remove->click();
    check(table->rowCount() == 1, "Remove deletes the first row");
    remove->click();
    check(table->rowCount() == 1,
          "Remove keeps at least one goal row");
    request = AltawrRunoptRequest();
    dialog.fillRequest(&request);
    check(request.goals.size() == 1,
          "the request follows the single remaining row");
  }

  // Kind-dependent enablement: VSWR kills the column port, Angle kills the
  // dB checkbox.
  auto* kindCombo =
      qobject_cast<QComboBox*>(table->cellWidget(0, 0));
  auto* columnPort =
      qobject_cast<QSpinBox*>(table->cellWidget(0, 2));
  auto* dbCheck = qobject_cast<QCheckBox*>(table->cellWidget(0, 6));
  check(kindCombo != nullptr && columnPort != nullptr && dbCheck != nullptr,
        "the goal row carries the kind/port/dB editors");
  if(kindCombo && columnPort && dbCheck) {
    const int vswrIndex = kindCombo->findText(QStringLiteral("VSWR(i)"));
    check(vswrIndex >= 0, "the kind combo lists VSWR(i)");
    if(vswrIndex >= 0) {
      kindCombo->setCurrentIndex(vswrIndex);
      check(!columnPort->isEnabled(),
            "the VSWR kind disables the column port");
      check(dbCheck->isEnabled(), "the VSWR kind keeps the dB checkbox");
      request = AltawrRunoptRequest();
      dialog.fillRequest(&request);
      check(request.goals.size() == 1 &&
                request.goals.at(0).kind == AltawrRunoptGoalKind::Vswr,
            "the VSWR kind maps onto the request");
    }
    const int angleIndex = kindCombo->findText(QStringLiteral("Ang(S(i,j))"));
    check(angleIndex >= 0, "the kind combo lists Ang(S(i,j))");
    if(angleIndex >= 0) {
      dbCheck->setChecked(true);
      kindCombo->setCurrentIndex(angleIndex);
      check(columnPort->isEnabled(),
            "the Angle kind keeps the column port");
      check(!dbCheck->isEnabled() && !dbCheck->isChecked(),
            "the Angle kind disables and clears the dB checkbox");
      request = AltawrRunoptRequest();
      dialog.fillRequest(&request);
      check(request.goals.size() == 1 &&
                request.goals.at(0).kind == AltawrRunoptGoalKind::Angle &&
                !request.goals.at(0).db,
            "the Angle kind maps onto the request without dB");
    }
  }
}

// Headless dialog smoke (offscreen platform): the code-built dialog
// prefills the pre-flight grid, defaults the goal rows and the algorithm,
// and maps the combo selections onto the request.
void runDialogSmoke(const AltawrRunoptPreflight& preflight)
{
  AltawrRunDialog dialog(preflight);
  AltawrRunoptRequest request;
  dialog.fillRequest(&request);
  check(request.gridStartHz == 100e6 && request.gridStopHz == 1e9 &&
            request.gridPoints == 91,
        "the dialog prefills the .SP grid into the request");
  check(request.algorithm == altawrRunoptDefaultAlgorithm(),
        "the dialog preselects the build default algorithm");
  check(request.maxEvals == 200, "the dialog budget is the certified 200");

  QComboBox* algorithm =
      dialog.findChild<QComboBox*>(QStringLiteral("altawrAlgorithmCombo"));
  check(algorithm != nullptr, "the dialog has the algorithm combo");
  if(algorithm) {
    const int randomIndex = algorithm->findText(QStringLiteral("Random"));
    check(randomIndex >= 0, "the algorithm combo lists Random");
    algorithm->setCurrentIndex(randomIndex);
    AltawrRunoptRequest randomRequest;
    dialog.fillRequest(&randomRequest);
    check(randomRequest.algorithm == AltawrRunoptAlgorithm::Random,
          "the algorithm combo selection maps onto the request");
  }

  // The goals-table behavior (default row, add/remove, enablement, request
  // mapping), exercised on this dialog instance.
  runGoalsDialogSmoke(dialog);

  // A less-than rule edit of the surviving default row maps onto the
  // request (the per-row rule combo).
  auto* table = dialog.findChild<QTableWidget*>(QStringLiteral("altawrGoalsTable"));
  auto* ruleCombo =
      table ? qobject_cast<QComboBox*>(table->cellWidget(0, 3)) : nullptr;
  check(ruleCombo != nullptr, "the goal row carries the rule combo");
  if(ruleCombo) {
    const int lessIndex = ruleCombo->findText(QStringLiteral("less than"));
    check(lessIndex >= 0, "the rule combo lists 'less than'");
    ruleCombo->setCurrentIndex(lessIndex);
    AltawrRunoptRequest ruleRequest;
    dialog.fillRequest(&ruleRequest);
    check(ruleRequest.goals.size() == 1 &&
              ruleRequest.goals.at(0).rule == AltawrRunoptRule::LessThan,
          "the rule combo selection maps onto the request goal");
  }
}

// The algorithm list of this build: NLopt only when compiled in.
void runAlgorithmList()
{
  const QList<QPair<AltawrRunoptAlgorithm, QString>> algorithms =
      altawrRunoptAlgorithms();
  bool hasGrid = false;
  bool hasRandom = false;
  bool hasNlopt = false;
  for (const auto& entry : algorithms) {
    hasGrid |= entry.first == AltawrRunoptAlgorithm::Grid;
    hasRandom |= entry.first == AltawrRunoptAlgorithm::Random;
    hasNlopt |= entry.first == AltawrRunoptAlgorithm::Nlopt;
  }
  check(hasGrid && hasRandom, "the algorithm list always offers Grid and Random");
#if defined(ALTAWR_WITH_NLOPT)
  check(hasNlopt, "the NLopt-enabled build lists NLopt LN_SBPLX");
  check(altawrRunoptDefaultAlgorithm() == AltawrRunoptAlgorithm::Nlopt,
        "the NLopt-enabled build defaults to NLopt");
#else
  check(!hasNlopt, "the NLopt-free build hides the NLopt entry");
  check(altawrRunoptDefaultAlgorithm() == AltawrRunoptAlgorithm::Grid,
        "the NLopt-free build defaults to Grid");
#endif
}

// The edited dialog grid flows into the run: stop the grid at 500 MHz and
// confirm the run still succeeds and reports a non-increasing cost (the
// canonical JSON's embedded grid is overridden).
void runEditedGrid(const QString& schPath)
{
  const QString schText = readText(schPath);
  AltawrRunoptPreflight preflight;
  QString error;
  check(altawrPreflightRunopt(schText, QStringLiteral("lpf_runopt.sch"),
                              &preflight, &error),
        "edited grid: pre-flight succeeds");
  if(failures != 0) return;

  AltawrRunoptRequest request;
  request.schematicPath = schPath;
  request.schematicText = schText;
  request.gridStartHz = preflight.gridStartHz;
  request.gridStopHz = 500e6; // the edit
  request.gridPoints = 41;
  request.goals.append(defaultGoal());
  request.algorithm = AltawrRunoptAlgorithm::Grid;

  AltawrRunoptReport report;
  check(altawrRunOptimization(request, &report, &error),
        "the edited-grid run succeeds: " + error.toStdString());
  check(report.bestCost <= report.initialCost,
        "the edited-grid run cost does not increase");
}

// Multi-goal orchestration: a three-row collection of mixed kinds runs
// headless and the report lists every per-goal cost summing into the total.
void runMultiGoal(const QString& schPath)
{
  const QString schText = readText(schPath);
  AltawrRunoptPreflight preflight;
  QString error;
  check(altawrPreflightRunopt(schText, QLatin1String(RunoptFixtureName),
                              &preflight, &error),
        "multi-goal: pre-flight succeeds");
  if(failures != 0) return;

  AltawrRunoptGoal reflection; // |S(1,1)| equal 0 (the default row)
  AltawrRunoptGoal match;      // VSWR(1) less_than 1.5, weight 2
  match.kind = AltawrRunoptGoalKind::Vswr;
  match.rule = AltawrRunoptRule::LessThan;
  match.target = 1.5;
  match.weight = 2.0;
  AltawrRunoptGoal transmission; // DB(|S(2,1)|) greater_than -40
  transmission.kind = AltawrRunoptGoalKind::SMagnitude;
  transmission.db = true;
  transmission.rowPort = 2;
  transmission.columnPort = 1;
  transmission.rule = AltawrRunoptRule::GreaterThan;
  transmission.target = -40.0;

  AltawrRunoptRequest request;
  request.schematicPath = schPath;
  request.schematicText = schText;
  request.gridStartHz = preflight.gridStartHz;
  request.gridStopHz = preflight.gridStopHz;
  request.gridPoints = preflight.gridPoints;
  request.goals.append(reflection);
  request.goals.append(match);
  request.goals.append(transmission);
  request.algorithm = AltawrRunoptAlgorithm::Grid; // deterministic

  AltawrRunoptReport report;
  check(altawrRunOptimization(request, &report, &error),
        "the three-goal run succeeds: " + error.toStdString());
  if(failures != 0) return;

  check(report.goalCosts.size() == 3,
        "the report lists exactly three per-goal costs");
  if(report.goalCosts.size() == 3) {
    check(report.goalCosts.at(0).measurement == QLatin1String("|S(1,1)|") &&
              report.goalCosts.at(0).rule == QLatin1String("equal") &&
              report.goalCosts.at(0).target == 0.0 &&
              report.goalCosts.at(0).weight == 1.0,
          "goal 1 reports |S(1,1)| equal 0 weight 1");
    check(report.goalCosts.at(1).measurement == QLatin1String("VSWR(1)") &&
              report.goalCosts.at(1).rule == QLatin1String("less_than") &&
              report.goalCosts.at(1).target == 1.5 &&
              report.goalCosts.at(1).weight == 2.0,
          "goal 2 reports VSWR(1) less_than 1.5 weight 2");
    check(report.goalCosts.at(2).measurement == QLatin1String("DB(|S(2,1)|)") &&
              report.goalCosts.at(2).rule == QLatin1String("greater_than") &&
              report.goalCosts.at(2).target == -40.0,
          "goal 3 reports DB(|S(2,1)|) greater_than -40");
    double sum = 0.0;
    for(const AltawrRunoptGoalCost& goal : report.goalCosts) {
      check(std::isfinite(goal.cost) && goal.cost >= 0.0,
            "every per-goal cost is finite and non-negative");
      sum += goal.cost;
    }
    check(sum == report.bestCost,
          "the per-goal costs sum exactly into the total best cost");
  }
  check(report.bestCost <= report.initialCost,
        "the multi-goal cost does not increase");
  std::printf("  multi-goal: evaluations=%llu, cost %.6g -> %.6g, "
              "goal costs",
              static_cast<unsigned long long>(report.evaluations),
              report.initialCost, report.bestCost);
  for(const AltawrRunoptGoalCost& goal : report.goalCosts) {
    std::printf(" %s=%.6g", goal.measurement.toStdString().c_str(), goal.cost);
  }
  std::printf("\n");
}

// Per-row goal validation fail-fasts: each error names the one-based row.
void runGoalValidationFailFasts()
{
  QString error;

  check(!altawrValidateRunoptGoals(QList<AltawrRunoptGoal>(), &error),
        "an empty goal list fails validation");
  checkContains(error, "at least one goal row", "the empty error explains");

  AltawrRunoptGoal zeroRowPort;
  zeroRowPort.rowPort = 0;
  error.clear();
  check(!altawrValidateRunoptGoals({defaultGoal(), zeroRowPort}, &error),
        "a zero row port fails validation");
  checkContains(error, "goal 2 (row 2)",
                "the zero row-port error names the second row");

  AltawrRunoptGoal zeroColumnPort;
  zeroColumnPort.columnPort = 0;
  error.clear();
  check(!altawrValidateRunoptGoals({zeroColumnPort}, &error),
        "a zero column port fails validation");
  checkContains(error, "goal 1 (row 1)",
                "the zero column-port error names the first row");

  // The VSWR family ignores the column port (AWR ignores the second VSWR
  // argument), so a zero column port must not fail there.
  AltawrRunoptGoal vswr;
  vswr.kind = AltawrRunoptGoalKind::Vswr;
  vswr.columnPort = 0;
  error.clear();
  check(altawrValidateRunoptGoals({vswr}, &error),
        "the VSWR family ignores the column port");

  AltawrRunoptGoal badWeight;
  badWeight.weight = 0.0;
  error.clear();
  check(!altawrValidateRunoptGoals({defaultGoal(), defaultGoal(), badWeight},
                                   &error),
        "a non-positive weight fails validation");
  checkContains(error, "goal 3 (row 3)", "the weight error names the row");

  AltawrRunoptGoal nanTarget;
  nanTarget.target = std::nan("");
  error.clear();
  check(!altawrValidateRunoptGoals({nanTarget}, &error),
        "a non-finite target fails validation");
  checkContains(error, "goal 1 (row 1)", "the target error names the row");

  // The valid default passes.
  error.clear();
  check(altawrValidateRunoptGoals({defaultGoal()}, &error),
        "the default goal row validates: " + error.toStdString());
}

} // namespace

int main(int argc, char* argv[])
{
  qputenv("QT_QPA_PLATFORM", "offscreen");
  QApplication app(argc, argv);
  if(argc < 5) {
    std::fprintf(stderr, "usage: altawr_runopt_test <lpf_runopt.sch> "
                         "<lpf_opt.sch> <lpf_opt_bad.sch> "
                         "<lpf_lumped_ideal.sch>\n");
    return 2;
  }
  const QString runoptPath = QString::fromLocal8Bit(argv[1]);
  const QString optPath = QString::fromLocal8Bit(argv[2]);
  const QString badPath = QString::fromLocal8Bit(argv[3]);
  const QString unmarkedPath = QString::fromLocal8Bit(argv[4]);

  runAlgorithmList();
  {
    AltawrRunoptPreflight preflight;
    QString error;
    check(altawrPreflightRunopt(readText(runoptPath),
                                QLatin1String(RunoptFixtureName),
                                &preflight, &error),
          "dialog smoke: pre-flight succeeds");
    if(failures == 0) {
      runDialogSmoke(preflight);
    }
  }
  runHappyPath(runoptPath);
  runMultiGoal(runoptPath);
  runBudgetTerminated(runoptPath);
  runEditedGrid(runoptPath);
  runFailFasts(optPath, badPath, unmarkedPath, runoptPath);
  runGoalValidationFailFasts();

  if(failures != 0) {
    std::printf("altawr_runopt_test: %d/%d checks FAILED\n", failures,
                checks);
    return 1;
  }
  std::printf("altawr_runopt_test: OK — %d checks passed "
              "(pre-flight .SP grid + Opt variables, in-process Grid run, "
              "multi-goal collection with per-goal costs, closed-loop "
              "import-back, budget termination, fail-fasts incl. per-row "
              "goal validation, goals-table dialog smoke, algorithm list)\n",
              checks);
  return 0;
}

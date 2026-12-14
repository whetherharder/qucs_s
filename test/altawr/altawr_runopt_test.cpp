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
//                no-op) -> costs do not increase, report data is complete;
//   budget       a one-evaluation budget terminates cleanly with
//                budget_exhausted;
//   fail-fasts   no Opt markings, no .SP analysis, non-linear sweep, too few
//                points, an unbounded marking (names the component), a
//                malformed marking (names the component);
//   algorithms   the build's algorithm list matches the compiled-in NLopt
//                state.

#include "qucs-altawr-rundialog.hpp"
#include "qucs-altawr-runopt.hpp"

#include <QApplication>
#include <QComboBox>
#include <QCoreApplication>
#include <QFile>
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

// Headless dialog smoke (offscreen platform): the code-built dialog
// prefills the pre-flight grid, defaults the goal and algorithm, and maps
// the combo selections onto the request.
void runDialogSmoke(const AltawrRunoptPreflight& preflight)
{
  AltawrRunDialog dialog(preflight);
  AltawrRunoptRequest request;
  dialog.fillRequest(&request);
  check(request.gridStartHz == 100e6 && request.gridStopHz == 1e9 &&
            request.gridPoints == 91,
        "the dialog prefills the .SP grid into the request");
  check(request.rule == AltawrRunoptRule::Equal && request.target == 0.0 &&
            request.db == false && request.weight == 1.0,
        "the dialog goal defaults are equal / target 0 / dB off / weight 1");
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

  QComboBox* rule =
      dialog.findChild<QComboBox*>(QStringLiteral("altawrRuleCombo"));
  check(rule != nullptr, "the dialog has the rule combo");
  if(rule) {
    const int lessIndex = rule->findText(QStringLiteral("less than"));
    check(lessIndex >= 0, "the rule combo lists 'less than'");
    rule->setCurrentIndex(lessIndex);
    AltawrRunoptRequest ruleRequest;
    dialog.fillRequest(&ruleRequest);
    check(ruleRequest.rule == AltawrRunoptRule::LessThan,
          "the rule combo selection maps onto the request");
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
  request.algorithm = AltawrRunoptAlgorithm::Grid;

  AltawrRunoptReport report;
  check(altawrRunOptimization(request, &report, &error),
        "the edited-grid run succeeds: " + error.toStdString());
  check(report.bestCost <= report.initialCost,
        "the edited-grid run cost does not increase");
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
  runBudgetTerminated(runoptPath);
  runEditedGrid(runoptPath);
  runFailFasts(optPath, badPath, unmarkedPath, runoptPath);

  if(failures != 0) {
    std::printf("altawr_runopt_test: %d/%d checks FAILED\n", failures,
                checks);
    return 1;
  }
  std::printf("altawr_runopt_test: OK — %d checks passed "
              "(pre-flight .SP grid + Opt variables, in-process Grid run, "
              "closed-loop import-back, budget termination, fail-fasts, "
              "algorithm list)\n",
              checks);
  return 0;
}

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
//   goal ranges  the W-G-2 per-goal members: the window gate + named
//                fail-fasts (mirroring the core's wording), the restricted
//                window / minimax / sloped / normalized cost divergence on
//                real runs, the defaults equivalence (explicit full-grid
//                window == the implicit default; degenerate slope == flat),
//                the checkpoint members + Continue restore, the QSettings
//                and optsetup round trips with legacy defaults;
//   grid scope   the page scope stamp of the QSettings last-state (the
//                grid-scope fix): same-page bytes prefill, a foreign page
//                (canonical pages included) keeps its own defaults;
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
//   optsetup     the per-project setup file (<sch>.altawr.optsetup.json):
//                byte-stable serialize/parse round trip, all six certified
//                measurement spellings, strict named rejections, atomic
//                store (no partial files), the dialog prefill precedence
//                (project file > QSettings last-state > .SP/Opt defaults),
//                the corrupt-file warning path (named, not overwritten)
//                and the save -> reopen -> identical-plan chain;
//   algorithms   the registry-driven surface: the fork entries mirror the
//                core's certified registry (names/availability/executor
//                flags/descriptors), the combo lists exactly the available
//                entries, the per-algorithm parameter panel renders the
//                selected algorithm's certified tunables (mbh included)
//                and round-trips them, the legacy numeric stored states
//                and old setup files load, the named fail-fasts mirror
//                the core (mbh gates, 32-bit pagmo seed, unknown names),
//                and a checkpoint resumes AND switches algorithms with
//                the provenance chain intact;
//   goalvis      the G1 goal-visualization mapping (kind -> panel routing,
//                rule -> line style, palette, legend labels, target-line
//                coordinates incl. sloped endpoints, panel-unit target
//                conversion, measured-curve samples mirroring the core's
//                VSWR clamp and the angle family, and the panel dataset
//                builder incl. its named fail-fasts);
//   acceptance   the headless dry-run of the user scenario: a synthetic
//                optimization run (LPF fixture, three goals of different
//                kinds) with monitoring on whose cost curve matches the
//                committed evaluations and whose goal-panel datasets carry
//                the goal target coordinates of the run's goal definitions.

#include "qucs-altawr-bridge.hpp"
#include "qucs-altawr-goalvis.hpp"
#include "qucs-altawr-monitordialog.hpp"
#if defined(ALTAWR_WITH_QTCHARTS)
#include "qucs-altawr-monitorchart.hpp"
#include <QtCharts/QLineSeries>
#endif
#include "qucs-altawr-monitor.hpp"
#include "qucs-altawr-optsetup.hpp"
#include "qucs-altawr-resultplot.hpp"
#include "qucs-altawr-resultview.hpp"
#include "qucs-altawr-rundialog.hpp"
#include "qucs-altawr-runopt.hpp"

#include "engine/detail/solver_backend.hpp"
#include "engine/solver_backend.hpp"
#include "remote/protocol.hpp"
#include "remote/remote_backend.hpp"
#include "remote/socket.hpp"

#include "qucs-altawr-atomic.hpp"
#include "qucs-altawr-runsettings.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QMessageBox>
#include <QRect>
#include <QScreen>
#include <QScrollArea>
#include <QThread>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimer>

#include <core/canonical_json_importer.hpp>
#include <engine/awr_closed_form.hpp>
#include <history/history_db.hpp>
#include <optimizer/objective.hpp>
#include <tools/opt_checkpoint.hpp>

#include <array>
#include <chrono>
#include <complex>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <system_error>
#include <thread>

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

// Forward declarations of the shared helpers defined further below (the
// W-G-2 sections use them ahead of their definitions).
AltawrRunSettings richSetupState();
void checkSameGoal(const AltawrRunoptGoal& expected,
                   const AltawrRunoptGoal& actual,
                   const std::string& what);
std::function<bool()> cancelAfterEvaluations(std::size_t evaluations);

// The certified objective of the happy-path run: the single |S(1,1)| linear
// equal-at-zero goal over the whole run grid, norm 2, weight 1 (exactly what
// the default goal row maps onto).
altawr::optimizer::Objective happyPathObjective()
{
  altawr::optimizer::Goal item;
  item.selector.row_port = 1;
  item.selector.column_port = 1;
  item.selector.measurement =
      altawr::optimizer::SParameterMeasurement::linear_magnitude;
  item.type = altawr::optimizer::GoalType::equal;
  item.target = 0.0;
  item.frequency_range =
      altawr::optimizer::FrequencyRange{100.0e6, 1000.0e6};
  item.weight = 1.0;
  item.norm = 2.0;
  return altawr::optimizer::Objective({item});
}

// Rebuilds an engine EvaluationResult from the pure fork curve struct (the
// inverse of the report mapping), so the objective can be re-evaluated on
// the plotted curves.
altawr::engine::EvaluationResult curvesToResult(
    const AltawrRunoptSCurves& curves)
{
  altawr::engine::EvaluationResult result;
  result.port_numbers = {1, 2};
  result.reference_impedances_ohm = {50.0, 50.0};
  result.points.reserve(static_cast<std::size_t>(curves.points.size()));
  for(const AltawrRunoptSPoint& point : curves.points) {
    altawr::engine::SParameterPoint out;
    out.frequency_hz = point.frequencyHz;
    out.s = altawr::engine::SParameterMatrix(2);
    out.s(0, 0) = point.s[AltawrS11Index];
    out.s(1, 0) = point.s[AltawrS21Index];
    out.s(0, 1) = point.s[AltawrS12Index];
    out.s(1, 1) = point.s[AltawrS22Index];
    result.points.push_back(out);
  }
  return result;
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
  request.algorithm = QStringLiteral("grid"); // deterministic

  AltawrRunoptReport report;
  const bool runOk =
      altawrRunOptimization(request, &report, &error);
  check(runOk,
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

  // The before/after S curves of the results view: the run collects both on
  // the run grid, and the initial curves equal a direct engine evaluation of
  // an independent export of the same fixture bitwise.
  check(report.curvesError.isEmpty(),
        "the run collects the S curves without an error: " +
            report.curvesError.toStdString());
  check(report.curvesBefore.points.size() == 91,
        "the initial curves carry the 91-point run grid");
  check(report.curvesAfter.points.size() == 91,
        "the optimized curves carry the 91-point run grid");
  if(report.curvesBefore.points.size() == 91 &&
     report.curvesAfter.points.size() == 91) {
    check(report.curvesBefore.points.first().frequencyHz == 100e6 &&
              report.curvesBefore.points.last().frequencyHz == 1e9,
          "the initial curves span the 100 MHz .. 1 GHz run grid");
    check(report.curvesAfter.points.first().frequencyHz == 100e6 &&
              report.curvesAfter.points.last().frequencyHz == 1e9,
          "the optimized curves span the same run grid");
    // before curves differ from the after curves somewhere (the fixture
    // value changed and the grid optimizer moved it)
    bool differ = false;
    for(int index = 0; index < 91 && !differ; ++index) {
      differ = report.curvesBefore.points.at(index).s[AltawrS11Index] !=
               report.curvesAfter.points.at(index).s[AltawrS11Index];
    }
    check(differ, "the optimized S11 curves differ from the initial ones");
  }

  // Ground truth vs engine: an independent bridge export of the fixture,
  // evaluated by the closed-form engine on the run grid, must equal the
  // reported initial curves bitwise (same file content, same engine).
  {
    QTemporaryDir truthDir;
    check(truthDir.isValid(), "temporary directory for the curve truth");
    const QString truthJson = truthDir.filePath(
        QStringLiteral("truth.altawr.json"));
    check(altawrBridgeExportCanonicalJson(schPath, truthJson).isEmpty(),
          "the independent truth export succeeds");
    const auto schematic =
        altawr::core::loadCanonicalSchematic(truthJson.toStdString());
    altawr::engine::AwrClosedFormEngine engine;
    const altawr::engine::EvaluationResult truth =
        engine.evaluate(schematic.circuit, schematic.analysis);
    check(static_cast<int>(truth.points.size()) ==
              report.curvesBefore.points.size(),
          "the engine truth carries the same point count");
    if(static_cast<int>(truth.points.size()) ==
           report.curvesBefore.points.size()) {
      bool allEqual = true;
      for(int index = 0; index < report.curvesBefore.points.size(); ++index) {
        const altawr::engine::SParameterPoint& expected = truth.points[static_cast<std::size_t>(index)];
        const AltawrRunoptSPoint& actual =
            report.curvesBefore.points.at(index);
        allEqual &= actual.frequencyHz == expected.frequency_hz &&
            actual.s[AltawrS11Index] == expected.s11() &&
            actual.s[AltawrS21Index] == expected.s21() &&
            actual.s[AltawrS12Index] == expected.s12() &&
            actual.s[AltawrS22Index] == expected.s22();
      }
      check(allEqual, "the initial curves equal the engine truth bitwise");
    }

    // The certified objective on the truth equals the reported initial cost,
    // and on the optimized curves equals the reported best cost: the plotted
    // curves are exactly the ones the reported costs came from.
    const auto objective = happyPathObjective();
    check(objective.evaluate(truth).total_cost == report.initialCost,
          "the objective on the initial curves equals the reported initial "
          "cost");
    check(objective.evaluate(curvesToResult(report.curvesAfter)).total_cost ==
              report.bestCost,
          "the objective on the optimized curves equals the reported best "
          "cost");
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
  request.algorithm = QStringLiteral("grid");
  request.maxEvals = 1;

  AltawrRunoptReport report;
  const bool runOk =
      altawrRunOptimization(request, &report, &error);
  check(runOk,
        "the budget-terminated run returns cleanly: " + error.toStdString());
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
  // dB checkbox. (Column indexes per the W-G-2 goal table: 0 kind, 2 column
  // port, 8 dB.)
  auto* kindCombo =
      qobject_cast<QComboBox*>(table->cellWidget(0, 0));
  auto* columnPort =
      qobject_cast<QSpinBox*>(table->cellWidget(0, 2));
  auto* dbCheck = qobject_cast<QCheckBox*>(table->cellWidget(0, 8));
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
  check(request.algorithm == altawrRunoptDefaultAlgorithmName(),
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
    check(randomRequest.algorithm == QStringLiteral("random"),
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
    const int lessIndex = ruleCombo->findText(QStringLiteral("меньше"));
    check(lessIndex >= 0, "the rule combo lists 'less than'");
    ruleCombo->setCurrentIndex(lessIndex);
    AltawrRunoptRequest ruleRequest;
    dialog.fillRequest(&ruleRequest);
    check(ruleRequest.goals.size() == 1 &&
              ruleRequest.goals.at(0).rule == AltawrRunoptRule::LessThan,
          "the rule combo selection maps onto the request goal");
  }

  // The persisted-settings glue on the dialog: applying a stored state
  // prefills every field and collectSettings reads exactly that state back.
  AltawrRunSettings stored;
  stored.gridStartHz = 10.0e6;
  stored.gridStopHz = 100.0e6;
  stored.gridPoints = 41;
  AltawrRunoptGoal vswrGoal;
  vswrGoal.kind = AltawrRunoptGoalKind::Vswr;
  vswrGoal.rule = AltawrRunoptRule::LessThan;
  vswrGoal.target = 1.5;
  vswrGoal.weight = 2.0;
  stored.goals = {defaultGoal(), vswrGoal};
  stored.algorithm = QStringLiteral("random");
  dialog.applySettings(stored);
  const AltawrRunSettings collected = dialog.collectSettings();
  check(collected.gridStartHz == stored.gridStartHz &&
            collected.gridStopHz == stored.gridStopHz &&
            collected.gridPoints == stored.gridPoints,
        "applySettings prefills the grid; collectSettings reads it back");
  check(collected.goals.size() == stored.goals.size(),
        "applySettings rebuilds the goal rows");
  check(collected.algorithm == stored.algorithm,
        "applySettings selects the stored algorithm");
}

// The solver-backend combo + per-run binding pins (sparse-default REV 2):
// the compiled-in registry in the combo with the runtime-default entry,
// the selection mapped onto the request, and the named validation against
// the registry (mkl is the deterministic not-compiled-in name in every
// build).
// The acceptance wave-2 dialog guards: the screen-fit cap (stage 5 FAIL:
// the dialog measured 1178 px on a 1024 px screen — Run/Cancel outside the
// viewport), the internal scroll host, the full algorithm registry in the
// combo (stage 5: the popup viewport truncated the list at the
// QComboBox default of 10 visible items) and the Russian dialog surface.
void runDialogScreenFitAndRegistry(const AltawrRunoptPreflight& preflight)
{
  AltawrRunDialog dialog(preflight);

  // The Russian dialog surface (the mixed-language finding): the title and
  // the run button are Russian literals now.
  check(dialog.windowTitle() == QStringLiteral("Запуск оптимизации AltAWR"),
        "wave2: the run dialog title is Russian");
  auto* buttons = dialog.findChild<QDialogButtonBox*>();
  check(buttons != nullptr &&
            buttons->button(QDialogButtonBox::Ok)->text() ==
                QStringLiteral("Запустить"),
        "wave2: the run button is Russian");

  // The screen-fit cap: the dialog never exceeds the available screen
  // geometry, the scroll host exists, and the button box stays OUTSIDE the
  // scrolled content (always reachable).
  const QRect available = QApplication::primaryScreen()->availableGeometry();
  check(dialog.maximumWidth() > 0 &&
            dialog.maximumWidth() <= available.width(),
        "wave2: the run dialog width is capped by the screen");
  check(dialog.maximumHeight() > 0 &&
            dialog.maximumHeight() <= available.height(),
        "wave2: the run dialog height is capped by the screen "
        "(the 1178-px-on-1024 screen defect class)");
  auto* scroll = dialog.findChild<QScrollArea*>(
      QStringLiteral("altawrRunDialogContentScroll"));
  check(scroll != nullptr, "wave2: the run dialog hosts an internal scroll");
  if(buttons != nullptr && scroll != nullptr) {
    check(buttons->parentWidget() != scroll->widget(),
          "wave2: Run/Cancel stay pinned outside the scrolled content");
  }

  // The algorithm registry is fully enumerable: the combo item count
  // equals the available registry entries, and the popup budget covers the
  // whole list (the 10-of-16 acceptance read).
  QComboBox* algorithm =
      dialog.findChild<QComboBox*>(QStringLiteral("altawrAlgorithmCombo"));
  check(algorithm != nullptr, "wave2: the algorithm combo exists");
  if(algorithm != nullptr) {
    int availableCount = 0;
    bool sgaAvailable = false;
    bool mbhAvailable = false;
    for(const AltawrRunoptAlgorithmEntry& entry :
        altawrRunoptAlgorithmEntries()) {
      if(!entry.available) continue;
      ++availableCount;
      sgaAvailable |= entry.name == QStringLiteral("pagmo_sga");
      mbhAvailable |= entry.name == QStringLiteral("pagmo_mbh");
    }
    check(algorithm->count() == availableCount,
          "wave2: the combo lists exactly the available registry entries");
    check(algorithm->maxVisibleItems() >= algorithm->count(),
          "wave2: the popup budget covers the whole list (no 10-item "
          "viewport truncation)");
#if defined(ALTAWR_WITH_PAGMO)
    check(availableCount >= 16,
          "wave2: the pagmo+NLopt build registers all 16 algorithms");
    check(sgaAvailable && mbhAvailable,
          "wave2: the pagmo kernel entries are available");
    check(algorithm->findText(QStringLiteral("pagmo sga")) >= 0 &&
              algorithm->findText(QStringLiteral("pagmo mbh (restart wrapper)"))
                  >= 0,
          "wave2: the pagmo kernel labels are in the combo");
#endif
  }
}

// The live-publish cadence guard (stage 6: the feed-driven publishes
// decayed to 0.74 Hz with 0.28-2.57 s jitter under the archipelago
// barriers): with a set interval the snapshot lands in the pending slot
// (nothing applies before the timer tick) and the wall clock applies it —
// the completion flush bypasses the timer.
void runMonitorDialogCadence()
{
  AltawrMonitorSetup setup;
  setup.enabled = true;
  setup.updateSeconds = 1.0;
  AltawrMonitorDialog dialog(setup, QList<AltawrRunoptGoal>(), 1.0e6, 2.0e6,
                             nullptr);
  QLabel* status = dialog.findChild<QLabel*>(
      QStringLiteral("altawrMonitorStatusLabel"));
  check(status != nullptr, "wave2 cadence: the status label exists");

  AltawrMonitorSnapshot snapshot;
  snapshot.evaluations = 7;
  snapshot.hasBest = true;
  snapshot.bestCost = 0.5;
  dialog.publishSnapshot(snapshot);
  // The publish must NOT apply synchronously (the pending slot + timer).
  check(status->text().contains(QStringLiteral("Ожидание")),
        "wave2 cadence: a timed publish defers to the wall-clock tick");

  // The timer applies within its interval (+ slack for the CI scheduler).
  QElapsedTimer waitClock;
  waitClock.start();
  while(waitClock.elapsed() < 2500 &&
        !status->text().contains(QStringLiteral("Оценка")))
    QApplication::processEvents(QEventLoop::AllEvents, 50);
  check(status->text().contains(QStringLiteral("Оценка")),
        "wave2 cadence: the timer applies the pending snapshot at the set "
        "interval");

  // The completion flush bypasses the timer: immediate apply.
  AltawrMonitorSnapshot finalSnapshot;
  finalSnapshot.evaluations = 9;
  finalSnapshot.finalFlush = true;
  dialog.publishSnapshot(finalSnapshot);
  QApplication::processEvents(QEventLoop::AllEvents, 50);
  check(status->text().contains(QStringLiteral("Оценка 9")),
        "wave2 cadence: the completion flush applies immediately");
}

void runSolverBackendCombo(const AltawrRunoptPreflight& preflight)
{
  AltawrRunDialog dialog(preflight);
  QString errorText;
  auto* combo = dialog.findChild<QComboBox*>(
      QStringLiteral("altawrSolverBackendCombo"));
  check(combo != nullptr, "the dialog has the solver-backend combo");
  if(!combo) {
    return;
  }
  const std::size_t registrySize =
      altawr::engine::detail::availableSolverBackends().size();
  check(static_cast<std::size_t>(combo->count()) == registrySize + 1,
        "the combo lists the runtime-default entry + the compiled-in "
        "registry");
  check(combo->itemData(0).toString() == QStringLiteral("default"),
        "the combo's first entry is the runtime default");
  const QString defaultName =
      altawr::engine::solverBackendName(
          altawr::engine::SolverBackend::compiled_default);
  check(combo->itemText(0).contains(defaultName),
        "the default entry's label names what the chain resolves to (" +
            defaultName.toStdString() + ")");

  // The default selection maps onto the request as "default" (the empty-
  // handed runtime chain, klu in the full build).
  AltawrRunoptRequest defaultRequest;
  dialog.fillRequest(&defaultRequest);
  check(defaultRequest.solverBackend == QStringLiteral("default"),
        "the default selection fills the request with 'default'");
  check(altawrValidateParallelConfig(defaultRequest, &errorText),
        "the default request passes the validation");

  // An explicit compiled-in selection maps onto the request and passes the
  // validation (own = the certified carrier; the full registry is
  // exercised per backend by the core's solver_default_policy_tests).
  const int ownIndex = combo->findData(QStringLiteral("own"));
  check(ownIndex >= 0, "the combo lists the certified own backend");
  if(ownIndex >= 0) {
    combo->setCurrentIndex(ownIndex);
    AltawrRunoptRequest ownRequest;
    dialog.fillRequest(&ownRequest);
    check(ownRequest.solverBackend == QStringLiteral("own"),
          "the own selection fills the request");
    check(altawrValidateParallelConfig(ownRequest, &errorText),
          "the own request passes the validation");
    const AltawrRunSettings collected = dialog.collectSettings();
    check(collected.solverBackend == QStringLiteral("own"),
          "collectSettings reads the solver-backend selection back");
    combo->setCurrentIndex(0);
  }

  // The named fail-fasts: a not-compiled-in backend (mkl — never compiled)
  // names the build's registry; a non-registry spelling is rejected.
  AltawrRunoptRequest mklRequest;
  mklRequest.solverBackend = QStringLiteral("mkl");
  check(!altawrValidateParallelConfig(mklRequest, &errorText),
        "the mkl request fails the validation");
  checkContains(errorText, "not compiled into this build",
                "the mkl error names the unavailability");
  AltawrRunoptRequest bogusRequest;
  bogusRequest.solverBackend = QStringLiteral("perkus");
  check(!altawrValidateParallelConfig(bogusRequest, &errorText),
        "a non-registry spelling fails the validation");
  checkContains(errorText, "not a registry name",
                "the bogus error names the registry");
}

// The registry-driven algorithm surface (the W-J UI overhaul): the fork's
// entries mirror the core's certified registry verbatim (names, labels,
// availability, executor flags, per-algorithm descriptors), the default is
// the registry's recommendation when compiled in, and Grid/Random are
// always in.
void runAlgorithmList()
{
  const QList<AltawrRunoptAlgorithmEntry> entries =
      altawrRunoptAlgorithmEntries();
  bool hasGrid = false;
  bool hasRandom = false;
  bool hasNlopt = false;
  bool gridEntryOk = true;
  for (const AltawrRunoptAlgorithmEntry& entry : entries) {
    hasGrid |= entry.name == QStringLiteral("grid");
    hasRandom |= entry.name == QStringLiteral("random");
    hasNlopt |= entry.name == QStringLiteral("nlopt_ln_sbplx");
    if (entry.name == QStringLiteral("grid")) {
      // The W-P surface: grid carries the executor flag (the workers > 1
      // ordered-commit candidate dispatch) and still no tunables.
      gridEntryOk = entry.params.isEmpty() && entry.executor &&
                    entry.available;
    }
    // The fork entry mirrors the core registry's canonical spelling: the
    // name round-trips through the core's certified parser.
    bool coreKnows = false;
    for (const altawr::tools::E2eAlgorithmEntry& core :
         altawr::tools::e2eAlgorithmRegistry()) {
      coreKnows |= QLatin1String(core.name) == entry.name;
    }
    check(coreKnows,
          "the fork entry '" + entry.name.toStdString() +
              "' is a certified core registry name");
  }
  check(hasGrid && hasRandom,
        "the algorithm registry always offers Grid and Random");
  check(gridEntryOk,
        "Grid carries no tunables and is always available");
#if defined(ALTAWR_WITH_NLOPT)
  check(hasNlopt, "the NLopt-enabled build lists NLopt LN_SBPLX");
  check(altawrRunoptDefaultAlgorithmName() == QStringLiteral("nlopt_ln_sbplx"),
        "the NLopt-enabled build defaults to NLopt");
#else
  check(!hasNlopt, "the NLopt-free build hides the NLopt entry");
  check(altawrRunoptDefaultAlgorithmName() == QStringLiteral("grid"),
        "the NLopt-free build defaults to Grid");
#endif
  // The certified algorithms the stale hardcoded list missed appear
  // automatically: the S10 Luksan set and the W-A mbh wrapper.
  bool hasLuksanLbfgs = false;
  bool hasMbh = false;
  int mbhParamCount = 0;
  for (const AltawrRunoptAlgorithmEntry& entry : entries) {
    hasLuksanLbfgs |= entry.name == QStringLiteral("nlopt_LD_LBFGS");
    if (entry.name == QStringLiteral("pagmo_mbh")) {
      hasMbh = true;
      mbhParamCount = entry.params.size();
    }
  }
  check(hasLuksanLbfgs, "the registry lists the certified nlopt_LD_LBFGS");
  check(hasMbh, "the registry lists the certified pagmo_mbh wrapper");
  check(mbhParamCount == 6,
        "pagmo_mbh declares its six certified tunables (seed + population "
        "+ inner algorithm/generations/stop/perturb)");
  // The W-P batch-fitness entries: the registry-driven combo lists them
  // with the executor flag set (the workers > 1 batch surface) and the
  // population descriptor present.
  for (const char* batchName : {"pagmo_de", "pagmo_pso_gen"}) {
    bool found = false;
    for (const AltawrRunoptAlgorithmEntry& entry : entries) {
      if (entry.name == QLatin1String(batchName)) {
        found = true;
        check(entry.executor,
              QStringLiteral("%1 carries the executor flag (the batch "
                             "workers surface)").arg(entry.name).toUtf8().constData());
        bool hasPopulation = false;
        for (const AltawrRunoptAlgorithmParam& param : entry.params) {
          hasPopulation |= param.key == QStringLiteral("pagmo_population");
        }
        check(hasPopulation,
              QStringLiteral("%1 declares the pagmo_population "
                             "descriptor").arg(entry.name).toUtf8().constData());
      }
    }
    check(found, QStringLiteral("the registry lists the certified %1 "
                                "batch kernel").arg(batchName).toUtf8().constData());
  }
#if defined(ALTAWR_WITH_PAGMO)
  for (const AltawrRunoptAlgorithmEntry& entry : entries) {
    if (entry.name == QStringLiteral("pagmo_mbh")) {
      check(entry.available, "the pagmo build compiles pagmo_mbh in");
    }
  }
#else
  for (const AltawrRunoptAlgorithmEntry& entry : entries) {
    if (entry.name == QStringLiteral("pagmo_mbh")) {
      check(!entry.available,
            "the pagmo-free build lists pagmo_mbh as unavailable");
    }
  }
#endif
}

// The registry-driven dialog (the W-J UI overhaul): the combo lists exactly
// the available registry entries, the per-algorithm parameter panel renders
// the selected algorithm's descriptors, the values flow into the request
// and the stored settings round-trip per algorithm (the mbh surface
// included).
void runRegistryDrivenCombo(const AltawrRunoptPreflight& preflight)
{
  AltawrRunDialog dialog(preflight);
  auto* combo =
      dialog.findChild<QComboBox*>(QStringLiteral("altawrAlgorithmCombo"));
  check(combo != nullptr, "the dialog has the algorithm combo");
  if (!combo) {
    return;
  }
  // The combo contents == the available registry entries (no hardcoded
  // fork-side list can drift).
  int availableCount = 0;
  for (const AltawrRunoptAlgorithmEntry& entry :
       altawrRunoptAlgorithmEntries()) {
    if (entry.available) {
      ++availableCount;
      const int index = combo->findData(entry.name);
      check(index >= 0,
            "the combo lists the available registry entry '" +
                entry.name.toStdString() + "'");
    }
  }
  check(combo->count() == availableCount,
        "the combo lists exactly the available registry entries");

  // The parameter panel switches with the selection: pagmo_mbh shows its
  // five certified tunables with the certified defaults.
  const int mbhIndex = combo->findData(QStringLiteral("pagmo_mbh"));
#if defined(ALTAWR_WITH_PAGMO)
  check(mbhIndex >= 0, "the combo lists pagmo_mbh in this build");
  if (mbhIndex >= 0) {
    combo->setCurrentIndex(mbhIndex);
    AltawrRunoptRequest mbhRequest;
    dialog.fillRequest(&mbhRequest);
    check(mbhRequest.algorithm == QStringLiteral("pagmo_mbh"),
          "the mbh selection maps onto the request");
    check(mbhRequest.pagmoSeed == 0 &&
              mbhRequest.mbhInnerAlgorithm == QStringLiteral("de") &&
              mbhRequest.mbhInnerGenerations == 1 &&
              mbhRequest.mbhStop == 5 && mbhRequest.mbhPerturb == 0.01,
          "the mbh rows carry the certified defaults");
    check(dialog.findChild<QLineEdit*>(
              QStringLiteral("altawrParam_pagmo_seed")) != nullptr &&
              dialog.findChild<QLineEdit*>(
                  QStringLiteral("altawrParam_mbh_inner_generations")) !=
                  nullptr &&
              dialog.findChild<QLineEdit*>(
                  QStringLiteral("altawrParam_mbh_stop")) != nullptr &&
              dialog.findChild<QLineEdit*>(
                  QStringLiteral("altawrParam_mbh_perturb")) != nullptr &&
              dialog.findChild<QComboBox*>(
                  QStringLiteral("altawrParam_mbh_inner_algorithm")) !=
                  nullptr,
          "the panel renders the five mbh descriptor rows");

    // The edited values flow request-ward and pass the core-mirroring
    // validation.
    auto* seedEdit = dialog.findChild<QLineEdit*>(
        QStringLiteral("altawrParam_pagmo_seed"));
    auto* innerGens = dialog.findChild<QLineEdit*>(
        QStringLiteral("altawrParam_mbh_inner_generations"));
    auto* stopEdit =
        dialog.findChild<QLineEdit*>(QStringLiteral("altawrParam_mbh_stop"));
    auto* perturbEdit = dialog.findChild<QLineEdit*>(
        QStringLiteral("altawrParam_mbh_perturb"));
    auto* innerCombo = dialog.findChild<QComboBox*>(
        QStringLiteral("altawrParam_mbh_inner_algorithm"));
    seedEdit->setText(QStringLiteral("4242"));
    innerGens->setText(QStringLiteral("3"));
    stopEdit->setText(QStringLiteral("7"));
    perturbEdit->setText(QStringLiteral("0.25"));
    innerCombo->setCurrentIndex(innerCombo->findText(QStringLiteral("sga")));
    AltawrRunoptRequest edited;
    dialog.fillRequest(&edited);
    check(edited.pagmoSeed == 4242 && edited.mbhInnerGenerations == 3 &&
              edited.mbhStop == 7 && edited.mbhPerturb == 0.25 &&
              edited.mbhInnerAlgorithm == QStringLiteral("sga"),
          "the edited mbh rows map onto the request");
    QString errorText;
    check(altawrValidateParallelConfig(edited, &errorText),
          "the edited mbh request passes the validation: " +
              errorText.toStdString());

    // The settings round-trip: collect -> toMap/fromMap -> optsetup
    // serialize/parse all preserve the per-algorithm values.
    const AltawrRunSettings collected = dialog.collectSettings();
    check(collected.algorithm == QStringLiteral("pagmo_mbh") &&
              collected.pagmoSeed == 4242 &&
              collected.mbhInnerGenerations == 3 &&
              collected.mbhStop == 7 && collected.mbhPerturb == 0.25 &&
              collected.mbhInnerAlgorithm == QStringLiteral("sga"),
          "collectSettings reads the edited mbh rows back");
    QString mapError;
    AltawrRunSettings fromMap;
    check(altawrRunSettingsFromMap(altawrRunSettingsToMap(collected),
                                   &fromMap, &mapError),
          "the mbh settings round-trip through the QVariantMap: " +
              mapError.toStdString());
    check(fromMap.mbhInnerAlgorithm == QStringLiteral("sga") &&
              fromMap.mbhInnerGenerations == 3 && fromMap.mbhStop == 7 &&
              fromMap.mbhPerturb == 0.25,
          "the mbh values survive the map round trip");
    std::string setupText;
    check(altawrSerializeOptSetup(fromMap, &setupText, &mapError),
          "the mbh settings serialize into the setup file: " +
              mapError.toStdString());
    AltawrRunSettings fromSetup;
    check(altawrParseOptSetup(setupText, &fromSetup, &mapError),
          "the mbh setup block parses back: " + mapError.toStdString());
    check(fromSetup.algorithm == QStringLiteral("pagmo_mbh") &&
              fromSetup.mbhInnerAlgorithm == QStringLiteral("sga") &&
              fromSetup.mbhInnerGenerations == 3 && fromSetup.mbhStop == 7 &&
              fromSetup.mbhPerturb == 0.25,
          "the mbh values survive the optsetup round trip");

    // applySettings on a fresh dialog restores the algorithm AND its
    // per-algorithm parameter rows.
    AltawrRunDialog restored(preflight);
    restored.applySettings(fromSetup);
    AltawrRunoptRequest restoredRequest;
    restored.fillRequest(&restoredRequest);
    check(restoredRequest.algorithm == QStringLiteral("pagmo_mbh") &&
              restoredRequest.pagmoSeed == 4242 &&
              restoredRequest.mbhInnerAlgorithm == QStringLiteral("sga") &&
              restoredRequest.mbhInnerGenerations == 3 &&
              restoredRequest.mbhStop == 7 && restoredRequest.mbhPerturb == 0.25,
          "applySettings restores the stored algorithm with its mbh rows");

    // Empty scalar rows fall back to the certified descriptor defaults.
    seedEdit->setText(QString());
    AltawrRunoptRequest defaulted;
    dialog.fillRequest(&defaulted);
    check(defaulted.pagmoSeed == 0,
          "an empty pagmo seed row falls back to the certified default");
  }
#else
  check(mbhIndex < 0,
        "the pagmo-free build hides the pagmo_mbh combo entry");
#endif

  // Switching to Grid hides the parameter rows (Grid carries no tunables)
  // and resets the algorithm-specific request fields to their defaults.
  const int gridIndex = combo->findData(QStringLiteral("grid"));
  check(gridIndex >= 0, "the combo lists Grid");
  if (gridIndex >= 0) {
    combo->setCurrentIndex(gridIndex);
    check(dialog.findChild<QLabel*>(
              QStringLiteral("altawrParamsEmptyLabel")) != nullptr,
          "the panel shows the no-tunables notice for Grid");
    AltawrRunoptRequest gridRequest;
    dialog.fillRequest(&gridRequest);
    check(gridRequest.algorithm == QStringLiteral("grid") &&
              gridRequest.mbhInnerGenerations == 1 && gridRequest.mbhStop == 5,
          "the Grid selection resets the algorithm-specific fields");

    // The multistart panel: the three certified tunables (the parallel
    // group keeps only the parallelization level).
    const int multistartIndex = combo->findData(QStringLiteral("multistart"));
#if defined(ALTAWR_WITH_NLOPT)
    check(multistartIndex >= 0,
          "the NLopt-enabled build lists Multistart");
    if (multistartIndex >= 0) {
      combo->setCurrentIndex(multistartIndex);
      check(dialog.findChild<QLineEdit*>(
                QStringLiteral("altawrParam_multistart_k")) != nullptr &&
                dialog.findChild<QComboBox*>(
                    QStringLiteral("altawrParam_multistart_local_algorithm")) !=
                    nullptr &&
                dialog.findChild<QLineEdit*>(
                    QStringLiteral("altawrParam_multistart_seed")) != nullptr,
            "the panel renders the multistart descriptor rows");
      auto* kEdit = dialog.findChild<QLineEdit*>(
          QStringLiteral("altawrParam_multistart_k"));
      kEdit->setText(QStringLiteral("9"));
      AltawrRunoptRequest multistartRequest;
      dialog.fillRequest(&multistartRequest);
      check(multistartRequest.algorithm == QStringLiteral("multistart") &&
                multistartRequest.multistartK == 9,
            "the multistart k row maps onto the request");
    }
#else
    check(multistartIndex < 0,
          "the NLopt-free build hides the Multistart combo entry");
#endif
  }
}

// The request-level fail-fasts of the registry-driven algorithm surface:
// the certified-name gate, the mbh restart gates (the exact adapter
// wordings), the 32-bit pagmo seed range and the executor P_total rule.
void runAlgorithmFailFasts()
{
  QString errorText;
  AltawrRunoptRequest base;
  base.gridStartHz = 100e6;
  base.gridStopHz = 1e9;
  base.gridPoints = 91;
  base.goals.append(defaultGoal());

  // An unknown spelling is not a certified registry name.
  {
    AltawrRunoptRequest request = base;
    request.algorithm = QStringLiteral("perkus");
    check(!altawrValidateParallelConfig(request, &errorText),
          "an unknown algorithm name fails the validation");
    checkContains(errorText, "not a certified registry name",
                  "the unknown-name error names the registry");
  }
  // The mbh restart gates (only on builds that compile pagmo_mbh's
  // availability gate past the registry check; on pagmo-free builds the
  // availability gate fires first — both are named fail-fasts).
  {
    AltawrRunoptRequest request = base;
    request.algorithm = QStringLiteral("pagmo_mbh");
    request.mbhInnerAlgorithm = QStringLiteral("nsga2");
    const bool validated = altawrValidateParallelConfig(request, &errorText);
#if defined(ALTAWR_WITH_PAGMO)
    check(!validated, "a bogus mbh inner algorithm fails the validation");
    checkContains(errorText,
                  "pagmo mbh inner algorithm must be one of de, pso_gen, "
                  "sga, sade, de1220",
                  "the inner-algorithm error mirrors the adapter wording");
#else
    check(!validated, "pagmo_mbh fails the validation on a pagmo-free build");
    checkContains(errorText, "not compiled into this build",
                  "the availability error names the build");
#endif
  }
#if defined(ALTAWR_WITH_PAGMO)
  {
    AltawrRunoptRequest request = base;
    request.algorithm = QStringLiteral("pagmo_mbh");
    request.mbhInnerGenerations = 0;
    check(!altawrValidateParallelConfig(request, &errorText),
          "zero mbh inner generations fail the validation");
    checkContains(errorText, "pagmo mbh inner generations must be at least one",
                  "the inner-generations error mirrors the adapter wording");
  }
  {
    AltawrRunoptRequest request = base;
    request.algorithm = QStringLiteral("pagmo_mbh");
    request.mbhStop = 0;
    check(!altawrValidateParallelConfig(request, &errorText),
          "zero mbh stop fails the validation");
    checkContains(errorText, "pagmo mbh stop must be at least one",
                  "the stop error mirrors the adapter wording");
  }
  {
    AltawrRunoptRequest request = base;
    request.algorithm = QStringLiteral("pagmo_mbh");
    request.mbhPerturb = 1.5;
    check(!altawrValidateParallelConfig(request, &errorText),
          "an out-of-window mbh perturb fails the validation");
    checkContains(errorText, "pagmo mbh perturb must be in (0, 1]",
                  "the perturb error mirrors the adapter wording");
  }
  {
    AltawrRunoptRequest request = base;
    request.algorithm = QStringLiteral("pagmo_mbh");
    request.pagmoSeed = quint64(4294967296ULL);
    check(!altawrValidateParallelConfig(request, &errorText),
          "a 33-bit pagmo seed fails the validation");
    checkContains(errorText, "32-bit pagmo seed range",
                  "the seed error names the pagmo range");
  }
  {
    AltawrRunoptRequest request = base;
    request.algorithm = QStringLiteral("pagmo_mbh");
    request.mbhPerturb = 0.0;
    check(!altawrValidateParallelConfig(request, &errorText),
          "a zero mbh perturb fails the validation");
    // The certified defaults pass.
    AltawrRunoptRequest passing = base;
    passing.algorithm = QStringLiteral("pagmo_mbh");
    check(altawrValidateParallelConfig(passing, &errorText),
          "the default mbh request passes the validation: " +
              errorText.toStdString());
  }
#endif
  // The executor P_total rule stays registry-driven (multistart).
  {
    AltawrRunoptRequest request = base;
    request.algorithm = QStringLiteral("multistart");
    request.workers = 2;
    request.freqThreads = 4;
#if defined(ALTAWR_WITH_NLOPT)
    check(!altawrValidateParallelConfig(request, &errorText),
          "the P_total rule fires on the multistart executor");
    checkContains(errorText,
                  "must not exceed the worker count",
                  "the P_total error names the budget rule");
    // The W-P surface: grid is an executor entry too (ordered-commit
    // candidates), so the P_total rule covers it the same way.
    AltawrRunoptRequest gridRequest = request;
    gridRequest.algorithm = QStringLiteral("grid");
    check(!altawrValidateParallelConfig(gridRequest, &errorText),
          "the P_total rule fires on the grid executor (W-P)");
    gridRequest.freqThreads = 2;
    check(altawrValidateParallelConfig(gridRequest, &errorText),
          "the grid executor validates inside its worker budget: " +
              errorText.toStdString());
#else
    check(!altawrValidateParallelConfig(request, &errorText),
          "multistart fails the validation on an NLopt-free build");
#endif
  }
}

// The persisted-state compatibility of the registry-driven identity:
// legacy numeric algorithm values load (the old enum order mapped onto the
// canonical names), unknown names fail the named load, and the certified
// names the fork previously rejected in setup files (the W-A extensions)
// now parse.
void runAlgorithmPersistence()
{
  QString errorText;
  // A minimal valid state body the legacy algorithm values load against.
  const auto legacyState = [](int algorithmValue) {
    QVariantMap map;
    map.insert(QStringLiteral("gridStartHz"), 100.0e6);
    map.insert(QStringLiteral("gridStopHz"), 1.0e9);
    map.insert(QStringLiteral("gridPoints"),
               static_cast<qulonglong>(91));
    QVariantList goals;
    QVariantMap goal;
    goal.insert(QStringLiteral("kind"), 0);
    goal.insert(QStringLiteral("rule"), 0);
    goal.insert(QStringLiteral("target"), 0.0);
    goal.insert(QStringLiteral("weight"), 1.0);
    goal.insert(QStringLiteral("rowPort"), 1);
    goal.insert(QStringLiteral("columnPort"), 1);
    goals.append(goal);
    map.insert(QStringLiteral("goals"), goals);
    map.insert(QStringLiteral("algorithm"), algorithmValue);
    return map;
  };
  {
    AltawrRunSettings loaded;
    check(altawrRunSettingsFromMap(legacyState(2), &loaded, &errorText),
          "the legacy numeric algorithm 2 loads: " +
              errorText.toStdString());
    check(loaded.algorithm == QStringLiteral("nlopt_ln_sbplx"),
          "the legacy 2 maps onto nlopt_ln_sbplx");
  }
  {
    AltawrRunSettings loaded;
    check(altawrRunSettingsFromMap(legacyState(9), &loaded, &errorText),
          "the legacy numeric algorithm 9 loads: " +
              errorText.toStdString());
    check(loaded.algorithm == QStringLiteral("pagmo_de1220"),
          "the legacy 9 maps onto pagmo_de1220");
  }
  {
    AltawrRunSettings loaded;
    check(!altawrRunSettingsFromMap(legacyState(42), &loaded, &errorText),
          "an out-of-range legacy algorithm fails the named load");
    checkContains(errorText, "not a certified registry name",
                  "the legacy failure names the registry");
  }
  {
    QVariantMap map = legacyState(0);
    map.insert(QStringLiteral("algorithm"), QStringLiteral("pagmo_mbh"));
    AltawrRunSettings loaded;
    check(altawrRunSettingsFromMap(map, &loaded, &errorText),
          "a stored pagmo_mbh name loads: " + errorText.toStdString());
    check(loaded.algorithm == QStringLiteral("pagmo_mbh") &&
              loaded.mbhInnerAlgorithm == QStringLiteral("de"),
          "the stored name loads with the certified mbh defaults");
  }
  // The setup-file compatibility: an OLD-format file (no mbh block, the
  // pre-overhaul algorithm set) loads unchanged; the W-A extension names
  // (previously the named parse-level rejection) now parse.
  {
    const std::string oldSetup =
        "{\n"
        "  \"schema\": \"altawr-goals\",\n"
        "  \"format_version\": 1,\n"
        "  \"grid\": {\"start_hz\": 1e+08, \"stop_hz\": 1e+09, \"points\": 91},\n"
        "  \"algorithm\": \"nlopt_ln_sbplx\",\n"
        "  \"goals\": [\n"
        "    {\"measurement\": \"|S(1,1)|\", \"rule\": \"equal\", \"target\": 0, "
        "\"weight\": 1, \"row_port\": 1, \"column_port\": 1, \"db\": false}\n"
        "  ]\n"
        "}\n";
    AltawrRunSettings loaded;
    check(altawrParseOptSetup(oldSetup, &loaded, &errorText),
          "an old-format setup file loads unchanged: " +
              errorText.toStdString());
    check(loaded.algorithm == QStringLiteral("nlopt_ln_sbplx"),
          "the old setup algorithm loads");
    check(loaded.mbhStop == 5,
          "the absent mbh block keeps the certified defaults");
  }
  {
    const auto setupWithAlgorithm = [](const char* algorithm) {
      return std::string(
                 "{\n"
                 "  \"schema\": \"altawr-goals\",\n"
                 "  \"format_version\": 1,\n"
                 "  \"grid\": {\"start_hz\": 1e+08, \"stop_hz\": 1e+09, "
                 "\"points\": 91},\n"
                 "  \"algorithm\": \"") +
             algorithm +
             "\",\n"
             "  \"goals\": [\n"
             "    {\"measurement\": \"|S(1,1)|\", \"rule\": \"equal\", "
             "\"target\": 0, \"weight\": 1, \"row_port\": 1, "
             "\"column_port\": 1, \"db\": false}\n"
             "  ]\n"
             "}\n";
    };
    AltawrRunSettings mbhSetup;
    check(altawrParseOptSetup(setupWithAlgorithm("pagmo_mbh"), &mbhSetup,
                              &errorText),
          "a pagmo_mbh setup file parses (the W-A extension): " +
              errorText.toStdString());
    check(mbhSetup.algorithm == QStringLiteral("pagmo_mbh"),
          "the pagmo_mbh setup algorithm loads");
    AltawrRunSettings luksanSetup;
    check(altawrParseOptSetup(setupWithAlgorithm("nlopt_LD_LBFGS"),
                              &luksanSetup, &errorText),
          "an nlopt_LD_LBFGS setup file parses (the S10 extension): " +
              errorText.toStdString());
    check(luksanSetup.algorithm == QStringLiteral("nlopt_LD_LBFGS"),
          "the nlopt_LD_LBFGS setup algorithm loads");
    AltawrRunSettings unknownSetup;
    check(!altawrParseOptSetup(setupWithAlgorithm("adam"), &unknownSetup,
                               &errorText),
          "an unknown setup algorithm still fails the named parse");
    checkContains(errorText, "adam", "the parse failure names the spelling");
  }
}

// The fork-side composability point of the checkpoint+switch matrix
// (registry-driven identities): a checkpoint recorded under one certified
// algorithm resumes onto that algorithm AND switches to any other
// available one; the provenance chain stays intact either way.
void runAlgorithmSwitchChain()
{
  altawr::tools::OptCheckpoint checkpoint;
  checkpoint.algorithm = "pagmo_mbh";
  checkpoint.fstart_hz = 100.0e6;
  checkpoint.fstop_hz = 1.0e9;
  checkpoint.points = 91;
  altawr::tools::OptCheckpointGoal goal;
  goal.measurement = "|S(1,1)|";
  goal.rule = "equal";
  goal.target = 0.0;
  goal.weight = 1.0;
  goal.row_port = 1;
  goal.column_port = 1;
  goal.range_start_hz = 100.0e6;
  goal.range_stop_hz = 1.0e9;
  checkpoint.goals.push_back(goal);
  altawr::tools::OptCheckpointVariable variable;
  variable.element = "C1";
  variable.parameter = "C";
  variable.minimum = 7e-12;
  variable.maximum = 14e-12;
  checkpoint.variables.push_back(variable);
  checkpoint.best_values.push_back(9.596e-12);
  checkpoint.best_cost = 0.03125;
  checkpoint.evaluations_consumed = 37;
  checkpoint.engine = "AwrClosedFormEngine";
  checkpoint.provenance_engine = "AwrClosedFormEngine";
  checkpoint.provenance_version = altawr::tools::kAltawrOptCheckpointVersion;
  checkpoint.run_id = "qucs-s-runopt";

  QTemporaryDir dir;
  check(dir.isValid(), "temporary directory for the switch-chain checkpoint");
  // The schematic path whose checkpoint suffix altawrLoadRunCheckpoint
  // appends (the loader owns the <sch>.altawr.optstate.json spelling).
  const QString schPath = dir.filePath(QStringLiteral("switch.sch"));
  const QString checkpointPath = altawrCheckpointPath(schPath);
  QString errorText;
  try {
    altawr::tools::storeOptCheckpoint(
        std::filesystem::path(checkpointPath.toStdString()), checkpoint);
  } catch (const std::exception& e) {
    check(false, std::string("the switch-chain checkpoint stores: ") +
                     e.what());
  }

  altawr::tools::OptCheckpoint loaded;
  check(altawrLoadRunCheckpoint(schPath, &loaded, &errorText),
        "the switch-chain checkpoint loads: " + errorText.toStdString());
  AltawrRunoptRequest request;
  check(altawrRequestFromCheckpoint(loaded, 200, &request, &errorText),
        "the checkpoint request reconstructs: " + errorText.toStdString());
  check(request.algorithm == QStringLiteral("pagmo_mbh"),
        "the resumed request carries the checkpoint's certified algorithm");
  check(request.resumeAlgoChain.size() == 1 &&
            request.resumeAlgoChain.at(0) == QStringLiteral("pagmo_mbh"),
        "the resumed provenance chain records the checkpoint algorithm");
#if defined(ALTAWR_WITH_PAGMO)
  check(altawrValidateParallelConfig(request, &errorText),
        "the resumed pagmo_mbh request passes the validation: " +
            errorText.toStdString());
  // The SWITCH: the same checkpoint continues under a different certified
  // algorithm; the chain provenance stays (pure provenance — the fork
  // appends the resumed run's algorithm at run time).
  request.algorithm = QStringLiteral("nlopt_ln_sbplx");
  check(altawrValidateParallelConfig(request, &errorText),
        "the switched request passes the validation: " +
            errorText.toStdString());
  check(request.resumeAlgoChain.size() == 1 &&
            request.resumeAlgoChain.at(0) == QStringLiteral("pagmo_mbh") &&
            request.algorithm == QStringLiteral("nlopt_ln_sbplx"),
        "the switch keeps the chain provenance");
#endif
  // A chain-carrying checkpoint seeds the recorded chain (else the single
  // algorithm — covered above).
  checkpoint.algo_chain = {"grid", "pagmo_mbh"};
  try {
    altawr::tools::storeOptCheckpoint(
        std::filesystem::path(checkpointPath.toStdString()), checkpoint);
  } catch (const std::exception& e) {
    check(false, std::string("the chained checkpoint stores: ") + e.what());
  }
  check(altawrLoadRunCheckpoint(schPath, &loaded, &errorText),
        "the chained checkpoint loads: " + errorText.toStdString());
  AltawrRunoptRequest chained;
  check(altawrRequestFromCheckpoint(loaded, 200, &chained, &errorText),
        "the chained request reconstructs: " + errorText.toStdString());
  check(chained.resumeAlgoChain.size() == 2 &&
            chained.resumeAlgoChain.at(0) == QStringLiteral("grid") &&
            chained.resumeAlgoChain.at(1) == QStringLiteral("pagmo_mbh"),
        "the recorded chain seeds the resumed request");
}

// The VISIBLE editor of one parameter row: the widget the user sees and
// types into, located through the form layout (label text match) — NOT
// through findChild-by-objectName, whose first-match order in the
// pre-fix code could land on a stale, pending-deletion editor set.
QWidget* visibleParamField(QDialog& dialog, const QString& label)
{
  auto* group = dialog.findChild<QGroupBox*>(
      QStringLiteral("altawrAlgorithmParamsGroup"));
  if (group == nullptr) {
    return nullptr;
  }
  auto* form = qobject_cast<QFormLayout*>(group->layout());
  if (form == nullptr) {
    return nullptr;
  }
  for (int row = 0; row < form->rowCount(); ++row) {
    QLayoutItem* labelItem = form->itemAt(row, QFormLayout::LabelRole);
    QLayoutItem* fieldItem = form->itemAt(row, QFormLayout::FieldRole);
    if (labelItem == nullptr || fieldItem == nullptr) {
      continue; // spanning rows (the no-tunables notice) have no label
    }
    QWidget* labelWidget = labelItem->widget();
    QWidget* fieldWidget = fieldItem->widget();
    if (labelWidget == nullptr || fieldWidget == nullptr) {
      continue;
    }
    if (auto* text = qobject_cast<QLabel*>(labelWidget)) {
      if (text->text() == label) {
        return fieldWidget;
      }
    }
  }
  return nullptr;
}

// The count of editors registered under one parameter object name in the
// dialog's child tree: 1 is the invariant (a second, stale set was the
// W-E MSI reopen-defect mechanism).
int editorSetCount(QDialog& dialog, const QString& key)
{
  return dialog.findChildren<QWidget*>(
             QStringLiteral("altawrParam_") + key)
      .size();
}

// The W-E MSI reopen defect (reproduced 3x on the installed product:
// archipelago islands 8 typed, 6 ran): a stored-state prefill built the
// parameter panel (applySettings) and the constructor tail built it
// AGAIN; the first editor set died via deleteLater — which, posted from
// the constructor (outside/under exec()'s loop level), never fires
// during the dialog's lifetime — so the dead set stayed a live child,
// the findChild-first-match parse read the DEAD editors, and the user's
// typed edits in the visible set were silently discarded.
//
// What headless CAN assert (and these checks FAIL on the pre-fix code):
// the structural invariants that eliminate the mechanism class —
//   * exactly one editor per parameter key in the child tree after a
//     stored-state reopen (pre-fix: 2 sets, the deferred deletions
//     never run headless either);
//   * typed edits on the VISIBLE layout editor reaching the request and
//     the collected settings (pre-fix the visible editor and the parsed
//     editor were different objects);
//   * the no-tunables notice never stacking across algorithm switches.
// What headless CANNOT assert: exec()'s nested-loop DeferredDelete
// timing itself (deletions posted at the constructor's loop level fire
// only when exec() returns — the exact W-E MSI mid-exec divergence is
// not reproducible without a real event loop). The fix removes that
// mechanism class by construction: one guarded constructor build,
// synchronous teardown (plain delete), and parsing/apply bound to the
// live member editor map instead of findChild.
void runReopenSemantics(const AltawrRunoptPreflight& preflight,
                        const QString& pagePath)
{
  QString errorText;
  // A known clean stored state (Grid), STAMPED for the page (the
  // grid-scope fix: an unstamped state would never prefill), so dialog A
  // opens without parameter rows and the user's configuration below is
  // the only source of the archipelago values.
  {
    AltawrRunSettings clean;
    clean.gridStartHz = 100.0e6;
    clean.gridStopHz = 1.0e9;
    clean.gridPoints = 91;
    clean.algorithm = QStringLiteral("grid");
    clean.goals.append(defaultGoal());
    altawrStampRunSettingsScope(clean, pagePath);
    QSettings store(QStringLiteral("qucs"), QStringLiteral("qucs_s"));
    altawrStoreRunSettings(store, clean);
  }

#if defined(ALTAWR_WITH_PAGMO)
  // Dialog A: the user opens the dialog, picks Archipelago, types
  // islands=6 into the VISIBLE field and accepts (the run stores the
  // accepted settings — collectSettings + the scope stamp +
  // altawrStoreRunSettings, the exact slotRun tail).
  AltawrRunSettings accepted;
  {
    AltawrRunDialog dialogA(preflight, pagePath, nullptr);
    auto* combo = dialogA.findChild<QComboBox*>(
        QStringLiteral("altawrAlgorithmCombo"));
    check(combo != nullptr, "reopen A: the algorithm combo exists");
    const int archIndex = combo->findData(QStringLiteral("archipelago"));
    check(archIndex >= 0, "reopen A: the combo lists Archipelago");
    combo->setCurrentIndex(archIndex);
    auto* islands = qobject_cast<QLineEdit*>(
        visibleParamField(dialogA, QStringLiteral("Archipelago islands")));
    check(islands != nullptr,
          "reopen A: the visible islands editor exists in the form layout");
    if (islands == nullptr) {
      return;
    }
    islands->setText(QStringLiteral("6"));
    accepted = dialogA.collectSettings();
    check(accepted.algorithm == QStringLiteral("archipelago") &&
              accepted.archIslands == 6,
          "reopen A: the typed islands reach the collected settings");
    altawrStampRunSettingsScope(accepted, pagePath);
    QSettings store(QStringLiteral("qucs"), QStringLiteral("qucs_s"));
    altawrStoreRunSettings(store, accepted);
  }

  // Dialog B: the REOPEN — a fresh instance in the same process; the
  // constructor prefill finds the stored (same-page stamped) state and
  // builds the panel through applySettings. This is the exact path that
  // double-built pre-fix.
  AltawrRunDialog dialogB(preflight, pagePath, nullptr);
  // The structural invariant: exactly one editor per parameter key (the
  // duplicate dead set is gone).
  for (const char* key :
       {"arch_islands", "arch_gens_per_barrier", "arch_local_algorithm",
        "arch_pop_sizes", "arch_seed"}) {
    check(editorSetCount(dialogB, QLatin1String(key)) == 1,
          std::string("reopen B: exactly one editor set for '") + key +
              "' (the stale set must not outlive the rebuild)");
  }
  // The visible field carries the stored islands; typing 8 into it must
  // reach the request (pre-fix the parse read the stale set and returned
  // the stored 6).
  auto* visible = qobject_cast<QLineEdit*>(
      visibleParamField(dialogB, QStringLiteral("Archipelago islands")));
  check(visible != nullptr,
        "reopen B: the visible islands editor exists in the form layout");
  if (visible == nullptr) {
    return;
  }
  check(visible->text() == QStringLiteral("6"),
        "reopen B: the visible field prefills with the stored islands");
  visible->setText(QStringLiteral("8"));
  AltawrRunoptRequest reopened;
  dialogB.fillRequest(&reopened);
  check(reopened.algorithm == QStringLiteral("archipelago") &&
            reopened.archIslands == 8,
        "reopen B: the typed islands 8 reach the request (the pre-fix "
        "defect ran the stale 6)");
  QString errorText2;
  check(altawrValidateParallelConfig(reopened, &errorText2),
        "reopen B: the typed request passes the validation: " +
            errorText2.toStdString());
  const AltawrRunSettings collectedB = dialogB.collectSettings();
  check(collectedB.archIslands == 8,
        "reopen B: collectSettings reads the typed islands back");
  // Switching away and back inside the same session: the in-session
  // memory restores 8 and the parse still reads the live editor.
  auto* comboB = dialogB.findChild<QComboBox*>(
      QStringLiteral("altawrAlgorithmCombo"));
  comboB->setCurrentIndex(comboB->findData(QStringLiteral("grid")));
  comboB->setCurrentIndex(comboB->findData(QStringLiteral("archipelago")));
  check(editorSetCount(dialogB, QStringLiteral("arch_islands")) == 1,
        "reopen B: the algorithm round trip keeps exactly one editor set");
  AltawrRunoptRequest roundTripped;
  dialogB.fillRequest(&roundTripped);
  check(roundTripped.archIslands == 8,
        "reopen B: the in-session memory restores the typed islands");
  // A repeated explicit applySettings keeps one editor set and the
  // stored values win.
  AltawrRunSettings again = collectedB;
  again.archIslands = 5;
  dialogB.applySettings(again);
  check(editorSetCount(dialogB, QStringLiteral("arch_islands")) == 1,
        "reopen B: a repeated applySettings keeps exactly one editor set");
  dialogB.fillRequest(&reopened);
  check(reopened.archIslands == 5,
        "reopen B: the last applied stored state wins over the memory");
#else
  Q_UNUSED(preflight);
  Q_UNUSED(pagePath);
#endif

  // The no-tunables notice (the zombie label of the pre-fix mechanism):
  // repeated switches onto a parameter-less algorithm keep exactly one
  // notice label.
  {
    AltawrRunDialog dialog(preflight, QString(), nullptr);
    auto* combo = dialog.findChild<QComboBox*>(
        QStringLiteral("altawrAlgorithmCombo"));
    const int gridIndex = combo->findData(QStringLiteral("grid"));
    combo->setCurrentIndex(gridIndex);
    combo->setCurrentIndex(gridIndex); // a second visit of the same entry
    check(dialog.findChildren<QLabel*>(
              QStringLiteral("altawrParamsEmptyLabel"))
              .size() == 1,
          "the no-tunables notice never stacks across rebuilds");
  }
}

// The DEFECT 2 proof (W-E MSI window: LD_LBFGS listed in the combo, the
// run died mid-flight "produced no best evaluation"): the registry's
// Luksan entries actually RUN in this build — the fork's pinned NLopt
// fetches with NLOPT_LUKSAN=ON now, matching the altawr core's own S10
// enablement (audited deterministic family).
void runLuksanRuns(const QString& schPath)
{
  AltawrRunoptPreflight preflight;
  QString errorText;
  check(altawrPreflightRunopt(readText(schPath),
                              QFileInfo(schPath).fileName(),
                              &preflight, &errorText),
        "Luksan: pre-flight succeeds: " + errorText.toStdString());
  if (failures != 0) return;
  for (const char* algorithm :
       {"nlopt_LD_LBFGS", "nlopt_LD_VAR1", "nlopt_LD_VAR2"}) {
    AltawrRunoptRequest request;
    request.schematicPath = schPath;
    request.schematicText = readText(schPath);
    request.gridStartHz = preflight.gridStartHz;
    request.gridStopHz = preflight.gridStopHz;
    request.gridPoints = preflight.gridPoints;
    request.goals.append(defaultGoal());
    request.algorithm = QLatin1String(algorithm);
    request.maxEvals = 30;
    AltawrRunoptReport report;
    check(altawrRunOptimization(request, &report, &errorText),
          std::string("Luksan: the ") + algorithm +
              " run succeeds: " + errorText.toStdString());
    if (failures != 0) return;
    check(report.algorithm == QLatin1String(algorithm),
          std::string("Luksan: the report names the run algorithm"));
    check(report.evaluations > 0,
          std::string("Luksan: the ") + algorithm +
              " run evaluated (the pre-fix build died before any best "
              "evaluation)");
    check(std::isfinite(report.bestCost) && report.bestCost > 0.0,
          std::string("Luksan: the ") + algorithm + " run has a best cost");
    // The termination truth (the W-J2 reopen check found a run the GUI
    // reported as "Optimization finished" while Details showed
    // Termination: library_error, NLopt result code -1): an error
    // termination is NOT a success, and neither is a best point worse than
    // the start. The gates mirror the core's own e2e gates (altawr#107:
    // summary.best_cost <= summary.initial_cost,
    // summary.termination != "library_error").
    check(report.termination != QLatin1String("library_error"),
          std::string("Luksan: the ") + algorithm +
              " run does not terminate with library_error (termination: " +
              report.termination.toStdString() + ", detail: " +
              report.terminationDetail.toStdString() + ")");
    check(report.bestCost <= report.initialCost,
          std::string("Luksan: the ") + algorithm +
              " run's best cost does not exceed the start cost (start " +
              std::to_string(report.initialCost) + ", best " +
              std::to_string(report.bestCost) + ")");
  }
  // The registry availability flags agree with the now-enabled family.
  for (const AltawrRunoptAlgorithmEntry& entry :
       altawrRunoptAlgorithmEntries()) {
    if (entry.name == QStringLiteral("nlopt_LD_LBFGS") ||
        entry.name == QStringLiteral("nlopt_LD_VAR1") ||
        entry.name == QStringLiteral("nlopt_LD_VAR2")) {
      check(entry.available,
            "the registry lists " + entry.name.toStdString() +
                " as available in this build");
    }
  }
}

// The edited dialog grid flows into the run: stop the grid at 500 MHz and
// confirm the run still succeeds and reports a non-increasing cost (the
// canonical JSON's embedded grid is overridden).

// --- multi-.SP selection (the AWR binding model) ------------------------------
//
// The dual-.SP fixture (SP1 100..1000 MHz / 91, SP2 200..400 MHz / 21):
// preflight keeps BOTH analyses (nothing fails at definition time), selects
// one (stored setup preference when it matches, else the first) and states
// the binding in the notice — never a silent choice. A run bound to SP2
// evaluates (and plots) exactly on SP2's grid; the dialog combo binds the
// request; the stored keys (optsetup / run settings / checkpoint) carry the
// selection.
void runMultiAnalysis(const QString& dualPath)
{
  const QString schText = readText(dualPath);

  // Default binding: the first analysis, explicitly noticed.
  {
    AltawrRunoptPreflight preflight;
    QString error;
    check(altawrPreflightRunopt(schText, QStringLiteral("lpf_runopt_dual.sch"),
                                &preflight, &error),
          "multi-.SP: pre-flight succeeds: " + error.toStdString());
    if(failures != 0) return;
    check(preflight.analyses.size() == 2,
          "multi-.SP: pre-flight keeps both analyses");
    if(preflight.analyses.size() == 2) {
      check(preflight.analyses.at(0).name == QLatin1String("SP1") &&
                preflight.analyses.at(0).gridStartHz == 100e6 &&
                preflight.analyses.at(0).gridStopHz == 1e9 &&
                preflight.analyses.at(0).gridPoints == 91,
            "multi-.SP: SP1 carries its 100..1000 MHz / 91 grid");
      check(preflight.analyses.at(1).name == QLatin1String("SP2") &&
                preflight.analyses.at(1).gridStartHz == 200e6 &&
                preflight.analyses.at(1).gridStopHz == 400e6 &&
                preflight.analyses.at(1).gridPoints == 21,
            "multi-.SP: SP2 carries its 200..400 MHz / 21 grid");
    }
    check(preflight.selectedAnalysis == QLatin1String("SP1"),
          "multi-.SP: the default binding is the first analysis");
    check(preflight.gridStartHz == 100e6 && preflight.gridStopHz == 1e9 &&
              preflight.gridPoints == 91,
          "multi-.SP: the preflight grid is the selected analysis's grid");
    check(preflight.analysisNotice ==
              QLatin1String("analysis 'SP1' selected of 2 (default: first)"),
          "multi-.SP: the default notice names first of two: " +
              preflight.analysisNotice.toStdString());

    // The stored preference binds SP2 and the notice marks it.
    AltawrRunoptPreflight preferred;
    check(altawrPreflightRunopt(schText, QStringLiteral("lpf_runopt_dual.sch"),
                                &preferred, &error, QStringLiteral("SP2")),
          "multi-.SP: the preferred pre-flight succeeds");
    check(preferred.selectedAnalysis == QLatin1String("SP2"),
          "multi-.SP: the stored preference binds SP2");
    check(preferred.gridStartHz == 200e6 && preferred.gridStopHz == 400e6 &&
              preferred.gridPoints == 21,
          "multi-.SP: the preferred grid is SP2's");
    check(preferred.analysisNotice ==
              QLatin1String("analysis 'SP2' selected of 2 (stored selection)"),
          "multi-.SP: the stored notice marks the selection: " +
              preferred.analysisNotice.toStdString());

    // A stale stored name falls back to the first, still noticed.
    AltawrRunoptPreflight stale;
    check(altawrPreflightRunopt(schText, QStringLiteral("lpf_runopt_dual.sch"),
                                &stale, &error, QStringLiteral("GONE")),
          "multi-.SP: the stale pre-flight succeeds");
    check(stale.selectedAnalysis == QLatin1String("SP1"),
          "multi-.SP: a stale stored name falls back to the first");
    check(stale.analysisNotice ==
              QLatin1String("analysis 'SP1' selected of 2 (stored selection "
                            "'GONE' no longer exists; default first)"),
          "multi-.SP: the stale notice names the fallback: " +
              stale.analysisNotice.toStdString());
  }

  // A run bound to SP2 evaluates and plots exactly on SP2's grid.
  {
    AltawrRunoptPreflight preflight;
    QString error;
    check(altawrPreflightRunopt(schText, QStringLiteral("lpf_runopt_dual.sch"),
                                &preflight, &error, QStringLiteral("SP2")),
          "multi-.SP run: pre-flight succeeds");
    AltawrRunoptRequest request;
    request.schematicPath = dualPath;
    request.schematicText = schText;
    request.gridStartHz = preflight.gridStartHz;
    request.gridStopHz = preflight.gridStopHz;
    request.gridPoints = preflight.gridPoints;
    request.spAnalysis = preflight.selectedAnalysis;
    request.goals.append(defaultGoal());
    request.algorithm = QStringLiteral("grid");
    AltawrRunoptReport report;
    check(altawrRunOptimization(request, &report, &error),
          "multi-.SP run: the SP2-bound run succeeds: " +
              error.toStdString());
    if(failures == 0) {
      check(report.bestCost <= report.initialCost,
            "multi-.SP run: the SP2-bound cost does not increase");
      check(report.curvesAfter.points.size() == 21,
            "multi-.SP run: the after curves carry SP2's 21 points");
      check(!report.curvesAfter.points.isEmpty() &&
                report.curvesAfter.points.first().frequencyHz == 200e6 &&
                report.curvesAfter.points.last().frequencyHz == 400e6,
            "multi-.SP run: the after curves span 200..400 MHz");
    }
  }

  // The dialog combo binds the request and the persisted settings; a stored
  // stale name falls back to the first entry.
  {
    AltawrRunoptPreflight preflight;
    QString error;
    check(altawrPreflightRunopt(schText, QStringLiteral("lpf_runopt_dual.sch"),
                                &preflight, &error),
          "multi-.SP dialog: pre-flight succeeds");
    AltawrRunDialog dialog(preflight);
    QComboBox* const combo =
        dialog.findChild<QComboBox*>(QStringLiteral("altawrAnalysisCombo"));
    check(combo != nullptr, "multi-.SP dialog: the analysis combo exists");
    if(combo != nullptr) {
      check(combo->count() == 2, "multi-.SP dialog: the combo lists both");
      check(combo->currentData().toString() == QLatin1String("SP1"),
            "multi-.SP dialog: the default selection is SP1");
      combo->setCurrentIndex(1);
      check(combo->currentData().toString() == QLatin1String("SP2"),
            "multi-.SP dialog: SP2 is selectable");
      QLabel* const notice = dialog.findChild<QLabel*>(
          QStringLiteral("altawrAnalysisNotice"));
      check(notice != nullptr &&
                notice->text() == QLatin1String("analysis 'SP2' selected of 2"),
            "multi-.SP dialog: the notice follows the selection");
      AltawrRunoptRequest request;
      request.schematicPath = dualPath;
      request.schematicText = schText;
      dialog.fillRequest(&request);
      check(request.spAnalysis == QLatin1String("SP2"),
            "multi-.SP dialog: the request carries the SP2 binding");
      const AltawrRunSettings collected = dialog.collectSettings();
      check(collected.spAnalysis == QLatin1String("SP2"),
            "multi-.SP dialog: the collected settings carry the binding");

      // A stored state with the binding applies back; a stale stored name
      // falls back to the first entry.
      AltawrRunSettings stored = collected;
      dialog.applySettings(stored);
      check(combo->currentData().toString() == QLatin1String("SP2"),
            "multi-.SP dialog: the stored binding applies");
      stored.spAnalysis = QStringLiteral("GONE");
      dialog.applySettings(stored);
      check(combo->currentData().toString() == QLatin1String("SP1"),
            "multi-.SP dialog: a stale stored binding falls back to first");
    }
  }

  // The optsetup file carries the binding as an OPTIONAL key: serialized
  // only when non-default, round-tripped when set.
  {
    AltawrRunSettings withSp;
    withSp.gridStartHz = 100e6;
    withSp.gridStopHz = 1e9;
    withSp.gridPoints = 91;
    withSp.goals.append(defaultGoal());
    withSp.spAnalysis = QStringLiteral("SP2");
    std::string text;
    check(altawrSerializeOptSetup(withSp, &text, nullptr),
          "multi-.SP optsetup: the SP2 setup serializes");
    check(text.find("\"sp_analysis\": \"SP2\"") != std::string::npos,
          "multi-.SP optsetup: the serialized file carries sp_analysis");
    AltawrRunSettings parsed;
    check(altawrParseOptSetup(text, &parsed, nullptr),
          "multi-.SP optsetup: the SP2 setup parses");
    check(parsed.spAnalysis == QLatin1String("SP2"),
          "multi-.SP optsetup: the binding round-trips");

    AltawrRunSettings defaultSp = withSp;
    defaultSp.spAnalysis.clear();
    check(altawrSerializeOptSetup(defaultSp, &text, nullptr),
          "multi-.SP optsetup: the default setup serializes");
    check(text.find("sp_analysis") == std::string::npos,
          "multi-.SP optsetup: a default binding writes no member (the "
          "pre-extension bytes)");
    check(altawrParseOptSetup(text, &parsed, nullptr) &&
              parsed.spAnalysis.isEmpty(),
          "multi-.SP optsetup: an absent member binds the default first");

    // Store/load through the file next to a schematic.
    QTemporaryDir directory;
    check(directory.isValid(), "multi-.SP optsetup: the temp dir is valid");
    const QString schPath = directory.filePath(QStringLiteral("dual.sch"));
    check(altawrStoreOptSetup(schPath, withSp, nullptr),
          "multi-.SP optsetup: the store succeeds");
    AltawrRunSettings loaded;
    check(altawrLoadOptSetup(schPath, &loaded, nullptr),
          "multi-.SP optsetup: the load succeeds");
    check(loaded.spAnalysis == QLatin1String("SP2"),
          "multi-.SP optsetup: the file binding loads");
  }

  // The checkpoint carries the binding; the Continue request seeds it.
  {
    AltawrRunoptPreflight preflight;
    QString error;
    check(altawrPreflightRunopt(schText, QStringLiteral("lpf_runopt_dual.sch"),
                                &preflight, &error, QStringLiteral("SP2")),
          "multi-.SP checkpoint: pre-flight succeeds");
    QTemporaryDir directory;
    check(directory.isValid(),
          "multi-.SP checkpoint: the temp dir is valid");
    const QString schPath = directory.filePath(
        QFileInfo(dualPath).fileName());
    check(QFile::copy(dualPath, schPath),
          "multi-.SP checkpoint: the fixture copies");
    AltawrRunoptRequest request;
    request.schematicPath = schPath;
    request.schematicText = schText;
    request.gridStartHz = preflight.gridStartHz;
    request.gridStopHz = preflight.gridStopHz;
    request.gridPoints = preflight.gridPoints;
    request.spAnalysis = preflight.selectedAnalysis;
    request.goals.append(defaultGoal());
    request.algorithm = QStringLiteral("grid");
    request.maxEvals = 1; // stop immediately: budget_exhausted
    AltawrRunoptReport report;
    check(altawrRunOptimization(request, &report, &error),
          "multi-.SP checkpoint: the one-evaluation run succeeds");
    check(altawrWriteRunCheckpoint(schPath, request, preflight, report, 0,
                                   &error),
          "multi-.SP checkpoint: the checkpoint writes: " +
              error.toStdString());
    altawr::tools::OptCheckpoint checkpoint;
    check(altawrLoadRunCheckpoint(schPath, &checkpoint, &error),
          "multi-.SP checkpoint: the checkpoint loads");
    check(checkpoint.sp_analysis == "SP2",
          "multi-.SP checkpoint: the binding is recorded");
    check(readText(altawrCheckpointPath(schPath))
              .contains("\"sp_analysis\": \"SP2\""),
          "multi-.SP checkpoint: the file carries the member");

    AltawrRunoptRequest resumed;
    resumed.schematicPath = schPath;
    resumed.schematicText = schText;
    check(altawrRequestFromCheckpoint(checkpoint, 200, &resumed, &error),
          "multi-.SP checkpoint: the Continue request rebuilds");
    check(resumed.spAnalysis == QLatin1String("SP2"),
          "multi-.SP checkpoint: the Continue request binds SP2");
  }
  std::printf("  multi-.SP selection covered\n");
}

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
  request.algorithm = QStringLiteral("grid");

  AltawrRunoptReport report;
  const bool runOk =
      altawrRunOptimization(request, &report, &error);
  check(runOk,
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
  request.algorithm = QStringLiteral("grid"); // deterministic

  AltawrRunoptReport report;
  const bool runOk =
      altawrRunOptimization(request, &report, &error);
  check(runOk,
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

// The W-G-2 goal-ranges fail-fasts of the shared row validation: the
// explicit window ordering/finiteness rules mirroring the core's objective
// validation wording, and the sloped stop-target finiteness.
void runGoalWindowValidationFailFasts()
{
  QString error;

  AltawrRunoptGoal reversed;
  reversed.hasFrequencyRange = true;
  reversed.rangeStartHz = 500.0e6;
  reversed.rangeStopHz = 100.0e6;
  error.clear();
  check(!altawrValidateRunoptGoals({defaultGoal(), reversed}, &error),
        "a reversed goal window fails validation");
  checkContains(error, "goal 2 (row 2)",
                "the window error names the second row");
  checkContains(error, "frequency range requires finite start <= stop",
                "the window error mirrors the core's wording");

  AltawrRunoptGoal nanStart;
  nanStart.hasFrequencyRange = true;
  nanStart.rangeStartHz = std::nan("");
  nanStart.rangeStopHz = 500.0e6;
  error.clear();
  check(!altawrValidateRunoptGoals({nanStart}, &error),
        "a non-finite window start fails validation");
  checkContains(error, "frequency range start must be finite",
                "the start finiteness error mirrors the core's wording");

  AltawrRunoptGoal nanStop;
  nanStop.hasFrequencyRange = true;
  nanStop.rangeStartHz = 100.0e6;
  nanStop.rangeStopHz = std::nan("");
  error.clear();
  check(!altawrValidateRunoptGoals({nanStop}, &error),
        "a non-finite window stop fails validation");
  checkContains(error, "frequency range stop must be finite",
                "the stop finiteness error mirrors the core's wording");

  AltawrRunoptGoal nanStopTarget;
  nanStopTarget.targetStop = std::nan("");
  error.clear();
  check(!altawrValidateRunoptGoals({nanStopTarget}, &error),
        "a non-finite ramp stop target fails validation");
  checkContains(error, "target stop must be a finite number",
                "the ramp stop error names the field");

  // An explicit window equal to the run grid and a degenerate single-point
  // window (start == stop, the core's golden single-point goal shape) both
  // validate.
  AltawrRunoptGoal fullWindow;
  fullWindow.hasFrequencyRange = true;
  fullWindow.rangeStartHz = 100.0e6;
  fullWindow.rangeStopHz = 1000.0e6;
  AltawrRunoptGoal singlePoint;
  singlePoint.hasFrequencyRange = true;
  singlePoint.rangeStartHz = 250.0e6;
  singlePoint.rangeStopHz = 250.0e6;
  error.clear();
  check(altawrValidateRunoptGoals({fullWindow, singlePoint}, &error),
        "full-grid and single-point windows validate: " +
            error.toStdString());

  // The window-vs-grid gate: a window beyond the run grid selects no grid
  // points; the gate mirrors the core's message naming the goal.
  AltawrRunoptGoal emptyWindow;
  emptyWindow.hasFrequencyRange = true;
  emptyWindow.rangeStartHz = 1.2e9;
  emptyWindow.rangeStopHz = 1.3e9;
  error.clear();
  check(!altawrGoalWindowSelectsGridPoints(emptyWindow, 0, 100.0e6, 1000.0e6,
                                           &error),
        "a window beyond the run grid fails the window gate");
  checkContains(error, "goal 1: frequency range contains no result points",
                "the window gate error mirrors the core's message");
  // The same window over ITS OWN covering grid passes the gate (the gate is
  // window-vs-grid, not the window alone).
  error.clear();
  check(altawrGoalWindowSelectsGridPoints(emptyWindow, 0, 1.0e9, 1.5e9,
                                          &error),
        "the same window passes the gate over a covering grid");
}

// The W-G-2 goal members through the dialog: applying a stored state with an
// explicit window/exponent/ramp prefills the new cells and collectSettings
// reads exactly that state back (the F cells round-trip through the SI
// quantity spelling; an implicit whole-grid row keeps its empty cells).
void runGoalRangesDialog(const AltawrRunoptPreflight& preflight)
{
  AltawrRunDialog dialog(preflight);
  AltawrRunSettings stored;
  stored.gridStartHz = preflight.gridStartHz;
  stored.gridStopHz = preflight.gridStopHz;
  stored.gridPoints = preflight.gridPoints;
  AltawrRunoptGoal ranged;
  ranged.hasFrequencyRange = true;
  ranged.rangeStartHz = 200.0e6;
  ranged.rangeStopHz = 800.0e6;
  ranged.norm = -1;
  ranged.slopedTarget = true;
  ranged.targetStop = -3.5;
  ranged.normalizedDifference = true;
  ranged.rule = AltawrRunoptRule::LessThan;
  ranged.target = -10.0;
  ranged.weight = 2.0;
  stored.goals = {defaultGoal(), ranged};
  dialog.applySettings(stored);
  const AltawrRunSettings collected = dialog.collectSettings();
  check(collected.goals.size() == 2,
        "ranges dialog: both rows rebuild");
  if(collected.goals.size() == 2) {
    checkSameGoal(stored.goals.at(0), collected.goals.at(0),
                  "ranges dialog: the implicit row keeps its defaults");
    checkSameGoal(stored.goals.at(1), collected.goals.at(1),
                  "ranges dialog: the explicit window/exponent/ramp row "
                  "round-trips through the cells");
  }

  // The cells of the second row: the F bounds carry the SI spelling, the
  // sloped checkbox is on and enables the stop-value edit, the norm cell
  // carries the integer.
  auto* table = dialog.findChild<QTableWidget*>(QStringLiteral("altawrGoalsTable"));
  check(table != nullptr && table->rowCount() == 2,
        "ranges dialog: the table carries both rows");
  if(table && table->rowCount() == 2) {
    const auto* fStart =
        qobject_cast<const QLineEdit*>(table->cellWidget(1, 9));
    const auto* fStop =
        qobject_cast<const QLineEdit*>(table->cellWidget(1, 10));
    const auto* norm =
        qobject_cast<const QLineEdit*>(table->cellWidget(1, 11));
    const auto* sloped =
        qobject_cast<const QCheckBox*>(table->cellWidget(1, 6));
    const auto* targetStop =
        qobject_cast<const QLineEdit*>(table->cellWidget(1, 5));
    check(fStart != nullptr && fStop != nullptr && norm != nullptr &&
              sloped != nullptr && targetStop != nullptr,
          "ranges dialog: the new cells exist");
    if(fStart && fStop && norm && sloped && targetStop) {
      bool ok = false;
      check(altawrParseQucsQuantity(fStart->text(), &ok) == 200.0e6 && ok,
            "ranges dialog: the F start cell spells 200 MHz");
      check(altawrParseQucsQuantity(fStop->text(), &ok) == 800.0e6 && ok,
            "ranges dialog: the F stop cell spells 800 MHz");
      check(norm->text().toInt() == -1,
            "ranges dialog: the norm cell carries the minimax exponent");
      check(sloped->isChecked(),
            "ranges dialog: the sloped checkbox is on");
      check(targetStop->isEnabled(),
            "ranges dialog: the sloped checkbox enables the stop value");
    }
    // The first row keeps the empty-grid placeholder cells.
    const auto* plainStart =
        qobject_cast<const QLineEdit*>(table->cellWidget(0, 9));
    check(plainStart != nullptr && plainStart->text().isEmpty(),
          "ranges dialog: the implicit row's F start cell stays empty");
  }
}

// The W-G-2 checkpoint path: a stopped run whose goal carries an explicit
// window, the minimax exponent and a sloped ramp writes all of them into
// the checkpoint (the core's additive members), and the Continue
// reconstruction restores the exact goal row.
void runGoalRangesCheckpoint(const QString& schPath)
{
  QTemporaryDir directory;
  check(directory.isValid(), "ranges checkpoint: the temp directory is valid");
  const QString workPath =
      directory.filePath(QFileInfo(schPath).fileName());
  check(QFile::copy(schPath, workPath),
        "ranges checkpoint: the fixture copies into the workspace");

  AltawrRunoptPreflight preflight;
  QString error;
  const QString schText = readText(workPath);
  check(altawrPreflightRunopt(schText, QFileInfo(workPath).fileName(),
                              &preflight, &error),
        "ranges checkpoint: pre-flight succeeds");

  AltawrRunoptGoal ranged;
  ranged.hasFrequencyRange = true;
  ranged.rangeStartHz = 150.0e6;
  ranged.rangeStopHz = 850.0e6;
  ranged.norm = -1;
  ranged.slopedTarget = true;
  ranged.targetStop = 0.25;
  AltawrRunoptRequest request;
  request.schematicPath = workPath;
  request.schematicText = schText;
  request.gridStartHz = preflight.gridStartHz;
  request.gridStopHz = preflight.gridStopHz;
  request.gridPoints = preflight.gridPoints;
  request.goals.append(ranged);
  request.algorithm = QStringLiteral("grid");
  request.maxEvals = 40;

  AltawrRunoptReport stopped;
  check(altawrRunOptimization(request, &stopped, &error,
                              cancelAfterEvaluations(3)),
        "ranges checkpoint: the cancelled run returns cleanly: " +
            error.toStdString());
  check(stopped.termination == QLatin1String("cancelled"),
        "ranges checkpoint: the termination reason is cancelled");
  QString checkpointError;
  check(altawrWriteRunCheckpoint(workPath, request, preflight, stopped, 0,
                                 &checkpointError),
        "ranges checkpoint: the checkpoint writes: " +
            checkpointError.toStdString());

  // The bytes carry the W-G-2 members verbatim.
  QFile checkpointFile(altawrCheckpointPath(workPath));
  check(checkpointFile.open(QIODevice::ReadOnly),
        "ranges checkpoint: the checkpoint file opens");
  const QString checkpointText =
      QString::fromUtf8(checkpointFile.readAll());
  check(checkpointText.contains(QLatin1String("\"range_start_hz\": 1.5e+08")),
        "ranges checkpoint: the window start rides the checkpoint");
  check(checkpointText.contains(QLatin1String("\"range_stop_hz\": 8.5e+08")),
        "ranges checkpoint: the window stop rides the checkpoint");
  check(checkpointText.contains(QLatin1String("\"norm\": -1")),
        "ranges checkpoint: the minimax exponent rides the checkpoint");
  check(checkpointText.contains(QLatin1String("\"sloped_target\": true")),
        "ranges checkpoint: the sloped flag rides the checkpoint");
  check(checkpointText.contains(QLatin1String("\"target_stop\": 0.25")),
        "ranges checkpoint: the ramp stop rides the checkpoint");

  altawr::tools::OptCheckpoint checkpoint;
  check(altawrLoadRunCheckpoint(workPath, &checkpoint, &error),
        "ranges checkpoint: the checkpoint parses: " + error.toStdString());
  AltawrRunoptRequest continued;
  continued.schematicPath = workPath;
  continued.schematicText = schText;
  check(altawrRequestFromCheckpoint(checkpoint, 200, &continued, &error),
        "ranges checkpoint: the continue request reconstructs: " +
            error.toStdString());
  check(continued.goals.size() == 1,
        "ranges checkpoint: the continue request carries the goal");
  if(continued.goals.size() == 1) {
    const AltawrRunoptGoal& restored = continued.goals.at(0);
    check(restored.hasFrequencyRange &&
              restored.rangeStartHz == 150.0e6 &&
              restored.rangeStopHz == 850.0e6,
          "ranges checkpoint: the window restores explicitly");
    check(restored.norm == -1,
          "ranges checkpoint: the minimax exponent restores");
    check(restored.slopedTarget && restored.targetStop == 0.25,
          "ranges checkpoint: the sloped ramp restores");
  }
}

// The W-G-2 persistence round trips: the QSettings map (optional keys,
// legacy states load with the defaults) and the optsetup text layer (the
// explicit members serialize, parse back byte-stably, and a hand-written
// pre-slice goal document parses with the certified defaults).
void runGoalRangesPersistence()
{
  QString error;

  // The QSettings map round trip with every member set.
  AltawrRunSettings state;
  state.gridStartHz = 100.0e6;
  state.gridStopHz = 1000.0e6;
  state.gridPoints = 91;
  AltawrRunoptGoal ranged;
  ranged.hasFrequencyRange = true;
  ranged.rangeStartHz = 250.0e6;
  ranged.rangeStopHz = 750.0e6;
  ranged.norm = 0;
  ranged.slopedTarget = true;
  ranged.targetStop = 1.75;
  ranged.normalizedDifference = true;
  state.goals = {ranged};
  state.algorithm = QStringLiteral("grid");
  const QVariantMap map = altawrRunSettingsToMap(state);
  AltawrRunSettings fromMap;
  check(altawrRunSettingsFromMap(map, &fromMap, &error),
        "ranges persistence: the map round trip parses: " +
            error.toStdString());
  if(fromMap.goals.size() == 1) {
    checkSameGoal(state.goals.at(0), fromMap.goals.at(0),
                  "ranges persistence: the map restores the goal members");
  } else {
    check(false, "ranges persistence: the map restores the goal row");
  }

  // The legacy QSettings map (no W-G-2 keys) loads with the defaults.
  QVariantMap legacyGoal =
      map.value(QStringLiteral("goals")).toList().at(0).toMap();
  legacyGoal.remove(QStringLiteral("slopedTarget"));
  legacyGoal.remove(QStringLiteral("targetStop"));
  legacyGoal.remove(QStringLiteral("normalizedDifference"));
  legacyGoal.remove(QStringLiteral("hasFrequencyRange"));
  legacyGoal.remove(QStringLiteral("rangeStartHz"));
  legacyGoal.remove(QStringLiteral("rangeStopHz"));
  legacyGoal.remove(QStringLiteral("norm"));
  QVariantMap legacyMap = map;
  legacyMap.insert(QStringLiteral("goals"), QVariantList{legacyGoal});
  AltawrRunSettings legacyState;
  check(altawrRunSettingsFromMap(legacyMap, &legacyState, &error),
        "ranges persistence: the legacy map parses: " +
            error.toStdString());
  if(legacyState.goals.size() == 1) {
    const AltawrRunoptGoal& goal = legacyState.goals.at(0);
    check(!goal.hasFrequencyRange && goal.norm == 2 &&
              !goal.slopedTarget && goal.targetStop == 0.0 &&
              !goal.normalizedDifference,
          "ranges persistence: the legacy goal loads with the defaults");
  } else {
    check(false, "ranges persistence: the legacy map keeps the goal row");
  }

  // A half-stored row is a named error, never a silent default.
  QVariantMap halfWindow = legacyMap;
  legacyGoal.insert(QStringLiteral("hasFrequencyRange"), true);
  halfWindow.insert(QStringLiteral("goals"), QVariantList{legacyGoal});
  AltawrRunSettings halfState;
  error.clear();
  check(!altawrRunSettingsFromMap(halfWindow, &halfState, &error),
        "ranges persistence: a window flag without bounds is rejected");
  checkContains(error, "without both stored bounds",
                "the half-window error names the missing bounds");

  // The optsetup text layer: the explicit members serialize and parse back
  // byte-stably (richSetupState's sixth row carries them).
  const AltawrRunSettings rich = richSetupState();
  std::string text;
  check(altawrSerializeOptSetup(rich, &text, &error),
        "ranges persistence: the rich setup serializes: " +
            error.toStdString());
  check(text.find("\"norm\": -1") != std::string::npos &&
            text.find("\"range_start_hz\": 5e+07") != std::string::npos &&
            text.find("\"range_stop_hz\": 5e+08") != std::string::npos &&
            text.find("\"sloped_target\": true") != std::string::npos &&
            text.find("\"target_stop\": -3") != std::string::npos &&
            text.find("\"normalized_difference\": true") !=
                std::string::npos,
        "ranges persistence: the W-G-2 members reach the setup bytes");
  AltawrRunSettings richParsed;
  check(altawrParseOptSetup(text, &richParsed, &error),
        "ranges persistence: the rich setup parses back: " +
            error.toStdString());
  check(richParsed.goals.size() == rich.goals.size(),
        "ranges persistence: the parse restores the goal count");
  for(int index = 0; index < rich.goals.size(); ++index) {
    checkSameGoal(rich.goals.at(index), richParsed.goals.at(index),
                  "ranges persistence: the parse restores goal row " +
                      std::to_string(index + 1));
  }
  std::string reparsed;
  check(altawrSerializeOptSetup(richParsed, &reparsed, &error),
        "ranges persistence: the parsed state re-serializes");
  check(reparsed == text,
        "ranges persistence: the setup round trip stays byte-stable");

  // A pre-slice goal document (no W-G-2 members) parses with the defaults.
  const std::string legacyDoc =
      "{\"schema\": \"altawr-goals\", \"format_version\": 1, "
      "\"grid\": {\"start_hz\": 100000000, \"stop_hz\": 1000000000, "
      "\"points\": 91}, \"algorithm\": \"grid\", \"goals\": ["
      "{\"measurement\": \"|S(1,1)|\", \"rule\": \"equal\", \"target\": 0, "
      "\"weight\": 1, \"row_port\": 1, \"column_port\": 1, \"db\": false}]}";
  AltawrRunSettings legacyParsed;
  check(altawrParseOptSetup(legacyDoc, &legacyParsed, &error),
        "ranges persistence: the pre-slice goal document parses: " +
            error.toStdString());
  if(legacyParsed.goals.size() == 1) {
    const AltawrRunoptGoal& goal = legacyParsed.goals.at(0);
    check(!goal.hasFrequencyRange && goal.norm == 2 &&
              !goal.slopedTarget && !goal.normalizedDifference &&
              goal.targetStop == 0.0,
          "ranges persistence: the pre-slice goal keeps the defaults");
  } else {
    check(false,
          "ranges persistence: the pre-slice document keeps the goal row");
  }
}

// The W-G-2 setup-file fail-fasts: the named rejections of the additive
// per-goal members.
void runGoalRangesOptSetupFailFasts()
{
  AltawrRunSettings parsed;
  QString error;

  const auto parseFails = [&](const std::string& doc,
                              const std::string& needle,
                              const std::string& what) {
    error.clear();
    const bool accepted = altawrParseOptSetup(doc, &parsed, &error);
    ++checks;
    if(accepted) {
      ++failures;
      std::fprintf(stderr, "FAIL: %s — the document was accepted\n",
                   what.c_str());
      return;
    }
    ++checks;
    if(!error.contains(QLatin1String(needle.c_str()))) {
      ++failures;
      std::fprintf(stderr,
                   "FAIL: %s — error \"%s\" does not mention \"%s\"\n",
                   what.c_str(), error.toStdString().c_str(),
                   needle.c_str());
    }
  };

  const std::string head =
      "{\"schema\": \"altawr-goals\", \"format_version\": 1, "
      "\"grid\": {\"start_hz\": 100000000, \"stop_hz\": 1000000000, "
      "\"points\": 91}, \"algorithm\": \"grid\", \"goals\": [";
  const std::string tail =
      "\"measurement\": \"|S(1,1)|\", \"rule\": \"equal\", \"target\": 0, "
      "\"weight\": 1, \"row_port\": 1, \"column_port\": 1, \"db\": false";

  parseFails(head + "{" + tail + ", \"range_start_hz\": 2e8}]}",
             "'range_start_hz' and 'range_stop_hz' must arrive as a pair",
             "a half window is rejected by name");
  parseFails(head + "{" + tail + ", \"range_stop_hz\": 2e8}]}",
             "'range_start_hz' and 'range_stop_hz' must arrive as a pair",
             "the other half window is rejected by name");
  parseFails(head + "{" + tail +
                 ", \"range_start_hz\": 5e8, \"range_stop_hz\": 2e8}]}",
             "frequency range requires finite start <= stop",
             "a reversed window is rejected with the core's wording");
  parseFails(head + "{" + tail +
                 ", \"range_start_hz\": 2e8, \"range_stop_hz\": "
                 "\"eight hundred\"}]}",
             "'range_stop_hz' must be a number",
             "a non-number window bound is rejected by name");
  parseFails(head + "{" + tail + ", \"norm\": 2.5}]}",
             "'norm' must be a plain integer",
             "a fractional norm is rejected by name");
  parseFails(head + "{" + tail + ", \"norm\": \"squared\"}]}",
             "'norm' must be a number",
             "a non-number norm is rejected by name");
  parseFails(head + "{" + tail + ", \"sloped_target\": true}]}",
             "'sloped_target' is true but the 'target_stop' member is "
             "missing",
             "a slope without its stop value is rejected by name");
  parseFails(head + "{" + tail +
                 ", \"sloped_target\": true, \"target_stop\": \"high\"}]}",
             "'target_stop' must be a number",
             "a non-number stop value is rejected by name");
  parseFails(head + "{" + tail + ", \"normalized_difference\": \"yes\"}]}",
             "'normalized_difference' must be a boolean",
             "a non-boolean normalized flag is rejected by name");
  parseFails(head + "{" + tail +
                 ", \"range_start_hz\": 1.2e9, \"range_stop_hz\": 1.3e9}]}",
             "frequency range contains no result points",
             "a window beyond the setup grid is rejected by the gate");
}

// The W-G-2 headless proof: the per-goal window actually restricts the
// evaluation window (a restricted window MUST change the deterministic
// initial cost), the minimax exponent diverges from the squared default,
// the sloped 2-point ramp and the normalized difference both move the cost
// while a degenerate slope reproduces the flat cost exactly, and an
// explicit window equal to the run grid is byte-equivalent to the implicit
// default (backward compatibility of the request shape).
void runGoalRangesCostDivergence(const QString& schPath)
{
  const QString schText = readText(schPath);
  AltawrRunoptPreflight preflight;
  QString error;
  check(altawrPreflightRunopt(schText, QStringLiteral("lpf_runopt.sch"),
                              &preflight, &error),
        "ranges: pre-flight succeeds: " + error.toStdString());
  if(failures != 0) return;

  const auto run = [&](const AltawrRunoptGoal& goal, QString* runError) {
    AltawrRunoptRequest request;
    request.schematicPath = schPath;
    request.schematicText = schText;
    request.gridStartHz = preflight.gridStartHz;   // 100 MHz .. 1 GHz
    request.gridStopHz = preflight.gridStopHz;
    request.gridPoints = preflight.gridPoints;     // 91 points
    request.goals.append(goal);
    request.algorithm = QStringLiteral("grid"); // deterministic
    request.maxEvals = 8; // the initial cost is the comparison target
    AltawrRunoptReport report;
    if(!altawrRunOptimization(request, &report, runError)) {
      return AltawrRunoptReport();
    }
    return report;
  };

  // Baseline: the implicit whole-grid squared flat goal.
  const AltawrRunoptReport baseline = run(defaultGoal(), &error);
  check(error.isEmpty(),
        "ranges: the baseline run succeeds: " + error.toStdString());
  if(!error.isEmpty()) return;
  check(baseline.initialCost > 0.0,
        "ranges: the baseline initial cost is positive");

  // An explicit window equal to the run grid reproduces the implicit
  // default exactly (the defaults-equivalence contract).
  AltawrRunoptGoal fullWindow = defaultGoal();
  fullWindow.hasFrequencyRange = true;
  fullWindow.rangeStartHz = preflight.gridStartHz;
  fullWindow.rangeStopHz = preflight.gridStopHz;
  error.clear();
  const AltawrRunoptReport fullWindowReport = run(fullWindow, &error);
  check(error.isEmpty(),
        "ranges: the full-grid explicit window run succeeds: " +
            error.toStdString());
  check(fullWindowReport.initialCost == baseline.initialCost &&
            fullWindowReport.bestCost == baseline.bestCost,
        "ranges: an explicit window equal to the run grid equals the "
        "implicit default");

  // A restricted window MUST change the cost: the goal evaluates only the
  // grid points inside 100..300 MHz instead of all 91.
  AltawrRunoptGoal restricted = defaultGoal();
  restricted.hasFrequencyRange = true;
  restricted.rangeStartHz = 100.0e6;
  restricted.rangeStopHz = 300.0e6;
  error.clear();
  const AltawrRunoptReport restrictedReport = run(restricted, &error);
  check(error.isEmpty(),
        "ranges: the restricted-window run succeeds: " +
            error.toStdString());
  check(restrictedReport.initialCost != baseline.initialCost,
        "ranges: the restricted window changes the initial cost");
  check(restrictedReport.goalCosts.size() == 1,
        "ranges: the restricted run reports its single goal");

  // Minimax vs L2: the same goal differing only in the exponent aggregates
  // differently (mean of squared errors vs the maximum error).
  AltawrRunoptGoal minimax = defaultGoal();
  minimax.norm = -1;
  error.clear();
  const AltawrRunoptReport minimaxReport = run(minimax, &error);
  check(error.isEmpty(),
        "ranges: the minimax run succeeds: " + error.toStdString());
  check(minimaxReport.initialCost != baseline.initialCost,
        "ranges: the minimax exponent diverges from the squared default");
  check(minimaxReport.goalCosts.size() == 1 &&
            minimaxReport.goalCosts.at(0).cost != baseline.goalCosts.at(0).cost,
        "ranges: the per-goal cost diverges between minimax and L2");

  // The sloped 2-point ramp: the target rises 0 -> 0.5 over the whole grid.
  AltawrRunoptGoal sloped = defaultGoal();
  sloped.slopedTarget = true;
  sloped.targetStop = 0.5;
  error.clear();
  const AltawrRunoptReport slopedReport = run(sloped, &error);
  check(error.isEmpty(),
        "ranges: the sloped run succeeds: " + error.toStdString());
  check(slopedReport.initialCost != baseline.initialCost,
        "ranges: the sloped ramp changes the initial cost");

  // The degenerate slope (sloped flag on, stop == target) reproduces the
  // flat goal exactly — the documented degeneration.
  AltawrRunoptGoal degenerate = defaultGoal();
  degenerate.slopedTarget = true;
  degenerate.targetStop = 0.0;
  error.clear();
  const AltawrRunoptReport degenerateReport = run(degenerate, &error);
  check(error.isEmpty(),
        "ranges: the degenerate-slope run succeeds: " + error.toStdString());
  check(degenerateReport.initialCost == baseline.initialCost,
        "ranges: the degenerate slope equals the flat goal");

  // The normalized difference moves the cost too.
  AltawrRunoptGoal normalized = defaultGoal();
  normalized.normalizedDifference = true;
  error.clear();
  const AltawrRunoptReport normalizedReport = run(normalized, &error);
  check(error.isEmpty(),
        "ranges: the normalized run succeeds: " + error.toStdString());
  check(normalizedReport.initialCost != baseline.initialCost,
        "ranges: the normalized difference changes the initial cost");

  // A window beyond the run grid selects no grid points: the named run
  // fail-fast mirrors the core's evaluation-time message.
  AltawrRunoptGoal emptyWindow = defaultGoal();
  emptyWindow.hasFrequencyRange = true;
  emptyWindow.rangeStartHz = 1.2e9;
  emptyWindow.rangeStopHz = 1.3e9;
  error.clear();
  AltawrRunoptReport rejected;
  check(!altawrRunOptimization(
              [&]() {
                AltawrRunoptRequest request;
                request.schematicPath = schPath;
                request.schematicText = schText;
                request.gridStartHz = preflight.gridStartHz;
                request.gridStopHz = preflight.gridStopHz;
                request.gridPoints = preflight.gridPoints;
                request.goals.append(emptyWindow);
                request.algorithm = QStringLiteral("grid");
                return request;
              }(),
              &rejected, &error),
        "ranges: an empty window fails the run");
  checkContains(error, "frequency range contains no result points",
                "the empty-window error mirrors the core's message");
}

// A synthetic two-point before/after curve set for the dataset writer tests.
void makeSyntheticCurves(AltawrRunoptSCurves* before,
                         AltawrRunoptSCurves* after)
{
  AltawrRunoptSPoint first;
  first.frequencyHz = 1.0e6;
  first.s[AltawrS11Index] = {1.0, 2.0};
  first.s[AltawrS21Index] = {0.5, 0.0};
  first.s[AltawrS12Index] = {0.0, 0.0};
  first.s[AltawrS22Index] = {-1.0, 0.5};
  AltawrRunoptSPoint second;
  second.frequencyHz = 2.0e6;
  second.s[AltawrS11Index] = {0.0, -1.0};
  second.s[AltawrS21Index] = {0.0, 0.0};
  second.s[AltawrS12Index] = {0.25, 0.0};
  second.s[AltawrS22Index] = {0.25, -0.25};
  before->points = {first, second};
  after->points = before->points;
  // Exactly representable values only, so the expected dataset bytes are
  // hand-writable below without double round-trip subtleties.
  after->points[0].s[AltawrS11Index] = {0.25, 0.5};
  after->points[1].s[AltawrS22Index] = {0.5, 0.0};
}

// The dB magnitude conversion of the results view.
void runDbConversion()
{
  check(altawrSMagnitudeDb({1.0, 0.0}) == 0.0, "dB(|S|=1) is exactly 0 dB");
  check(altawrSMagnitudeDb({0.1, 0.0}) == -20.0,
        "dB(|S|=0.1) is exactly -20 dB");
  const double half = 0.5; // |{0.5, 0.5}| = sqrt(1/2)
  check(std::abs(altawrSMagnitudeDb({half, half}) +
                 3.0102999566398) < 1e-11,
        "dB(|S|=sqrt(1/2)) is the -3.0103 dB magnitude");
  const double zero = altawrSMagnitudeDb({0.0, 0.0});
  check(std::isinf(zero) && zero < 0.0,
        "dB(|S|=0) is negative infinity");
  check(std::abs(altawrSMagnitudeDb({3.0, 4.0}) - 13.9794000867204) < 1e-11,
        "dB(|3+4j| = 5) is the 20*log10(5) magnitude");
}

// The dataset writer of the results view: byte-stable output in the exact
// Qucs dataset grammar the native diagram classes parse, with named
// fail-fasts.
void runDatasetWriter()
{
  AltawrRunoptSCurves before;
  AltawrRunoptSCurves after;
  makeSyntheticCurves(&before, &after);

  QString text;
  QString error;
  check(altawrResultDatasetText(before, after, &text, &error),
        "the synthetic dataset text builds: " + error.toStdString());

  QString textAgain;
  QString ignored;
  check(altawrResultDatasetText(before, after, &textAgain, &ignored),
        "the second dataset build succeeds");
  check(text == textAgain,
        "the dataset text is byte-stable across identical calls");

  // The exact bytes of the two-point synthetic example (the dataset grammar
  // Graph::loadDatFile parses: '+re+jim' with the unsigned magnitude after
  // the 'j', real-only values without the imaginary part).
  const QString expected = QStringLiteral(
      "<Qucs Dataset 0.0.18>\n"
      "<indep frequency 2>\n"
      "  +1.00000000000000000e+06\n"
      "  +2.00000000000000000e+06\n"
      "</indep>\n"
      "<dep S[1,1].opt_before frequency>\n"
      "  +1.00000000000000000e+00+j2.00000000000000000e+00\n"
      "  +0.00000000000000000e+00-j1.00000000000000000e+00\n"
      "</dep>\n"
      "<dep S[2,1].opt_before frequency>\n"
      "  +5.00000000000000000e-01\n"
      "  +0.00000000000000000e+00\n"
      "</dep>\n"
      "<dep S[1,2].opt_before frequency>\n"
      "  +0.00000000000000000e+00\n"
      "  +2.50000000000000000e-01\n"
      "</dep>\n"
      "<dep S[2,2].opt_before frequency>\n"
      "  -1.00000000000000000e+00+j5.00000000000000000e-01\n"
      "  +2.50000000000000000e-01-j2.50000000000000000e-01\n"
      "</dep>\n"
      "<dep S[1,1].opt_after frequency>\n"
      "  +2.50000000000000000e-01+j5.00000000000000000e-01\n"
      "  +0.00000000000000000e+00-j1.00000000000000000e+00\n"
      "</dep>\n"
      "<dep S[2,1].opt_after frequency>\n"
      "  +5.00000000000000000e-01\n"
      "  +0.00000000000000000e+00\n"
      "</dep>\n"
      "<dep S[1,2].opt_after frequency>\n"
      "  +0.00000000000000000e+00\n"
      "  +2.50000000000000000e-01\n"
      "</dep>\n"
      "<dep S[2,2].opt_after frequency>\n"
      "  -1.00000000000000000e+00+j5.00000000000000000e-01\n"
      "  +5.00000000000000000e-01\n"
      "</dep>\n");
  check(text == expected,
        "the synthetic dataset text matches the expected bytes");

  // All eight variable blocks plus the shared frequency axis are present.
  const QStringList labels = altawrResultLegendLabels();
  check(labels.size() == 8, "the legend lists exactly eight curves");
  check(labels.at(0) == QLatin1String("S[1,1] before") &&
            labels.at(7) == QLatin1String("S[2,2] after"),
        "the legend labels follow the dataset order");

  // Named fail-fasts.
  AltawrRunoptSCurves empty;
  error.clear();
  check(!altawrResultDatasetText(empty, after, &text, &error),
        "empty initial curves fail the dataset build");
  checkContains(error, "initial-value S curves are empty",
                "the empty-before error explains the stage");
  error.clear();
  check(!altawrResultDatasetText(before, empty, &text, &error),
        "empty optimized curves fail the dataset build");
  checkContains(error, "optimized-value S curves are empty",
                "the empty-after error explains the stage");

  AltawrRunoptSCurves wrongGrid = after;
  wrongGrid.points[1].frequencyHz = 3.0e6;
  error.clear();
  check(!altawrResultDatasetText(before, wrongGrid, &text, &error),
        "a differing grid fails the dataset build");
  checkContains(error, "grids differ at point 2",
                "the grid mismatch error names the point");

  AltawrRunoptSCurves descending = before;
  descending.points[1].frequencyHz = 0.5e6;
  error.clear();
  check(!altawrResultDatasetText(descending, after, &text, &error),
        "a non-ascending grid fails the dataset build");
  checkContains(error, "not strictly ascending",
                "the non-ascending error names the grid");

  AltawrRunoptSCurves nonFinite = before;
  nonFinite.points[0].s[AltawrS11Index] =
      {std::numeric_limits<double>::quiet_NaN(), 0.0};
  error.clear();
  check(!altawrResultDatasetText(nonFinite, after, &text, &error),
        "a non-finite value fails the dataset build");
  checkContains(error, "non-finite S value",
                "the non-finite error names the value");
}

// The collector of the run's before/after curves: named fail-fasts when an
// evaluation fails (the report still shows; the curves stay empty).
void runCurveCollectorFailFasts()
{
  AltawrRunoptSCurves before;
  AltawrRunoptSCurves after;
  QString error;
  check(!altawrCollectResultCurves(
            QStringLiteral("/nonexistent/before.altawr.json"),
            QStringLiteral("/nonexistent/after.altawr.json"),
            100e6, 1e9, 91, &before, &after, &error),
        "a missing canonical file fails the collector");
  checkContains(error, "S-curve evaluation of the initial schematic failed",
                "the collector error names the initial stage");
  checkContains(error, "before.altawr.json",
                "the collector error names the file");
  check(before.points.isEmpty() && after.points.isEmpty(),
        "a failed collection leaves both curve lists empty");
}

// A strictly non-zero-magnitude curve set for the view smoke: the diagram
// layer's logarithmic y axis (the dB display) declares a zero magnitude
// invalid, exactly like any native Qucs diagram, so the render test uses
// physically nonzero samples.
void makePlotCurves(AltawrRunoptSCurves* before, AltawrRunoptSCurves* after)
{
  for(int index = 0; index < 3; ++index) {
    AltawrRunoptSPoint point;
    point.frequencyHz = 1.0e6 + 1.0e6 * index;
    point.s[AltawrS11Index] = {0.5 - 0.1 * index, 0.2 + 0.05 * index};
    point.s[AltawrS21Index] = {0.7, 0.1 * (index + 1)};
    point.s[AltawrS12Index] = {0.1 * (3 - index), 0.3};
    point.s[AltawrS22Index] = {0.6, -0.2};
    before->points.append(point);
    AltawrRunoptSPoint optimized = point;
    optimized.s[AltawrS11Index] = {0.3, 0.1};
    optimized.s[AltawrS22Index] = {0.4, 0.1};
    after->points.append(optimized);
  }
}

// Headless smoke of the results view (offscreen platform): the plot widget
// loads the synthetic curves into the native RectDiagram and paints
// non-blank output; the per-project store round-trips.
void runResultViewSmoke()
{
  AltawrRunoptSCurves before;
  AltawrRunoptSCurves after;
  makeSyntheticCurves(&before, &after);
  AltawrRunoptSCurves plotBefore;
  AltawrRunoptSCurves plotAfter;
  makePlotCurves(&plotBefore, &plotAfter);

  AltawrResultPlotWidget plot;
  QString error;
  check(plot.setCurves(plotBefore, plotAfter, &error),
        "the plot widget accepts the synthetic curves: " +
            error.toStdString());

  // The G1 goal visualization: a mixed goal set draws its target lines per
  // mode (dB goals in the dB display, linear goals in the linear display)
  // and stacks the VSWR/Angle goal panels below the main panel.
  AltawrRunoptGoal dbGoal;
  dbGoal.db = true;
  dbGoal.rowPort = 2;
  dbGoal.columnPort = 1;
  dbGoal.rule = AltawrRunoptRule::LessThan;
  dbGoal.target = -20.0;
  AltawrRunoptGoal vswrGoal;
  vswrGoal.kind = AltawrRunoptGoalKind::Vswr;
  vswrGoal.rule = AltawrRunoptRule::LessThan;
  vswrGoal.target = 1.5;
  AltawrRunoptGoal slopedGoal = dbGoal;
  slopedGoal.slopedTarget = true;
  slopedGoal.targetStop = -40.0;
  const QList<AltawrRunoptGoal> viewGoals = {defaultGoal(), dbGoal,
                                             slopedGoal, vswrGoal};
  check(plot.setGoals(viewGoals, 1.0e6, 3.0e6, &error),
        "the plot widget accepts the goal visualization: " +
            error.toStdString());

  // Rendering (dB mode is the default): the painted plot must be non-blank
  // and carry curve pixels of the first curve color (blue).
  QImage image(715, 460, QImage::Format_ARGB32);
  image.fill(0xffffffff);
  plot.render(&image);
  int dark = 0;
  int blue = 0;
  for(int y = 0; y < image.height(); ++y) {
    for(int x = 0; x < image.width(); ++x) {
      const QRgb pixel = image.pixel(x, y);
      if(qGray(pixel) < 128) ++dark;
      if(qBlue(pixel) > 200 && qRed(pixel) < 100 && qGreen(pixel) < 100) {
        ++blue;
      }
    }
  }
  check(dark > 500, "the painted results plot is non-blank");
  check(blue > 10, "the painted plot carries the before-curve blue pixels");
  // The dB display draws the two dB goals' target lines in their palette
  // colors (goal 2 is the teal 0x008080, distinct from the curve green's
  // zero blue).
  int teal = 0;
  for(int y = 0; y < image.height(); ++y) {
    for(int x = 0; x < image.width(); ++x) {
      const QRgb pixel = image.pixel(x, y);
      if(qRed(pixel) <= 90 && qGreen(pixel) >= 110 && qGreen(pixel) <= 150 &&
          qBlue(pixel) >= 110) {
        ++teal;
      }
    }
  }
  check(teal > 5,
        "the painted results view carries the dB goal's line pixels");

  // The linear mode switch paints as well (the linear |S| goal's target
  // line replaces the dB goals' lines).
  plot.setMode(AltawrResultPlotWidget::Mode::Linear);
  image.fill(0xffffffff);
  plot.render(&image);
  dark = 0;
  int orange = 0;
  for(int y = 0; y < image.height(); ++y) {
    for(int x = 0; x < image.width(); ++x) {
      const QRgb pixel = image.pixel(x, y);
      if(qGray(pixel) < 128) ++dark;
      if(qRed(pixel) >= 200 && qGreen(pixel) >= 70 && qGreen(pixel) <= 130 &&
          qBlue(pixel) <= 70) {
        ++orange;
      }
    }
  }
  check(dark > 500, "the linear-mode plot is non-blank");
  check(orange > 5,
        "the linear display carries the linear goal's line pixels");

  // Invalid curves fail with a named error.
  AltawrRunoptSCurves empty;
  error.clear();
  check(!plot.setCurves(empty, after, &error),
        "the plot widget rejects empty curves");
  checkContains(error, "initial-value S curves are empty",
                "the plot widget error names the problem");

  // The per-project store: store, lookup, miss, and the dialog open path.
  AltawrRunoptReport report;
  report.engine = QStringLiteral("AwrClosedFormEngine");
  report.curvesBefore = before;
  report.curvesAfter = after;
  altawrStoreRunResults(QStringLiteral("project:demo"), report);
  check(altawrHasStoredRunResults(QStringLiteral("project:demo")),
        "the stored results are found by key");
  check(!altawrHasStoredRunResults(QStringLiteral("project:other")),
        "an unknown key has no stored results");
  check(!altawrShowStoredResultDialog(nullptr, QStringLiteral("project:other")),
        "an unknown key opens no dialog");
  check(altawrShowStoredResultDialog(nullptr, QStringLiteral("project:demo")),
        "the stored results open the dialog");
}


bool goalsEqual(const QList<AltawrRunoptGoal>& left,
                const QList<AltawrRunoptGoal>& right)
{
  if(left.size() != right.size()) return false;
  for(int index = 0; index < left.size(); ++index) {
    const AltawrRunoptGoal& l = left.at(index);
    const AltawrRunoptGoal& r = right.at(index);
    if(l.kind != r.kind || l.db != r.db || l.rowPort != r.rowPort ||
       l.columnPort != r.columnPort || l.rule != r.rule ||
       l.target != r.target || l.weight != r.weight) {
      return false;
    }
  }
  return true;
}

// A deterministic "Stop" hook: the e2e core checks the hook once before and
// once after each evaluation, so a hook that flips after 2*K calls cancels
// the run ahead of evaluation K+1 — exactly K evaluations completed.
std::function<bool()> cancelAfterEvaluations(std::size_t evaluations)
{
  auto calls = std::make_shared<std::size_t>(0);
  return [evaluations, calls]() {
    return ++(*calls) > 2 * evaluations;
  };
}

// Stop + checkpoint + resume: a cancelled run applies the best point found
// so far, writes a checkpoint next to the schematic, and "Continue..."
// reconstructs its request from that checkpoint (warm start at the best
// point, new full budget) and finishes the run.
void runStopMidwayCheckpointResume(const QString& schPath)
{
  QTemporaryDir directory;
  check(directory.isValid(), "stop: the temporary directory is valid");
  const QString workPath = directory.filePath(
      QFileInfo(schPath).fileName());
  check(QFile::copy(schPath, workPath), "stop: the fixture copies into the workspace");

  AltawrRunoptPreflight preflight;
  QString error;
  const QString schText = readText(workPath);
  check(altawrPreflightRunopt(schText, QFileInfo(workPath).fileName(),
                              &preflight, &error),
        "stop: pre-flight succeeds");

  AltawrRunoptRequest request;
  request.schematicPath = workPath;
  request.schematicText = schText;
  request.gridStartHz = preflight.gridStartHz;
  request.gridStopHz = preflight.gridStopHz;
  request.gridPoints = preflight.gridPoints;
  request.goals.append(defaultGoal());
  request.algorithm = QStringLiteral("grid");
  request.maxEvals = 40;

  const std::size_t stopAfter = 3;
  AltawrRunoptReport stopped;
  check(altawrRunOptimization(request, &stopped, &error,
                              cancelAfterEvaluations(stopAfter)),
        "the cancelled run returns cleanly: " + error.toStdString());
  check(stopped.termination == QLatin1String("cancelled"),
        "the termination reason is cancelled");
  check(stopped.evaluations == stopAfter,
        "the run stopped at exactly the requested evaluation");
  check(stopped.bestValuesSi.size() == preflight.variables.size(),
        "the stopped report carries the best point per variable");
  check(!stopped.changes.isEmpty(),
        "the stopped run still plans the best point onto the schematic");
  check(stopped.bestCost <= stopped.initialCost,
        "the stopped run's best cost does not exceed the initial cost");

  // The kill-safe core-side checkpoint (acceptance wave 3, 13-D1): the GUI
  // run wires E2eConfig::optstate_out, so the CORE already wrote the
  // checkpoint at the orderly cancelled termination — before any GUI
  // finish flow runs. A kill -9 at this moment still leaves the file.
  {
    altawr::tools::OptCheckpoint coreCheckpoint;
    QString coreError;
    check(altawrLoadRunCheckpoint(workPath, &coreCheckpoint, &coreError) &&
              QFile::exists(altawrCheckpointPath(workPath)),
          "the core wrote the kill-safe checkpoint at the cancelled "
          "termination (optstate_out wiring): " + coreError.toStdString());
    check(coreCheckpoint.evaluations_consumed == stopAfter,
          "the core-written checkpoint counts the consumed evaluations");
  }

  // The GUI's altawrFinishRun equivalent: a cancelled run writes the
  // checkpoint next to the schematic before the report dialog opens.
  QString checkpointWriteError;
  check(altawrWriteRunCheckpoint(workPath, request, preflight, stopped, 0,
                                 &checkpointWriteError),
        "the stopped run writes its checkpoint: " +
            checkpointWriteError.toStdString());

  // The checkpoint exists next to the schematic, parses and matches.
  const QString checkpointPath = altawrCheckpointPath(workPath);
  check(QFile::exists(checkpointPath), "the checkpoint file exists");
  altawr::tools::OptCheckpoint checkpoint;
  check(altawrLoadRunCheckpoint(workPath, &checkpoint, &error),
        "the checkpoint parses: " + error.toStdString());
  check(checkpoint.algorithm == "grid", "the checkpoint names the algorithm");
  check(checkpoint.evaluations_consumed == stopAfter,
        "the checkpoint counts the consumed evaluations");
  check(checkpoint.goals.size() == 1 &&
            checkpoint.goals.front().measurement == "|S(1,1)|",
        "the checkpoint stores the goal row");
  check(checkpoint.variables.size() ==
            static_cast<std::size_t>(preflight.variables.size()),
        "the checkpoint stores every Opt-marked variable");
  check(altawrCheckpointMatchesPreflight(checkpoint, preflight, &error),
        "the fresh checkpoint matches the schematic pre-flight");
  check(altawrHasValidCheckpoint(workPath),
        "the schematic has a valid checkpoint");

  // Continue: reconstruct the request from the checkpoint (warm start at
  // the best point, a NEW full budget) and finish the run. The caller
  // supplies the schematic identity BEFORE the call (the GUI order) — the
  // reconstruction must keep it.
  AltawrRunoptRequest continuedRequest;
  continuedRequest.schematicPath = workPath;
  continuedRequest.schematicText = schText;
  check(altawrRequestFromCheckpoint(checkpoint, 200, &continuedRequest, &error),
        "the continue request is reconstructed: " + error.toStdString());
  // The budget carry (acceptance wave 3, 7-D2): the continued request
  // forwards the consumed evaluations so the core-side checkpoint
  // accumulates the chain.
  continuedRequest.priorEvaluations = checkpoint.evaluations_consumed;
  check(continuedRequest.schematicPath == workPath &&
            continuedRequest.schematicText == schText,
        "the reconstruction keeps the caller-supplied schematic identity");
  check(continuedRequest.gridStartHz == request.gridStartHz &&
            continuedRequest.gridStopHz == request.gridStopHz &&
            continuedRequest.gridPoints == request.gridPoints,
        "the continue request carries the stopped run's grid");
  check(goalsEqual(continuedRequest.goals, request.goals),
        "the continue request carries the stopped run's goal rows");
  check(continuedRequest.algorithm == request.algorithm,
        "the continue request carries the stopped run's algorithm");
  check(continuedRequest.maxEvals == 200,
        "the continue request starts a new full budget");
  check(continuedRequest.initialValuesSi == stopped.bestValuesSi,
        "the continue request warm-starts at the checkpoint best point");
  AltawrRunoptReport continued;
  continued.priorEvaluations = checkpoint.evaluations_consumed;
  check(altawrRunOptimization(continuedRequest, &continued, &error),
        "the continued run returns cleanly: " + error.toStdString());
  check(continued.termination != QLatin1String("cancelled"),
        "the continued run is not cancelled");
  check(continued.evaluations > 0, "the continued run evaluated");
  check(continued.bestCost <= stopped.bestCost,
        "the continued run does not regress the stopped best cost");

  // A stopped continuation refreshes the checkpoint with the accumulated
  // evaluations; a completed continuation clears it.
  AltawrRunoptRequest stoppedAgain = continuedRequest;
  stoppedAgain.maxEvals = 1;
  AltawrRunoptReport stoppedAgainReport;
  // as if the completed continuation had refreshed the checkpoint before
  // the user starts yet another continuation from it
  stoppedAgainReport.priorEvaluations =
      continued.priorEvaluations + continued.evaluations;
  check(altawrRunOptimization(stoppedAgain, &stoppedAgainReport, &error),
        "the re-stopped continuation returns cleanly");
  check(stoppedAgainReport.termination == QLatin1String("budget_exhausted"),
        "the re-stopped continuation hits its budget again");
  QString writeError;
  check(altawrWriteRunCheckpoint(workPath, stoppedAgain, preflight,
                                 stoppedAgainReport,
                                 stoppedAgainReport.priorEvaluations,
                                 &writeError),
        "the refreshed checkpoint writes: " + writeError.toStdString());
  altawr::tools::OptCheckpoint refreshed;
  check(altawrLoadRunCheckpoint(workPath, &refreshed, &error),
        "the refreshed checkpoint parses");
  check(refreshed.evaluations_consumed ==
            stopped.evaluations + continued.evaluations + 1,
        "the refreshed checkpoint accumulates all three runs");
  // The resume provenance chain rides the refreshed checkpoint too. The
  // core serializes the member only when it holds more than one entry (a
  // single algorithm degenerates to the plain algorithm member — the
  // legacy spelling), so the single-step continuation here must come back
  // chain-free with the algorithm member intact; a SWITCHED continuation
  // (two recorded steps) must serialize the whole chain.
  check(refreshed.algo_chain.empty() &&
            refreshed.algorithm == "grid",
        "the refreshed single-step continuation keeps the plain algorithm "
        "member (the chain degenerates)");
  {
    AltawrRunoptRequest switchedAgain = stoppedAgain;
    switchedAgain.resumeAlgoChain = {QStringLiteral("grid"),
                                     QStringLiteral("pagmo_mbh"),
                                     QStringLiteral("nlopt_ln_sbplx")};
    check(altawrWriteRunCheckpoint(workPath, switchedAgain, preflight,
                                   stoppedAgainReport,
                                   stoppedAgainReport.priorEvaluations,
                                   &writeError),
          "the switched refreshed checkpoint writes: " +
              writeError.toStdString());
    altawr::tools::OptCheckpoint switched;
    check(altawrLoadRunCheckpoint(workPath, &switched, &error),
          "the switched refreshed checkpoint parses");
    // The wave-3 append contract (the runE2e semantics the GUI writer now
    // mirrors): the resumed chain rides verbatim and THIS run's algorithm
    // appends last, so the GUI rewrite at finish never drops the continued
    // run's own step. The synthetic report names "grid" (the chain input's
    // run), hence the fourth entry.
    check(switched.algo_chain.size() == 4 &&
              switched.algo_chain.at(0) == "grid" &&
              switched.algo_chain.at(1) == "pagmo_mbh" &&
              switched.algo_chain.at(2) == "nlopt_ln_sbplx" &&
              switched.algo_chain.at(3) == "grid",
          "the switched continuation's checkpoint carries the whole chain "
          "plus the appended run algorithm");
  }
  QFile::remove(checkpointPath); // the completion branch of a finished run
  check(!altawrHasValidCheckpoint(workPath),
        "the completed run cleared the checkpoint");

  // Warm-start mechanics through the fork orchestration: a one-evaluation
  // Random run evaluates exactly the checkpoint best point (Random starts
  // at the variables' start values).
  AltawrRunoptRequest warmProbe = continuedRequest;
  warmProbe.algorithm = QStringLiteral("random");
  warmProbe.maxEvals = 1;
  AltawrRunoptReport warmReport;
  check(altawrRunOptimization(warmProbe, &warmReport, &error),
        "the warm-start probe returns cleanly: " + error.toStdString());
  check(warmReport.evaluations == 1,
        "the warm-start probe made exactly one evaluation");
  check(warmReport.bestValuesSi == stopped.bestValuesSi,
        "the warm-start probe evaluated exactly the checkpoint best point");
}

// The checkpoint pairs with the schematic pre-flight BY IDENTITY (fixwave C,
// acceptance 13-D2/7-D3): the checkpoint at rest lists its variables in the
// canonical identity order, the pre-flight in document order. A checkpoint
// whose variables come in the REVERSE of the pre-flight order still matches,
// the mapping hands every pre-flight variable its own entry, the per-variable
// values never cross, and a duplicate identity is refused by name.
void runCheckpointIdentityPairing(const QString& schPath)
{
  QTemporaryDir directory;
  check(directory.isValid(), "pairing: the temporary directory is valid");
  const QString workPath = directory.filePath(
      QFileInfo(schPath).fileName());
  check(QFile::copy(schPath, workPath), "pairing: the fixture copies");

  AltawrRunoptPreflight preflight;
  QString error;
  const QString schText = readText(workPath);
  check(altawrPreflightRunopt(schText, QFileInfo(workPath).fileName(),
                              &preflight, &error),
        "pairing: pre-flight succeeds: " + error.toStdString());
  const int n = static_cast<int>(preflight.variables.size());
  check(n >= 2, "pairing: the fixture carries at least two Opt-marked variables");
  if(n < 2) return;

  // The identity-bound best value of pre-flight variable `index`: inside its
  // bounds and distinct per variable.
  const auto valueOf = [&preflight](int index) {
    const AltawrRunoptVariable& variable = preflight.variables.at(index);
    return variable.minimumSi + (variable.maximumSi - variable.minimumSi) *
                                    (0.25 + 0.1 * static_cast<double>(index));
  };
  altawr::tools::OptCheckpoint reversed;
  reversed.algorithm = "grid";
  reversed.fstart_hz = preflight.gridStartHz;
  reversed.fstop_hz = preflight.gridStopHz;
  reversed.points = preflight.gridPoints;
  reversed.goals.push_back(altawr::tools::OptCheckpointGoal{});
  for(int index = n - 1; index >= 0; --index) {
    const AltawrRunoptVariable& variable = preflight.variables.at(index);
    altawr::tools::OptCheckpointVariable entry;
    entry.element = variable.componentName.toStdString();
    entry.parameter = variable.parameter.toStdString();
    entry.minimum = variable.minimumSi;
    entry.maximum = variable.maximumSi;
    reversed.variables.push_back(entry);
    reversed.best_values.push_back(valueOf(index));
  }

  QList<qsizetype> mapping;
  error.clear();
  check(altawrCheckpointMatchesPreflight(reversed, preflight, &error, &mapping),
        "pairing: a checkpoint in reverse order matches the pre-flight: " +
            error.toStdString());
  check(mapping.size() == n, "pairing: the mapping names every pre-flight variable");
  bool mirrored = mapping.size() == n;
  for(int index = 0; index < n && index < mapping.size(); ++index)
    mirrored = mirrored && mapping.at(index) == static_cast<qsizetype>(n - 1 - index);
  check(mirrored, "pairing: every pre-flight variable maps to its own checkpoint entry");
  check(altawrCheckpointMatchesPreflight(reversed, preflight, &error),
        "pairing: the call without the mapping matches too");
  bool valuesFollowIdentity = mapping.size() == n;
  for(int index = 0; index < n && index < mapping.size(); ++index) {
    valuesFollowIdentity = valuesFollowIdentity &&
        reversed.best_values.at(static_cast<std::size_t>(mapping.at(index))) ==
            valueOf(index);
  }
  check(valuesFollowIdentity,
        "pairing: the mapped best values belong to their variables (never crossed)");

  altawr::tools::OptCheckpoint duplicated = reversed;
  duplicated.variables[1] = duplicated.variables[0];
  error.clear();
  check(!altawrCheckpointMatchesPreflight(duplicated, preflight, &error),
        "pairing: a duplicate checkpoint identity is refused");
  checkContains(error, "does not match",
                "pairing: the duplicate names the missing variable");
}

// Pre-flight of stale checkpoints: a mismatching variable set, changed
// bounds, a corrupt file and a missing file each fail fast with a named
// error and no run.
void runStaleCheckpointFailFasts(const QString& schPath)
{
  QTemporaryDir directory;
  check(directory.isValid(), "stale: the temporary directory is valid");
  const QString workPath = directory.filePath(
      QFileInfo(schPath).fileName());
  check(QFile::copy(schPath, workPath), "stale: the fixture copies");

  AltawrRunoptPreflight preflight;
  QString error;
  const QString schText = readText(workPath);
  check(altawrPreflightRunopt(schText, QFileInfo(workPath).fileName(),
                              &preflight, &error),
        "stale: pre-flight succeeds");

  AltawrRunoptRequest request;
  request.schematicPath = workPath;
  request.schematicText = schText;
  request.gridStartHz = preflight.gridStartHz;
  request.gridStopHz = preflight.gridStopHz;
  request.gridPoints = preflight.gridPoints;
  request.goals.append(defaultGoal());
  request.algorithm = QStringLiteral("grid");
  request.maxEvals = 1;
  AltawrRunoptReport report;
  const bool runOk =
      altawrRunOptimization(request, &report, &error);
  check(runOk,
        "stale: the budget run returns cleanly");
  QString writeError;
  check(altawrWriteRunCheckpoint(workPath, request, preflight, report, 0,
                                 &writeError),
        "stale: the checkpoint writes");

  // A schematic whose Opt-marked variable SET changed: the same fixture
  // with the marked inductor L1 renamed to L9 (the Opt marking travels with
  // the record, so the checkpoint's L1 binding no longer matches).
  QString otherText = schText;
  otherText.replace(QLatin1String("<L L1 1 240 230"),
                    QLatin1String("<L L9 1 240 230"));
  check(otherText != schText, "stale: the renamed variant differs");
  AltawrRunoptPreflight otherPreflight;
  check(altawrPreflightRunopt(otherText, QFileInfo(workPath).fileName(),
                              &otherPreflight, &error),
        "stale: the renamed fixture's pre-flight succeeds");
  altawr::tools::OptCheckpoint checkpoint;
  check(altawrLoadRunCheckpoint(workPath, &checkpoint, &error),
        "stale: the checkpoint parses");
  error.clear();
  check(!altawrCheckpointMatchesPreflight(checkpoint, otherPreflight, &error),
        "a mismatching variable set fails the checkpoint pre-flight");
  checkContains(error, "does not match",
                "the mismatch error names the variable");

  // Changed bounds on the same variable set (min 8 nH -> 9 nH).
  QString editedText = schText;
  editedText.replace(QLatin1String("#8n 15.53n 30n"),
                     QLatin1String("#9n 15.53n 30n"));
  check(editedText != schText, "the bounds edit differs from the fixture");
  AltawrRunoptPreflight editedPreflight;
  check(altawrPreflightRunopt(editedText, QFileInfo(workPath).fileName(),
                              &editedPreflight, &error),
        "stale: the edited pre-flight succeeds");
  error.clear();
  check(!altawrCheckpointMatchesPreflight(checkpoint, editedPreflight, &error),
        "changed Opt bounds fail the checkpoint pre-flight");
  checkContains(error, "changed", "the bounds error names the change");

  // A corrupt checkpoint file fails the load, naming the problem.
  QFile corruptFile(altawrCheckpointPath(workPath));
  check(corruptFile.open(QIODevice::WriteOnly | QIODevice::Truncate),
        "stale: the corrupt file opens");
  corruptFile.write("{ not json ");
  corruptFile.close();
  altawr::tools::OptCheckpoint garbage;
  error.clear();
  check(!altawrLoadRunCheckpoint(workPath, &garbage, &error),
        "a corrupt checkpoint fails the load");
  checkContains(error, "altawr optstate",
                "the corrupt error names the checkpoint format");
  check(!altawrHasValidCheckpoint(workPath),
        "a corrupt checkpoint is not valid");

  // A missing checkpoint names the expected path.
  QFile::remove(altawrCheckpointPath(workPath));
  error.clear();
  check(!altawrLoadRunCheckpoint(workPath, &garbage, &error),
        "a missing checkpoint fails the load");
  checkContains(error, ".altawr.optstate.json",
                "the missing error names the checkpoint path");
  check(!altawrHasValidCheckpoint(workPath),
        "a missing checkpoint is not valid");
}

// Persisted Run settings (QSettings, application scope): the pure map
// round trip, the QSettings round trip, the absent-state fallback and the
// malformed-state rejections.
void runSettingsPersistenceRoundTrip()
{
  const QTemporaryDir directory;
  check(directory.isValid(), "settings: the temporary directory is valid");
  QSettings settings(
      directory.filePath(QStringLiteral("settings.ini")),
      QSettings::IniFormat);

  AltawrRunSettings stored;
  stored.gridStartHz = 10.0e6;
  stored.gridStopHz = 2.0e9;
  stored.gridPoints = 201;
  AltawrRunoptGoal vswrGoal;
  vswrGoal.kind = AltawrRunoptGoalKind::Vswr;
  vswrGoal.rule = AltawrRunoptRule::LessThan;
  vswrGoal.target = 1.5;
  vswrGoal.weight = 2.5;
  vswrGoal.rowPort = 2;
  AltawrRunoptGoal dbGoal;
  dbGoal.kind = AltawrRunoptGoalKind::SMagnitude;
  dbGoal.db = true;
  dbGoal.rule = AltawrRunoptRule::GreaterThan;
  dbGoal.target = -20.0;
  dbGoal.weight = 0.5;
  dbGoal.rowPort = 2;
  dbGoal.columnPort = 1;
  stored.goals = {defaultGoal(), vswrGoal, dbGoal};
  stored.algorithm = QStringLiteral("random");

  // The pure map round trip.
  const QVariantMap map = altawrRunSettingsToMap(stored);
  AltawrRunSettings fromMap;
  QString error;
  check(altawrRunSettingsFromMap(map, &fromMap, &error),
        "the settings map round trips: " + error.toStdString());
  check(fromMap.gridStartHz == stored.gridStartHz &&
            fromMap.gridStopHz == stored.gridStopHz &&
            fromMap.gridPoints == stored.gridPoints,
        "the map round trip restores the grid");
  check(fromMap.goals.size() == stored.goals.size(),
        "the map round trip restores the goal count");
  for(int index = 0; index < stored.goals.size(); ++index) {
    const AltawrRunoptGoal& expected = stored.goals.at(index);
    const AltawrRunoptGoal& actual = fromMap.goals.at(index);
    check(actual.kind == expected.kind && actual.db == expected.db &&
              actual.rowPort == expected.rowPort &&
              actual.columnPort == expected.columnPort &&
              actual.rule == expected.rule &&
              actual.target == expected.target &&
              actual.weight == expected.weight,
          "the map round trip restores goal row " + std::to_string(index + 1));
  }
  check(fromMap.algorithm == stored.algorithm,
        "the map round trip restores the algorithm");

  // The solver backend (sparse-default REV 2): the default struct stores
  // "default" (the runtime default chain); an explicit registry name round
  // trips; an absent key loads the default (pre-slice states); an unknown
  // spelling fails with a named error.
  check(fromMap.solverBackend == stored.solverBackend,
        "the map round trip restores the solver backend");
  AltawrRunSettings kluState = stored;
  kluState.solverBackend = QStringLiteral("klu");
  AltawrRunSettings kluLoaded;
  check(altawrRunSettingsFromMap(altawrRunSettingsToMap(kluState),
                                 &kluLoaded, &error) &&
            kluLoaded.solverBackend == QStringLiteral("klu"),
        "an explicit solver backend round trips");
  QVariantMap legacyState = altawrRunSettingsToMap(stored);
  legacyState.remove(QStringLiteral("solverBackend"));
  AltawrRunSettings legacyLoaded;
  check(altawrRunSettingsFromMap(legacyState, &legacyLoaded, &error) &&
            legacyLoaded.solverBackend == QStringLiteral("default"),
        "a pre-slice state without the solver-backend key loads the "
        "runtime default");
  QVariantMap bogusBackend = altawrRunSettingsToMap(stored);
  bogusBackend.insert(QStringLiteral("solverBackend"),
                      QStringLiteral("perkus"));
  check(!altawrRunSettingsFromMap(bogusBackend, &fromMap, &error),
        "an unknown solver-backend spelling fails the map parse");
  checkContains(error, "solverBackend",
                "the unknown solver-backend error names the key");

  // The QSettings round trip.
  altawrStoreRunSettings(settings, stored);
  AltawrRunSettings loaded;
  check(altawrLoadRunSettings(settings, &loaded, &error),
        "the stored settings load back: " + error.toStdString());
  check(loaded.goals.size() == stored.goals.size() &&
            loaded.algorithm == stored.algorithm &&
            loaded.gridPoints == stored.gridPoints,
        "the QSettings round trip restores the state");

  // Storing again replaces the state.
  AltawrRunSettings smaller = stored;
  smaller.goals = {defaultGoal()};
  smaller.algorithm = QStringLiteral("grid");
  altawrStoreRunSettings(settings, smaller);
  check(altawrLoadRunSettings(settings, &loaded, &error) &&
            loaded.goals.size() == 1 &&
            loaded.algorithm == QStringLiteral("grid"),
        "re-storing replaces the persisted state");

  // An absent state (fresh settings file) reports false and the caller
  // falls back to the .SP/Opt defaults.
  QSettings fresh(
      directory.filePath(QStringLiteral("fresh.ini")), QSettings::IniFormat);
  check(!altawrLoadRunSettings(fresh, &loaded, &error),
        "no stored settings report absence");
  checkContains(error, "no stored",
                "the absence error says so");

  // Malformed stored states fail with a named reason.
  QVariantMap degenerate = altawrRunSettingsToMap(stored);
  degenerate.insert(QStringLiteral("gridPoints"), 1);
  check(!altawrRunSettingsFromMap(degenerate, &loaded, &error),
        "a degenerate grid fails the map parse");
  checkContains(error, "two points",
                "the degenerate error names the grid");

  QVariantMap unknownAlgorithm = altawrRunSettingsToMap(stored);
  unknownAlgorithm.insert(QStringLiteral("algorithm"), 99);
  check(!altawrRunSettingsFromMap(unknownAlgorithm, &loaded, &error),
        "an unknown algorithm fails the map parse");

  QVariantMap zeroWeight = altawrRunSettingsToMap(stored);
  QVariantList goals = zeroWeight.value(QStringLiteral("goals")).toList();
  QVariantMap firstGoal = goals.first().toMap();
  firstGoal.insert(QStringLiteral("weight"), -1.0);
  goals.replace(0, firstGoal);
  zeroWeight.insert(QStringLiteral("goals"), goals);
  check(!altawrRunSettingsFromMap(zeroWeight, &loaded, &error),
        "a non-positive weight fails the map parse");
  checkContains(error, "positive",
                "the weight error names the row problem");
}

// The page scope stamp of the stored state (the run-dialog grid-scope
// fix): the accepted Run stamps the page identity (absolute path + the
// page content hash) and the fallback applies only for the same page
// bytes. Headless matrix of altawrStampRunSettingsScope /
// altawrRunSettingsMatchesPage over real files, plus the map round trip
// (additive keys; a pre-scope legacy state loads with empty members and
// never matches).
void runSettingsScopePersistence()
{
  const QTemporaryDir directory;
  check(directory.isValid(), "scope: the temporary directory is valid");
  const QString page = directory.filePath(QStringLiteral("page.sch"));
  const QString other = directory.filePath(QStringLiteral("other.sch"));
  {
    QFile file(page);
    check(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "scope: the page file opens");
    file.write("<Qucs Schematic 26.1.1>\n");
    file.close();
    QFile second(other);
    check(second.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "scope: the other page file opens");
    second.write("<Qucs Schematic 26.1.1>\n");
    second.close();
  }

  AltawrRunSettings stamped;
  stamped.gridStartHz = 100.0e6;
  stamped.gridStopHz = 1000.0e6;
  stamped.gridPoints = 91;
  stamped.goals = {defaultGoal()};
  altawrStampRunSettingsScope(stamped, page);
  check(!stamped.scopePagePath.isEmpty() && !stamped.scopePageHash.isEmpty(),
        "scope: the stamp fills the path and the hash");
  check(stamped.scopePagePath == QFileInfo(page).absoluteFilePath(),
        "scope: the stamp carries the absolute page path");
  check(altawrRunSettingsMatchesPage(stamped, page),
        "scope: the same page matches");

  // The additive map round trip: the stamp survives store/load.
  AltawrRunSettings fromMap;
  QString error;
  check(altawrRunSettingsFromMap(altawrRunSettingsToMap(stamped), &fromMap,
                                 &error),
        "scope: the stamped state map round trips: " + error.toStdString());
  check(fromMap.scopePagePath == stamped.scopePagePath &&
            fromMap.scopePageHash == stamped.scopePageHash,
        "scope: the map round trip restores the stamp");
  check(altawrRunSettingsMatchesPage(fromMap, page),
        "scope: the reloaded state matches the same page");
  check(!altawrRunSettingsMatchesPage(fromMap, other),
        "scope: a DIFFERENT page never matches (even with equal bytes)");

  // An edited page is a different scope: the hash is part of the stamp.
  {
    QFile file(page);
    check(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "scope: the page reopens for the edit");
    file.write("<Qucs Schematic 26.1.1>\n<wires/>\n");
    file.close();
  }
  check(!altawrRunSettingsMatchesPage(fromMap, page),
        "scope: an edited page (other bytes) never matches");
  altawrStampRunSettingsScope(fromMap, page);
  check(altawrRunSettingsMatchesPage(fromMap, page),
        "scope: a re-stamp adopts the new page bytes");

  // The empty-path / unreadable-page edges: no identity, no match.
  AltawrRunSettings blank;
  check(blank.scopePagePath.isEmpty() && blank.scopePageHash.isEmpty(),
        "scope: a fresh state is unstamped");
  check(!altawrRunSettingsMatchesPage(blank, page),
        "scope: an unstamped (pre-scope legacy) state never matches");
  altawrStampRunSettingsScope(blank, page);
  check(!blank.scopePageHash.isEmpty(), "scope: the stamp hashes real bytes");
  QFile::remove(page);
  check(!altawrRunSettingsMatchesPage(blank, page),
        "scope: an unreadable page never matches");
  AltawrRunSettings nowhere;
  altawrStampRunSettingsScope(nowhere, QString());
  check(nowhere.scopePagePath.isEmpty() && nowhere.scopePageHash.isEmpty(),
        "scope: an empty page path stamps nothing");
  check(!altawrRunSettingsMatchesPage(stamped, QString()),
        "scope: an empty current page path never matches");
}

// ---- project setup file (altawr-goals) ----------------------------------
//
// The per-schematic optimization setup (<schematic>.altawr.optsetup.json):
// byte-stable serialize/parse of the goals + grid + algorithm, strict named
// rejections, atomic store, the dialog prefill precedence
// (project file > QSettings last-state > .SP/Opt defaults), the corrupt-file
// warning path and the full save -> reopen -> run chain.

// A setup state exercising every goal family the dialog can produce, over a
// distinctive grid, with a distinctive algorithm.
AltawrRunSettings richSetupState()
{
  AltawrRunSettings state;
  state.gridStartHz = 10.0e6;
  state.gridStopHz = 2.0e9;
  state.gridPoints = 201;
  AltawrRunoptGoal linear; // |S(2,3)| equal 0
  linear.rowPort = 2;
  linear.columnPort = 3;
  AltawrRunoptGoal dbMagnitude; // DB(|S(2,1)|) greater_than -20
  dbMagnitude.db = true;
  dbMagnitude.rowPort = 2;
  dbMagnitude.columnPort = 1;
  dbMagnitude.rule = AltawrRunoptRule::GreaterThan;
  dbMagnitude.target = -20.0;
  dbMagnitude.weight = 0.5;
  AltawrRunoptGoal vswr; // VSWR(2) less_than 1.5 weight 2.5
  vswr.kind = AltawrRunoptGoalKind::Vswr;
  vswr.rowPort = 2;
  vswr.rule = AltawrRunoptRule::LessThan;
  vswr.target = 1.5;
  vswr.weight = 2.5;
  AltawrRunoptGoal dbVswr; // DB(VSWR(1)) greater_than 1
  dbVswr.kind = AltawrRunoptGoalKind::Vswr;
  dbVswr.db = true;
  dbVswr.rule = AltawrRunoptRule::GreaterThan;
  dbVswr.target = 1.0;
  dbVswr.weight = 3.0;
  AltawrRunoptGoal angle; // Ang(S(1,2)) equal 0
  angle.kind = AltawrRunoptGoalKind::Angle;
  angle.rowPort = 1;
  angle.columnPort = 2;
  angle.weight = 4.0;
  AltawrRunoptGoal ranged; // W-G-2: window + minimax + ramp + normalized
  ranged.hasFrequencyRange = true;
  ranged.rangeStartHz = 50.0e6;
  ranged.rangeStopHz = 500.0e6;
  ranged.norm = -1;
  ranged.slopedTarget = true;
  ranged.targetStop = -3.0;
  ranged.normalizedDifference = true;
  state.goals = {linear, dbMagnitude, vswr, dbVswr, angle, ranged};
  state.algorithm = QStringLiteral("random");
  return state;
}

void checkSameGoal(const AltawrRunoptGoal& expected,
                   const AltawrRunoptGoal& actual,
                   const std::string& what)
{
  check(actual.kind == expected.kind && actual.db == expected.db &&
            actual.rowPort == expected.rowPort &&
            actual.columnPort == expected.columnPort &&
            actual.rule == expected.rule &&
            actual.target == expected.target &&
            actual.weight == expected.weight &&
            actual.slopedTarget == expected.slopedTarget &&
            actual.targetStop == expected.targetStop &&
            actual.normalizedDifference == expected.normalizedDifference &&
            actual.hasFrequencyRange == expected.hasFrequencyRange &&
            (!expected.hasFrequencyRange ||
                (actual.rangeStartHz == expected.rangeStartHz &&
                 actual.rangeStopHz == expected.rangeStopHz)) &&
            actual.norm == expected.norm,
        what);
}

// Round trip through the pure text layer: parse(serialize(x)) restores x
// field for field and serialize(parse(serialize(x))) reproduces the bytes
// exactly (byte stability of writer output).
void runOptSetupRoundTrip()
{
  const AltawrRunSettings state = richSetupState();
  std::string text;
  QString error;
  check(altawrSerializeOptSetup(state, &text, &error),
        "the rich setup state serializes: " + error.toStdString());
  check(text.find("\"schema\": \"altawr-goals\"") != std::string::npos,
        "the serialized setup carries the altawr-goals schema marker");
  check(text.find("\"format_version\": 1") != std::string::npos,
        "the serialized setup carries format_version 1");

  AltawrRunSettings parsed;
  check(altawrParseOptSetup(text, &parsed, &error),
        "the serialized setup parses back: " + error.toStdString());
  check(parsed.gridStartHz == state.gridStartHz &&
            parsed.gridStopHz == state.gridStopHz &&
            parsed.gridPoints == state.gridPoints,
        "the parse restores the grid");
  check(parsed.algorithm == state.algorithm,
        "the parse restores the algorithm");
  check(parsed.goals.size() == state.goals.size(),
        "the parse restores the goal count");
  for(int index = 0; index < state.goals.size(); ++index) {
    checkSameGoal(state.goals.at(index), parsed.goals.at(index),
                  "the parse restores goal row " + std::to_string(index + 1));
  }

  std::string reparsed;
  check(altawrSerializeOptSetup(parsed, &reparsed, &error),
        "the parsed state re-serializes");
  check(reparsed == text,
        "the setup round trip is byte-stable (serialize/parse/serialize)");

  // File layer: store -> has -> load -> equal; atomic publish leaves no
  // temporary behind.
  const QTemporaryDir directory;
  check(directory.isValid(), "setup round trip: the temp directory is valid");
  const QString workPath = directory.filePath(QStringLiteral("proj.sch"));
  check(altawrStoreOptSetup(workPath, state, &error),
        "the setup stores next to the schematic: " + error.toStdString());
  check(altawrHasOptSetup(workPath), "the stored setup file exists");
  check(altawrOptSetupPath(workPath) ==
            workPath + QStringLiteral(".altawr.optsetup.json"),
        "the setup path is <schematic>.altawr.optsetup.json");
  QFile stored(altawrOptSetupPath(workPath));
  check(stored.open(QIODevice::ReadOnly), "the stored file opens");
  const QByteArray bytes = stored.readAll();
  check(bytes == QByteArray(text.c_str(), static_cast<int>(text.size())),
        "the stored file bytes equal the serialized text exactly");
  AltawrRunSettings loaded;
  check(altawrLoadOptSetup(workPath, &loaded, &error),
        "the stored setup loads: " + error.toStdString());
  check(loaded.gridPoints == state.gridPoints &&
            loaded.goals.size() == state.goals.size() &&
            loaded.algorithm == state.algorithm,
        "the file round trip restores the state");
  const QStringList tmpLeftovers = QDir(directory.path()).entryList(
      QStringList{QStringLiteral("*.tmp")}, QDir::Files | QDir::Hidden);
  check(tmpLeftovers.isEmpty(),
        "no temporary files remain after the atomic store");
}

// Every certified measurement kind parses through the setup file with the
// same spelling rules the orchestration uses; the unwrapped angle
// normalizes onto the dialog's angle family exactly like a continued
// checkpoint run, and the normalization is byte-stable.
void runOptSetupSixMeasurementKinds()
{
  AltawrRunSettings state;
  state.gridStartHz = 100.0e6;
  state.gridStopHz = 1000.0e6;
  state.gridPoints = 91;
  state.algorithm = QStringLiteral("grid");
  AltawrRunoptGoal linear; // 1: |S(2,3)|
  linear.rowPort = 2;
  linear.columnPort = 3;
  AltawrRunoptGoal dbMagnitude; // 2: DB(|S(2,1)|)
  dbMagnitude.db = true;
  dbMagnitude.rowPort = 2;
  dbMagnitude.columnPort = 1;
  dbMagnitude.rule = AltawrRunoptRule::GreaterThan;
  dbMagnitude.target = -30.0;
  AltawrRunoptGoal vswr; // 3: VSWR(2)
  vswr.kind = AltawrRunoptGoalKind::Vswr;
  vswr.rowPort = 2;
  vswr.rule = AltawrRunoptRule::LessThan;
  vswr.target = 2.0;
  AltawrRunoptGoal dbVswr; // 4: DB(VSWR(1))
  dbVswr.kind = AltawrRunoptGoalKind::Vswr;
  dbVswr.db = true;
  dbVswr.rule = AltawrRunoptRule::GreaterThan;
  dbVswr.target = -1.0;
  AltawrRunoptGoal angle; // 5: Ang(S(1,2))
  angle.kind = AltawrRunoptGoalKind::Angle;
  angle.rowPort = 1;
  angle.columnPort = 2;
  angle.target = 0.5;
  AltawrRunoptGoal unwrapped; // 6: AngU(S(1,2)) — not dialog-producible
  unwrapped.kind = AltawrRunoptGoalKind::Angle;
  unwrapped.rowPort = 1;
  unwrapped.columnPort = 2;
  unwrapped.target = 0.25;
  state.goals = {linear, dbMagnitude, vswr, dbVswr, angle, unwrapped};

  std::string text;
  QString error;
  check(altawrSerializeOptSetup(state, &text, &error),
        "the six-kind state serializes (AngU serializes as Ang)");
  // Patch the last angle spelling onto the unwrapped form: the exact
  // bytes the certified parser accepts beyond the writer's own output.
  const std::string needle = "Ang(S(1,2))";
  const std::size_t at = text.rfind(needle);
  check(at != std::string::npos, "the sixth goal serializes as Ang(S(1,2))");
  const std::string patched = text.substr(0, at) + "AngU(S(1,2))" +
                              text.substr(at + needle.size());

  AltawrRunSettings parsed;
  check(altawrParseOptSetup(patched, &parsed, &error),
        "all six certified measurement spellings parse: " + error.toStdString());
  if(parsed.goals.size() != 6) {
    check(parsed.goals.size() == 6, "the six-kind parse carries six goals");
    return;
  }
  check(parsed.goals.at(0).kind == AltawrRunoptGoalKind::SMagnitude &&
            !parsed.goals.at(0).db && parsed.goals.at(0).rowPort == 2 &&
            parsed.goals.at(0).columnPort == 3,
        "|S(i,j)| parses as the linear magnitude family");
  check(parsed.goals.at(1).kind == AltawrRunoptGoalKind::SMagnitude &&
            parsed.goals.at(1).db && parsed.goals.at(1).rowPort == 2 &&
            parsed.goals.at(1).columnPort == 1,
        "DB(|S(i,j)|) parses as the dB magnitude family");
  check(parsed.goals.at(2).kind == AltawrRunoptGoalKind::Vswr &&
            !parsed.goals.at(2).db && parsed.goals.at(2).rowPort == 2 &&
            parsed.goals.at(2).columnPort == 1,
        "VSWR(i) parses as the VSWR family (the dead column port is 1)");
  check(parsed.goals.at(3).kind == AltawrRunoptGoalKind::Vswr &&
            parsed.goals.at(3).db && parsed.goals.at(3).rowPort == 1,
        "DB(VSWR(i)) parses as the dB VSWR family");
  check(parsed.goals.at(4).kind == AltawrRunoptGoalKind::Angle &&
            parsed.goals.at(4).rowPort == 1 &&
            parsed.goals.at(4).columnPort == 2,
        "Ang(S(i,j)) parses as the angle family");
  check(parsed.goals.at(5).kind == AltawrRunoptGoalKind::Angle &&
            parsed.goals.at(5).rowPort == 1 &&
            parsed.goals.at(5).columnPort == 2,
        "AngU(S(i,j)) parses through the certified spelling and normalizes "
        "onto the angle family");
  check(parsed.goals.at(5).target == 0.25,
        "the AngU goal keeps its target");

  // The normalization is byte-stable: re-serializing the parsed state
  // reproduces the writer's canonical text (with the plain Ang spelling).
  std::string reserialized;
  check(altawrSerializeOptSetup(parsed, &reserialized, &error),
        "the parsed six-kind state re-serializes");
  check(reserialized == text,
        "the AngU normalization round-trips onto the canonical bytes");
}

// Strict parse: unknown schema/version, degenerate grids, unknown
// algorithm, empty goals, uncertified spellings, disagreeing stored fields,
// malformed JSON — each rejected with a named error.
void runOptSetupFailFasts()
{
  AltawrRunSettings parsed;
  QString error;

  const auto parseFails = [&](const std::string& doc,
                              const std::string& needle,
                              const std::string& what) {
    error.clear();
    const bool accepted = altawrParseOptSetup(doc, &parsed, &error);
    ++checks;
    if(accepted) {
      ++failures;
      std::fprintf(stderr, "FAIL: %s — the document was accepted\n",
                   what.c_str());
      return;
    }
    ++checks;
    if(!error.contains(QLatin1String(needle.c_str()))) {
      ++failures;
      std::fprintf(stderr,
                   "FAIL: %s — error \"%s\" does not mention \"%s\"\n",
                   what.c_str(), error.toStdString().c_str(),
                   needle.c_str());
    }
  };

  const std::string head =
      "{\"schema\": \"altawr-goals\", \"format_version\": 1, "
      "\"grid\": {\"start_hz\": 100000000, \"stop_hz\": 1000000000, "
      "\"points\": 91}, \"algorithm\": \"grid\", \"goals\": [";

  parseFails(
      "{\"schema\": \"other\", \"format_version\": 1, \"grid\": "
      "{\"start_hz\": 1, \"stop_hz\": 2, \"points\": 3}, \"algorithm\": "
      "\"grid\", \"goals\": [{\"measurement\": \"|S(1,1)|\", \"rule\": "
      "\"equal\", \"target\": 0, \"weight\": 1, \"row_port\": 1, "
      "\"column_port\": 1, \"db\": false}]}",
      "is not 'altawr-goals'", "an unknown schema is rejected by name");
  parseFails(
      "{\"schema\": \"altawr-goals\", \"format_version\": 2, \"grid\": "
      "{\"start_hz\": 1, \"stop_hz\": 2, \"points\": 3}, \"algorithm\": "
      "\"grid\", \"goals\": [{\"measurement\": \"|S(1,1)|\", \"rule\": "
      "\"equal\", \"target\": 0, \"weight\": 1, \"row_port\": 1, "
      "\"column_port\": 1, \"db\": false}]}",
      "format_version 2 is not supported",
      "an unknown format version is rejected by name");
  parseFails(
      "{\"schema\": \"altawr-goals\", \"format_version\": 1, \"grid\": "
      "{\"start_hz\": 2, \"stop_hz\": 1, \"points\": 3}, \"algorithm\": "
      "\"grid\", \"goals\": [{\"measurement\": \"|S(1,1)|\", \"rule\": "
      "\"equal\", \"target\": 0, \"weight\": 1, \"row_port\": 1, "
      "\"column_port\": 1, \"db\": false}]}",
      "degenerate", "a stop-below-start grid is rejected");
  parseFails(
      "{\"schema\": \"altawr-goals\", \"format_version\": 1, \"grid\": "
      "{\"start_hz\": -1, \"stop_hz\": 2, \"points\": 3}, \"algorithm\": "
      "\"grid\", \"goals\": [{\"measurement\": \"|S(1,1)|\", \"rule\": "
      "\"equal\", \"target\": 0, \"weight\": 1, \"row_port\": 1, "
      "\"column_port\": 1, \"db\": false}]}",
      "degenerate", "a negative start is rejected");
  parseFails(
      "{\"schema\": \"altawr-goals\", \"format_version\": 1, \"grid\": "
      "{\"start_hz\": 1, \"stop_hz\": 2, \"points\": 1}, \"algorithm\": "
      "\"grid\", \"goals\": [{\"measurement\": \"|S(1,1)|\", \"rule\": "
      "\"equal\", \"target\": 0, \"weight\": 1, \"row_port\": 1, "
      "\"column_port\": 1, \"db\": false}]}",
      "two points", "a one-point grid is rejected");
  parseFails(
      "{\"schema\": \"altawr-goals\", \"format_version\": 1, \"grid\": "
      "{\"start_hz\": 1, \"stop_hz\": 2, \"points\": 3}, \"algorithm\": "
      "\"bogo\", \"goals\": [{\"measurement\": \"|S(1,1)|\", \"rule\": "
      "\"equal\", \"target\": 0, \"weight\": 1, \"row_port\": 1, "
      "\"column_port\": 1, \"db\": false}]}",
      "algorithm 'bogo'", "an unknown algorithm is rejected by name");
  parseFails(
      "{\"schema\": \"altawr-goals\", \"format_version\": 1, \"grid\": "
      "{\"start_hz\": 1, \"stop_hz\": 2, \"points\": 3}, \"algorithm\": "
      "\"grid\", \"goals\": []}",
      "no goals", "an empty goal list is rejected");
  parseFails(
      "{\"schema\": \"altawr-goals\", \"format_version\": 1, \"grid\": "
      "{\"start_hz\": 1, \"stop_hz\": 2, \"points\": 3}, \"algorithm\": "
      "\"grid\"}",
      "missing the 'goals' member", "a missing goals member is rejected");
  parseFails(
      "{\"schema\": \"altawr-goals\", \"format_version\": 1, \"grid\": "
      "{\"start_hz\": 1, \"stop_hz\": 2, \"points\": 3}, \"algorithm\": "
      "\"grid\", \"goals\": [{\"rule\": \"equal\", \"target\": 0, "
      "\"weight\": 1, \"row_port\": 1, \"column_port\": 1, \"db\": false}]}",
      "missing the 'measurement' member",
      "a goal without a measurement is rejected");
  parseFails(
      "{\"schema\": \"altawr-goals\", \"format_version\": 1, \"grid\": "
      "{\"start_hz\": 1, \"stop_hz\": 2, \"points\": 3}, \"algorithm\": "
      "\"grid\", \"goals\": [{\"measurement\": \"MAG(1,1)\", \"rule\": "
      "\"equal\", \"target\": 0, \"weight\": 1, \"row_port\": 1, "
      "\"column_port\": 1, \"db\": false}]}",
      "unsupported goal measurement spelling",
      "an uncertified measurement spelling is rejected");
  parseFails(
      "{\"schema\": \"altawr-goals\", \"format_version\": 1, \"grid\": "
      "{\"start_hz\": 1, \"stop_hz\": 2, \"points\": 3}, \"algorithm\": "
      "\"grid\", \"goals\": [{\"measurement\": \"|S(1,1)|\", \"rule\": "
      "\"at_most\", \"target\": 0, \"weight\": 1, \"row_port\": 1, "
      "\"column_port\": 1, \"db\": false}]}",
      "not one of equal/less_than/greater_than",
      "an unknown rule is rejected");
  parseFails(
      "{\"schema\": \"altawr-goals\", \"format_version\": 1, \"grid\": "
      "{\"start_hz\": 1, \"stop_hz\": 2, \"points\": 3}, \"algorithm\": "
      "\"grid\", \"goals\": [{\"measurement\": \"|S(2,1)|\", \"rule\": "
      "\"equal\", \"target\": 0, \"weight\": 1, \"row_port\": 9, "
      "\"column_port\": 1, \"db\": false}]}",
      "'row_port'", "a row port disagreeing with the spelling is rejected");
  parseFails(
      "{\"schema\": \"altawr-goals\", \"format_version\": 1, \"grid\": "
      "{\"start_hz\": 1, \"stop_hz\": 2, \"points\": 3}, \"algorithm\": "
      "\"grid\", \"goals\": [{\"measurement\": \"|S(2,1)|\", \"rule\": "
      "\"equal\", \"target\": 0, \"weight\": 1, \"row_port\": 2, "
      "\"column_port\": 9, \"db\": false}]}",
      "'column_port'",
      "a column port disagreeing with the spelling is rejected");
  parseFails(
      "{\"schema\": \"altawr-goals\", \"format_version\": 1, \"grid\": "
      "{\"start_hz\": 1, \"stop_hz\": 2, \"points\": 3}, \"algorithm\": "
      "\"grid\", \"goals\": [{\"measurement\": \"DB(|S(2,1)|)\", \"rule\": "
      "\"equal\", \"target\": 0, \"weight\": 1, \"row_port\": 2, "
      "\"column_port\": 1, \"db\": false}]}",
      "'db'", "a dB flag disagreeing with the spelling is rejected");
  parseFails(
      "{\"schema\": \"altawr-goals\", \"format_version\": 1, \"grid\": "
      "{\"start_hz\": 1, \"stop_hz\": 2, \"points\": 3}, \"algorithm\": "
      "\"grid\", \"goals\": [{\"measurement\": \"|S(1,1)|\", \"rule\": "
      "\"equal\", \"target\": 0, \"weight\": 0, \"row_port\": 1, "
      "\"column_port\": 1, \"db\": false}]}",
      "positive", "a zero weight is rejected with the row named");
  parseFails(head + "}]}", "malformed number",
             "a truncated document is rejected");
  parseFails(
      std::string(
          "{\"schema\": \"altawr-goals\", \"schema\": \"altawr-goals\", "
          "\"format_version\": 1, \"grid\": {\"start_hz\": 1, \"stop_hz\": "
          "2, \"points\": 3}, \"algorithm\": \"grid\", \"goals\": []}"),
      "duplicate object key", "a duplicate key is rejected");
  parseFails(
      std::string(
          "{\"schema\": \"altawr-goals\", \"format_version\": 1, \"grid\": "
          "{\"start_hz\": 1, \"stop_hz\": 2, \"points\": 3}, \"algorithm\": "
          "\"grid\", \"goals\": []} trailing"),
      "trailing content", "trailing content is rejected");
  parseFails(
      "{\"schema\": \"altawr-goals\", \"format_version\": 1, \"grid\": "
      "{\"start_hz\": 1.5.5, \"stop_hz\": 2, \"points\": 3}, \"algorithm\": "
      "\"grid\", \"goals\": []}",
      "offset", "a malformed number names its byte offset");
  parseFails(
      "{\"schema\": \"altawr-goals\", \"format_version\": 1, \"grid\": "
      "{\"start_hz\": 1, \"stop_hz\": 2, \"points\": 3}, \"algorithm\": "
      "\"grid\", \"goals\": [{\"measurement\": 3, \"rule\": \"equal\", "
      "\"target\": 0, \"weight\": 1, \"row_port\": 1, \"column_port\": 1, "
      "\"db\": false}]}",
      "goal 1", "a wrong-typed goal member names the goal");

  // The VSWR families tolerate a stored (dead) column port, exactly like
  // the checkpoint tolerates the dialog's disabled spinbox value.
  AltawrRunSettings parsed2;
  check(altawrParseOptSetup(
            "{\"schema\": \"altawr-goals\", \"format_version\": 1, "
            "\"grid\": {\"start_hz\": 1000000, \"stop_hz\": 2000000, "
            "\"points\": 11}, \"algorithm\": \"grid\", \"goals\": "
            "[{\"measurement\": \"VSWR(2)\", \"rule\": \"less_than\", "
            "\"target\": 2, \"weight\": 1, \"row_port\": 2, "
            "\"column_port\": 7, \"db\": false}]}",
            &parsed2, &error),
        "a dead VSWR column port is tolerated: " + error.toStdString());
  check(parsed2.goals.size() == 1 && parsed2.goals.at(0).columnPort == 1,
        "the dead VSWR column port normalizes to the spelling's 1");
}

// The file layer's named failures: a missing file, a corrupt file, atomic
// store failures that leave no partial files behind.
void runOptSetupFileFailFasts()
{
  const QTemporaryDir directory;
  check(directory.isValid(), "setup files: the temp directory is valid");
  const QString workPath = directory.filePath(QStringLiteral("proj.sch"));
  const AltawrRunSettings state = richSetupState();
  QString error;

  check(!altawrHasOptSetup(workPath), "no setup file exists yet");
  AltawrRunSettings loaded;
  check(!altawrLoadOptSetup(workPath, &loaded, &error),
        "a missing setup file fails the load");
  checkContains(error, "no AltAWR optimization setup file",
                "the missing error says so");

  // A corrupt file: the load fails with the parse error AND the path.
  const QString setupPath = altawrOptSetupPath(workPath);
  {
    QFile corrupt(setupPath);
    check(corrupt.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "the corrupt fixture opens");
    corrupt.write("{\"schema\": \"altawr-goals\", ");
    corrupt.close();
  }
  error.clear();
  check(!altawrLoadOptSetup(workPath, &loaded, &error),
        "a corrupt setup file fails the load");
  checkContains(error, ".altawr.optsetup.json",
                "the corrupt error names the setup file");
  checkContains(error, "altawr optsetup",
                "the corrupt error names the setup format");

  // Atomic store failure 1: the target directory does not exist.
  const QString missingDirPath =
      directory.filePath(QStringLiteral("no/such/dir/proj.sch"));
  error.clear();
  check(!altawrStoreOptSetup(missingDirPath, state, &error),
        "storing into a missing directory fails");
  checkContains(error, "directory does not exist",
                "the missing-directory error says so");
  check(!altawrHasOptSetup(missingDirPath),
        "no setup file appeared in the failed store");

  // Atomic store failure 2: the final path is occupied by a directory, so
  // the publish rename fails — the temporary is cleaned up and the failure
  // is named.
  const QString occupiedPath = directory.filePath(QStringLiteral("occupied.sch"));
  const QString occupiedSetup = altawrOptSetupPath(occupiedPath);
  check(QDir(directory.path()).mkpath(
            QFileInfo(occupiedSetup).fileName()),
        "the occupied-path fixture directory is created");
  error.clear();
  check(!altawrStoreOptSetup(occupiedPath, state, &error),
        "storing over a directory fails");
  checkContains(error, "cannot publish",
                "the occupied-path error names the publish failure");
  const QStringList leftovers = QDir(directory.path()).entryList(
      QStringList{QStringLiteral("*.tmp")}, QDir::Files | QDir::Hidden);
  check(leftovers.isEmpty(),
        "the failed publish leaves no temporary file behind");

  // An invalid state never produces a file (the validation precedes the
  // I/O).
  AltawrRunSettings invalid = state;
  invalid.goals.first().target = std::nan("");
  error.clear();
  check(!altawrStoreOptSetup(workPath, invalid, &error),
        "an invalid state fails the store");
  checkContains(error, "finite", "the invalid-state error names the target");
}

// Headless prefill precedence: project setup file > QSettings last-state >
// .SP/Opt defaults; the checkpoint never prefills; a corrupt setup file
// warns by name, is not overwritten silently, and an explicit Run replaces
// it; the full save -> reopen -> run chain reproduces the same plan.
void runOptSetupPrecedence(const QString& schPath)
{
  const QString schText = readText(schPath);
  AltawrRunoptPreflight preflight;
  QString error;
  check(altawrPreflightRunopt(schText, QFileInfo(schPath).fileName(),
                              &preflight, &error),
        "precedence: pre-flight succeeds");
  if(failures != 0) return;

  const QTemporaryDir directory;
  check(directory.isValid(), "precedence: the temp directory is valid");
  const QString workPath = directory.filePath(QFileInfo(schPath).fileName());
  check(QFile::copy(schPath, workPath), "precedence: the fixture copies");
  const QString setupPath = altawrOptSetupPath(workPath);

  // The last-used application state (distinctive grid, single goal),
  // STAMPED for this page (the grid-scope fix: the accepted Run stamps the
  // state with the page identity; the fallback applies same-page only).
  QSettings settings(directory.filePath(QStringLiteral("laststate.ini")),
                     QSettings::IniFormat);
  AltawrRunSettings lastState;
  lastState.gridStartHz = 100.0e6;
  lastState.gridStopHz = 1000.0e6;
  lastState.gridPoints = 91;
  lastState.goals = {defaultGoal()};
  lastState.algorithm = QStringLiteral("grid");
  altawrStampRunSettingsScope(lastState, workPath);
  altawrStoreRunSettings(settings, lastState);

  // 3) no project file, valid QSettings -> the last state prefills.
  {
    AltawrRunDialog dialog(preflight, workPath, &settings);
    check(dialog.setupLoadWarning().isEmpty(),
          "a clean open records no setup warning");
    AltawrRunoptRequest request;
    dialog.fillRequest(&request);
    check(request.gridStartHz == lastState.gridStartHz &&
              request.gridPoints == lastState.gridPoints,
          "with no project file the QSettings last state prefills");
    check(request.goals.size() == 1 &&
              request.goals.at(0).kind == AltawrRunoptGoalKind::SMagnitude,
          "the QSettings last state's single goal prefills");
    check(request.algorithm == QStringLiteral("grid"),
          "the QSettings last state's algorithm prefills");
  }

  // 2-scoped) the grid-scope fix (the LPF acceptance defect, its exact
  // shape: an element-mode page WITHOUT a project setup must not inherit
  // the previous session's grid): a valid stored state stamped for
  // ANOTHER page never prefills — the .SP/Opt defaults stay in place,
  // byte-identical to a clean-settings open.
  {
    AltawrRunSettings foreign = lastState;
    foreign.gridStartHz = 7.0e6;
    foreign.gridStopHz = 8.0e6;
    foreign.gridPoints = 17;
    altawrStampRunSettingsScope(foreign, schPath); // a DIFFERENT page
    altawrStoreRunSettings(settings, foreign);

    QSettings clean(directory.filePath(QStringLiteral("clean.ini")),
                    QSettings::IniFormat);
    AltawrRunDialog baseline(preflight, workPath, &clean);
    AltawrRunoptRequest defaults;
    baseline.fillRequest(&defaults);

    AltawrRunDialog dialog(preflight, workPath, &settings);
    AltawrRunoptRequest request;
    dialog.fillRequest(&request);
    check(request.gridStartHz == defaults.gridStartHz &&
              request.gridStopHz == defaults.gridStopHz &&
              request.gridPoints == defaults.gridPoints,
          "a foreign-page stored state never prefills its grid (the "
          "grid-scope fix: the .SP/Opt defaults stay)");
    check(request.goals.size() == defaults.goals.size(),
          "a foreign-page stored state brings no foreign goal rows");
    check(request.algorithm == defaults.algorithm &&
              request.maxEvals == defaults.maxEvals,
          "a foreign-page stored state applies no engine scope either");
  }
  // The same-page stamp is back: the later cases (setup wins, corrupt
  // fallback) rely on the stored last state prefilling.
  altawrStoreRunSettings(settings, lastState);

  // The project setup (distinctive grid, two goals, distinctive algorithm).
  AltawrRunSettings projectSetup;
  projectSetup.gridStartHz = 20.0e6;
  projectSetup.gridStopHz = 40.0e6;
  projectSetup.gridPoints = 41;
  AltawrRunoptGoal vswrGoal;
  vswrGoal.kind = AltawrRunoptGoalKind::Vswr;
  vswrGoal.rule = AltawrRunoptRule::LessThan;
  vswrGoal.target = 1.5;
  vswrGoal.weight = 2.0;
  projectSetup.goals = {defaultGoal(), vswrGoal};
  projectSetup.algorithm = QStringLiteral("random");
  check(altawrStoreOptSetup(workPath, projectSetup, &error),
        "precedence: the project setup stores: " + error.toStdString());

  // 1) project file + QSettings -> the project file wins.
  {
    AltawrRunDialog dialog(preflight, workPath, &settings);
    check(dialog.setupLoadWarning().isEmpty(),
          "a project-file open records no warning");
    AltawrRunoptRequest request;
    dialog.fillRequest(&request);
    check(request.gridStartHz == 20.0e6 && request.gridStopHz == 40.0e6 &&
              request.gridPoints == 41,
          "the project setup file outranks the QSettings last state");
    check(request.goals.size() == 2 &&
              request.goals.at(1).kind == AltawrRunoptGoalKind::Vswr,
          "the project setup's goal rows prefill");
    check(request.algorithm == QStringLiteral("random"),
          "the project setup's algorithm prefills");
  }

  // 1, still: with BOTH a setup file and a stop checkpoint present, the
  // dialog prefills from the setup file (the checkpoint is run-state resume
  // for the Continue action and never prefills).
  {
    altawr::tools::OptCheckpoint checkpoint;
    checkpoint.algorithm = "grid";
    checkpoint.fstart_hz = 100.0e6;
    checkpoint.fstop_hz = 1000.0e6;
    checkpoint.points = 91;
    altawr::tools::OptCheckpointGoal checkpointGoal;
    checkpointGoal.measurement = "|S(1,1)|";
    checkpointGoal.rule = "equal";
    checkpointGoal.range_start_hz = 100.0e6;
    checkpointGoal.range_stop_hz = 1000.0e6;
    checkpoint.goals.push_back(checkpointGoal);
    altawr::tools::OptCheckpointVariable variable;
    variable.element = "L1";
    variable.parameter = "L";
    variable.minimum = 8e-9;
    variable.maximum = 30e-9;
    variable.minimum_display = "8 nH";
    variable.maximum_display = "30 nH";
    checkpoint.variables.push_back(variable);
    checkpoint.best_values.push_back(8e-9);
    checkpoint.best_cost = 1.0;
    checkpoint.evaluations_consumed = 3;
    checkpoint.engine = "AwrClosedFormEngine";
    checkpoint.provenance_engine = "AwrClosedFormEngine";
    checkpoint.run_id = "qucs-s-runopt";
    try {
      altawr::tools::storeOptCheckpoint(
          std::filesystem::path(
              altawrCheckpointPath(workPath).toStdString()),
          checkpoint);
    } catch(const std::exception& e) {
      check(false, std::string("the coexistence checkpoint stores: ") +
                       e.what());
    }
    check(altawrHasValidCheckpoint(workPath),
          "the coexistence checkpoint is valid");

    AltawrRunDialog dialog(preflight, workPath, &settings);
    check(dialog.setupLoadWarning().isEmpty(),
          "the coexistence open records no warning");
    AltawrRunoptRequest request;
    dialog.fillRequest(&request);
    check(request.gridStartHz == 20.0e6 && request.gridPoints == 41,
          "with a checkpoint present the setup file still prefills");
    QFile::remove(altawrCheckpointPath(workPath));
  }

  // The corrupt-file path: named warning, fallback prefill, the file is
  // NOT overwritten by opening — only an explicit Run replaces it.
  {
    const QByteArray corruptBytes("{ broken");
    QFile file(setupPath);
    check(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "the corrupt setup opens for writing");
    file.write(corruptBytes);
    file.close();

    AltawrRunDialog dialog(preflight, workPath, &settings);
    check(!dialog.setupLoadWarning().isEmpty(),
          "a corrupt project setup records a warning");
    checkContains(dialog.setupLoadWarning(), "optsetup",
                  "the warning names the setup file");
    checkContains(dialog.setupLoadWarning(), "expected an object key string",
                  "the warning carries the named parse error");
    AltawrRunoptRequest request;
    dialog.fillRequest(&request);
    check(request.gridStartHz == lastState.gridStartHz &&
              request.gridPoints == lastState.gridPoints,
          "the corrupt fallback prefills the QSettings last state");
    QFile reopened(setupPath);
    check(reopened.open(QIODevice::ReadOnly) &&
              reopened.readAll() == corruptBytes,
          "opening a corrupt setup does not overwrite it");
    // The read handle is released before the explicit Run: on Windows a
    // handle kept open on the target (without FILE_SHARE_DELETE) makes the
    // replacing rename of the atomic publish fail with access denied - the
    // test's own handle blocked the store it was about to verify.
    reopened.close();

    // Explicit Run/Accept: the dialog's accepted state replaces the corrupt
    // file (named store failures are non-fatal; this store succeeds).
    auto* buttons = dialog.findChild<QDialogButtonBox*>();
    check(buttons != nullptr, "the dialog has the button box");
    if(buttons) {
      buttons->button(QDialogButtonBox::Ok)->click();
      AltawrRunSettings afterAccept;
      check(altawrLoadOptSetup(workPath, &afterAccept, &error),
            "the explicit run replaces the corrupt file: " +
                error.toStdString());
      check(afterAccept.gridStartHz == lastState.gridStartHz &&
                afterAccept.gridPoints == lastState.gridPoints &&
                afterAccept.algorithm == QStringLiteral("grid"),
            "the accepted state is what the replaced file carries");
    }
  }

  // The full chain: save setup -> reopen schematic -> the dialog prefills
  // from the project file -> the run plans exactly like a direct run of the
  // saved state (Grid is deterministic).
  {
    QFile::remove(setupPath);
    AltawrRunSettings saved;
    saved.gridStartHz = preflight.gridStartHz;
    saved.gridStopHz = preflight.gridStopHz;
    saved.gridPoints = preflight.gridPoints;
    saved.goals = {defaultGoal()};
    saved.algorithm = QStringLiteral("grid");

    AltawrRunDialog firstDialog(preflight, workPath, &settings);
    firstDialog.applySettings(saved);
    auto* buttons = firstDialog.findChild<QDialogButtonBox*>();
    check(buttons != nullptr, "the chain: the dialog has the button box");
    if(!buttons) return;
    buttons->button(QDialogButtonBox::Ok)->click();
    AltawrRunSettings stored;
    check(altawrLoadOptSetup(workPath, &stored, &error),
          "the chain: the run saved the project setup: " +
              error.toStdString());
    check(stored.gridPoints == saved.gridPoints &&
              stored.goals.size() == 1 &&
              stored.algorithm == QStringLiteral("grid"),
          "the chain: the saved setup equals the accepted state");

    // Reopen: the dialog prefills from the project file.
    AltawrRunDialog secondDialog(preflight, workPath, &settings);
    check(secondDialog.setupLoadWarning().isEmpty(),
          "the chain: the reopen records no warning");
    AltawrRunoptRequest viaDialog;
    secondDialog.fillRequest(&viaDialog);
    check(viaDialog.gridStartHz == saved.gridStartHz &&
              viaDialog.gridStopHz == saved.gridStopHz &&
              viaDialog.gridPoints == saved.gridPoints &&
              viaDialog.algorithm == saved.algorithm &&
              viaDialog.goals.size() == saved.goals.size(),
          "the chain: the reopened dialog prefills the saved setup");
    checkSameGoal(saved.goals.at(0), viaDialog.goals.at(0),
                  "the chain: the reopened goal row equals the saved row");

    // The run through the reopened dialog vs the direct run of the saved
    // state: the same plan, exactly.
    viaDialog.schematicPath = workPath;
    viaDialog.schematicText = schText;
    AltawrRunoptRequest direct;
    direct.schematicPath = workPath;
    direct.schematicText = schText;
    direct.gridStartHz = saved.gridStartHz;
    direct.gridStopHz = saved.gridStopHz;
    direct.gridPoints = saved.gridPoints;
    direct.goals = saved.goals;
    direct.algorithm = saved.algorithm;

    AltawrRunoptReport dialogReport;
    check(altawrRunOptimization(viaDialog, &dialogReport, &error),
          "the chain: the dialog-driven run succeeds: " +
              error.toStdString());
    AltawrRunoptReport directReport;
    check(altawrRunOptimization(direct, &directReport, &error),
          "the chain: the direct run succeeds");
    check(dialogReport.changes.size() == directReport.changes.size(),
          "the chain: both runs plan the same number of changes");
    check(dialogReport.changes.size() <= 2,
          "the chain: at most the marked parameters change");
    for(int index = 0;
        index < dialogReport.changes.size() &&
        index < directReport.changes.size();
        ++index) {
      const AltawrRunoptChange& via = dialogReport.changes.at(index);
      const AltawrRunoptChange& directChange = directReport.changes.at(index);
      check(via.componentName == directChange.componentName &&
                via.propertyName == directChange.propertyName &&
                via.oldValue == directChange.oldValue &&
                via.newValue == directChange.newValue &&
                via.siValue == directChange.siValue,
            "the chain: change " + std::to_string(index + 1) +
                " is identical in both runs");
    }
    check(dialogReport.bestCost == directReport.bestCost,
          "the chain: both runs reach the same best cost");
    check(dialogReport.bestCost <= dialogReport.initialCost,
          "the chain: the dialog-driven run does not regress the cost");
  }
}

} // namespace


// --- run-monitor extension --------------------------------------------------
//
// The live monitoring configuration surface and its pure logic: the
// parallel-execution request fields map onto the e2e core (the validation
// fail-fasts mirror the core's named rules), the throttled accumulator
// publishes exactly at the configured evaluation multiples plus one
// completion flush, the free/costly plot modes differ only in what the
// snapshot carries, monitoring OFF keeps the whole layer out of the run,
// and the live window receives the marshalled snapshots (offscreen queued
// delivery) and remains the results view on completion.

void runParallelConfigValidation()
{
  AltawrRunoptRequest request;
  request.algorithm = QStringLiteral("multistart");
  request.workers = 2;
  request.freqThreads = 2;
  QString error;
  check(altawrValidateParallelConfig(request, &error),
        "parallel: the 2x2 explicit product validates: " +
            error.toStdString());

  // The P_total budget rule: freq_threads above the worker budget fails
  // fast naming both numbers.
  request.freqThreads = 4;
  check(!altawrValidateParallelConfig(request, &error),
        "parallel: freq_threads=4 inside worker budget 2 is rejected");
  checkContains(error, "must not exceed the worker count",
                "parallel: the P_total error names the rule");

  // The W-P surface: grid is an executor entry (ordered-commit candidates),
  // so the P_total rule binds it exactly like multistart; the workers > 1
  // count on a SERIAL algorithm is rejected outright naming the
  // parallelizable set; workers = 1 keeps freq_threads unrestricted.
  request.algorithm = QStringLiteral("grid");
  check(!altawrValidateParallelConfig(request, &error),
        "parallel: grid workers=2 with freq_threads=4 hits the P_total rule");
  checkContains(error, "must not exceed the worker count",
                "parallel: the grid P_total error names the rule");
  request.algorithm = QStringLiteral("random");
  check(!altawrValidateParallelConfig(request, &error),
        "parallel: workers=2 on the serial random search is rejected");
  checkContains(error, "has no effect on the serial algorithm 'random'",
                "parallel: the serial guard names the algorithm");
  request.workers = 1;
  request.freqThreads = 8;
  check(altawrValidateParallelConfig(request, &error),
        "parallel: workers=1 keeps freq_threads unrestricted: " +
            error.toStdString());

  // The multistart parameters.
  request.algorithm = QStringLiteral("multistart");
  request.workers = 1;
  request.freqThreads = 1;
  request.multistartK = 0;
  check(!altawrValidateParallelConfig(request, &error),
        "parallel: multistart k=0 is rejected");
  checkContains(error, "start count must be at least one",
                "parallel: the multistart k error names the field");
  request.multistartK = 4;
  request.multistartLocalAlgorithm = QStringLiteral("BOGUS");
  check(!altawrValidateParallelConfig(request, &error),
        "parallel: an unknown multistart local algorithm is rejected");
  checkContains(error, "LN_SBPLX, LN_NELDERMEAD, or LD_SLSQP",
                "parallel: the local-algorithm error names the certified set");
  request.multistartLocalAlgorithm = QStringLiteral("LN_SBPLX");

  // The archipelago parameters.
  request.algorithm = QStringLiteral("archipelago");
  request.archIslands = 1;
  check(!altawrValidateParallelConfig(request, &error),
        "parallel: archipelago islands=1 is rejected");
  checkContains(error, "at least two",
                "parallel: the islands error names the minimum");
  request.archIslands = 3;
  request.archGensPerBarrier = 0;
  check(!altawrValidateParallelConfig(request, &error),
        "parallel: archipelago generations=0 is rejected");
  request.archGensPerBarrier = 2;
  request.archLocalAlgorithm = QStringLiteral("bogus");
  check(!altawrValidateParallelConfig(request, &error),
        "parallel: an unknown archipelago local algorithm is rejected");
  checkContains(error, "de or pso_gen",
                "parallel: the archipelago kernel error names the set");
  request.archLocalAlgorithm = QStringLiteral("de");
  request.archPopSizes = {12, 12};
  check(!altawrValidateParallelConfig(request, &error),
        "parallel: a partial population list is rejected");
  checkContains(error, "exactly one size per island",
                "parallel: the population list error names the shape");
  request.archPopSizes = {4, 4, 4};
  check(!altawrValidateParallelConfig(request, &error),
        "parallel: de islands below the five-member minimum are rejected");
  checkContains(error, "at least five members",
                "parallel: the kernel minimum is named");
  request.archPopSizes = {12, 12, 12};
  check(altawrValidateParallelConfig(request, &error),
        "parallel: a full-size population list validates: " +
            error.toStdString());
  request.archPopSizes.clear();

  // The pagmo seed range.
  request.algorithm = QStringLiteral("pagmo_sga");
  request.pagmoSeed = quint64(1) << 32;
  check(!altawrValidateParallelConfig(request, &error),
        "parallel: an out-of-range pagmo seed is rejected");
  checkContains(error, "32-bit pagmo seed range",
                "parallel: the pagmo seed error names the range");
  request.pagmoSeed = 42;
  check(altawrValidateParallelConfig(request, &error),
        "parallel: an in-range pagmo seed validates: " + error.toStdString());

  // The monitoring setup: disabled monitoring has no constraints; enabled
  // monitoring requires a positive update frequency.
  request.monitor = AltawrMonitorSetup();
  check(altawrValidateParallelConfig(request, &error),
        "parallel: disabled monitoring validates: " + error.toStdString());
  request.monitor.enabled = true;
  request.monitor.everyEvaluations = 0;
  check(!altawrValidateParallelConfig(request, &error),
        "parallel: enabled monitoring with K=0 is rejected");
  checkContains(error, "update frequency must be at least one",
                "parallel: the monitoring error names the frequency");
}

void runMonitorAccumulatorThrottle()
{
  // Throttle exactness: K = 3 publishes exactly at the committed counts
  // 3, 6, 9 and once more at the documented completion flush.
  AltawrMonitorSetup setup;
  setup.enabled = true;
  setup.everyEvaluations = 3;
  setup.plotBestCost = true;
  setup.plotScatter = true;
  AltawrMonitorAccumulator accumulator(setup);

  AltawrRunoptSCurves bestSCurves;
  AltawrRunoptSCurves liveSCurves;
  makeSyntheticCurves(&bestSCurves, &liveSCurves);

  int published = 0;
  quint64 lastPublishedCount = 0;
  bool bestCarried = false;
  for(quint64 index = 1; index <= 10; ++index) {
    // A deterministic landscape: every third commit improves.
    const bool improved = (index % 3 == 0);
    const std::optional<double> cost =
        (index % 2 == 0) ? std::optional<double>(0.5 * double(index))
                         : std::nullopt; // odd commits fail
    AltawrRunoptSCurves evaluationSCurves;
    const bool carriesSCurves = (index % 2 == 1);
    if(carriesSCurves) {
      evaluationSCurves = bestSCurves;
    }
    const auto snapshot = accumulator.feed(
        index, cost.has_value(), cost, improved,
        improved ? 0.1 * double(index) : 0.3,
        setup.plotSCurves && carriesSCurves ? &evaluationSCurves : nullptr);
    if(snapshot.has_value()) {
      ++published;
      lastPublishedCount = snapshot->evaluations;
      check(snapshot->evaluations == index,
            "monitor: the publish snapshot names the committed count");
      bestCarried = bestCarried || snapshot->hasBest;
    }
  }
  check(published == 3, "monitor: K=3 publishes exactly at 3/6/9 (got " +
                            std::to_string(published) + ")");
  check(lastPublishedCount == 9,
        "monitor: the last throttled publish sits at count 9");
  check(bestCarried, "monitor: the improvement chain reaches the snapshots");

  // The completion flush: always published once, flagged, and carrying the
  // final state.
  const AltawrMonitorSnapshot flush = accumulator.flush();
  check(flush.finalFlush, "monitor: the flush snapshot is flagged");
  check(flush.evaluations == 10,
        "monitor: the flush carries the final committed count");
  check(flush.scatterCurve.size() == 5,
        "monitor: the scatter collects exactly the successful commits");
  check(flush.bestCostCurve.size() == 3,
        "monitor: the best curve collects exactly the improving commits");
  check(flush.bestCostCurve.back().x == 9.0 &&
            flush.bestCostCurve.back().y == 0.9,
        "monitor: the best curve ends at the last improvement");

  // K = 1 publishes at every commit.
  setup.everyEvaluations = 1;
  AltawrMonitorAccumulator every(setup);
  int everyPublished = 0;
  for(quint64 index = 1; index <= 5; ++index) {
    if(every.feed(index, true, 1.0, false, 2.0, nullptr).has_value()) {
      ++everyPublished;
    }
  }
  check(everyPublished == 5, "monitor: K=1 publishes at every commit");

  // The S mode: only a plotSCurves setup retains the best commit's curves.
  setup.everyEvaluations = 1;
  setup.plotSCurves = true;
  AltawrMonitorAccumulator sMode(setup);
  auto first = sMode.feed(1, true, 1.0, true, 1.0, &bestSCurves);
  check(first.has_value() && first->hasSCurves,
        "monitor: the S mode carries the best commit's curves");
  auto second = sMode.feed(2, true, 1.0, false, 1.0, nullptr);
  check(second.has_value() && second->hasSCurves,
        "monitor: the S curves of the best commit are retained across "
        "non-improving commits");
  AltawrMonitorSetup noS = setup;
  noS.plotSCurves = false;
  AltawrMonitorAccumulator plainMode(noS);
  auto plain = plainMode.feed(1, true, 1.0, true, 1.0, &bestSCurves);
  check(plain.has_value() && !plain->hasSCurves,
        "monitor: the S-free mode never carries curves (no marshalling "
        "cost)");
}

void runMonitorDatasetWriter()
{
  AltawrMonitorSnapshot snapshot;
  snapshot.evaluations = 4;
  snapshot.hasBest = true;
  snapshot.bestCost = 0.2;
  snapshot.bestCostCurve = {{1.0, 0.5}, {3.0, 0.2}};
  snapshot.scatterCurve = {{1.0, 0.5}, {2.0, 0.4}, {3.0, 0.2}, {4.0, 0.3}};

  QString text;
  QString error;
  check(altawrMonitorCostDatasetText(snapshot, &text, &error),
        "monitor dataset: the cost dataset builds: " + error.toStdString());
  checkContains(text, "<indep evaluation 4>",
                "monitor dataset: the independent variable spans the "
                "committed evaluations");
  checkContains(text, "<dep cost.best evaluation>",
                "monitor dataset: the best-cost curve is a dep block");
  checkContains(text, "<dep cost.eval evaluation>",
                "monitor dataset: the scatter is a dep block");

  // Byte stability: identical input, identical bytes.
  QString text2;
  check(altawrMonitorCostDatasetText(snapshot, &text2, &error),
        "monitor dataset: the second build succeeds");
  check(text == text2, "monitor dataset: identical input builds identical "
                       "bytes");

  // Named fail-fasts.
  AltawrMonitorSnapshot empty;
  check(!altawrMonitorCostDatasetText(empty, &text, &error),
        "monitor dataset: a snapshot without commits is rejected");
  checkContains(error, "no successful evaluation yet",
                "monitor dataset: the empty error names the state");
  AltawrMonitorSnapshot unordered = snapshot;
  unordered.scatterCurve[1].x = 3.0; // breaks the ascending index order
  check(!altawrMonitorCostDatasetText(unordered, &text, &error),
        "monitor dataset: a non-ascending index list is rejected");
  checkContains(error, "not strictly ascending",
                "monitor dataset: the order error names the rule");

  // The live S dataset: the four variables carry the .live suffix.
  AltawrRunoptSCurves curves;
  AltawrRunoptSCurves ignored;
  makeSyntheticCurves(&curves, &ignored);
  check(altawrMonitorSDatasetText(curves, &text, &error),
        "monitor dataset: the S dataset builds: " + error.toStdString());
  checkContains(text, "S[1,1].live", "monitor dataset: the S variables are "
                                     "spelled live");
  AltawrRunoptSCurves emptyCurves;
  check(!altawrMonitorSDatasetText(emptyCurves, &text, &error),
        "monitor dataset: empty S curves are rejected");
}

void runMonitorOffIsZeroOverhead(const QString& runoptPath)
{
  // Monitoring OFF: the run request carries no enabled monitor setup and
  // the sink never fires — the run stays the byte-identical legacy path
  // (the same request shape as the plain happy path).
  const QString schText = readText(runoptPath);
  AltawrRunoptPreflight preflight;
  QString preflightError;
  check(altawrPreflightRunopt(schText, QLatin1String(RunoptFixtureName),
                              &preflight, &preflightError),
        "monitor off: the pre-flight succeeds: " +
            preflightError.toStdString());
  AltawrRunoptRequest request;
  request.schematicPath = runoptPath;
  request.schematicText = schText;
  request.gridStartHz = preflight.gridStartHz;
  request.gridStopHz = preflight.gridStopHz;
  request.gridPoints = preflight.gridPoints;
  request.goals.append(defaultGoal());
  request.algorithm = QStringLiteral("grid");
  request.monitor = AltawrMonitorSetup(); // enabled = false
  bool sinkFired = false;
  AltawrRunoptReport report;
  QString error;
  const bool ok = altawrRunOptimization(
      request, &report, &error, {},
      [&sinkFired](const AltawrMonitorSnapshot&) { sinkFired = true; });
  check(ok, "monitor off: the run succeeds with an off setup: " +
                error.toStdString());
  check(!sinkFired, "monitor off: the sink never fires");
}

void runMonitorLiveRunThrough(const QString& runoptPath)
{
  // Monitoring ON through the real in-process run: the throttled snapshots
  // arrive on the calling thread and the completion flush closes the feed.
  AltawrMonitorSetup setup;
  setup.enabled = true;
  setup.everyEvaluations = 5;
  setup.plotBestCost = true;
  setup.plotScatter = true;
  setup.plotSCurves = true;

  const QString schText = readText(runoptPath);
  AltawrRunoptPreflight preflight;
  QString preflightError;
  check(altawrPreflightRunopt(schText, QLatin1String(RunoptFixtureName),
                              &preflight, &preflightError),
        "monitor live: the pre-flight succeeds: " +
            preflightError.toStdString());

  AltawrRunoptRequest request;
  request.schematicPath = runoptPath;
  request.schematicText = schText;
  request.gridStartHz = preflight.gridStartHz;
  request.gridStopHz = preflight.gridStopHz;
  request.gridPoints = preflight.gridPoints;
  request.goals.append(defaultGoal());
  request.algorithm = QStringLiteral("grid"); // deterministic; feed
                                                   // carries the engine S
  request.monitor = setup;
  request.maxEvals = 24;

  int publishes = 0;
  int flushes = 0;
  quint64 lastEvaluations = 0;
  bool carriedSCurves = false;
  const AltawrMonitorSink sink =
      [&publishes, &flushes, &lastEvaluations,
       &carriedSCurves](const AltawrMonitorSnapshot& snapshot) {
        ++publishes;
        lastEvaluations = snapshot.evaluations;
        if(snapshot.finalFlush) ++flushes;
        carriedSCurves = carriedSCurves || snapshot.hasSCurves;
      };
  AltawrRunoptReport report;
  QString error;
  const bool liveOk = altawrRunOptimization(request, &report, &error, {}, sink);
  check(liveOk,
        "monitor live: the monitored run succeeds: " + error.toStdString());
  check(publishes >= 2,
        "monitor live: the throttle publishes during the run (got " +
            std::to_string(publishes) + ")");
  check(flushes == 1, "monitor live: exactly one completion flush");
  check(lastEvaluations == report.evaluations,
        "monitor live: the flush names the final committed count");
  check(carriedSCurves,
        "monitor live: the feed carries the best commit's S curves");
}

void runMonitorDialogSmoke()
{
  // The live window (offscreen): the queued marshalling delivers the
  // snapshot to the GUI thread and the plot paints non-blank output (the
  // goal panels included — the smoke carries a mixed goal set); the
  // completion transition keeps the window open as the results view.
  AltawrMonitorSetup setup;
  setup.enabled = true;
  setup.everyEvaluations = 1;
  // The legacy immediate-publish path (updateSeconds <= 0): this smoke
  // asserts the delivered snapshot, not the timed cadence — the wave-2
  // timer coalescing owns the timed path (runMonitorDialogCadence).
  setup.updateSeconds = 0.0;
  setup.plotBestCost = true;
  setup.plotScatter = true;
  setup.plotSCurves = true;

  AltawrRunoptGoal dbGoal;
  dbGoal.db = true;
  dbGoal.rowPort = 2;
  dbGoal.columnPort = 1;
  dbGoal.rule = AltawrRunoptRule::LessThan;
  dbGoal.target = -20.0;
  AltawrRunoptGoal vswrGoal;
  vswrGoal.kind = AltawrRunoptGoalKind::Vswr;
  vswrGoal.rule = AltawrRunoptRule::LessThan;
  vswrGoal.target = 1.5;
  const QList<AltawrRunoptGoal> goals = {defaultGoal(), dbGoal, vswrGoal};

  AltawrMonitorDialog dialog(setup, goals, 1.0e6, 3.0e6, nullptr);
  dialog.setObjectName(QStringLiteral("altawrMonitorDialogSmoke"));
  dialog.resize(715, 1200);
  dialog.show();

  AltawrMonitorSnapshot snapshot;
  snapshot.evaluations = 3;
  snapshot.hasBest = true;
  snapshot.bestCost = 0.25;
  snapshot.bestCostCurve = {{1.0, 0.5}, {2.0, 0.3}, {3.0, 0.25}};
  snapshot.scatterCurve = {{1.0, 0.5}, {2.0, 0.4}, {3.0, 0.25}};
  AltawrRunoptSCurves curves;
  AltawrRunoptSCurves ignored;
  makeSyntheticCurves(&curves, &ignored);
  AltawrRunoptSCurves plotCurves;
  AltawrRunoptSCurves plotIgnored;
  makePlotCurves(&plotCurves, &plotIgnored);
  snapshot.hasSCurves = true;
  snapshot.bestSCurves = plotCurves;

  dialog.publishSnapshot(snapshot);
  // The queued connection delivers on the GUI event loop.
  QEventLoop loop;
  QTimer::singleShot(50, &loop, &QEventLoop::quit);
  loop.exec();

  auto* statusLabel =
      dialog.findChild<QLabel*>(QStringLiteral("altawrMonitorStatusLabel"));
  check(statusLabel != nullptr, "monitor dialog: the status label exists");
  check(statusLabel->text().contains(QStringLiteral("3")),
        "monitor dialog: the delivered snapshot updates the status line");

  // The painted live plot is non-blank and carries the goal palette pixels
  // (the goal target lines of the smoke's mixed goal set); the bare plot
  // widget keeps the legend chips out of the pixel count.
  auto* smokePlot =
      dialog.findChild<QWidget*>(QStringLiteral("altawrMonitorPlot"));
  check(smokePlot != nullptr, "monitor dialog: the live plot widget exists");
  QImage image(715, 4 * 280, QImage::Format_ARGB32);
  image.fill(0xffffffff);
  if(smokePlot != nullptr) smokePlot->render(&image);
  int dark = 0;
  int goalColor = 0;
  for(int y = 0; y < image.height(); ++y) {
    for(int x = 0; x < image.width(); ++x) {
      const QRgb pixel = image.pixel(x, y);
      if(qGray(pixel) < 128) ++dark;
      if(qRed(pixel) >= 200 && qGreen(pixel) >= 70 && qGreen(pixel) <= 130 &&
          qBlue(pixel) <= 70) {
        ++goalColor;
      }
    }
  }
  check(dark > 200, "monitor dialog: the painted live plot is non-blank");
  check(goalColor > 5,
        "monitor dialog: the painted plot carries goal-line pixels");

  // The completion transition: the window remains the results view — it
  // stays visible, keeps the live plots and gains the before/after panel.
  AltawrRunoptReport report;
  report.engine = QStringLiteral("AwrClosedFormEngine");
  report.algorithm = QStringLiteral("grid");
  report.termination = QStringLiteral("grid_exhausted");
  report.evaluations = 3;
  report.curvesBefore = plotCurves;
  report.curvesAfter = plotIgnored;
  report.goals = goals;
  report.gridStartHz = 1.0e6;
  report.gridStopHz = 3.0e6;
  dialog.showFinalResults(report);
  check(dialog.isVisible(),
        "monitor dialog: the window stays open as the results view");
  check(dialog.property("altawrResultDialog").toBool(),
        "monitor dialog: the window carries the results-dialog property");
}

// --- G1 goal visualization ---------------------------------------------------
//
// The pure goal->visual mapping (the single source of truth behind the live
// window's goal panels and the results view's goal lines): kind -> panel
// routing, rule -> line style, the goal palette, the legend labels, the
// target-line coordinates (flat and sloped), the panel-unit target
// conversion of the dB panels, the measured-curve samples (the core's
// clamped VSWR and the wrapped angle, mirrored exactly) and the panel
// dataset builder with its named fail-fasts.

void runGoalVisMapping()
{
  const AltawrGoalPanelKind kLinear = AltawrGoalPanelKind::SMagnitudeLinear;
  const AltawrGoalPanelKind kDb = AltawrGoalPanelKind::SMagnitudeDb;
  const AltawrGoalPanelKind kVswr = AltawrGoalPanelKind::VswrLinear;
  const AltawrGoalPanelKind kVswrDb = AltawrGoalPanelKind::VswrDb;
  const AltawrGoalPanelKind kAngle = AltawrGoalPanelKind::Angle;

  // Kind -> panel routing (the dB checkbox turns the magnitude families
  // into their dB panels; the angle family has no dB form).
  AltawrRunoptGoal goal;
  check(altawrGoalPanelKind(goal) == kLinear,
        "goalvis: the default |S| goal routes to the linear |S| panel");
  goal.db = true;
  check(altawrGoalPanelKind(goal) == kDb,
        "goalvis: the dB |S| goal routes to the dB |S| panel");
  goal.kind = AltawrRunoptGoalKind::Vswr;
  goal.db = false;
  check(altawrGoalPanelKind(goal) == kVswr,
        "goalvis: the VSWR goal routes to the VSWR panel");
  goal.db = true;
  check(altawrGoalPanelKind(goal) == kVswrDb,
        "goalvis: the DB(VSWR) goal routes to the VSWR dB panel");
  goal.kind = AltawrRunoptGoalKind::Angle;
  goal.db = true; // the angle family ignores the dB flag
  check(altawrGoalPanelKind(goal) == kAngle,
        "goalvis: the angle goal routes to the angle panel (dB ignored)");

  check(altawrGoalPanelLabel(kLinear) == QStringLiteral("|S|") &&
            altawrGoalPanelLabel(kDb) == QStringLiteral("|S|, dB") &&
            altawrGoalPanelLabel(kVswr) == QStringLiteral("VSWR") &&
            altawrGoalPanelLabel(kVswrDb) == QStringLiteral("VSWR, dB") &&
            altawrGoalPanelLabel(kAngle) == QStringLiteral("Ang, rad"),
        "goalvis: the panel labels name the measurement families");
  check(altawrGoalPanelIsDb(kDb) && altawrGoalPanelIsDb(kVswrDb) &&
            !altawrGoalPanelIsDb(kLinear) && !altawrGoalPanelIsDb(kVswr) &&
            !altawrGoalPanelIsDb(kAngle),
        "goalvis: exactly the two dB panels render on the log axis");

  // Rule -> style (the certified scheme: solid = equal, dashed =
  // less_than, dash-dot = greater_than).
  check(altawrGoalRuleStyle(AltawrRunoptRule::Equal) == 0,
        "goalvis: the equal rule draws the solid target line");
  check(altawrGoalRuleStyle(AltawrRunoptRule::LessThan) == 1,
        "goalvis: the less_than rule draws the dashed target line");
  check(altawrGoalRuleStyle(AltawrRunoptRule::GreaterThan) == 3,
        "goalvis: the greater_than rule draws the dash-dot target line");

  // The palette: stable, distinct, wrapping at six.
  check(altawrGoalColor(0) != altawrGoalColor(1) &&
            altawrGoalColor(1) != altawrGoalColor(2) &&
            altawrGoalColor(4) != altawrGoalColor(5),
        "goalvis: the palette entries are distinct");
  check(altawrGoalColor(6) == altawrGoalColor(0),
        "goalvis: the palette wraps at six with a stable order");

  // The legend labels: the certified task spelling for the dB goal.
  AltawrRunoptGoal dbGoal;
  dbGoal.db = true;
  dbGoal.rowPort = 2;
  dbGoal.columnPort = 1;
  dbGoal.rule = AltawrRunoptRule::LessThan;
  dbGoal.target = -40.0;
  dbGoal.weight = 2.0;
  check(altawrGoalLegendLabel(dbGoal, 0) ==
            QStringLiteral("G1: DB(|S(2,1)|) < -40 dB (weight 2)"),
        "goalvis: the dB goal legend label spells the task's example");
  check(altawrGoalLegendLabel(defaultGoal(), 0) ==
            QStringLiteral("G1: |S(1,1)| = 0 (weight 1)"),
        "goalvis: the default goal's legend label carries the equal glyph");
  AltawrRunoptGoal vswrGoal;
  vswrGoal.kind = AltawrRunoptGoalKind::Vswr;
  vswrGoal.rule = AltawrRunoptRule::GreaterThan;
  vswrGoal.target = 1.5;
  check(altawrGoalLegendLabel(vswrGoal, 1) ==
            QStringLiteral("G2: VSWR(1) > 1.5 (weight 1)"),
        "goalvis: the VSWR goal's legend label carries the greater glyph");
  AltawrRunoptGoal angleGoal;
  angleGoal.kind = AltawrRunoptGoalKind::Angle;
  angleGoal.columnPort = 2;
  angleGoal.target = 0.5;
  check(altawrGoalLegendLabel(angleGoal, 2) ==
            QStringLiteral("G3: Ang(S(1,2)) = 0.5 rad (weight 1)"),
        "goalvis: the angle goal's legend label carries the rad unit");
  check(altawrGoalMeasurementSpelling(dbGoal) ==
            QStringLiteral("DB(|S(2,1)|)"),
        "goalvis: the measurement spelling matches the summary's form");

  // The target-line coordinates: flat, sloped, and the degenerate slope.
  AltawrRunoptGoal flat;
  flat.target = 0.25;
  const AltawrGoalTargetLine flatLine =
      altawrGoalTargetLine(flat, 1.0e8, 5.0e8);
  check(flatLine.x1 == 1.0e8 && flatLine.x2 == 5.0e8 &&
            flatLine.y1 == 0.25 && flatLine.y2 == 0.25,
        "goalvis: a flat goal's target line is horizontal over the grid");
  AltawrRunoptGoal sloped;
  sloped.target = -10.0;
  sloped.slopedTarget = true;
  sloped.targetStop = -40.0;
  const AltawrGoalTargetLine slopedLine =
      altawrGoalTargetLine(sloped, 1.0e8, 5.0e8);
  check(slopedLine.x1 == 1.0e8 && slopedLine.x2 == 5.0e8 &&
            slopedLine.y1 == sloped.target &&
            slopedLine.y2 == sloped.targetStop,
        "goalvis: a sloped goal's line endpoints carry target and "
        "target_stop");
  AltawrRunoptGoal degenerate = sloped;
  degenerate.targetStop = degenerate.target;
  const AltawrGoalTargetLine degenerateLine =
      altawrGoalTargetLine(degenerate, 1.0e8, 5.0e8);
  check(degenerateLine.y1 == degenerateLine.y2,
        "goalvis: a degenerate slope (stop == target) is horizontal");

  // An explicit per-goal window (W-G-2): the line spans the goal's own
  // window, not the run grid.
  AltawrRunoptGoal windowed = sloped;
  windowed.hasFrequencyRange = true;
  windowed.rangeStartHz = 2.0e8;
  windowed.rangeStopHz = 3.0e8;
  const AltawrGoalTargetLine windowedLine =
      altawrGoalTargetLine(windowed, 1.0e8, 5.0e8);
  check(windowedLine.x1 == 2.0e8 && windowedLine.x2 == 3.0e8 &&
            windowedLine.y1 == windowed.target &&
            windowedLine.y2 == windowed.targetStop,
        "goalvis: an explicit window draws the line over the goal's own "
        "window");

  // The panel-unit target conversion: dB panels spell 10^(target/20),
  // every other panel takes the base-unit target verbatim.
  check(std::abs(altawrGoalTargetDatasetValue(dbGoal, -40.0) - 0.01) < 1e-18,
        "goalvis: a -40 dB target spells as the 0.01 linear magnitude");
  check(std::abs(altawrGoalTargetDatasetValue(flat, 0.25) - 0.25) < 1e-18,
        "goalvis: a linear target spells verbatim");
  AltawrRunoptGoal vswrDbGoal = vswrGoal;
  vswrDbGoal.db = true;
  check(std::abs(altawrGoalTargetDatasetValue(vswrDbGoal, 20.0) - 10.0) <
            1e-12,
        "goalvis: a +20 dB VSWR target spells as the 10x VSWR magnitude");

  // The measured-curve samples: |S|, the clamped VSWR, the wrapped angle.
  AltawrRunoptGoal magnitudeGoal; // |S(1,1)|
  check(altawrGoalPanelMeasurement(magnitudeGoal, {3.0, 4.0}) == 5.0,
        "goalvis: the magnitude family spells |S| = 5 for {3,4j}");
  AltawrRunoptGoal vswrMeasurement;
  vswrMeasurement.kind = AltawrRunoptGoalKind::Vswr;
  check(std::abs(altawrGoalPanelMeasurement(vswrMeasurement, {0.5, 0.0}) -
                 3.0) < 1e-15,
        "goalvis: the VSWR of |S| = 0.5 is exactly 3");
  check(std::abs(altawrGoalPanelMeasurement(vswrMeasurement, {0.2, 0.0}) -
                 1.5) < 1e-15,
        "goalvis: the VSWR of |S| = 0.2 is exactly 1.5");
  check(altawrGoalPanelMeasurement(vswrMeasurement, {1.0, 0.0}) == 1.0e15,
        "goalvis: |S| = 1 clamps to the positive +1e15 VSWR bound");
  check(std::abs(altawrGoalPanelMeasurement(vswrMeasurement, {1.2, 0.0}) +
                 11.0) < 1e-12,
        "goalvis: |S| > 1 keeps the core's negative VSWR ratio");
  AltawrRunoptGoal angleMeasurement;
  angleMeasurement.kind = AltawrRunoptGoalKind::Angle;
  check(std::abs(altawrGoalPanelMeasurement(angleMeasurement, {1.0, 1.0}) -
                 0.7853981633974483) < 1e-15,
        "goalvis: the angle of {1,1j} is the wrapped pi/4");
  check(std::abs(altawrGoalPanelMeasurement(angleMeasurement, {-1.0, 0.0}) -
                 3.141592653589793) < 1e-15,
        "goalvis: the angle of {-1,0} is exactly pi (the wrap boundary)");

  // The sample routing: VSWR reads the row port (the column is ignored),
  // the other families read S(row,column).
  const std::complex<double> s11{1.0, 0.0};
  const std::complex<double> s21{2.0, 0.0};
  const std::complex<double> s12{3.0, 0.0};
  const std::complex<double> s22{4.0, 0.0};
  AltawrRunoptGoal vswrRow2 = vswrMeasurement;
  vswrRow2.rowPort = 2;
  vswrRow2.columnPort = 5; // ignored for the VSWR families
  check(altawrGoalSample(vswrRow2, s11, s21, s12, s22) == s22,
        "goalvis: a VSWR(2) goal reads S(2,2) ignoring the column port");
  AltawrRunoptGoal mag21;
  mag21.rowPort = 2;
  mag21.columnPort = 1;
  check(altawrGoalSample(mag21, s11, s21, s12, s22) == s21,
        "goalvis: an |S(2,1)| goal reads S(2,1)");
  check(altawrGoalHasPlottableSample(vswrRow2) &&
            altawrGoalHasPlottableSample(mag21),
        "goalvis: the VSWR row gate is the row port alone");
  AltawrRunoptGoal vswrRow3 = vswrRow2;
  vswrRow3.rowPort = 3;
  check(!altawrGoalHasPlottableSample(vswrRow3),
        "goalvis: a VSWR goal beyond the two-port grid plots no curve");
  AltawrRunoptGoal mag13;
  mag13.columnPort = 3;
  check(!altawrGoalHasPlottableSample(mag13),
        "goalvis: a goal beyond the two-port grid draws no measured curve");

  // The measured-curve variable names.
  check(altawrGoalCurveVariable(dbGoal, QStringLiteral(".live")) ==
            QStringLiteral("S[2,1].live"),
        "goalvis: the magnitude curve variable is the S spelling");
  check(altawrGoalCurveVariable(vswrGoal, QStringLiteral(".opt_before")) ==
            QStringLiteral("vswr1.opt_before"),
        "goalvis: the VSWR curve variable names the row port");
  check(altawrGoalCurveVariable(angleGoal, QStringLiteral(".live")) ==
            QStringLiteral("ang[1,2].live"),
        "goalvis: the angle curve variable names the ports");

  // The kind routing of a mixed goal list.
  const QList<AltawrRunoptGoal> mixed = {defaultGoal(), dbGoal, vswrGoal,
                                         angleGoal};
  check(altawrGoalIndicesForPanel(kLinear, mixed) == QList<int>{0},
        "goalvis: the linear panel routes the |S| goal");
  check(altawrGoalIndicesForPanel(kDb, mixed) == QList<int>{1},
        "goalvis: the dB panel routes the DB(|S|) goal");
  check(altawrGoalIndicesForPanel(kVswr, mixed) == QList<int>{2},
        "goalvis: the VSWR panel routes the VSWR goal");
  check(altawrGoalIndicesForPanel(kAngle, mixed) == QList<int>{3},
        "goalvis: the angle panel routes the angle goal");
  check(!altawrPanelHasGoals(kVswrDb, mixed),
        "goalvis: a family without goals builds no panel");

  // The target blocks: global goal numbering, dataset-unit values,
  // sloped endpoints.
  QString blocks;
  QString gvError;
  AltawrRunoptGoal slopedGoal = sloped;
  slopedGoal.db = true; // the dB panel conversion applies to the slope too
  const QList<AltawrRunoptGoal> blockGoals = {flat, slopedGoal};
  check(altawrGoalTargetBlocksText(kLinear, blockGoals, 1.0e8, 5.0e8,
                                   &blocks, &gvError),
        "goalvis: the linear target blocks build: " +
            gvError.toStdString());
  checkContains(blocks, "<indep goalfreq1 3>",
                "goalvis: the first target block owns its three-point "
                "independent variable (the collinear middle point keeps "
                "the line drawable)");
  checkContains(blocks, "<dep goal.1.target goalfreq1>",
                "goalvis: the first target block spells the global goal "
                "number");
  checkContains(blocks, "+2.50000000000000000e-01",
                "goalvis: the flat target's value is spelled at all three "
                "collinear points");
  // A kind's target blocks carry only the routed goals (the flat linear
  // goal stays off the dB blocks).
  check(altawrGoalTargetBlocksText(kDb, blockGoals, 1.0e8, 5.0e8, &blocks,
                                   &gvError),
        "goalvis: the dB blocks build for the routed sloped goal");
  check(!blocks.contains(QLatin1String("goal.1.target")),
        "goalvis: the dB blocks skip the unrouted linear goal");
  const QString slopedStopExpected = QString::number(
      altawrGoalTargetDatasetValue(slopedGoal, slopedGoal.targetStop), 'e', 17);
  checkContains(blocks, slopedStopExpected.toStdString(),
                "goalvis: the sloped -40 dB stop spells as the 0.01 linear "
                "magnitude: " + slopedStopExpected.toStdString());
  // A non-finite target fails fast naming the goal.
  AltawrRunoptGoal nanGoal = flat;
  nanGoal.target = std::nan("");
  gvError.clear();
  check(!altawrGoalTargetBlocksText(kLinear, {nanGoal}, 1.0e8, 5.0e8,
                                    &blocks, &gvError),
        "goalvis: a non-finite target rejects the target blocks");
  checkContains(gvError, "non-finite target",
                "goalvis: the target error names the rule");

  // The panel dataset builder: curves + targets, stages, fail-fasts.
  AltawrRunoptSCurves before;
  AltawrRunoptSCurves after;
  makePlotCurves(&before, &after);
  AltawrGoalPanelStage beforeStage;
  beforeStage.curves = &before;
  beforeStage.variableSuffix = QStringLiteral(".opt_before");
  AltawrGoalPanelStage afterStage;
  afterStage.curves = &after;
  afterStage.variableSuffix = QStringLiteral(".opt_after");
  const QList<AltawrRunoptGoal> vswrGoals = {vswrGoal};
  QString dataset;
  check(altawrGoalPanelDatasetText(kVswr, vswrGoals, 1.0e6, 3.0e6,
                                   {beforeStage, afterStage}, &dataset,
                                   &gvError),
        "goalvis: the VSWR panel dataset builds: " + gvError.toStdString());
  checkContains(dataset, "<indep frequency 3>",
                "goalvis: the panel dataset spans the curve grid");
  checkContains(dataset, "<dep vswr1.opt_before frequency>",
                "goalvis: the before stage's VSWR curve is a dep block");
  checkContains(dataset, "<dep vswr1.opt_after frequency>",
                "goalvis: the after stage's VSWR curve is a dep block");
  checkContains(dataset, "<dep goal.1.target goalfreq1>",
                "goalvis: the target block rides the panel dataset");
  // The VSWR curve block carries one clamped-VSWR sample per grid point.
  {
    const QString block = dataset.mid(
        dataset.indexOf(QLatin1String("<dep vswr1.opt_before frequency>")));
    const QString body = block.left(block.indexOf(QLatin1String("</dep>")));
    int samples = 0;
    for(const QString& line : body.split(QLatin1Char('\n'))) {
      if(line.trimmed().startsWith(QLatin1Char('+')) ||
          line.trimmed().startsWith(QLatin1Char('-')) ||
          line.trimmed().startsWith(QLatin1Char('0')) ||
          line.trimmed().startsWith(QLatin1Char('1'))) {
        ++samples;
      }
    }
    check(samples == before.points.size(),
          "goalvis: the VSWR curve block carries one sample per point");
  }

  // Without curve data the two-point run grid backs the panel.
  QString bare;
  check(altawrGoalPanelDatasetText(kVswr, vswrGoals, 1.0e6, 3.0e6, {},
                                   &bare, &gvError),
        "goalvis: the curve-free panel dataset builds");
  checkContains(bare, "<indep frequency 2>",
                "goalvis: the curve-free panel spans the run grid");
  check(!bare.contains("<dep vswr1"),
        "goalvis: a curve-free panel spells no measured curves");

  // A goals-without-plottable-samples panel spells targets only.
  AltawrRunoptGoal farGoal = dbGoal;
  farGoal.rowPort = 3;
  farGoal.columnPort = 3;
  QString farDataset;
  check(altawrGoalPanelDatasetText(kDb, {farGoal}, 1.0e6, 3.0e6,
                                   {beforeStage}, &farDataset, &gvError),
        "goalvis: an out-of-range goal still builds its panel dataset");
  checkContains(farDataset, "<dep goal.1.target goalfreq1>",
                "goalvis: the out-of-range goal's target line still draws");
  check(!farDataset.contains("<dep S[3,3]"),
        "goalvis: the out-of-range goal spells no measured curve");

  // Named fail-fasts: no routed goals, a non-ascending grid, disagreeing
  // stage grids, non-finite curve data.
  gvError.clear();
  check(!altawrGoalPanelDatasetText(kAngle, vswrGoals, 1.0e6, 3.0e6, {},
                                    &dataset, &gvError),
        "goalvis: a panel without routed goals is rejected");
  checkContains(gvError, "no routed goals",
                "goalvis: the routing error names the state");
  AltawrRunoptSCurves unordered = before;
  unordered.points[1].frequencyHz = unordered.points[0].frequencyHz;
  AltawrGoalPanelStage unorderedStage;
  unorderedStage.curves = &unordered;
  unorderedStage.variableSuffix = QStringLiteral(".opt_before");
  gvError.clear();
  check(!altawrGoalPanelDatasetText(kVswr, vswrGoals, 1.0e6, 3.0e6,
                                    {unorderedStage}, &dataset, &gvError),
        "goalvis: a non-ascending curve grid is rejected");
  checkContains(gvError, "not strictly ascending",
                "goalvis: the grid error names the rule");
  AltawrRunoptSCurves shortAfter = after;
  shortAfter.points.removeLast();
  AltawrGoalPanelStage shortStage;
  shortStage.curves = &shortAfter;
  shortStage.variableSuffix = QStringLiteral(".opt_after");
  gvError.clear();
  check(!altawrGoalPanelDatasetText(kVswr, vswrGoals, 1.0e6, 3.0e6,
                                    {beforeStage, shortStage}, &dataset,
                                    &gvError),
        "goalvis: disagreeing stage grids are rejected");
  checkContains(gvError, "grids disagree",
                "goalvis: the stage error names the mismatch");
}

// The acceptance dry-run of the G1 slice (headless): the synthetic
// optimization run of the user scenario — a small LPF, three goals of
// different kinds (linear |S|, dB |S|, VSWR), live monitoring at K=1 —
// asserting the plotted data structures: the cost curve matches the
// committed evaluations, the goal-panel datasets carry the goal target
// coordinates of the run's goal definitions, and the report carries the
// goal definitions + grid the final views draw from.

void runAcceptanceDryRun(const QString& runoptPath)
{
  AltawrMonitorSetup setup;
  setup.enabled = true;
  setup.everyEvaluations = 1;
  // The legacy immediate-publish path (updateSeconds <= 0): this
  // acceptance view asserts the delivered snapshot's pixels, not the
  // timed cadence (runMonitorDialogCadence covers that).
  setup.updateSeconds = 0.0;
  setup.plotBestCost = true;
  setup.plotScatter = true;
  setup.plotSCurves = true;

  const QString schText = readText(runoptPath);
  AltawrRunoptPreflight preflight;
  QString preflightError;
  check(altawrPreflightRunopt(schText, QLatin1String(RunoptFixtureName),
                              &preflight, &preflightError),
        "acceptance: the pre-flight succeeds: " +
            preflightError.toStdString());

  AltawrRunoptRequest request;
  request.schematicPath = runoptPath;
  request.schematicText = schText;
  request.gridStartHz = preflight.gridStartHz;
  request.gridStopHz = preflight.gridStopHz;
  request.gridPoints = preflight.gridPoints;
  AltawrRunoptGoal linearGoal = defaultGoal(); // |S(1,1)| equal 0
  AltawrRunoptGoal dbGoal;
  dbGoal.db = true;
  dbGoal.rowPort = 2;
  dbGoal.columnPort = 1;
  dbGoal.rule = AltawrRunoptRule::LessThan;
  dbGoal.target = -20.0;
  dbGoal.weight = 2.0;
  AltawrRunoptGoal vswrGoal;
  vswrGoal.kind = AltawrRunoptGoalKind::Vswr;
  vswrGoal.rule = AltawrRunoptRule::LessThan;
  vswrGoal.target = 1.5;
  request.goals = {linearGoal, dbGoal, vswrGoal};
  request.algorithm = QStringLiteral("grid"); // deterministic; feed
                                                   // carries engine S
  request.monitor = setup;
  request.maxEvals = 24;

  QList<AltawrMonitorSnapshot> snapshots;
  const AltawrMonitorSink sink =
      [&snapshots](const AltawrMonitorSnapshot& snapshot) {
        snapshots.append(snapshot);
      };
  AltawrRunoptReport report;
  QString error;
  // Capture the outcome BEFORE building the message: argument evaluation
  // order is unspecified, so an inline call may leave the message holding
  // the PRE-call (empty) error.
  const bool monitoredOk =
      altawrRunOptimization(request, &report, &error, {}, sink);
  check(monitoredOk,
        "acceptance: the monitored run succeeds: " + error.toStdString());
  check(snapshots.size() == static_cast<int>(report.evaluations) + 1,
        "acceptance: K=1 publishes at every commit plus one flush (got " +
            QString::number(snapshots.size()).toStdString() + " of " +
            QString::number(report.evaluations).toStdString() + ")");
  check(!snapshots.isEmpty() && snapshots.back().finalFlush,
        "acceptance: the last publish is the documented completion flush");

  // The report carries the goal definitions and the grid the views draw.
  check(report.goals.size() == 3 && report.goals.at(1).db &&
            report.goals.at(2).kind == AltawrRunoptGoalKind::Vswr,
        "acceptance: the report carries the run's goal definitions");
  check(report.goals.at(1).target == -20.0 &&
            report.goals.at(1).weight == 2.0,
        "acceptance: the report goal fields mirror the request");
  check(report.gridStartHz == request.gridStartHz &&
            report.gridStopHz == request.gridStopHz,
        "acceptance: the report carries the run grid");
  check(report.goalCosts.size() == 3,
        "acceptance: the report lists the per-goal costs");

  // The Objective panel's cost curve matches the committed evaluations:
  // every committed grid evaluation carries its total cost, the scatter is
  // the 1..N index sequence, and the best-so-far curve ends at the run's
  // best cost.
  const AltawrMonitorSnapshot& last = snapshots.back();
  check(last.scatterCurve.size() == static_cast<int>(report.evaluations),
        "acceptance: the scatter collects exactly the committed "
        "evaluations (got " +
            QString::number(last.scatterCurve.size()).toStdString() + ")");
  bool ascending = true;
  for(int index = 0; index < last.scatterCurve.size(); ++index) {
    if(last.scatterCurve.at(index).x != static_cast<double>(index + 1)) {
      ascending = false;
    }
  }
  check(ascending, "acceptance: the scatter x values are the 1..N commit "
                   "sequence");
  check(last.hasBest && std::abs(last.bestCostCurve.back().y -
                                 report.bestCost) < 1e-15,
        "acceptance: the best-cost curve ends at the run's best cost");
  bool bestNonIncreasing = true;
  for(int index = 1; index < last.bestCostCurve.size(); ++index) {
    if(last.bestCostCurve.at(index).y >
        last.bestCostCurve.at(index - 1).y) {
      bestNonIncreasing = false;
    }
  }
  check(bestNonIncreasing,
        "acceptance: the best-so-far cost curve never increases");

  // The goal-panel datasets of the final snapshot: per-goal target
  // coordinates matching the goal definitions, on the goals' panels.
  const AltawrGoalPanelStage liveStage = [&]() {
    AltawrGoalPanelStage stage;
    stage.curves = &last.bestSCurves;
    stage.variableSuffix = QStringLiteral(".live");
    return stage;
  }();
  const QList<AltawrGoalPanelKind> panelKinds = {
      AltawrGoalPanelKind::SMagnitudeLinear, AltawrGoalPanelKind::SMagnitudeDb,
      AltawrGoalPanelKind::VswrLinear};
  for(const AltawrGoalPanelKind kind : panelKinds) {
    QString dataset;
    QString datasetError;
    check(altawrGoalPanelDatasetText(kind, report.goals, report.gridStartHz,
                                     report.gridStopHz, {liveStage},
                                     &dataset, &datasetError),
          "acceptance: the live panel dataset builds: " +
              datasetError.toStdString());
    if(kind == AltawrGoalPanelKind::SMagnitudeLinear) {
      checkContains(dataset, "<dep goal.1.target goalfreq1>",
                    "acceptance: the |S| goal's target line rides its "
                    "panel dataset");
      checkContains(dataset, "+0.00000000000000000e+00",
                    "acceptance: the |S| goal's target 0 is spelled");
    } else if(kind == AltawrGoalPanelKind::SMagnitudeDb) {
      checkContains(dataset, "<dep goal.2.target goalfreq2>",
                    "acceptance: the DB(|S|) goal's target line rides its "
                    "panel dataset");
      checkContains(dataset,
                    QString::number(std::pow(10.0, -20.0 / 20.0), 'e', 17)
                        .toStdString(),
                    "acceptance: the -20 dB target spells as the 0.1 "
                    "linear magnitude");
      checkContains(dataset, "<dep S[2,1].live frequency>",
                    "acceptance: the dB goal's measured curve rides the "
                    "same panel");
    } else {
      checkContains(dataset, "<dep goal.3.target goalfreq3>",
                    "acceptance: the VSWR goal's target line rides its "
                    "panel dataset");
      checkContains(dataset, "1.50000000000000000e+00",
                    "acceptance: the VSWR target 1.5 is spelled");
      checkContains(dataset, "<dep vswr1.live frequency>",
                    "acceptance: the VSWR goal's measured curve rides the "
                    "same panel");
    }
  }

  // The live window with the run's goals (offscreen): the painted view is
  // non-blank and carries the first goal's palette pixels (the target
  // lines), the status line updates, and the completion transition fills
  // the per-goal chips with the final costs.
  AltawrMonitorDialog dialog(setup, request.goals, request.gridStartHz,
                             request.gridStopHz, nullptr);
  dialog.setObjectName(QStringLiteral("altawrAcceptanceDialog"));
  dialog.resize(715, 900);
  dialog.show();
  dialog.publishSnapshot(last);
  QEventLoop loop;
  QTimer::singleShot(50, &loop, &QEventLoop::quit);
  loop.exec();
  auto* statusLabel =
      dialog.findChild<QLabel*>(QStringLiteral("altawrMonitorStatusLabel"));
  check(statusLabel != nullptr &&
            statusLabel->text().contains(
                QString::number(report.evaluations)),
        "acceptance: the status line names the final evaluation count");
  // Render the bare plot widget (no legend chips): the goal-palette pixels
  // can only come from the goal target lines themselves.
  auto* plotWidget =
      dialog.findChild<QWidget*>(QStringLiteral("altawrMonitorPlot"));
  check(plotWidget != nullptr,
        "acceptance: the live plot widget exists");
  QImage image(715, 1 + 3 * 280 + 20, QImage::Format_ARGB32);
  image.fill(0xffffffff);
  if(plotWidget != nullptr) plotWidget->render(&image);
  int dark = 0;
  int goalColor = 0;
  for(int y = 0; y < image.height(); ++y) {
    for(int x = 0; x < image.width(); ++x) {
      const QRgb pixel = image.pixel(x, y);
      if(qGray(pixel) < 128) ++dark;
      // The first goal's palette color (0xe06000 orange): its target line
      // is the only orange element of the |S| panel.
      if(qRed(pixel) >= 200 && qGreen(pixel) >= 70 && qGreen(pixel) <= 130 &&
          qBlue(pixel) <= 70) {
        ++goalColor;
      }
    }
  }
  check(dark > 500, "acceptance: the painted live window is non-blank");
  check(goalColor > 5,
        "acceptance: the painted window carries the goal-1 target line "
        "pixels (widget-level, no legend chips)");
  dialog.showFinalResults(report);
  check(dialog.isVisible(),
        "acceptance: the window stays open as the results view");
#if defined(ALTAWR_WITH_QTCHARTS)
  // The Qt Charts panel (the W-F platform): the library QLegend replaces
  // the G3 chip legend, and the completion folds the final costs into the
  // goal target series' legend labels. Assert the renamed legend label.
  auto* chartPlot =
      dialog.findChild<AltawrMonitorChartWidget*>(
          QStringLiteral("altawrMonitorPlot"));
  check(chartPlot != nullptr,
        "acceptance: the live plot is the Qt Charts widget");
  bool costShown = false;
  if(chartPlot != nullptr) {
    const auto panels = chartPlot->goalChartsForTest();
    for(const auto& panel : panels) {
      for(QAbstractSeries* abstractSeries : panel.chart->series()) {
        auto* series = qobject_cast<QLineSeries*>(abstractSeries);
        if(series != nullptr &&
           series->name().contains(QStringLiteral("cost"))) {
          costShown = true;
        }
      }
    }
  }
  check(costShown,
        "acceptance: the completion folds the final costs into the goal "
        "target series' legend labels (the QLegend replaces the chips)");
#else
  auto* legend =
      dialog.findChild<QWidget*>(QStringLiteral("altawrObjectiveGoalLegend"));
  check(legend != nullptr, "acceptance: the Objective goal legend exists");
  bool costShown = false;
  if(legend != nullptr) {
    for(const QLabel* label : legend->findChildren<QLabel*>()) {
      if(label->text().contains(QStringLiteral("cost"))) {
        costShown = true;
      }
    }
  }
  check(costShown,
        "acceptance: the completion fills the goal chips with the final "
        "costs");
#endif
}

// --------------------------------------------------------------
// The remote-worker section (parallel-remote GUI slice): the persisted
// state (QSettings map + per-project optsetup), the dialog round trip, the
// named fail-fasts, the greeting probe against a mock worker listener and
// the E2eConfig remote_backend_factory binding (the dead-endpoint run
// fail-fast + the byte-identical disabled run).

void runRemoteSettingsPersistence()
{
  // The round trip: enabled with endpoints stores and loads exactly. The
  // rest of the state (the grid, a goal row) must be valid — the loader
  // validates the whole stored map.
  AltawrRunSettings stored;
  stored.gridStartHz = 100.0e6;
  stored.gridStopHz = 1000.0e6;
  stored.gridPoints = 91;
  stored.goals.append(defaultGoal());
  stored.remoteEnabled = true;
  stored.remoteEndpoints = {QStringLiteral("127.0.0.1:9001"),
                            QStringLiteral("[::1]:9002"),
                            QStringLiteral("worker.example:31415")};
  const QVariantMap map = altawrRunSettingsToMap(stored);
  AltawrRunSettings loaded;
  QString error;
  check(altawrRunSettingsFromMap(map, &loaded, &error),
        "remote settings: the enabled round trip loads: " +
            error.toStdString());
  check(loaded.remoteEnabled && loaded.remoteEndpoints == stored.remoteEndpoints,
        "remote settings: the enabled round trip preserves the toggle and "
        "the endpoint rows");

  // A disabled state with work-in-progress rows loads untouched (the
  // section is inert while disabled).
  AltawrRunSettings disabled = stored;
  disabled.remoteEnabled = false;
  disabled.remoteEndpoints = {QStringLiteral("not-an-endpoint")};
  QString disabledError;
  check(altawrRunSettingsFromMap(altawrRunSettingsToMap(disabled), &loaded,
                                 &disabledError),
        "remote settings: a disabled state with unvalidated rows loads "
        "(the section is inert): " + disabledError.toStdString());
  check(!loaded.remoteEnabled &&
            loaded.remoteEndpoints == disabled.remoteEndpoints,
        "remote settings: the disabled state keeps its rows verbatim");

  // Pre-slice backward compat: a stored map without the remote keys loads
  // with the certified defaults (disabled, no endpoints).
  QVariantMap preSlice = altawrRunSettingsToMap(stored);
  preSlice.remove(QStringLiteral("remoteEnabled"));
  preSlice.remove(QStringLiteral("remoteEndpoints"));
  QString compatError;
  check(altawrRunSettingsFromMap(preSlice, &loaded, &compatError),
        "remote settings: a pre-slice stored state loads unchanged: " +
            compatError.toStdString());
  check(!loaded.remoteEnabled && loaded.remoteEndpoints.isEmpty(),
        "remote settings: the pre-slice state keeps the disabled/local "
        "defaults");

  // The named fail-fasts of the enabled state.
  auto checkRejected = [&](const QVariantMap& broken,
                           const std::string& needle,
                           const std::string& what) {
    AltawrRunSettings rejected;
    QString rejectError;
    check(!altawrRunSettingsFromMap(broken, &rejected, &rejectError),
          what + ": the load fails");
    checkContains(rejectError, needle, what + ": the error is named");
  };
  {
    QVariantMap noEndpoints = map;
    noEndpoints.insert(QStringLiteral("remoteEndpoints"), QVariantList());
    checkRejected(noEndpoints, "carries no endpoint",
                  "remote settings: enabled with no endpoints");
  }
  {
    QVariantMap badFormat = map;
    badFormat.insert(QStringLiteral("remoteEndpoints"),
                     QVariantList{QStringLiteral("127.0.0.1")});
    checkRejected(badFormat, "host:port",
                  "remote settings: an endpoint without a port");
  }
  {
    QVariantMap badType = map;
    badType.insert(QStringLiteral("remoteEndpoints"),
                   QVariantList{QStringLiteral("")});
    checkRejected(badType, "host:port",
                  "remote settings: an empty endpoint row");
  }

  // The request-level validation mirrors the same rules.
  AltawrRunoptRequest request;
  request.algorithm = QStringLiteral("multistart");
  QString requestError;
  request.remoteEnabled = true;
  check(!altawrValidateParallelConfig(request, &requestError),
        "remote settings: the request validation rejects enabled+empty");
  checkContains(requestError, "no worker endpoint",
                "remote settings: the request error names the empty list");
  request.remoteEndpoints = {QStringLiteral("host:")};
  check(!altawrValidateParallelConfig(request, &requestError),
        "remote settings: the request validation rejects a bad endpoint");
  checkContains(requestError, "host:",
                "remote settings: the request error names the endpoint");
  request.remoteEndpoints = {QStringLiteral("127.0.0.1:9001")};
  check(altawrValidateParallelConfig(request, &requestError),
        "remote settings: a valid enabled request validates: " +
            requestError.toStdString());

  // The QSettings round trip (the application-scope last-used state).
  QTemporaryDir directory;
  check(directory.isValid(),
        "remote settings: the QSettings temporary directory is valid");
  if(directory.isValid()) {
    QSettings settings(directory.filePath(QStringLiteral("settings.ini")),
                       QSettings::IniFormat);
    altawrStoreRunSettings(settings, stored);
    AltawrRunSettings qLoaded;
    QString qError;
    check(altawrLoadRunSettings(settings, &qLoaded, &qError),
          "remote settings: the QSettings round trip loads: " +
              qError.toStdString());
    check(qLoaded.remoteEnabled &&
              qLoaded.remoteEndpoints == stored.remoteEndpoints,
          "remote settings: the QSettings round trip preserves the section");
  }
}

void runRemoteOptSetupRoundTrip()
{
  AltawrRunSettings state;
  state.gridStartHz = 100.0e6;
  state.gridStopHz = 1000.0e6;
  state.gridPoints = 91;
  state.goals.append(defaultGoal());
  state.remoteEnabled = true;
  state.remoteEndpoints = {QStringLiteral("127.0.0.1:9001"),
                           QStringLiteral("worker.example:31415")};
  std::string text;
  QString error;
  check(altawrSerializeOptSetup(state, &text, &error),
        "remote optsetup: the serialization succeeds: " + error.toStdString());
  check(text.find("\"remote_workers\"") != std::string::npos,
        "remote optsetup: the serialized text carries the remote_workers "
        "member");
  AltawrRunSettings parsed;
  check(altawrParseOptSetup(text, &parsed, &error),
        "remote optsetup: the parse succeeds: " + error.toStdString());
  check(parsed.remoteEnabled &&
            parsed.remoteEndpoints == state.remoteEndpoints,
        "remote optsetup: the round trip preserves the section");
  // Byte stability: serialize(parse(serialize(x))) == serialize(x).
  std::string again;
  check(altawrSerializeOptSetup(parsed, &again, &error),
        "remote optsetup: the re-serialization succeeds");
  check(again == text, "remote optsetup: the serialization is byte-stable");

  // Pre-slice compat: a setup file without the remote_workers member loads
  // with the disabled/local defaults (the file below is the byte-stable
  // pre-slice shape: the member stripped from the serialized text).
  const std::string needle = "\"remote_workers\": {\"enabled\": true, "
                             "\"endpoints\": [\"127.0.0.1:9001\", "
                             "\"worker.example:31415\"]},\n";
  const auto position = text.find(needle);
  check(position != std::string::npos,
        "remote optsetup: the stripped member is locatable verbatim");
  if(position != std::string::npos) {
    std::string preSlice = text;
    preSlice.erase(position, needle.size());
    AltawrRunSettings compat;
    QString compatError;
    check(altawrParseOptSetup(preSlice, &compat, &compatError),
          "remote optsetup: a pre-slice setup file loads unchanged: " +
              compatError.toStdString());
    check(!compat.remoteEnabled && compat.remoteEndpoints.isEmpty(),
          "remote optsetup: the pre-slice setup keeps the disabled/local "
          "defaults");
  }

  // The enabled-but-empty member fails named.
  AltawrRunSettings empty;
  empty.gridStartHz = 100.0e6;
  empty.gridStopHz = 1000.0e6;
  empty.gridPoints = 91;
  empty.goals.append(defaultGoal());
  empty.remoteEnabled = true;
  std::string emptyText;
  QString emptyError;
  check(!altawrSerializeOptSetup(empty, &emptyText, &emptyError),
        "remote optsetup: enabled with no endpoints refuses to serialize");
  checkContains(emptyError, "no worker endpoint",
                "remote optsetup: the refusal is named");

  // A malformed endpoint spelling inside the file fails named on store.
  AltawrRunSettings bad;
  bad.gridStartHz = 100.0e6;
  bad.gridStopHz = 1000.0e6;
  bad.gridPoints = 91;
  bad.goals.append(defaultGoal());
  bad.remoteEnabled = true;
  bad.remoteEndpoints = {QStringLiteral("just-a-host")};
  std::string badText;
  QString badError;
  check(!altawrSerializeOptSetup(bad, &badText, &badError),
        "remote optsetup: the bad endpoint refuses to serialize");
  checkContains(badError, "host:port",
                "remote optsetup: the refusal names the spelling");
}

void runRemoteDialogRoundTrip(const QString& runoptPath)
{
  AltawrRunoptPreflight preflight;
  QString preflightError;
  check(altawrPreflightRunopt(readText(runoptPath),
                              QLatin1String(RunoptFixtureName),
                              &preflight, &preflightError),
        "remote dialog: the pre-flight succeeds: " +
            preflightError.toStdString());
  if(failures != 0) return;
  AltawrRunDialog dialog(preflight);
  auto* check2 = dialog.findChild<QCheckBox*>(
      QStringLiteral("altawrRemoteCheck"));
  auto* table = dialog.findChild<QTableWidget*>(
      QStringLiteral("altawrRemoteEndpointsTable"));
  check(check2 != nullptr, "remote dialog: the toggle exists");
  check(table != nullptr,
        "remote dialog: the endpoint table exists");
  if(!check2 || !table) return;
  check(table->columnCount() == 2,
        "remote dialog: the table has the endpoint and status columns");
  check(table->rowCount() == 1,
        "remote dialog: the table starts with one editable row");
  check(!check2->isChecked(),
        "remote dialog: the section starts disabled (local execution "
        "exactly as before)");
  auto* probeButton = dialog.findChild<QPushButton*>(
      QStringLiteral("altawrRemoteProbe"));
  auto* addButton = dialog.findChild<QPushButton*>(
      QStringLiteral("altawrRemoteEndpointAdd"));
  check(probeButton != nullptr && addButton != nullptr,
        "remote dialog: the check and add buttons exist");
  if(probeButton && addButton) {
    check(!probeButton->isEnabled() && !addButton->isEnabled(),
          "remote dialog: the section controls are disabled while the "
          "toggle is off");
  }

  // The enabled round trip: applySettings fills the toggle and the rows;
  // collectSettings reads exactly that state (validation ran beforehand).
  AltawrRunSettings stored;
  stored.goals.append(defaultGoal());
  stored.remoteEnabled = true;
  stored.remoteEndpoints = {QStringLiteral("127.0.0.1:9001"),
                            QStringLiteral("[::1]:9002")};
  dialog.applySettings(stored);
  check(check2->isChecked(), "remote dialog: applySettings enables the "
                             "toggle");
  check(table->rowCount() == 2,
        "remote dialog: applySettings rebuilds the endpoint rows");
  check(table->item(1, 0)->text() == QLatin1String("[::1]:9002"),
        "remote dialog: the endpoint rows carry the stored spellings");
  const AltawrRunSettings collected = dialog.collectSettings();
  check(collected.remoteEnabled &&
            collected.remoteEndpoints == stored.remoteEndpoints,
        "remote dialog: collectSettings reads the section back");

  // The request carries the same fields (fillRequest).
  AltawrRunoptRequest request;
  dialog.fillRequest(&request);
  check(request.remoteEnabled &&
            request.remoteEndpoints == stored.remoteEndpoints,
        "remote dialog: fillRequest maps the section onto the request");

  // Disabled with endpoint rows: collectSettings keeps the rows, the
  // validation is inert.
  stored.remoteEnabled = false;
  stored.remoteEndpoints = {QStringLiteral("127.0.0.1:9001"), QString()};
  dialog.applySettings(stored);
  AltawrRunSettings disabledCollected = dialog.collectSettings();
  check(!disabledCollected.remoteEnabled &&
            disabledCollected.remoteEndpoints ==
                QStringList{QStringLiteral("127.0.0.1:9001")},
        "remote dialog: the disabled section keeps its non-empty rows and "
        "drops the empty one");
}

// The mock worker listener: serves exactly one GREETING frame per
// connection (the requested payload), then closes.
void serveGreetingOnce(altawr::remote::TcpListener* listener,
                       const std::string& greetingPayload)
{
  altawr::remote::TcpSocket socket = listener->accept();
  altawr::remote::sendFrame(socket, altawr::remote::FrameType::greeting,
                            greetingPayload);
}

void runRemoteEndpointProbe()
{
  AltawrRunoptPreflight preflight;
  preflight.gridStartHz = 100e6;
  preflight.gridStopHz = 1e9;
  preflight.gridPoints = 91;
  AltawrRunDialog dialog(preflight);

  auto* check2 = dialog.findChild<QCheckBox*>(
      QStringLiteral("altawrRemoteCheck"));
  auto* table = dialog.findChild<QTableWidget*>(
      QStringLiteral("altawrRemoteEndpointsTable"));
  auto* probeButton = dialog.findChild<QPushButton*>(
      QStringLiteral("altawrRemoteProbe"));
  if(!check2 || !table || !probeButton) {
    check(false, "remote probe: the section widgets exist");
    return;
  }

  // A live mock worker: one valid greeting on 127.0.0.1:<ephemeral>.
  altawr::remote::TcpListener listener(
      altawr::remote::Endpoint{"127.0.0.1", "0"});
  const altawr::remote::Endpoint bound = listener.boundEndpoint();
  const QString liveEndpoint =
      QStringLiteral("%1:%2").arg(QLatin1String(bound.host.c_str()),
                                  QLatin1String(bound.service.c_str()));
  altawr::remote::Greeting greeting;
  greeting.worker_label = "mock-worker";
  const std::string greetingPayload = altawr::remote::encodeGreeting(greeting);
  bool served = false;
  QThread* server = QThread::create([&]() {
    serveGreetingOnce(&listener, greetingPayload);
    served = true;
  });
  // NOT deleteLater-connected: this thread is joined explicitly below, and
  // a queued deleteDuring the probe's event loop would free the object
  // under server->wait().
  server->start();

  check2->setChecked(true);
  table->item(0, 0)->setText(liveEndpoint);
  QMetaObject::invokeMethod(&dialog, "slotProbeRemoteWorkers");
  // The flight lands within a few seconds (loopback connect + greeting);
  // the button returns to "Check" when it does.
  const auto probeFinished = [&]() {
    return probeButton->text() == QStringLiteral("Проверить") &&
           table->item(0, 1) != nullptr &&
           table->item(0, 1)->text().startsWith(QLatin1String("OK"));
  };
  QEventLoop loop;
  QTimer timeout;
  timeout.setSingleShot(true);
  QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
  timeout.start(10000);
  while(!probeFinished() && timeout.isActive()) {
    loop.processEvents(QEventLoop::AllEvents, 50);
  }
  check(timeout.isActive(), "remote probe: the flight completes in time");
  check(table->item(0, 1) != nullptr &&
            table->item(0, 1)->text().startsWith(QLatin1String("OK")),
        "remote probe: the live endpoint reports OK (got: " +
            (table->item(0, 1) != nullptr
                 ? table->item(0, 1)->text().toStdString()
                 : std::string("<none>")) + ")");
  if(server) {
    server->wait(5000);
    delete server; // joined above; not deleteLater-connected
    server = nullptr;
  }
  check(served, "remote probe: the mock worker served its greeting");

  // A dead endpoint reports the named FAIL inline.
  table->item(0, 0)->setText(QStringLiteral("127.0.0.1:1"));
  table->item(0, 1)->setText(QString());
  QMetaObject::invokeMethod(&dialog, "slotProbeRemoteWorkers");
  QEventLoop deadLoop;
  QTimer deadTimeout;
  deadTimeout.setSingleShot(true);
  QObject::connect(&deadTimeout, &QTimer::timeout, &deadLoop,
                   &QEventLoop::quit);
  deadTimeout.start(30000);
  const auto deadProbeFinished = [&]() {
    return probeButton->text() == QStringLiteral("Проверить") &&
        table->item(0, 1) != nullptr &&
        table->item(0, 1)->text().startsWith(QStringLiteral("СБОЙ"));
  };
  while(!deadProbeFinished() && deadTimeout.isActive()) {
    deadLoop.processEvents(QEventLoop::AllEvents, 50);
  }
  check(deadTimeout.isActive(),
        "remote probe: the dead-endpoint flight completes in time");
  check(deadProbeFinished(),
        "remote probe: the dead endpoint reports FAIL inline (got: " +
            (table->item(0, 1) != nullptr
                 ? table->item(0, 1)->text().toStdString()
                 : std::string("<none>")) + ")");
}

#if defined(ALTAWR_WITH_NLOPT)
// The E2eConfig binding: an enabled section with an unreachable endpoint
// fails the run at executor construction (the factory handshake), naming
// the endpoint; the disabled section runs byte-identically to the pre-slice
// behavior (zero behavior change when the toggle is off).
void runRemoteFactoryBinding(const QString& schPath)
{
  const QString schText = readText(schPath);
  AltawrRunoptPreflight preflight;
  QString error;
  check(altawrPreflightRunopt(schText, QStringLiteral("lpf_runopt.sch"),
                              &preflight, &error),
        "remote binding: the pre-flight succeeds");
  if(failures != 0) return;

  AltawrRunoptRequest deadRequest;
  deadRequest.schematicPath = schPath;
  deadRequest.schematicText = schText;
  deadRequest.gridStartHz = preflight.gridStartHz;
  deadRequest.gridStopHz = preflight.gridStopHz;
  deadRequest.gridPoints = preflight.gridPoints;
  deadRequest.goals.append(defaultGoal());
  deadRequest.algorithm = QStringLiteral("multistart");
  deadRequest.maxEvals = 4;
  deadRequest.remoteEnabled = true;
  deadRequest.remoteEndpoints = {QStringLiteral("127.0.0.1:1")};
  AltawrRunoptReport ignored;
  QString deadError;
  check(!altawrRunOptimization(deadRequest, &ignored, &deadError),
        "remote binding: the run with an unreachable worker fails fast");
  checkContains(deadError, "127.0.0.1:1",
                "remote binding: the failure names the endpoint");

  // The same configuration with the toggle OFF runs exactly as before
  // (the endpoints are inert).
  AltawrRunoptRequest localRequest = deadRequest;
  localRequest.remoteEnabled = false;
  localRequest.maxEvals = 4;
  AltawrRunoptReport localReport;
  QString localError;
  check(altawrRunOptimization(localRequest, &localReport, &localError),
        "remote binding: the disabled section runs like the pre-slice "
        "behavior: " + localError.toStdString());
  check(localReport.termination == QLatin1String("budget_exhausted"),
        "remote binding: the disabled run terminates normally");
}
#endif

// The live-history wiring (live-history slice): every run writes its JSONL
// log and the shared SQLite run history into `<schematic dir>/altawr-run/`
// (the derive-from-schematic-path pattern of the optstate checkpoint file).
// Truth checks: the log publishes at the deterministic path with one line
// per evaluation, the database holds the run row plus exactly that ladder
// (dual-write), named parameters land per evaluation, a second run of the
// same schematic accumulates into the same database (and republishes the
// log), and the OPTIONAL semantics: a run from a read-only project
// directory succeeds exactly as before (no altawr-run directory, no
// failure) — the wiring never breaks a run.
void runLiveHistoryPaths(const QString& schPath)
{
  const QString schText = readText(schPath);

  QTemporaryDir project;
  check(project.isValid(), "live-history: the project temp dir is valid");
  const QString workPath = project.filePath(QStringLiteral("proj.sch"));
  QFile::copy(schPath, workPath);
  {
    QFile work(workPath);
    check(work.open(QIODevice::WriteOnly | QIODevice::Append),
          "live-history: the schematic copy is writable");
  }

  AltawrRunoptPreflight preflight;
  QString error;
  check(altawrPreflightRunopt(schText, QLatin1String(RunoptFixtureName),
                              &preflight, &error),
        "live-history: pre-flight succeeds");
  if(failures != 0) return;

  auto makeRequest = [&]() {
    AltawrRunoptRequest request;
    request.schematicPath = workPath;
    request.schematicText = schText;
    request.gridStartHz = preflight.gridStartHz;
    request.gridStopHz = preflight.gridStopHz;
    request.gridPoints = preflight.gridPoints;
    request.goals.append(defaultGoal());
    request.algorithm = QStringLiteral("grid");
    request.maxEvals = 6; // a small deterministic budget
    return request;
  };

  // 1) The first run: the wiring creates the directory, the log and the DB.
  AltawrRunoptReport report;
  QString runError;
  check(altawrRunOptimization(makeRequest(), &report, &runError),
        "live-history: the first run succeeds: " + runError.toStdString());
  if(failures != 0) return;
  const QString runDir = project.path() + QStringLiteral("/altawr-run");
  const QString logPath =
      runDir + QStringLiteral("/proj.altawr-run.jsonl");
  const QString dbPath = runDir + QStringLiteral("/altawr_history.db");
  check(QDir(runDir).exists(), "live-history: altawr-run/ created");
  check(QFileInfo::exists(logPath),
        "live-history: the JSONL log published at the derived path");
  check(QFileInfo::exists(dbPath),
        "live-history: the history database created at the derived path");

  // The log is the per-evaluation archive: one line per evaluation.
  const QStringList logLines =
      readText(logPath).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
  check(static_cast<quint64>(logLines.size()) == report.evaluations,
        "live-history: one JSONL line per evaluation");

  // The database is the truth of the same run (dual-write).
  {
    altawr::history::HistoryDb db(
        std::filesystem::path(dbPath.toStdString()));
    auto query = [&db](const std::string& sql) {
      const auto rows = db.query(sql);
      return rows.empty() ? std::optional<std::string>()
                          : rows.front().front();
    };
    check(query("SELECT COUNT(*) FROM evaluations") ==
              std::to_string(report.evaluations),
          "live-history: the DB holds exactly the run's evaluations");
    check(query("SELECT status FROM runs WHERE id=1") == std::string("completed"),
          "live-history: the DB run row is completed");
    check(query("SELECT run_id FROM runs WHERE id=1") ==
              std::string("qucs-s-runopt"),
          "live-history: the DB run row carries the GUI run id");
    check(query("SELECT COUNT(*) FROM evaluations WHERE best_so_far=1")
                  .has_value(),
          "live-history: the best-so-far ladder is queryable");
    check(query("SELECT COUNT(*) FROM evaluations_params") ==
              std::to_string(
                  static_cast<unsigned long long>(report.evaluations) *
                  static_cast<unsigned long long>(preflight.variables.size())),
          "live-history: named parameters stored per evaluation and variable");
    check(query("SELECT COUNT(*) FROM evaluations WHERE evaluation_index "
                ">= 1125899906842624") == std::string("0"),
          "live-history: no provisional indices remain after the run");
  }

  // 2) The second run of the SAME schematic: the log is republished at the
  // same deterministic path and the database accumulates the second run.
  AltawrRunoptReport secondReport;
  check(altawrRunOptimization(makeRequest(), &secondReport, &runError),
        "live-history: the second run succeeds: " + runError.toStdString());
  {
    altawr::history::HistoryDb db(
        std::filesystem::path(dbPath.toStdString()));
    const auto rows = db.query("SELECT COUNT(*) FROM runs");
    check(rows.front().front() == std::optional<std::string>("2"),
          "live-history: the shared database accumulated both runs");
  }
  const QStringList secondLines =
      readText(logPath).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
  check(static_cast<quint64>(secondLines.size()) == secondReport.evaluations,
        "live-history: the deterministic log path holds the latest run");

  // 3) The OPTIONAL semantics: a read-only project directory runs exactly
  // as before (no altawr-run/, no failure).
  {
    QTemporaryDir readOnly;
    check(readOnly.isValid(), "live-history: the read-only temp dir is valid");
    const QString roPath = readOnly.filePath(QStringLiteral("ro.sch"));
    QFile::copy(schPath, roPath);
    QFile::setPermissions(readOnly.path(),
        QFileDevice::ReadOwner | QFileDevice::ExeOwner);
    // The premise is verified, not assumed: on Windows the permissions only
    // toggle the read-only attribute of a directory, and files can still be
    // created in it. Where the directory stays writable the scenario does
    // not apply (nothing to degrade from) and is reported as skipped.
    const QString probePath =
        readOnly.filePath(QStringLiteral(".altawr-ro-probe"));
    bool writable = false;
    {
      QFile probe(probePath);
      writable = probe.open(QIODevice::WriteOnly);
    }
    if (writable) {
      QFile::remove(probePath);
    }
    if (writable) {
      QFile::setPermissions(readOnly.path(),
          QFileDevice::ReadOwner | QFileDevice::WriteOwner |
              QFileDevice::ExeOwner);
      std::printf("  live-history: the read-only project directory cannot "
                  "be established on this platform (the directory stays "
                  "writable) - the scenario is skipped\n");
    } else {
      AltawrRunoptRequest request = makeRequest();
      request.schematicPath = roPath;
      request.schematicText = schText;
      AltawrRunoptReport ignored;
      // The call goes first: the order of the two arguments of check() is
      // unspecified, and a message built before the call carried an empty
      // error.
      const bool ran = altawrRunOptimization(request, &ignored, &runError);
      check(ran,
            "live-history: a run in a read-only project directory succeeds: " +
                runError.toStdString());
      check(!QDir(readOnly.path() + QStringLiteral("/altawr-run")).exists(),
            "live-history: no altawr-run/ appears in a read-only directory");
      QFile::setPermissions(readOnly.path(),
          QFileDevice::ReadOwner | QFileDevice::WriteOwner |
              QFileDevice::ExeOwner);
    }
  }
  std::printf("  live-history paths: log+DB at <schematic dir>/altawr-run/, "
              "%llu evaluations dual-written, read-only dir degrades cleanly\n",
              static_cast<unsigned long long>(report.evaluations));
}


// ---- the variable-driven document mode (the A1 fix, the real-project
// regression): the Run dialog owns the OPTIMIZE VARIABLES of an AltAWR
// canonical JSON document. The REAL fixture is the Filt6resT2 mean
// document (test/altawr/filt6resT2_mean.altawr.json): the PHASE-3
// variable-form transcription of AWR schematic Filt554Res6sqT_CL — 9
// optimize variables over 29, 51 equations, the 241-point 520..568 MHz
// analysis grid. Exactly the document whose GUI run was impossible
// before this slice (anomaly A1).

void runVariableDrivenDocumentPreflight(const QString& canonicalPath)
{
  AltawrRunoptPreflight preflight;
  QString error;
  check(altawrPreflightCanonicalRunopt(canonicalPath, &preflight, &error),
        "varopt: the document pre-flight succeeds (" +
            error.toStdString() + ")");
  check(preflight.canonicalDocumentPath == canonicalPath,
        "varopt: the pre-flight carries the document path");
  check(preflight.variables.size() == 9,
        "varopt: the real Filt6resT2 mean document carries 9 optimize "
        "variables (got " +
            std::to_string(preflight.variables.size()) + ")");
  for(const AltawrRunoptVariable& variable : preflight.variables) {
    check(variable.variableDriven && variable.model == QLatin1String("VAR"),
          "varopt: every row is a variable-driven VAR row");
    const double mean = variable.minimumSi +
                        (variable.maximumSi - variable.minimumSi) / 2.0;
    check(variable.valueSiValid &&
              std::abs(variable.valueSi - mean) <=
                  1e-12 * std::abs(mean),
          "varopt: " + variable.parameter.toStdString() +
              " prefills mean(min,max) (the owner's standing mean-init "
              "rule)");
  }
  // The names and bounds of the real project (the AWR optimizer window),
  // spot-checked on the two variables the phase-3 report documents.
  const AltawrRunoptVariable* l11 = nullptr;
  for(const AltawrRunoptVariable& variable : preflight.variables) {
    if(variable.parameter == QLatin1String("L11")) l11 = &variable;
  }
  check(l11 != nullptr, "varopt: the document carries the L11 variable");
  if(l11 != nullptr) {
    check(l11->minimumSi == 0.0 && l11->maximumSi == 105.0 &&
              l11->valueSi == 52.5,
          "varopt: L11 binds the AWR bounds [0, 105] with the mean start "
          "52.5");
  }
  check(preflight.gridStartHz == 520.0e6 && preflight.gridStopHz == 568.0e6 &&
            preflight.gridPoints == 241,
        "varopt: the document's analysis grid is the AWR 520..568 MHz / "
        "241-point grid");
  check(!preflight.analysisNotice.isEmpty(),
        "varopt: the pre-flight names the variable-driven mode explicitly");
}

void runVariableDrivenDocumentFailFasts(const QString& workDir)
{
  const auto write = [&workDir](const char* name, const char* text) {
    const QString path = workDir + QLatin1String("/") + QLatin1String(name);
    QFile file(path);
    file.open(QIODevice::WriteOnly | QIODevice::Truncate);
    file.write(text);
    return path;
  };
  AltawrRunoptPreflight preflight;
  QString error;
  check(!altawrPreflightCanonicalRunopt(
            write("varopt_no_vars.json",
                  "{\"analysis\":{\"frequency_grid\":{\"type\":\"linear\","
                  "\"start_hz\":1e6,\"stop_hz\":2e6,\"points\":11}},"
                  "\"variables\":[{\"name\":\"a\",\"value\":{"
                  "\"type\":\"real\",\"unit\":\"none\",\"value\":1}}]}"),
            &preflight, &error),
        "varopt: a document without optimize variables fails fast");
  check(error.contains("no optimize variable"),
        "varopt: the no-axis failure names the reason");
  check(!altawrPreflightCanonicalRunopt(
            write("varopt_bad_grid.json",
                  "{\"analysis\":{\"frequency_grid\":{\"type\":\"linear\","
                  "\"start_hz\":2e6,\"stop_hz\":2e6,\"points\":11}},"
                  "\"variables\":[{\"name\":\"a\",\"value\":{"
                  "\"type\":\"real\",\"unit\":\"none\",\"value\":1},"
                  "\"optimization\":{\"optimize\":true,\"minimum\":{"
                  "\"type\":\"real\",\"unit\":\"none\",\"value\":0},"
                  "\"maximum\":{\"type\":\"real\",\"unit\":\"none\","
                  "\"value\":5}}]}"),
            &preflight, &error),
        "varopt: a degenerate analysis grid fails fast");
  check(!altawrPreflightCanonicalRunopt(
            write("varopt_bad_bounds.json",
                  "{\"analysis\":{\"frequency_grid\":{\"type\":\"linear\","
                  "\"start_hz\":1e6,\"stop_hz\":2e6,\"points\":11}},"
                  "\"variables\":[{\"name\":\"a\",\"value\":{"
                  "\"type\":\"real\",\"unit\":\"none\",\"value\":1},"
                  "\"optimization\":{\"optimize\":true,\"minimum\":{"
                  "\"type\":\"real\",\"unit\":\"none\",\"value\":5},"
                  "\"maximum\":{\"type\":\"real\",\"unit\":\"none\","
                  "\"value\":0}}]}"),
            &preflight, &error),
        "varopt: inverted bounds fail fast naming the variable");
  check(error.contains("a"), "varopt: the bounds failure names 'a'");
}

#if defined(ALTAWR_WITH_PAGMO)
// The real-document RUN through the dialog's orchestration path: 9
// optimize variables, the document input (grid overridden to a reduced
// window for the headless budget), the infeasible-point policy ON
// (Archipelago + the phase-3 guard semantics) and the live monitoring
// with the out-of-band best-S re-evaluation — the exact demo
// configuration, headless. Regression for anomaly A1: the variable-driven
// GUI run starts, completes its budget and reports the 9-variable best
// point.
void runVariableDrivenDocumentRun(const QString& canonicalPath,
                                  const QString& schematicPath)
{
  AltawrRunoptRequest request;
  request.schematicPath = schematicPath; // the run-directory anchor
  request.canonicalDocumentPath = canonicalPath;
  request.gridStartHz = 520.0e6;
  request.gridStopHz = 524.0e6;
  request.gridPoints = 21;
  // VSWR(1) < 1 on the reduced window: strictly positive at any real
  // point (the squared violation of an unattainable target), so the run
  // has improvements to find — the DB(|S21|) window of the demo goals is
  // already met at the mean start on this reduced grid (initial cost 0
  // leaves no strict improvement to publish).
  // The VSWR(1) family with the unattainable target 1: strictly positive
  // violation at any real point (VSWR >= 1), so the run has improvements
  // to find and publish (the squared violation drives the best-cost
  // ladder and the out-of-band best-S re-evaluation).
  AltawrRunoptGoal goal;
  goal.kind = AltawrRunoptGoalKind::Vswr;
  goal.db = false;
  goal.rowPort = 1;
  goal.columnPort = 1;
  goal.rule = AltawrRunoptRule::LessThan;
  goal.target = 1.0;
  goal.weight = 1.0;
  request.goals.append(goal);
  request.algorithm = QLatin1String("archipelago");
  request.maxEvals = 40;
  request.workers = 2;
  request.archIslands = 2;
  request.archGensPerBarrier = 1;
  request.archLocalAlgorithm = QLatin1String("de");
  request.infeasiblePenalty = true;
  request.monitor.enabled = true;
  request.monitor.everyEvaluations = 10;
  request.monitor.plotBestCost = true;
  request.monitor.plotSCurves = true;

  AltawrRunoptReport report;
  QString error;
  int snapshots = 0;
  bool liveSCurves = false;
  const bool ok = altawrRunOptimization(
      request, &report, &error, nullptr,
      [&snapshots, &liveSCurves](const AltawrMonitorSnapshot& snapshot) {
        ++snapshots;
        if(snapshot.hasSCurves && !snapshot.bestSCurves.points.isEmpty())
          liveSCurves = true;
        check(snapshot.evaluations > 0,
              "varopt live: the snapshot carries the committed count");
        check(snapshot.elapsedSeconds >= 0.0,
              "varopt live: the snapshot carries the elapsed time");
      });
  std::fprintf(stderr,
               "liveS=%d\\n",
               report.initialCost, report.bestCost,
               report.termination.toUtf8().constData(),
               int(report.evaluations), snapshots, int(liveSCurves));
  std::fflush(stderr);
  check(ok, "varopt: the variable-driven GUI run completes (" +
                error.toStdString() + ")");
  check(report.termination == QLatin1String("budget_exhausted"),
        "varopt: the run exhausts its budget (got " +
            report.termination.toStdString() + ")");
  check(report.evaluations == 40,
        "varopt: the run reports the full budget");
  // The best point carries the 9 variable values — the summary caps list
  // the fixed direct entries first (the relaxed canonical derivation) and
  // the variable axes last, so the assertion is the tail count.
  check(report.bestValuesSi.size() >= 9,
        "varopt: the best point carries the variable values (got " +
            std::to_string(report.bestValuesSi.size()) + ")");
  check(report.initialCost > 0.0 && std::isfinite(report.bestCost),
        "varopt: the run costs are finite");
  check(snapshots >= 2,
        "varopt live: the throttled publish produced snapshots (got " +
            std::to_string(snapshots) + ")");
  check(liveSCurves,
        "varopt live: the out-of-band best-S re-evaluation reached the "
        "snapshots (Archipelago carries no in-feed curves)");
}
#endif // ALTAWR_WITH_PAGMO

// The checkpoint variable identity across the binding modes (acceptance
// wave 3, 7-D2): the core-written canonical checkpoint carries the
// netlist VARIABLE name (element/parameter empty) and must resume through
// the canonical pre-flight, while the element-mode identity never matches
// a document pre-flight (a stale cross-mode rejection, not a crash).
void runCanonicalCheckpointIdentity()
{
  altawr::tools::OptCheckpoint checkpoint;
  checkpoint.algorithm = "grid";
  checkpoint.fstart_hz = 520.0e6;
  checkpoint.fstop_hz = 568.0e6;
  checkpoint.points = 151;
  altawr::tools::OptCheckpointGoal goal;
  goal.measurement = "|S(1,1)|";
  goal.rule = "equal";
  goal.target = 0.0;
  goal.weight = 1.0;
  goal.row_port = 1;
  goal.column_port = 1;
  goal.range_start_hz = 520.0e6;
  goal.range_stop_hz = 568.0e6;
  checkpoint.goals.push_back(goal);
  altawr::tools::OptCheckpointVariable variable;
  // The variable-driven spelling of the core writer: the netlist variable
  // name, element/parameter EMPTY.
  variable.netlist_variable = "w0";
  variable.minimum = 0.0;
  variable.maximum = 105.0;
  checkpoint.variables.push_back(variable);
  checkpoint.best_values.push_back(52.5);
  checkpoint.best_cost = 0.5;
  checkpoint.evaluations_consumed = 12;
  checkpoint.engine = "AwrClosedFormEngine";
  checkpoint.provenance_engine = "AwrClosedFormEngine";
  checkpoint.provenance_version = altawr::tools::kAltawrOptCheckpointVersion;
  checkpoint.run_id = "qucs-s-runopt";

  AltawrRunoptPreflight canonicalPreflight;
  AltawrRunoptVariable axis;
  axis.variableDriven = true;
  axis.model = QStringLiteral("VAR");
  axis.parameter = QStringLiteral("w0");
  axis.minimumSi = 0.0;
  axis.maximumSi = 105.0;
  canonicalPreflight.variables.append(axis);
  canonicalPreflight.schematicName = QStringLiteral("document.altawr.json");
  QString error;
  check(altawrCheckpointMatchesPreflight(checkpoint, canonicalPreflight,
                                         &error),
        "the core-written canonical checkpoint matches the document "
        "pre-flight: " + error.toStdString());

  AltawrRunoptPreflight elementPreflight;
  AltawrRunoptVariable elementAxis;
  elementAxis.componentName = QStringLiteral("L1");
  elementAxis.parameter = QStringLiteral("L");
  elementAxis.minimumSi = 0.0;
  elementAxis.maximumSi = 105.0;
  elementPreflight.variables.append(elementAxis);
  elementPreflight.schematicName = QStringLiteral("lpf_runopt.sch");
  QString elementError;
  check(!altawrCheckpointMatchesPreflight(checkpoint, elementPreflight,
                                          &elementError),
        "the canonical checkpoint never matches an element pre-flight "
        "(named mismatch, not a crash)");
}

// The Run dialog on a CANONICAL page keeps the DOCUMENT scope (5-D3): a
// stored state — the project setup file AND the QSettings last-used state,
// both carrying the element-mode LPF grid (100..1000 MHz / 91) — must not
// clobber the canonical document grid (520..568 MHz / 151), the .SP
// binding notice stays the variable-driven statement, and the ENGINE scope
// (budget, algorithm) still restores from the stored state.
void runDialogCanonicalPrefill(const QString& canonicalPath)
{
  AltawrRunoptPreflight preflight;
  QString error;
  check(altawrPreflightCanonicalRunopt(canonicalPath, &preflight, &error),
        "prefill: the document pre-flight succeeds (" +
            error.toStdString() + ")");
  const double docStart = preflight.gridStartHz;
  const double docStop = preflight.gridStopHz;
  const quint64 docPoints = preflight.gridPoints;
  check(docPoints >= 2, "prefill: the document grid is real");

  QTemporaryDir directory;
  check(directory.isValid(), "prefill: the temp directory is valid");
  const QString workPath = directory.filePath(QStringLiteral("page.sch"));
  { QFile f(workPath); f.open(QIODevice::WriteOnly); f.write(" "); }

  // The foreign stored state (the 5-D3 regression carrier): the element
  // grid + a distinctive budget, both as the project setup file and as
  // the QSettings last-used state.
  AltawrRunSettings foreign;
  foreign.gridStartHz = 100.0e6;
  foreign.gridStopHz = 1000.0e6;
  foreign.gridPoints = 91;
  foreign.goals = {defaultGoal()};
  foreign.algorithm = QStringLiteral("grid");
  foreign.maxEvals = 555;
  QString storeError;
  check(altawrStoreOptSetup(workPath, foreign, &storeError),
        "prefill: the foreign project setup stores: " +
            storeError.toStdString());
  QSettings settings(directory.filePath(QStringLiteral("laststate.ini")),
                     QSettings::IniFormat);
  altawrStoreRunSettings(settings, foreign);

  AltawrRunDialog dialog(preflight, workPath, &settings);
  AltawrRunoptRequest request;
  dialog.fillRequest(&request);
  check(request.gridStartHz == docStart && request.gridStopHz == docStop &&
            request.gridPoints == docPoints,
        "the canonical document grid survives BOTH stored states (the "
        "5-D3 fix)");
  check(request.canonicalDocumentPath == canonicalPath,
        "the canonical mode is intact in the prefilled request");
  check(request.maxEvals == 555,
        "the engine scope (budget) still restores from the stored state");
  check(request.algorithm == QStringLiteral("grid"),
        "the engine scope (algorithm) still restores");
  check(request.spAnalysis.isEmpty(),
        "the canonical page binds no .SP analysis (the document owns the "
        "grid)");
  auto *notice = dialog.findChild<QLabel *>(
      QStringLiteral("altawrAnalysisNotice"));
  check(notice != nullptr &&
            notice->text().contains(
                QStringLiteral("variable-driven document")),
        "the analysis notice keeps the variable-driven statement (got: " +
            (notice != nullptr ? notice->text() : QString())
                .toStdString() +
            ")");

  // The grid-scope fix on the canonical page: with the setup file removed,
  // the page-scoped QSettings fallback drives. A SAME-PAGE stamped state
  // restores the ENGINE scope (the budget) while the document grid stays
  // document-owned; a FOREIGN-page stamped state applies NOTHING (neither
  // the grid nor the budget — the certified defaults stay).
  QFile::remove(altawrOptSetupPath(workPath));
  {
    AltawrRunSettings samePage = foreign;
    altawrStampRunSettingsScope(samePage, workPath);
    altawrStoreRunSettings(settings, samePage);
    AltawrRunDialog sameDialog(preflight, workPath, &settings);
    AltawrRunoptRequest request;
    sameDialog.fillRequest(&request);
    check(request.gridStartHz == docStart && request.gridStopHz == docStop &&
              request.gridPoints == docPoints,
          "a same-page stored state never clobbers the document grid");
    check(request.maxEvals == 555,
          "a same-page stored state restores the engine scope (budget)");
    check(request.algorithm == QStringLiteral("grid"),
          "a same-page stored state restores the algorithm");
  }
  {
    AltawrRunSettings otherPage = foreign;
    otherPage.gridStartHz = 7.0e6;
    otherPage.gridStopHz = 8.0e6;
    otherPage.gridPoints = 17;
    const QString anchor = directory.filePath(QStringLiteral("other.sch"));
    { QFile f(anchor); f.open(QIODevice::WriteOnly); f.write(" "); }
    altawrStampRunSettingsScope(otherPage, anchor);
    altawrStoreRunSettings(settings, otherPage);
    AltawrRunDialog foreignDialog(preflight, workPath, &settings);
    AltawrRunoptRequest request;
    foreignDialog.fillRequest(&request);
    check(request.gridStartHz == docStart && request.gridStopHz == docStop &&
              request.gridPoints == docPoints,
          "a foreign-page state never touches the canonical grid");
    check(request.maxEvals == 200,
          "a foreign-page state applies no engine scope on a canonical "
          "page (the certified budget default stays)");
  }
}

// The kill-safe canonical checkpoint (acceptance wave 3, 13-D1/7-D2): a
// CANCELLED canonical run leaves a valid checkpoint next to the page (the
// core's optstate_out writer — before any GUI finish flow), the identity
// matches the document pre-flight, and a continued run with the carry
// ACCUMULATES the chain budget in the refreshed checkpoint.
void runCanonicalKillSafeCheckpointResume(const QString& canonicalPath)
{
  QTemporaryDir directory;
  check(directory.isValid(), "kill-safe: the temp directory is valid");
  const QString anchor = directory.filePath(QStringLiteral("page.sch"));
  { QFile f(anchor); f.open(QIODevice::WriteOnly); f.write(" "); }

  AltawrRunoptRequest request;
  request.schematicPath = anchor;
  request.canonicalDocumentPath = canonicalPath;
  request.gridStartHz = 520.0e6;
  request.gridStopHz = 524.0e6;
  request.gridPoints = 21;
  AltawrRunoptGoal goal;
  goal.kind = AltawrRunoptGoalKind::Vswr;
  goal.db = false;
  goal.rowPort = 1;
  goal.columnPort = 1;
  goal.rule = AltawrRunoptRule::LessThan;
  goal.target = 1.0;
  goal.weight = 1.0;
  request.goals.append(goal);
  request.algorithm = QStringLiteral("grid");
  request.maxEvals = 20;
  request.infeasiblePenalty = true;

  const std::size_t stopAfter = 2;
  AltawrRunoptReport stopped;
  QString error;
  check(altawrRunOptimization(request, &stopped, &error,
                              cancelAfterEvaluations(stopAfter)),
        "kill-safe: the cancelled canonical run returns cleanly (" +
            error.toStdString() + ")");
  check(stopped.termination == QLatin1String("cancelled"),
        "kill-safe: the canonical run stopped (got " +
            stopped.termination.toStdString() + ")");
  check(stopped.evaluations == stopAfter,
        "kill-safe: the canonical run stopped at the requested evaluation");

  // The CORE wrote the checkpoint at the orderly cancelled termination —
  // no GUI finish flow involved (a kill at this moment leaves the file).
  check(QFile::exists(altawrCheckpointPath(anchor)),
        "kill-safe: the core wrote the canonical checkpoint at the "
        "cancelled termination (optstate_out wiring)");
  altawr::tools::OptCheckpoint checkpoint;
  check(altawrLoadRunCheckpoint(anchor, &checkpoint, &error),
        "kill-safe: the canonical checkpoint parses: " +
            error.toStdString());
  check(checkpoint.evaluations_consumed == stopAfter,
        "kill-safe: the canonical checkpoint counts the consumed "
        "evaluations");
  check(!checkpoint.variables.empty() &&
            checkpoint.variables.front().element.empty(),
        "kill-safe: the canonical checkpoint spells the variable-driven "
        "identity (empty element)");

  // The identity matches the document pre-flight (the Continue gate).
  AltawrRunoptPreflight preflight;
  check(altawrPreflightCanonicalRunopt(canonicalPath, &preflight, &error),
        "kill-safe: the document pre-flight succeeds");
  check(altawrCheckpointMatchesPreflight(checkpoint, preflight, &error),
        "kill-safe: the core-written canonical checkpoint matches the "
        "document pre-flight: " + error.toStdString());

  // Continue with the carry: the refreshed checkpoint accumulates the
  // chain budget (evaluations_before_run wiring).
  AltawrRunoptRequest continuedRequest;
  continuedRequest.schematicPath = anchor;
  continuedRequest.canonicalDocumentPath = canonicalPath;
  check(altawrRequestFromCheckpoint(checkpoint, 40, &continuedRequest,
                                    &error),
        "kill-safe: the continue request reconstructs: " +
            error.toStdString());
  continuedRequest.priorEvaluations = checkpoint.evaluations_consumed;
  AltawrRunoptReport continued;
  continued.priorEvaluations = continuedRequest.priorEvaluations;
  check(altawrRunOptimization(continuedRequest, &continued, &error),
        "kill-safe: the continued canonical run completes (" +
            error.toStdString() + ")");
  check(continued.evaluations > 0,
        "kill-safe: the continued canonical run evaluated");
  altawr::tools::OptCheckpoint afterContinue;
  check(altawrLoadRunCheckpoint(anchor, &afterContinue, &error),
        "kill-safe: the continued run's checkpoint parses: " +
            error.toStdString());
  check(afterContinue.evaluations_consumed ==
            continued.priorEvaluations + continued.evaluations,
        "kill-safe: the refreshed checkpoint accumulates the chain budget "
        "(consumed " +
            std::to_string(afterContinue.evaluations_consumed) + ", want " +
            std::to_string(continued.priorEvaluations +
                           continued.evaluations) +
            ")");
}

// The live-page dataset generator (the project-graphs slice): the page
// trace spellings (dB21, VSWR1) computed from synthetic curves, byte
// conventions equal to the other live dataset writers.
void runLivePageDatasetText()
{
  AltawrRunoptSCurves curves;
  // Custom two-point curves with non-zero magnitudes on EVERY trace: the
  // dB columns of a zero magnitude are the documented negative infinity
  // (altawrSMagnitudeDb), which the live page generator names and refuses.
  AltawrRunoptSPoint first;
  first.frequencyHz = 520.0e6;
  first.s[AltawrS11Index] = {0.5, 0.0};
  first.s[AltawrS21Index] = {0.1, 0.0};
  first.s[AltawrS12Index] = {0.1, 0.0};
  first.s[AltawrS22Index] = {0.4, 0.0};
  AltawrRunoptSPoint second;
  second.frequencyHz = 568.0e6;
  second.s[AltawrS11Index] = {0.25, 0.0};
  second.s[AltawrS21Index] = {0.05, 0.0};
  second.s[AltawrS12Index] = {0.05, 0.0};
  second.s[AltawrS22Index] = {0.2, 0.0};
  curves.points = {first, second};
  check(curves.points.size() >= 2, "varopt live page: synthetic curves ready");
  QString text;
  QString error;
  check(altawrLivePageDatasetText(
            curves, {QLatin1String("dB21"), QLatin1String("VSWR1"),
                     QLatin1String("S(1,1)")},
            &text, &error),
        "varopt live page: the dataset builds (" + error.toStdString() +
            ")");
  check(text.startsWith(QLatin1String("<Qucs Dataset")),
        "varopt live page: the dataset spells the qucs header");
  check(text.contains(QLatin1String("<dep dB21 frequency>")),
        "varopt live page: the dB21 column binds the frequency axis");
  check(text.contains(QLatin1String("<dep VSWR1 frequency>")),
        "varopt live page: the VSWR1 column binds the frequency axis");
  check(text.contains(QLatin1String("<dep S(1,1) frequency>")),
        "varopt live page: the raw S column is complex");
  // The dB21 value of the first synthetic sample: |S21| = 0.1 -> exactly
  // -20 dB, spelled in the dataset's scientific convention (the same
  // datasetNumber the other live writers use).
  const double expected =
      20.0 * std::log10(std::abs(curves.points.first().s[AltawrS21Index]));
  check(expected == -20.0,
        "varopt live page: the fixture spells an exact dB value");
  check(text.contains(QLatin1String("-2.00000000000000000e+01")),
        "varopt live page: the dB21 value matches 20*log10(|S21|)");
  error.clear();
  check(!altawrLivePageDatasetText(curves,
                                   {QLatin1String("wombat")},
                                   &text, &error),
        "varopt live page: an unsupported trace fails fast");
  check(error.contains("wombat"),
        "varopt live page: the failure names the trace");
}

// Fixwave A (acceptance 6-D7): the live window cannot be destroyed while the
// worker publishes into it. Every close path - close() (the title-bar X,
// Alt+F4, WM_CLOSE) and reject() (Escape, the Close button's rejected signal)
// - is ignored until the worker has finished (setWorkerFinished(), the settle
// of altawrRunAsync; showFinalResults sets the same state). The worker-side
// gate (AltawrMonitorDialog::SinkGate) is nulled in the destructor, so a late
// publish is dropped instead of touching freed memory - the use-after-free
// the optimizer threads died of (0xC0000374, 3/3 on the M3 build).
void runMonitorDialogCloseGuard()
{
  AltawrMonitorSetup setup;
  setup.enabled = true;
  setup.updateSeconds = 0.0;
  auto gate = std::make_shared<AltawrMonitorDialog::SinkGate>();
  QPointer<AltawrMonitorDialog> dialog = new AltawrMonitorDialog(
      setup, QList<AltawrRunoptGoal>(), 1.0e6, 2.0e6, nullptr);
  dialog->setSinkGate(gate);
  QLabel* status = dialog->findChild<QLabel*>(
      QStringLiteral("altawrMonitorStatusLabel"));
  check(status != nullptr && !dialog->isWorkerFinished(),
        "close guard: a fresh window is in the running state");

  // close() while the worker publishes: refused, the window survives (the
  // window is delete-on-close: an accepted close would destroy it).
  dialog->close();
  QApplication::processEvents(QEventLoop::AllEvents, 50);
  check(!dialog.isNull(),
        "close guard: close() during the run does not close the window");
  dialog->reject();
  QApplication::processEvents(QEventLoop::AllEvents, 50);
  check(!dialog.isNull(),
        "close guard: reject() during the run does not close the window");
  dialog->setVisible(true);
  QApplication::processEvents(QEventLoop::AllEvents, 50);
  dialog->close();
  QApplication::processEvents(QEventLoop::AllEvents, 50);
  check(!dialog.isNull() && dialog->isVisible(),
        "close guard: a shown window stays shown on close() during the run");

  // The worker side reaches the window only through the gate.
  AltawrMonitorSnapshot snapshot;
  snapshot.evaluations = 5;
  snapshot.hasBest = true;
  snapshot.bestCost = 0.5;
  snapshot.finalFlush = true;
  AltawrMonitorDialog::publishThrough(gate, snapshot);
  QApplication::processEvents(QEventLoop::AllEvents, 50);
  check(gate->dialog == dialog.data(), "close guard: the gate points at the window");
  check(status != nullptr && status->text().contains(QStringLiteral("5")),
        "close guard: a gated publish reaches the window");

  // The worker finished: closing is allowed again and destroys the window.
  dialog->setWorkerFinished();
  check(dialog->isWorkerFinished(),
        "close guard: setWorkerFinished() ends the running state");
  dialog->close();
  QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QApplication::processEvents(QEventLoop::AllEvents, 50);
  check(dialog.isNull(),
        "close guard: after the worker finished close() destroys the window");
  check(gate->dialog == nullptr, "close guard: the destructor cleared the gate");
  // A late publish through the gate is dropped - it never touches freed memory.
  AltawrMonitorDialog::publishThrough(gate, snapshot);
  QApplication::processEvents(QEventLoop::AllEvents, 50);
  check(gate->dialog == nullptr,
        "close guard: a late publish after the destruction is dropped");
  std::fprintf(stderr, "close guard (6-D7): %d check(s) run, %d failure(s) so far\n",
               checks, failures);
  std::fflush(stderr);
}

namespace {

// The atomic publish of the fork's project files survives the short sharing
// violation of a real-time scanner (qucs-altawr-atomic.hpp): the replacing
// rename is retried while another handle keeps the target open without
// FILE_SHARE_DELETE, and succeeds once that handle is gone. A real error is
// returned at once.
void runAtomicPublishRetry()
{
  QTemporaryDir directory;
  check(directory.isValid(), "atomic publish: the temp directory is valid");
  if(!directory.isValid()) {
    return;
  }
  const QString targetPath = directory.filePath(QStringLiteral("setup.json"));
  const QString temporaryPath =
      directory.filePath(QStringLiteral("setup.json.tmp"));
  const auto write = [](const QString& path, const char* text) -> bool {
    QFile file(path);
    if(!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
      return false;
    }
    return file.write(text) == static_cast<qint64>(std::strlen(text));
  };
  std::error_code error;

  // 1) No holder: the rename replaces an existing file at once.
  check(write(targetPath, "old") && write(temporaryPath, "new"),
        "atomic publish: the files write");
  check(altawrRenameReplacing(altawrStdPath(temporaryPath),
                              altawrStdPath(targetPath), error) && !error,
        "atomic publish: the rename replaces an existing file");
  check(readText(targetPath) == QStringLiteral("new"),
        "atomic publish: the target carries the new bytes");

  // 2) A holder without FILE_SHARE_DELETE keeps the target for 150 ms.
  check(write(temporaryPath, "newer"),
        "atomic publish: the second temporary writes");
  QFile holder(targetPath);
  check(holder.open(QIODevice::ReadOnly),
        "atomic publish: the holder opens the target");
  bool published = false;
  std::error_code publishError;
  std::thread publisher([&]() {
    published = altawrRenameReplacing(altawrStdPath(temporaryPath),
                                      altawrStdPath(targetPath), publishError);
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  holder.close();
  publisher.join();
  check(published && !publishError,
        std::string("atomic publish: the rename succeeds past a transient "
                    "sharing violation: ") + publishError.message());
  check(readText(targetPath) == QStringLiteral("newer"),
        "atomic publish: the target carries the retried bytes");
  check(!std::filesystem::exists(altawrStdPath(temporaryPath)),
        "atomic publish: the temporary is gone after the publish");

  // 3) A real error is returned as is (a missing source): nothing to retry.
  error.clear();
  check(!altawrRenameReplacing(
            altawrStdPath(directory.filePath(QStringLiteral("missing.tmp"))),
            altawrStdPath(targetPath), error) && error,
        "atomic publish: a real error is returned, not retried away");
  std::printf("  atomic publish: replaces at once, waits out a 150 ms sharing "
              "violation%s, returns a real error\n",
              published ? "" : " (FAILED)");
}

// The headless guard against MODAL message boxes. The dialog code reports a
// named, non-fatal problem with QMessageBox::warning (a failed setup-file
// store; the deferred warning about an invalid setup file next to the
// schematic); offscreen nobody closes the box, and the test then waits in the
// nested event loop forever (seen once: a frozen gate for half an hour). Every
// message box is closed right after it is shown - through the event loop, so
// the caller's exec() returns exactly as it does after a human clicks OK -
// and its text is logged, which keeps the named problem visible.
class MessageBoxGuard : public QObject {
public:
  explicit MessageBoxGuard(QObject* parent) : QObject(parent) {}

protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if(event->type() == QEvent::Show && watched->isWidgetType()
        && watched->inherits("QMessageBox")) {
      auto* box = qobject_cast<QMessageBox*>(watched);
      if(box) {
        std::fprintf(stderr,
                     "  message box closed by the headless guard: [%s] %s\n",
                     box->windowTitle().toUtf8().constData(),
                     box->text().toUtf8().constData());
        std::fflush(stderr);
        QTimer::singleShot(std::chrono::milliseconds(0), box,
                           [box]() { box->reject(); });
      }
    }
    return QObject::eventFilter(watched, event);
  }
};

} // namespace

int main(int argc, char* argv[])
{
  qputenv("QT_QPA_PLATFORM", "offscreen");
  // Unbuffered test output: a crash must not swallow the checks already printed.
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::setvbuf(stderr, nullptr, _IONBF, 0);
  QApplication app(argc, argv);
  MessageBoxGuard messageBoxGuard(&app);
  app.installEventFilter(&messageBoxGuard);
  if(argc < 5) {
    std::fprintf(stderr, "usage: altawr_runopt_test <lpf_runopt.sch> "
                         "<lpf_opt.sch> <lpf_opt_bad.sch> "
                         "<lpf_lumped_ideal.sch> [lpf_runopt_dual.sch]\n");
    return 2;
  }
  const QString runoptPath = QString::fromLocal8Bit(argv[1]);
  const QString optPath = QString::fromLocal8Bit(argv[2]);
  const QString badPath = QString::fromLocal8Bit(argv[3]);
  const QString unmarkedPath = QString::fromLocal8Bit(argv[4]);
  const QString dualPath = argc > 5 ? QString::fromLocal8Bit(argv[5])
                                    : QString();
  // The real variable-driven document (the A1 regression fixture): the
  // Filt6resT2 mean canonical JSON (argv[6]).
  const QString varoptPath = argc > 6 ? QString::fromLocal8Bit(argv[6])
                                      : QString();
  if(!dualPath.isEmpty()) {
    runMultiAnalysis(dualPath);
  }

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
      runDialogScreenFitAndRegistry(preflight);
      runSolverBackendCombo(preflight);
      runGoalRangesDialog(preflight);
      runRegistryDrivenCombo(preflight);
    }
  }
  runMonitorDialogCadence();
  runMonitorDialogCloseGuard();
  runAlgorithmFailFasts();
  runAlgorithmPersistence();
  runAlgorithmSwitchChain();
  {
    AltawrRunoptPreflight reopenPreflight;
    QString reopenError;
    check(altawrPreflightRunopt(readText(runoptPath),
                                QLatin1String(RunoptFixtureName),
                                &reopenPreflight, &reopenError),
          "reopen: pre-flight succeeds");
    if(failures == 0) {
      runReopenSemantics(reopenPreflight, runoptPath);
    }
  }
#if defined(ALTAWR_WITH_NLOPT)
  runLuksanRuns(runoptPath);
#endif
  runHappyPath(runoptPath);
  runMultiGoal(runoptPath);
  runBudgetTerminated(runoptPath);
  runEditedGrid(runoptPath);
  runLiveHistoryPaths(runoptPath);
  runFailFasts(optPath, badPath, unmarkedPath, runoptPath);
  runGoalValidationFailFasts();
  runGoalWindowValidationFailFasts();
  runGoalRangesCostDivergence(runoptPath);
  runGoalRangesCheckpoint(runoptPath);
  runGoalRangesPersistence();
  runGoalRangesOptSetupFailFasts();
  runStopMidwayCheckpointResume(runoptPath);
  runCheckpointIdentityPairing(runoptPath);
  runStaleCheckpointFailFasts(runoptPath);
  runSettingsPersistenceRoundTrip();
  runSettingsScopePersistence();
  runRemoteSettingsPersistence();
  runRemoteOptSetupRoundTrip();
  runRemoteDialogRoundTrip(runoptPath);
  runRemoteEndpointProbe();
#if defined(ALTAWR_WITH_NLOPT)
  runRemoteFactoryBinding(runoptPath);
#endif
  runOptSetupRoundTrip();
  runOptSetupSixMeasurementKinds();
  runOptSetupFailFasts();
  runOptSetupFileFailFasts();
  runOptSetupPrecedence(runoptPath);
  runAtomicPublishRetry();
  runDbConversion();
  runDatasetWriter();
  runCurveCollectorFailFasts();
  runResultViewSmoke();
  runParallelConfigValidation();
  runMonitorAccumulatorThrottle();
  runMonitorDatasetWriter();
  runMonitorOffIsZeroOverhead(runoptPath);
  runMonitorLiveRunThrough(runoptPath);
  runMonitorDialogSmoke();
  runGoalVisMapping();
  runAcceptanceDryRun(runoptPath);
  runLivePageDatasetText();
  runCanonicalCheckpointIdentity();
  runVariableDrivenDocumentFailFasts(
      QFileInfo(runoptPath).absolutePath());
  if(!varoptPath.isEmpty()) {
  runVariableDrivenDocumentPreflight(varoptPath);
  runDialogCanonicalPrefill(varoptPath);
  runCanonicalKillSafeCheckpointResume(varoptPath);
#if defined(ALTAWR_WITH_PAGMO)
  runVariableDrivenDocumentRun(varoptPath, runoptPath);
#endif
  }

  // Test hygiene (the wave-3 kill-safe wiring): every direct run now
  // writes the optstate checkpoint next to its schematic path; the tests
  // that run against the real fixtures would leave those files behind.
  for(const QString& fixture : {runoptPath, optPath, badPath, unmarkedPath,
                                dualPath}) {
    if(!fixture.isEmpty()) QFile::remove(altawrCheckpointPath(fixture));
  }
  if(failures != 0) {
    std::printf("altawr_runopt_test: %d/%d checks FAILED\n", failures,
                checks);
    return 1;
  }
  std::printf("altawr_runopt_test: OK — %d checks passed "
              "(pre-flight .SP grid + Opt variables, in-process Grid run, "
              "multi-goal collection with per-goal costs, closed-loop "
              "import-back, budget termination, stop mid-way + checkpoint "
              "+ warm-started continuation, stale-checkpoint fail-fasts, "
              "QSettings run-settings persistence, per-project optsetup "
              "persistence (byte-stable round trip, six certified "
              "measurement kinds, strict fail-fasts, atomic store, prefill "
              "precedence project > QSettings > defaults, corrupt-file "
              "warning, save -> reopen -> identical-plan chain), fail-fasts "
              "incl. per-row goal validation, W-G-2 per-goal windows/"
              "exponent/slope (window gate + named fail-fasts, restricted-"
              "window and minimax/slope/normalized cost divergence, "
              "defaults equivalence, checkpoint members + Continue restore, "
              "QSettings/optsetup round trips + legacy defaults), before/"
              "after S curves vs the engine, dB conversion, dataset writer, "
              "results-view smoke with goal visualization, registry-driven "
              "algorithm surface (combo == available registry entries, "
              "per-algorithm parameter panel + mbh round trip, legacy "
              "numeric/old-file loads, mbh/P_total/name fail-fasts, "
              "checkpoint resume + algorithm switch chain), "
              "G1 goal->visual mapping (kind->panel, rule->style, legend "
              "labels, target lines incl. sloped and explicit windows, "
              "panel-unit conversion, clamped VSWR/angle samples, panel "
              "dataset builder), acceptance dry-run (cost curve vs "
              "committed evaluations, goal target coordinates on the run's "
              "goal panels, live window with goal chips))\n",
              checks);
  return 0;
}

/***************************************************************************
                           qucs-altawr-runopt.hpp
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

// Pure QtCore orchestration of the "File -> Run AltAWR optimization..."
// action: pre-flight checks on the current schematic text, the in-process
// export -> altawr core optimize -> patched-JSON run, and the import-back
// plan against the current schematic. GUI-free on purpose (exercised by the
// altawr_runopt_test ctest); only the thin QAction wiring in QucsApp and the
// code-built AltawrRunDialog touch widgets.

#ifndef QUCS_ALTAWR_RUNOPT_HPP
#define QUCS_ALTAWR_RUNOPT_HPP

#include "qucs-altawr-canonical.hpp"
#include "qucs-altawr-monitor.hpp"
#include "qucs-altawr-resultplot.hpp"

#include <QList>
#include <QString>
#include <QStringList>
#include <functional>
#include <memory>

#include <tools/opt_checkpoint.hpp>

// One Opt-marked parameter of the current schematic, with the bounds spelled
// in its Opt marking. Everything is in the parameter's display unit ("8 nH")
// except the *Si doubles, which are SI.
//
// The variable-driven extension (qucs_s nb/varopt-run-dialog, the A1 fix):
// variableDriven = true marks an OPTIMIZE VARIABLE of an AltAWR canonical
// JSON document (the AWR VAR model, the core's PR #112 variable-driven
// optimization) instead of an element parameter of the schematic. For a
// variable-driven entry componentName stays empty, model is "VAR" and
// parameter carries the variable name; the bounds are the document's SI
// optimization bounds and valueSi is the MEAN of the bounds (the owner's
// standing mean-init rule) — the run rewrites the document's variable
// nominals to the same means, so the dialog prefill and the actual start
// point agree.
struct AltawrRunoptVariable {
  QString componentName;   // "L1"
  QString model;           // "L" / "C" / "R" / "MLIN" / "VAR"
  QString parameter;       // "L" / "C" / "R" / "W" / the variable name
  QString unitSuffix;      // "H" / "F" / "Ohm" / "m" / "" (variables)
  QString valueText;       // current property spelling, e.g. "15.53 nH"
  bool valueSiValid = false;
  double valueSi = 0.0;    // current value in SI (when valueSiValid)
  QString minimumText;     // Opt minimum spelling, e.g. "8 nH"
  QString maximumText;     // Opt maximum spelling, e.g. "30 nH"
  double minimumSi = 0.0;
  double maximumSi = 0.0;
  bool variableDriven = false; // canonical optimize variable (see above)
};

// One .SP analysis of the current schematic (the multi-.SP extension,
// mirroring the AWR project tree: several .SP definitions may exist side by
// side; each becomes a separately selectable analysis). The grid fields are
// the analysis's own sweep (the preflight grid of the SELECTED analysis is
// what AltawrRunoptPreflight::grid* carries).
struct AltawrRunoptAnalysis {
  QString name; // the .SP component name, e.g. "SP1"
  double gridStartHz = 0.0;
  double gridStopHz = 0.0;
  quint64 gridPoints = 0;
};

// The pre-flight result: the SELECTED .SP analysis grid of the current
// schematic plus every Opt-marked parameter (in schematic order). The
// multi-.SP extension adds the full analysis list, the selection and the
// explicit notice («analysis 'X' selected of N» — never a silent choice).
struct AltawrRunoptPreflight {
  QString schematicName;   // as spelled in errors
  double gridStartHz = 0.0;
  double gridStopHz = 0.0;
  quint64 gridPoints = 0;
  // Multi-.SP extension: every .SP analysis of the schematic in document
  // order; selectedAnalysis is the name the run binds (the stored setup
  // preference when it matches one of the analyses, else the first); the
  // grid fields above are the selected analysis's grid. analysisNotice is
  // the human-readable binding statement for the dialog/preflight output.
  QList<AltawrRunoptAnalysis> analyses;
  QString selectedAnalysis;
  QString analysisNotice;
  QList<AltawrRunoptVariable> variables;
  // The variable-driven document mode (the A1 fix, qucs_s
  // nb/varopt-run-dialog): non-empty when the pre-flight describes an AltAWR
  // canonical JSON document's OPTIMIZE VARIABLES instead of the schematic's
  // element Opt marks. The path names the document the run consumes
  // (config.canonical input); the grid fields above carry the document's
  // analysis grid. Empty = the element-marking mode (bit-identical legacy).
  QString canonicalDocumentPath;
};

// Pre-flight of the Run AltAWR optimization: detects the .SP analyses and
// enumerates the Opt-marked parameters of the current schematic text.
// preferredAnalysis is the stored setup's .SP selection (empty = the
// default first analysis; a name that matches none of the schematic's
// analyses falls back to the first — the notice names the fallback).
// Fails fast (returns false with *error naming the schematic and, where
// applicable, the component) when
//   - the schematic has no Components section, no .SP analyses, a
//     non-linear sweep, noise or characteristic-values output enabled on
//     ANY of them (the bridge export certifies every record), or a
//     degenerate grid (unparsable start/stop/points, start <= 0,
//     stop < start, fewer than two points);
//   - no component carries an Opt marking;
//   - a marking is malformed, unbounded, unsupported for its component, or
//     the current value lies outside the marking's bounds.
// The exported .SP properties must follow the certified profile (a
// fork-saved .SP record: Type/Start/Stop/Points in property positions 0..3).
bool altawrPreflightRunopt(
    const QString& schText, const QString& schematicName,
    AltawrRunoptPreflight* out, QString* error,
    const QString& preferredAnalysis = QString());

// Pre-flight of the variable-driven document mode (the A1 fix, qucs_s
// nb/varopt-run-dialog): reads an AltAWR canonical JSON document and
// collects its OPTIMIZE VARIABLES (the core's PR #112 variable-driven
// optimization surface) into the same pre-flight shape the element-marking
// mode produces, so the Run dialog owns the variable-driven form with no
// second code path: the variable table lists the optimize variables
// (name / mean(min,max) / min / max — the owner's standing mean-init rule),
// the grid group pre-fills from the document's analysis grid, and the run
// consumes THE DOCUMENT (request.canonicalDocumentPath). Fails fast
// (returns false with *error naming the file and field) when the file is
// unreadable, not canonical JSON, carries no optimize variable, or its
// analysis grid is degenerate. Pure; shared by the Run slot's document
// picker and the headless altawr_runopt_test.
bool altawrPreflightCanonicalRunopt(const QString& canonicalPath,
                                    AltawrRunoptPreflight* out,
                                    QString* error);

// The goal rule of a goal row (AWR goal relations).
enum class AltawrRunoptRule {
  Equal,       // penalize |M - target| (AWR equal-type goal)
  LessThan,    // penalize max(0, M - target)
  GreaterThan, // penalize max(0, target - M)
};

// The measurement family of a goal row. The dB checkbox of the row turns the
// magnitude families into their DB spellings; the angle family has no dB
// form. The altawr core kinds behind them: SMagnitude -> |S(i,j)| /
// DB(|S(i,j)|), Vswr -> VSWR(i) / DB(VSWR(i)), Angle -> Ang(S(i,j)).
enum class AltawrRunoptGoalKind {
  SMagnitude, // |S(i,j)| magnitude (dB checkbox -> DB(|S(i,j)|))
  Vswr,       // VSWR(i) (dB checkbox -> DB(VSWR(i))); column port unused
  Angle,      // Ang(S(i,j)) in radians (no dB form)
};

// One goal of the run (the multi-goal extension of the Goal section). Ports
// are one-based S(i,j) matrix indices; the VSWR family reads |S_row,row| and
// ignores columnPort exactly like AWR ignores the second VSWR argument.
//
// The per-goal window/exponent/slope members (the W-G-2 goal-ranges slice,
// additive): the goal window defaults to the whole run grid (the historical
// behavior; hasFrequencyRange false keeps every certified request shape
// unchanged), the exponent defaults to the squared L = 2, and the slope and
// normalized-difference flags default to off. When set they lift 1:1 onto
// the e2e core's E2eGoalConfig fields of the same names (range_start_hz/
// range_stop_hz/norm/sloped_target/target_stop/normalized_difference), whose
// optimizer semantics are golden-verified: the target interpolates linearly
// from target to targetStop over the goal window (AWR AddGoal yStart/yStop,
// targetStop == target degenerates to the flat case), and L <= 0 selects the
// minimax aggregation instead of the squared mean.
struct AltawrRunoptGoal {
  AltawrRunoptGoalKind kind = AltawrRunoptGoalKind::SMagnitude;
  bool db = false;
  quint32 rowPort = 1;
  quint32 columnPort = 1;
  AltawrRunoptRule rule = AltawrRunoptRule::Equal;
  double target = 0.0;
  double weight = 1.0;
  bool slopedTarget = false; // target interpolates to targetStop over the window
  double targetStop = 0.0;   // target at the goal window stop (sloped only)
  bool normalizedDifference = false; // e = 50*|(M-T)/T| (MWO Normalized Diff)
  bool hasFrequencyRange = false;    // false = the whole run grid
  double rangeStartHz = 0.0;         // goal window start (hasFrequencyRange)
  double rangeStopHz = 0.0;          // goal window stop (hasFrequencyRange)
  int norm = 2;                      // AWR exponent L; L <= 0 = minimax
};

// Validates the goal rows before any run: fail-fast per row (the error names
// the one-based row number) when the ports are zero, the target is not a
// finite number, the weight is not a positive finite number, the explicit
// goal window (when present) is not a finite start <= stop pair, the sloped
// stop target is not finite, or (defense in depth) the list is empty. The
// messages mirror the core's own objective validation wording. Pure; shared
// by the dialog and the orchestration.
bool altawrValidateRunoptGoals(const QList<AltawrRunoptGoal>& goals,
                               QString* error);

// The W-G-2 goal-window gate: a goal window — the explicit per-goal range
// or the run grid itself — must select at least one run-grid point (the
// core measures no interpolation and fails the evaluation with "goal N:
// frequency range contains no result points"; this gate mirrors the message
// before any work happens). Returns false with *error naming the one-based
// goal. Pure; shared by the orchestration's run gate and the setup-file
// parse.
bool altawrGoalWindowSelectsGridPoints(const AltawrRunoptGoal& goal,
                                       int goalIndex, double gridStartHz,
                                       double gridStopHz, QString* error);

// The e2e core measurement kind of a goal row: the dB checkbox turns the
// magnitude families into their DB kinds; the angle family has no dB form.
// The single source of truth for the certified kind mapping — shared by the
// orchestration, the checkpoint writer and the project setup file.
altawr::tools::E2eGoalKind altawrRunoptGoalCoreKind(const AltawrRunoptGoal& goal);

// The goal row of an e2e core measurement kind: the parse-back mapping of the
// checkpoint and the project setup file. Maps the certified kind onto the
// dialog's family (+ dB flag); the unwrapped angle normalizes onto the plain
// angle family exactly like a continued checkpoint run does. Ports and the
// rest of the row stay caller-owned (the measurement spelling parses them).
void altawrGoalFromCoreKind(altawr::tools::E2eGoalKind kind,
                            AltawrRunoptGoal* out);

// The optimization algorithm identity: the CANONICAL core registry spelling
// ("grid", "random", "nlopt_ln_sbplx", "multistart", "archipelago",
// "nlopt_GN_MLSL_LDS", "nlopt_LD_CCSAQ", "nlopt_LD_LBFGS", "nlopt_LD_VAR1",
// "nlopt_LD_VAR2", "pagmo_sga", "pagmo_sade", "pagmo_de1220", "pagmo_mbh").
// This is the exact vocabulary the altawr core's algorithm registry, the
// checkpoint files and the project setup file already use, so the Run
// dialog combo, the persisted states and the files all speak one language
// and a NEW core-certified algorithm appears in the combo automatically —
// no fork-side hardcoded list can go stale (the registry-driven combo is
// the W-J UI overhaul).

// One per-algorithm tunable descriptor: the fork's Qt view of the core
// registry's E2eAlgorithmParam. The bounds mirror the core's own validation
// gates verbatim; the core's fail-fasts stay the authority and the dialog
// validation mirrors them.
struct AltawrRunoptAlgorithmParam {
  enum class Type { Uinteger, Real, Choice, UintList };
  QString key;         // the E2eConfig member spelling, e.g. "multistart_k"
  QString label;       // the human row label
  Type type;
  double defaultValue = 0.0;
  double minimum = 0.0; // inclusive; Real exclusions spelled in meaning
  double maximum = 0.0; // inclusive
  QStringList choices;  // the certified spellings (Choice)
  QString meaning;      // one-line semantics (the row tooltip)
};

// One entry of the certified algorithm registry of THIS build: the combo
// label, the canonical name, the compiled-in flag, the executor flag (the
// multistart/archipelago P_total worker surface) and the per-algorithm
// tunable descriptors. The list IS the core's e2eAlgorithmRegistry() —
// the same surface the CLI --algorithm renders — in the core's recommended
// menu order.
struct AltawrRunoptAlgorithmEntry {
  QString name;
  QString label;
  QString library;                // "" = always compiled in; "nlopt"/"pagmo"
  bool available = false;         // compiled into this build
  bool executor = false;          // workers/P_total surface applies
  bool recommendedDefault = false;
  QList<AltawrRunoptAlgorithmParam> params;
};

// The certified algorithm registry of this build (every certified entry,
// available or not — availability gates the combo listing).
QList<AltawrRunoptAlgorithmEntry> altawrRunoptAlgorithmEntries();

// The default algorithm name of this build: the registry's recommended
// default when compiled in (NLopt LN_SBPLX), else the first available entry.
QString altawrRunoptDefaultAlgorithmName();

// True when the name is a certified registry name (the build availability
// is NOT required: a stored state may name an algorithm this build does
// not compile, and the load must stay possible).
bool altawrIsCertifiedAlgorithmName(const QString& name);

// Everything the one-click run needs besides the dialog inputs.
struct AltawrRunoptRequest {
  QString schematicPath;  // the saved .sch file (the export input)
  QString schematicText;  // the same file's text (the import-back reference)
  // The variable-driven document mode (the A1 fix): non-empty when the run
  // consumes an AltAWR canonical JSON document (its OPTIMIZE VARIABLES are
  // the optimization axes) instead of the bridge export of the schematic.
  // The document is copied into the run's temporary directory untouched
  // (the original file is never written), the dialog grid overrides the
  // document's analysis grid exactly like the element-mode grid override,
  // every optimize variable's nominal is set to mean(min,max) (the owner's
  // standing mean-init start rule), and the import-back plan is skipped
  // (the driven parameter values of the patched document do not map onto
  // the schematic's component properties 1:1). Empty = the element mode
  // (bit-identical legacy).
  QString canonicalDocumentPath;
  // The additive infeasible-point policy (the core's
  // E2eConfig::infeasible_penalty): price domain-infeasible / engine-failed
  // evaluations as total-reflection penalty records instead of terminating
  // the run (the phase-3 guard semantics). Default false = the certified
  // terminal behavior (bit-identical legacy).
  bool infeasiblePenalty = false;
  // Frequency grid of the run: the evaluation grid of the exported canonical
  // JSON is overridden with these values when they differ from the exported
  // .SP grid. A goal whose window is not explicit covers the whole grid.
  double gridStartHz = 0.0;
  double gridStopHz = 0.0;
  quint64 gridPoints = 0;
  // The .SP analysis the run binds (multi-.SP extension, the AWR binding
  // model): the exact .SP component name ("" = the default first analysis).
  // Forwarded onto the e2e core's E2eConfig::sp_analysis verbatim; the core
  // rebinds the run grid to the selected analysis's grid and the summary
  // reports the binding. A stored name that no longer matches the schematic
  // fails the run with the core's named error — the dialog only offers
  // existing names, so this guards non-dialog callers.
  QString spAnalysis;
  // The goal rows of the run, in table order. An empty list fails fast
  // (the dialog always fills at least one row; the historical single
  // |S(1,1)| equal / target 0 default is its first row).
  QList<AltawrRunoptGoal> goals;
  // The algorithm of the run: the canonical registry name (see above).
  // The run gate fail-fasts on a name that is not certified or not
  // compiled into this build, exactly like the core's own gates.
  QString algorithm = QStringLiteral("grid");
  quint64 maxEvals = 200;
  // Warm start (checkpoint resume, checkpoint extension): one SI value per
  // Opt-marked variable in pre-flight order; non-empty overrides every
  // variable's start (the checkpoint best point). Empty = the historical
  // starts at the imported nominals.
  QList<double> initialValuesSi;
  // The parallel-execution configuration (run-monitor configuration slice,
  // additive): forwarded verbatim onto the e2e E2eConfig. All defaults are
  // the certified e2e defaults, so a dialog that never opened the new
  // section runs byte-identically to the pre-slice behavior.
  quint64 workers = 1;          // multistart/archipelago ParallelExecutor P
  quint64 freqThreads = 1;      // engine frequency parallelism
  // The MNA solver backend bound to the run (sparse-default REV 2, one
  // backend per run): "" = the runtime default chain (klu > openblas >
  // eigen > own over the compiled-in backends; sparse first per the
  // approved direction), otherwise an exact registry name ("own",
  // "eigen", "openblas", "klu"). A name that is not compiled into this
  // build fails the named validation; the run's provenance carries
  // solver=<token> of the bound backend.
  QString solverBackend;
  quint64 multistartK = 4;      // multistart start count
  QString multistartLocalAlgorithm = QStringLiteral("LN_SBPLX");
  quint64 multistartSeed = 0;   // multistart master seed
  quint64 archIslands = 4;      // archipelago island count I (>= 2)
  quint64 archGensPerBarrier = 5;
  QString archLocalAlgorithm = QStringLiteral("de");
  QList<quint64> archPopSizes;  // empty = the default 20 per island
  quint64 archSeed = 0;         // archipelago master seed
  quint64 pagmoSeed = 0;        // pagmo kernels master seed (32-bit range)
  // The W-P population knob (registry-driven): forwarded onto the core's
  // E2eConfig::pagmo_population for EVERY pagmo algorithm (the certified
  // default 20 reproduces the pre-field runs bitwise; the per-kernel
  // minimums are the adapter gates: de >= 5, pso_gen >= 1, sga >= 2,
  // sade/de1220 >= 7).
  quint64 pagmoPopulation = 20;
  // The §5.1 MBH-restart surface (registry-driven, additive): consumed only
  // when algorithm == "pagmo_mbh"; every other algorithm ignores these
  // fields and keeps its byte-identical legacy behavior. The defaults are
  // the certified e2e defaults, so a dialog that never touched the mbh rows
  // runs byte-identically to the pre-slice behavior.
  QString mbhInnerAlgorithm = QStringLiteral("de");
  quint64 mbhInnerGenerations = 1;
  quint64 mbhStop = 5;
  double mbhPerturb = 0.01;
  // The remote worker dispatch (parallel-remote GUI slice, architecture
  // section 5.2): disabled by default — the core's remote_backend_factory
  // stays unset and every algorithm runs its byte-identical local path.
  // Enabled with a non-empty endpoint list binds the run onto
  // altawr::remote::makeRemoteBackendFactory(endpoints, options) exactly
  // like the refbench CLI --remote path (the e2e core honors the factory
  // for the multistart/archipelago executor algorithms; the run token
  // follows the CLI convention: the run id, "qucs-s-runopt").
  bool remoteEnabled = false;
  QStringList remoteEndpoints;  // "host:port" rows, Endpoint::parse spellings
  // The resume provenance chain (algorithm-composable Continue, the W-A
  // core's E2eConfig::algo_chain contract): the checkpoint's recorded chain
  // when present, else the single recorded algorithm — seeded only by
  // altawrRequestFromCheckpoint (the Continue flow). Empty for fresh runs
  // (the core field stays unset: byte-identical legacy behavior). Pure
  // provenance: runE2e appends the resumed run's algorithm, so the resumed
  // summary and the next checkpoint record the whole execution order.
  QStringList resumeAlgoChain;
  // The checkpoint a continued run resumes from (fixwave C, acceptance
  // 13-D2/7-D3): forwarded onto E2eConfig::resume_checkpoint, so the CORE
  // pairs the checkpoint with the run's variables BY NAME - the stale gate
  // and the warm start both (checkpointBestValuesInVariableOrder). A
  // checkpoint at rest lists its variables in the canonical identity order
  // while the schematic pre-flight and the run enumerate them in document
  // order; every positional pairing of the two crossed the axes. Set only by
  // altawrRequestFromCheckpoint; empty for fresh runs.
  std::shared_ptr<const altawr::tools::OptCheckpoint> resumeCheckpoint;
  // The budget carry-over of a continued run (the Continue flow): the
  // evaluations_consumed of the resumed checkpoint, forwarded onto
  // E2eConfig::evaluations_before_run so the kill-safe optstate checkpoint
  // the core writes accumulates the whole chain exactly like the GUI's own
  // report (priorEvaluations) always did. Zero for fresh runs
  // (byte-identical legacy).
  quint64 priorEvaluations = 0;
  // The live monitoring configuration (run-monitor extension); disabled by
  // default (zero overhead: no core monitor callback is set).
  AltawrMonitorSetup monitor;
};

// Validates the parallel-execution and live-monitoring configuration of a
// request against the altawr core's named rules (the run-monitor
// configuration slice, the surfaces registry-driven since the W-J UI
// overhaul): the algorithm must be a certified registry name compiled into
// this build, worker/frequency-thread positivity and the P_total rule
// (freq_threads <= workers on the registry's executor algorithms), the
// multistart k/local-algorithm set, the archipelago island/generation/
// local-algorithm/population-list rules, the 32-bit pagmo seed range (the
// registry's pagmo-library algorithms), the mbh restart gates (inner
// kernel set, inner generations >= 1, stop >= 1, perturb in (0, 1]; the
// exact adapter fail-fast wordings), the remote-worker section (enabled
// implies at least one endpoint; every endpoint parses as host:port) and
// the monitoring setup. Pure; shared by the dialog and the orchestration.
bool altawrValidateParallelConfig(const AltawrRunoptRequest& request,
                                  QString* error);

// Validates the remote-worker endpoint list: every entry must parse as
// host:port (the core Endpoint::parse rules: IPv6 literals bracketed, an
// empty host defaults to loopback, a numeric port). Returns false with a
// named error on the first malformed entry; an empty list is NOT an error
// here (the enabled-implies-non-empty rule lives in the request validation,
// where it belongs contextually). Pure; shared by the request validation,
// the persisted-state loading and the dialog's probe.
bool altawrValidateRemoteEndpoints(const QStringList& endpoints,
                                   QString* error);

// One schematic value the run wants to replace: the full AltawrValueUpdate
// of the import-back plan (component name, property name and position, the
// expected model, the old property spelling and the new spelling with unit),
// so the caller can apply the same plan the manual import action uses.
using AltawrRunoptChange = AltawrValueUpdate;

// One per-goal cost of the finished run (mirrors the e2e summary's goal
// report; the total bestCost is the exact sum of these costs).
struct AltawrRunoptGoalCost {
  QString measurement; // canonical AWR spelling, e.g. "DB(|S(2,1)|)"
  QString rule;        // "equal" / "less_than" / "greater_than"
  double target = 0.0;
  double weight = 1.0;
  double cost = 0.0;
};

// The run result for the report dialog.
struct AltawrRunoptReport {
  QString engine;            // evaluation backend, e.g. "AwrClosedFormEngine"
  QString algorithm;         // e2e algorithm name, e.g. "grid" /
                             // "nlopt_ln_sbplx"
  QString termination;       // e.g. "grid_exhausted" / "budget_exhausted"
  QString terminationDetail; // adapter detail (may be empty)
  double initialCost = 0.0;
  double bestCost = 0.0;
  quint64 evaluations = 0;
  QList<AltawrRunoptGoalCost> goalCosts;      // per-goal costs, in goal order
  // The goal definitions of the run, in goal order (the G1 goal-visualization
  // slice): the results view and the live window's final panel draw each
  // goal's target line over the goal's own window (the explicit per-goal
  // range when set, else the run grid below). Filled by the orchestration
  // from the request; empty only for reports built outside a run (tests).
  QList<AltawrRunoptGoal> goals;
  double gridStartHz = 0.0; // the run grid the implicit goal windows cover
  double gridStopHz = 0.0;
  QList<AltawrRunoptChange> changes;          // old -> new, with units
  QList<AltawrUnmatchedElement> unmatched;    // elements that could not apply
  // The initial-value and best-value S curves of the run, evaluated on the
  // run grid through the run's engine (the "AltAWR optimization results"
  // view plots them). Empty when the collection failed; curvesError then
  // carries the named failure message and the rest of the report stays
  // complete.
  AltawrRunoptSCurves curvesBefore;
  AltawrRunoptSCurves curvesAfter;
  QString curvesError;
  // The best point of the run in SI, one value per Opt-marked variable, in
  // the core summary's (canonical identity) order - bestValueIdentities
  // names the variable of every entry. Pair by identity, never by position:
  // the pre-flight lists the same variables in document order.
  QList<double> bestValuesSi;
  QStringList bestValueIdentities;  // parallel to bestValuesSi (the identity
                                    // key of each value: "L1.L", or the netlist
                                    // alias of a variable-driven axis)
  // Evaluations consumed by earlier run(s) a continued run resumed from
  // (checkpoint "Continue AltAWR optimization..."); zero for fresh runs.
  // The report dialog shows the accumulation; the checkpoint writer adds it
  // into the stored evaluations_consumed.
  quint64 priorEvaluations = 0;
};

// One-click run: exports the saved schematic as canonical JSON (bridge
// export), runs the altawr e2e chain in-process (import -> optimize -> patch
// the optimized values into a patched canonical JSON; nothing outside the
// temporary directory is written), and plans the import-back of the patched
// values against the current schematic text. Returns false with *error
// naming the problem; the schematic is never touched by this function.
bool altawrRunOptimization(const AltawrRunoptRequest& request,
                           AltawrRunoptReport* report, QString* error);

// The cooperative-cancellation overload (Stop + checkpoint extension): the
// hook is checked between optimizer evaluations (a running evaluation is
// never interrupted). A true return ends the run cleanly with the
// termination "cancelled" while the best point found so far still reaches
// the report and the import-back plan. An empty hook reproduces the plain
// overload exactly.
bool altawrRunOptimization(const AltawrRunoptRequest& request,
                           AltawrRunoptReport* report, QString* error,
                           const std::function<bool()>& cancelled);

// The live-monitoring overload (run-monitor extension): adds the monitor
// sink the throttled snapshots are delivered to. The sink is invoked on the
// thread running this function, once per publish point of the accumulator
// (every AltawrMonitorSetup::everyEvaluations committed evaluations, plus
// the final flush) — the caller marshals to the GUI thread. When
// request.monitor.enabled is false no core monitor callback is set at all
// (zero overhead beyond the callback absence) and the sink is never
// invoked. A sink that throws is swallowed by the throttling layer:
// plotting is auxiliary and never stops the optimization.
using AltawrMonitorSink = std::function<void(const AltawrMonitorSnapshot&)>;
bool altawrRunOptimization(const AltawrRunoptRequest& request,
                           AltawrRunoptReport* report, QString* error,
                           const std::function<bool()>& cancelled,
                           const AltawrMonitorSink& monitorSink);

// The checkpoint file of a schematic, written next to it:
// <schematic>.altawr.optstate.json.
QString altawrCheckpointPath(const QString& schematicPath);

// Serializes the stopped-run state of a finished (cancelled or
// budget-terminated) run into the checkpoint file next to the schematic:
// goals (kinds/rule/target/weight/ports), the run grid, the algorithm, the
// variable bounds (element/parameter/min/max SI plus the Opt display
// spellings), the best point so far, the evaluations consumed (the run's
// evaluations plus priorEvaluations of resumed runs), engine/provenance and
// the altawr version. Atomic publish; fails fast naming the path.
bool altawrWriteRunCheckpoint(const QString& schematicPath,
                              const AltawrRunoptRequest& request,
                              const AltawrRunoptPreflight& preflight,
                              const AltawrRunoptReport& report,
                              quint64 priorEvaluations, QString* error);

// Loads and parses the checkpoint next to the schematic. Returns false with
// a named error when the file is missing or malformed (the caller decides
// whether that enables "Continue AltAWR optimization...").
bool altawrLoadRunCheckpoint(const QString& schematicPath,
                             altawr::tools::OptCheckpoint* out, QString* error);

// True when a valid checkpoint file exists next to the schematic (the file
// parses strictly). Used for the Continue action's availability.
bool altawrHasValidCheckpoint(const QString& schematicPath);

// Pre-flight of a stale checkpoint against the current schematic's
// pre-flight: the variable set (paired BY IDENTITY, never by position: the
// checkpoint at rest is in the canonical identity order, the pre-flight in
// document order - fixwave C, acceptance 13-D2) and the SI bounds must
// match exactly, and the checkpoint must carry at least one goal and one
// variable. Any mismatch fails fast with a named error and no run.
// checkpointIndexOfPreflight (optional): the checkpoint variable index of
// every pre-flight variable, for the callers that read the checkpoint's
// per-variable values (the Continue dialog prefill).
bool altawrCheckpointMatchesPreflight(
    const altawr::tools::OptCheckpoint& checkpoint,
    const AltawrRunoptPreflight& preflight, QString* error,
    QList<qsizetype>* checkpointIndexOfPreflight = nullptr);

// Reconstructs the run request of a continued run from a loaded checkpoint:
// the grid, the goal rows and the algorithm come from the checkpoint, the
// budget is a NEW full budget (documented semantics: the continuation gets
// the standard budget again; the accumulated evaluations of the stopped run
// stay recorded in the checkpoint and reappear in the report), and the warm
// start is the checkpoint best point. Only request.schematicPath and
// request.schematicText stay caller-supplied.
bool altawrRequestFromCheckpoint(
    const altawr::tools::OptCheckpoint& checkpoint,
    quint64 newBudgetEvaluations, AltawrRunoptRequest* out, QString* error);

#endif // QUCS_ALTAWR_RUNOPT_HPP

/***************************************************************************
                           qucs-altawr-monitor.hpp
                              ---------------------
    begin                : Mon Dec 15 2026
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

// Pure QtCore logic of the live AltAWR optimization monitor (the "watch the
// optimization run" plots, the run-monitor extension): the monitoring setup,
// the throttled snapshot accumulator fed by the altawr core's per-evaluation
// monitor callback, and the byte-stable Qucs dataset text of the live plots.
// GUI-free on purpose (exercised headless by altawr_runopt_test); the widget
// layer lives in qucs-altawr-monitordialog.
//
// Throttling semantics (the resource-economical knob, user requirement 3):
// the accumulator publishes a snapshot to the GUI exactly when the committed
// evaluation index is a multiple of AltawrMonitorSetup::everyEvaluations
// (every K committed evaluations, K >= 1), plus one documented final flush
// snapshot when the run ends — so a K-configured run publishes at exactly
// K, 2K, 3K, ... committed evaluations and once at completion. Everything
// between publishes is accumulated (the curves are rebuilt whole from the
// accumulated history at every publish; nothing is dropped, only the GUI
// update cadence is throttled). Monitoring OFF means the fork sets no core
// monitor callback at all: zero overhead beyond the callback absence (the
// altawr core's byte-identical legacy contract).
//
// Plot modes (all toggleable in the Run dialog):
//   - best-so-far cost vs evaluation index (free: from the monitor feed);
//   - candidate scatter, every committed successful evaluation's cost vs
//     its index (free: from the monitor feed);
//   - the S-parameter curves of the current best (from the feed too: the
//     core carries every committed evaluation's engine S curves on the
//     direct algorithm paths, so the accumulator retains the S of the last
//     improving commit — the current best's exact S at engine precision,
//     with NO extra evaluation spent; the costly re-evaluate-per-update
//     design was considered and rejected). Not available for the
//     multistart/archipelago master commits (their feed carries no engine
//     result — documented altawr-side); the Run dialog disables the toggle
//     there. The final before/after results view is unaffected.

#ifndef QUCS_ALTAWR_MONITOR_HPP
#define QUCS_ALTAWR_MONITOR_HPP

#include "qucs-altawr-resultplot.hpp"

#include <QList>
#include <QMetaType>
#include <QString>

#include <engine/evaluation.hpp>

#include <optional>

// The monitoring configuration collected by the Run dialog and persisted
// with the run settings. enabled = false (the default) disables monitoring
// entirely: no core monitor callback, no live window.
struct AltawrMonitorSetup {
  bool enabled = false;
  int everyEvaluations = 10; // publish every K committed evaluations (>= 1)
  bool plotBestCost = true;  // best-so-far cost vs evaluation index (free)
  bool plotScatter = true;   // candidate cost scatter (free)
  bool plotSCurves = false;  // S curves of the current best (from the feed)
};

// One (x, y) sample of a live cost curve; x is the 1-based evaluation index.
struct AltawrMonitorPoint {
  double x = 0.0;
  double y = 0.0;
};

// The immutable GUI-side state of one publish: everything the live plot
// window needs to redraw. Produced by the accumulator on the worker thread
// and marshalled to the GUI thread by value (Qt queued connection).
struct AltawrMonitorSnapshot {
  quint64 evaluations = 0;  // committed evaluations so far (1-based count)
  bool hasBest = false;     // a best-so-far point exists
  double bestCost = 0.0;
  bool finalFlush = false;  // the documented completion flush
  QList<AltawrMonitorPoint> bestCostCurve; // per improving commit
  QList<AltawrMonitorPoint> scatterCurve;  // per successful commit
  // The S curves of the best-so-far commit, present only when
  // AltawrMonitorSetup::plotSCurves is set and the feed carried an engine
  // result for the best commit so far.
  bool hasSCurves = false;
  AltawrRunoptSCurves bestSCurves;
};

Q_DECLARE_METATYPE(AltawrMonitorSnapshot)

// Validates a monitor setup: enabled monitoring requires everyEvaluations
// >= 1 (named error otherwise). Pure; shared by the dialog and the
// orchestration.
bool altawrValidateMonitorSetup(const AltawrMonitorSetup& setup, QString* error);

// Converts one committed evaluation's engine result (the altawr core
// EvaluationMonitorRecord::evaluation) onto the two-port curve struct of the
// results view. Returns false when the result is not a two-port evaluation
// (the monitor feed swallows the failure: plotting is auxiliary and must
// never stop the optimization).
bool altawrMonitorSCurvesFromEvaluation(
    const altawr::engine::EvaluationResult& result, AltawrRunoptSCurves* out);

// The throttled snapshot accumulator. Lives on the worker thread for the
// duration of one run; fed once per committed evaluation in commit order.
class AltawrMonitorAccumulator {
 public:
  explicit AltawrMonitorAccumulator(AltawrMonitorSetup setup);

  const AltawrMonitorSetup& setup() const { return setup_; }

  // Feeds one committed evaluation (the fields of the altawr core monitor
  // record the fork consumes). Returns a snapshot when this commit is a
  // publish point (index % K == 0), nullopt otherwise. sCurves is the
  // committed evaluation's converted S curves (null when the feed carried
  // none or the conversion failed).
  std::optional<AltawrMonitorSnapshot> feed(quint64 evaluationIndex,
                                            bool success,
                                            std::optional<double> totalCost,
                                            bool improved, double bestCost,
                                            const AltawrRunoptSCurves* sCurves);

  // The documented completion flush: the final snapshot, always published
  // once when the run ends (its finalFlush flag is set).
  AltawrMonitorSnapshot flush() const;

 private:
  AltawrMonitorSnapshot currentSnapshot() const;

  AltawrMonitorSetup setup_;
  quint64 evaluations_ = 0;
  bool hasBest_ = false;
  double bestCost_ = 0.0;
  QList<AltawrMonitorPoint> bestCostCurve_;
  QList<AltawrMonitorPoint> scatterCurve_;
  bool hasSCurves_ = false;
  AltawrRunoptSCurves bestSCurves_;
};

// Builds the live cost dataset text (the Qucs dataset format the native
// diagram classes read, byte-stable like the results dataset): one
// <indep evaluation N> block over the committed evaluation indices plus two
// <dep> blocks, "cost.best" (the best-so-far improvement curve) and
// "cost.eval" (the candidate scatter). Both curve lists may be empty only
// before the first successful commit; a dataset with zero samples fails
// fast (nothing plotted yet). Fails fast with a named *error when the
// indices are not strictly ascending, a value is non-finite, or both
// requested curves are empty.
bool altawrMonitorCostDatasetText(const AltawrMonitorSnapshot& snapshot,
                                  QString* text, QString* error);

// Builds the live S-curve dataset text of the best-so-far commit: the same
// one-<indep frequency N> + four-<dep> layout as the results dataset, with
// the ".live" stage suffix (variables "S[i,j].live").
bool altawrMonitorSDatasetText(const AltawrRunoptSCurves& curves,
                               QString* text, QString* error);

#endif // QUCS_ALTAWR_MONITOR_HPP

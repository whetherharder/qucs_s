/***************************************************************************
                           qucs-altawr-monitordialog.hpp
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

// The widget layer of the live AltAWR optimization monitor (the run-monitor
// extension + the G1 goal-visualization slice): a non-modal dialog that
// opens with the run (monitoring enabled) and hosts the live plots — the
// dedicated Objective panel (the improving total cost, log-scale y, best
// curve + candidate scatter) and the goal panels (one per measurement
// family among the run's goals, each drawing every routed goal's target
// line in the goal's color and rule style, plus the goal's measured
// best-so-far curve when the feed carries S curves) — as native
// RectDiagrams fed by the pure qucs-altawr-monitor and qucs-altawr-goalvis
// dataset logic. Snapshots arrive from the worker thread through Qt queued
// connections (the altawrMonitorPublish entry); the dialog stays the open
// window when the run completes and receives the final before/after results
// view through showFinalResults. Only built when ALTAWR_CORE_DIR is set.
//
// Panel set (top to bottom; every panel a native RectDiagram):
//   - "Objective: cost" — always (the dedicated improving-objective curve
//     of the G1 slice): the best-so-far cost and the candidate scatter over
//     the committed evaluation index, log-scale y (the documented linear
//     fallback keeps the panel rendering when a plotted cost is <= 0, where
//     a logarithmic axis has no scale). The per-goal cost chips live below
//     the plots (dialog level): the monitoring feed carries the total cost
//     only, so during the run the chips name the goals in their colors and
//     gain each goal's final cost from the run report at completion
//     (E2eSummary::goals consumed — no core feed field added).
//   - "|S|" (linear) — when the S-curve toggle is on (the legacy all-four
//     best-so-far magnitude view of the run-monitor slice) or when at least
//     one linear-|S| goal routes there (its target line must be visible
//     even without curve data).
//   - "|S|, dB", "VSWR", "VSWR, dB", "Ang, rad" — one per measurement
//     family with at least one routed goal (the G1 rule: a goal's kind is
//     always among the plotted panels, with or without curve data).
// Goal target lines: thick line in the goal's palette color, styled by the
// rule (solid = equal, dashed = less_than, dash-dot = greater_than — the
// certified qucs-altawr-goalvis scheme); the goal's measured curve (where
// a distinct one exists) rides the same color, thin.

#ifndef QUCS_ALTAWR_MONITORDIALOG_HPP
#define QUCS_ALTAWR_MONITORDIALOG_HPP

#include "diagrams/rectdiagram.h"
#include "qucs-altawr-goalvis.hpp"
#include "qucs-altawr-monitor.hpp"
#include "qucs-altawr-plotwidgets.hpp"
#include "qucs-altawr-runopt.hpp"

#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QTemporaryDir>
#include <QTimer>
#include <QWidget>

#include <memory>
#include <mutex>
#include <vector>

class AltawrRunoptReport;
class QVBoxLayout;

// The live plot host: the Objective panel (best-so-far cost curve +
// candidate scatter over the evaluation index, log-scale y with the
// documented linear fallback) and the goal panels routed by the run's
// goals. The dataset files backing the graphs live in a private temporary
// directory for this widget's lifetime. applySnapshot must be called on
// the GUI thread (the queued marshalling of altawrMonitorPublish
// guarantees it).
//
// This is the NATIVE fallback implementation of AltawrMonitorPlotBase (the
// Qt Charts default lives in qucs-altawr-monitorchart).
class AltawrMonitorPlotWidget : public AltawrMonitorPlotBase {
  Q_OBJECT
 public:
  explicit AltawrMonitorPlotWidget(const AltawrMonitorSetup& setup,
                                   const QList<AltawrRunoptGoal>& goals,
                                   double gridStartHz, double gridStopHz,
                                   QWidget* parent = nullptr);

  // Rebuilds the datasets and the graphs from the snapshot and repaints.
  void applySnapshot(const AltawrMonitorSnapshot& snapshot) override;

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  struct GoalPanel {
    AltawrGoalPanelKind kind;
    std::unique_ptr<RectDiagram> diagram;
  };

  // Paints one diagram at its stacked offset.
  void paintPanel(QPainter& painter, RectDiagram& diagram);

  AltawrMonitorSetup setup_;
  QList<AltawrRunoptGoal> goals_;
  double gridStartHz_ = 0.0;
  double gridStopHz_ = 0.0;
  RectDiagram objectiveDiagram;
  std::vector<GoalPanel> goalPanels; // in panel order, kind-routed
  QTemporaryDir temporaryDirectory;
};

// The live monitor window of one run. Carries the "altawrResultDialog"
// property (the results-dialog lifecycle: an already-open window of the
// same parent is closed before a results dialog shows, and this window
// becomes the results view on completion). While the run is in flight the
// window cannot be closed (its Close button is hidden): the worker thread
// publishes snapshots into it through Qt queued connections, and a
// user-driven destruction mid-run would race those publishes. The Close
// button reappears when the run completes (showFinalResults; the worker is
// joined by then).
//
// Fixwave A (acceptance 6-D7, crash 0xC0000374 3/3): the contract above
// used to be enforced by hiding the Close button only, while the title-bar
// X, Alt+F4 and Escape still destroyed the window (WA_DeleteOnClose) and
// the worker's next publishSnapshot() then ran on freed memory - the heap
// corruption the optimizer threads died of. Every close path now routes
// through closeEvent()/reject(), which ignore the request until the worker
// has finished; and the worker reaches the dialog only through SinkGate, a
// mutex-guarded pointer the destructor clears, so no publish can ever touch
// a dying dialog even if the owner window goes away mid-run.
class AltawrMonitorDialog : public QDialog {
  Q_OBJECT
 public:
  AltawrMonitorDialog(const AltawrMonitorSetup& setup,
                      const QList<AltawrRunoptGoal>& goals,
                      double gridStartHz, double gridStopHz,
                      QWidget* parent);
  ~AltawrMonitorDialog() override;

  // The worker-side gate of the monitor sink: the pointer the worker
  // dereferences, guarded by the mutex the dialog's destructor takes to
  // clear it. Shared between the dialog and the worker's sink closure.
  struct SinkGate {
    std::mutex mutex;
    AltawrMonitorDialog* dialog = nullptr;
  };

  // Hands the gate to the worker side. Call once, on the GUI thread, right
  // after construction and before the worker thread starts.
  void setSinkGate(const std::shared_ptr<SinkGate>& gate);

  // Thread-safe publish entry for the worker thread: locks the gate and
  // forwards to publishSnapshot() while the dialog is alive. Never blocks
  // the worker beyond the destructor's own (short) lock.
  static void publishThrough(const std::shared_ptr<SinkGate>& gate,
                             const AltawrMonitorSnapshot& snapshot);

  // Queued marshalling of one snapshot from the worker thread: the publish
  // entry the monitor sink calls. Never blocks the worker.
  void publishSnapshot(const AltawrMonitorSnapshot& snapshot);

  // The worker has finished and been joined (altawrRunAsync's settle, both
  // the completed and the drained path): from here on the window may be
  // closed again - showFinalResults() sets it for a successful run, the
  // caller sets it explicitly when no report follows (a failed run closes
  // the window).
  void setWorkerFinished();
  bool isWorkerFinished() const { return workerFinished_; }

  // The completion transition: shows the run summary and the before/after
  // curves of the finished report in this window (the live plots stay
  // above them), so the live window remains the results view. The
  // Objective panel's goal chips gain each goal's final cost (the report's
  // per-goal cost list — the feed itself carries the total cost only).
  void showFinalResults(const AltawrRunoptReport& report);

 protected:
  // The close contract: title-bar X, Alt+F4, WM_CLOSE and the Close button
  // all end here; ignored while the worker is still publishing.
  void closeEvent(QCloseEvent* event) override;

 public Q_SLOTS:
  // Escape / QDialogButtonBox::rejected: ignored while the worker is still
  // publishing (the same contract as closeEvent).
  void reject() override;

 private:
  // Applies one snapshot to the labels, the plots and (through
  // snapshotPublished) the open project pages. Must run on the GUI thread.
  void applySnapshotNow(const AltawrMonitorSnapshot& snapshot);
  // The wall-clock publish tick of the timer coalescing.
  void applyPendingSnapshot();

  AltawrMonitorSetup setup_;
  QList<AltawrRunoptGoal> goals_;
  double gridStartHz_ = 0.0;
  double gridStopHz_ = 0.0;
  AltawrMonitorPlotBase* plot = nullptr;
  QLabel* statusLabel = nullptr;
  QLabel* perfLabel = nullptr; // the live performance readout (the live
                               // project-graphs slice): evals/sec mean and
                               // trailing-window + elapsed
  QVBoxLayout* plotsLayout = nullptr; // the scroll content: live plots +
                                      // final panel
  QWidget* finalPanel = nullptr;
  QDialogButtonBox* buttons = nullptr;
  QList<QLabel*> goalChipLabels; // the Objective panel's per-goal chips,
                                 // in goal order (cost appended at
                                 // completion)
  // The timer-driven publish cadence (acceptance wave 2, stage 6: the
  // requested 1 Hz decayed to 0.74 Hz with 0.28-2.57 s jitter because the
  // publishes rode the feed arrivals — archipelago barrier commits come in
  // bursts). publishSnapshot stores the latest snapshot and arms this
  // timer; the wall clock, not the feed clock, applies it — the set
  // interval holds within the timer resolution even during the barrier
  // bursts, and the GUI processes at most one snapshot per interval (no
  // repaint pile-up, Stop stays responsive).
  QTimer publishTimer_;
  AltawrMonitorSnapshot pendingSnapshot_;
  bool hasPendingSnapshot_ = false;
  // The close contract state (see the class comment): false from
  // construction until the worker has finished.
  bool workerFinished_ = false;
  // The gate shared with the worker's sink (set by setSinkGate); cleared
  // under its lock by the destructor.
  std::shared_ptr<SinkGate> sinkGate_;
 signals:
  // Emitted on the GUI thread from applySnapshot (the live project-graphs
  // slice, qucs_s nb/varopt-run-dialog): the main window's project-page
  // publisher listens and refreshes the open display pages' live datasets
  // with the same snapshot the live window draws.
  void snapshotPublished(const AltawrMonitorSnapshot& snapshot);
};

#endif // QUCS_ALTAWR_MONITORDIALOG_HPP

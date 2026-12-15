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
// extension): a non-modal dialog that opens with the run (monitoring
// enabled) and hosts the live plots — the best-so-far cost curve, the
// candidate cost scatter and the S curves of the current best — as native
// RectDiagrams fed by the pure qucs-altawr-monitor dataset logic. Snapshots
// arrive from the worker thread through Qt queued connections (the
// altawrMonitorPublish entry); the dialog stays the open window when the run
// completes and receives the final before/after results view through
// showFinalResults. Only built when ALTAWR_CORE_DIR is set.

#ifndef QUCS_ALTAWR_MONITORDIALOG_HPP
#define QUCS_ALTAWR_MONITORDIALOG_HPP

#include "diagrams/rectdiagram.h"
#include "qucs-altawr-monitor.hpp"
#include "qucs-altawr-runopt.hpp"

#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QTemporaryDir>
#include <QWidget>

#include <memory>

class AltawrRunoptReport;

// The live plot host: the cost diagram (best-so-far curve + candidate
// scatter over the evaluation index) and, when the setup enables it and the
// feed carried S curves, the best-so-far S diagram. The dataset files
// backing the graphs live in a private temporary directory for this
// widget's lifetime. applySnapshot must be called on the GUI thread (the
// queued marshalling of altawrMonitorPublish guarantees it).
class AltawrMonitorPlotWidget : public QWidget {
  Q_OBJECT
 public:
  explicit AltawrMonitorPlotWidget(const AltawrMonitorSetup& setup,
                                   QWidget* parent = nullptr);

  // Rebuilds the datasets and the graphs from the snapshot and repaints.
  void applySnapshot(const AltawrMonitorSnapshot& snapshot);

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  AltawrMonitorSetup setup_;
  RectDiagram costDiagram;
  std::unique_ptr<RectDiagram> sDiagram; // present only with plotSCurves
  QTemporaryDir temporaryDirectory;
  bool hasSCurves = false;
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
class AltawrMonitorDialog : public QDialog {
  Q_OBJECT
 public:
  AltawrMonitorDialog(const AltawrMonitorSetup& setup, QWidget* parent);

  // Queued marshalling of one snapshot from the worker thread: the publish
  // entry the monitor sink calls. Never blocks the worker.
  void publishSnapshot(const AltawrMonitorSnapshot& snapshot);

  // The completion transition: shows the run summary and the before/after
  // curves of the finished report in this window (the live plots stay
  // above them), so the live window remains the results view.
  void showFinalResults(const AltawrRunoptReport& report);

 private:
  AltawrMonitorSetup setup_;
  AltawrMonitorPlotWidget* plot = nullptr;
  QLabel* statusLabel = nullptr;
  QWidget* finalPanel = nullptr;
  QDialogButtonBox* buttons = nullptr;
};

#endif // QUCS_ALTAWR_MONITORDIALOG_HPP

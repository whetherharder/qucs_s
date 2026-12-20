/***************************************************************************
                           qucs-altawr-rundialog.hpp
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

// The code-built dialog of the "File -> Run AltAWR optimization..." action:
// shows the pre-flight (.SP grid + Opt-marked parameters) and collects the
// goal/algorithm inputs. All the actual work lives in the pure
// qucs-altawr-runopt orchestration; this class only validates the inputs and
// fills the request.
//
// Prefill precedence (explicit resolution order):
//   1. the project setup file next to the schematic
//      (<schematic>.altawr.optsetup.json — what to optimize for THIS
//      project) when it exists and parses;
//   2. the application's last accepted state (QSettings, altawr/runopt);
//   3. the .SP/Opt-derived defaults.
// A corrupt project setup file warns with its named parse error, is left
// untouched and the prefill falls through to the next source. On every
// accepted run the dialog atomically writes the project setup file (and
// keeps the QSettings last-state). The stop checkpoint
// (<schematic>.altawr.optstate.json) never prefills this dialog — it is
// run-state resume for "Continue AltAWR optimization..." only; the two
// files may coexist.

#ifndef QUCS_ALTAWR_RUNDIALOG_HPP
#define QUCS_ALTAWR_RUNDIALOG_HPP

#include "qucs-altawr-runopt.hpp"
#include "qucs-altawr-runsettings.hpp"

#include <QDialog>
#include <QDoubleSpinBox>
#include <QList>
#include <QMap>

class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QSettings;
class QSpinBox;
class QTableWidget;

class AltawrRunDialog : public QDialog {
  Q_OBJECT
 public:
  // schematicPath: the saved .sch the setup file lives next to (empty in
  // headless callers: no project file load, no project file save).
  // applicationSettings: injectable for headless tests (a null pointer
  // creates the fork's default QSettings("qucs", "qucs_s")).
  explicit AltawrRunDialog(const AltawrRunoptPreflight& preflight,
                           const QString& schematicPath = QString(),
                           QSettings* applicationSettings = nullptr,
                           QWidget* parent = nullptr);

  // Fills the run request from the (already validated) dialog inputs. The
  // caller supplies the schematic identity; the grid, goal rows and
  // algorithm fields come from the dialog.
  void fillRequest(AltawrRunoptRequest* request) const;

  // The current dialog state, as persisted between opens (validated input
  // assumed; the fields are exactly what fillRequest parses).
  AltawrRunSettings collectSettings() const;

  // Applies a persisted state to the fields (the pure inverse of
  // collectSettings; the grid edits and the goal rows are rebuilt).
  // documentScope=false restores only the run-ENGINE scope (algorithm,
  // budget, solver, parallel, monitoring) and leaves the DOCUMENT scope
  // (the .SP binding, the grid fields, the goal rows) untouched — the
  // canonical variable-driven document owns that scope (the acceptance
  // 5-D3 fix: a stored state of another document never clobbers the
  // document grid of a canonical page).
  void applySettings(const AltawrRunSettings& settings,
                     bool documentScope = true);

  // The Continue budget carry (acceptance 7-D2): the TOTAL evaluation
  // budget of the run chain this dialog continues. Set by the Continue
  // flow before exec(); the accepted setup file then records the SAME
  // total (the budget field itself shows the REMAINING evaluations), so
  // Stop -> Continue -> Stop chains subtract each run's own evaluations
  // only. 0 (the default) = a fresh Run: the accepted maxEvals IS the
  // total.
  void setBudgetTotalCarry(quint64 totalEvaluations) {
    budgetTotalCarry_ = totalEvaluations;
  }

  // The named warning collected while opening (a corrupt project setup
  // file), empty on a clean open. The dialog shows it once its event loop
  // runs; headless tests read it directly.
  const QString& setupLoadWarning() const { return setupLoadWarning_; }

 private slots:
  void slotRun();
  // The per-run connect probe ("Check"): every endpoint row gets a protocol
  // v1 GREETING handshake attempt on a worker thread (the RemoteBackend
  // constructor path: connect + greeting verify, named failure otherwise)
  // and the per-endpoint OK/FAIL line lands in the table's status column.
  void slotProbeRemoteWorkers();

 private:
  bool parseGrid(double* startHz, double* stopHz, quint64* points,
                 QString* error) const;
  // Parses and validates every goal row (fail-fast per row, the error names
  // the one-based row number); fills *goals only on success.
  bool parseGoals(QList<AltawrRunoptGoal>* goals, QString* error) const;
  // Parses and validates the parallel-execution + live-monitoring fields
  // (the named fail-fasts mirror the core's rules); fills *workers,
  // *freqThreads and the seeds only on success.
  bool parseParallel(AltawrRunoptRequest* request, QString* error) const;
  bool parseMonitor(AltawrMonitorSetup* setup, QString* error) const;
  // Collects the endpoint rows in table order. Enabled: every row must be a
  // non-empty host:port spelling (the named error cites the one-based row);
  // the empty-list rule lives in altawrValidateParallelConfig. Disabled:
  // the non-empty rows are collected as-is and never validated (the section
  // is inert while disabled). Pure; shared by the validation and the
  // collection paths.
  QStringList collectRemoteEndpoints(bool enabled, QString* error) const;
  // Removes every goal row and appends one editable row per settings.goals.
  void rebuildGoalRows(const QList<AltawrRunoptGoal>& goals);
  // Rebuilds the registry-driven per-algorithm parameter panel for the
  // current algorithmCombo selection: one labeled row per descriptor of
  // the selected certified algorithm (the row editors carry
  // "altawrParam_<key>" object names), pre-filled from the in-session edit
  // memory / the last applied stored state (defaults otherwise). The old
  // editors are destroyed SYNCHRONOUSLY and the live set is registered in
  // paramEditors_ — parsing and applying reference that map directly, so
  // a stale editor set can never shadow the visible one (the W-E MSI
  // reopen-defect mechanism, DEFECT 1 of 2026-12-17). With
  // captureSessionEdits (the combo-change default) the current editor
  // values snapshot into the in-session memory first; applySettings
  // passes false — a stored apply must not re-enter the values it is
  // about to override.
  void rebuildAlgorithmParams(bool captureSessionEdits = true);
  // Parses the per-algorithm parameter rows of the current selection into
  // the request's typed fields (fail-fast per row, the error names the row
  // label; the gate rules mirror the core's validation). Reads the live
  // paramEditors_ map only. Pure; shared by the validation and the
  // collection paths.
  bool parseAlgorithmParams(AltawrRunoptRequest* request, QString* error) const;
  // The typed value of one parameter row as stored/applied (empty = the
  // descriptor default applies); read from the live editor map.
  QString paramRowText(const QString& key) const;
  // Fills one parameter row from its stored spelling (empty = the default);
  // writes the live editor map only.
  void applyParamRow(const AltawrRunoptAlgorithmParam& param,
                     const QString& text);

  // Appends one editable goal row from the given definition (the
  // historical |S(1,1)| equal / target 0 whole-grid squared default for a
  // default-constructed AltawrRunoptGoal) and wires the row's kind combo to
  // the dB checkbox and the column-port editor enablement.
  void addGoalRow(const AltawrRunoptGoal& goal = AltawrRunoptGoal());

  AltawrRunoptPreflight preflight;
  QString schematicPath;
  QString setupLoadWarning_;
  // The .SP binding selector (multi-.SP extension, the AWR binding model):
  // lists every analysis the schematic defines (document order); picking
  // one prefills the grid fields with that analysis's sweep and the run
  // binds it (E2eConfig::sp_analysis). Persisted as the OPTIONAL
  // "sp_analysis" key (default = first); the preflight notice below marks
  // the binding — never a silent choice.
  QComboBox* analysisCombo;
  QLabel* analysisNoticeLabel;
  QLineEdit* startEdit;
  QLineEdit* stopEdit;
  QLineEdit* pointsEdit;
  QTableWidget* variableTable;
  QTableWidget* goalsTable;
  QPushButton* addGoalButton;
  QPushButton* removeGoalButton;
  QComboBox* algorithmCombo;
  // The certified algorithm registry of this build (the W-J UI overhaul):
  // the combo lists the available entries and the per-algorithm parameter
  // panel below renders the selected entry's descriptor list — no
  // fork-side hardcoded algorithm or parameter list exists anymore.
  QList<AltawrRunoptAlgorithmEntry> algorithmEntries;
  // The registry-driven per-algorithm parameter panel: the form is cleared
  // and rebuilt from the selected entry's descriptors on every combo
  // change (one row per tunable: seed, population sizes, mbh inner
  // gens/stop/perturb, multistart k, archipelago topology, ...). The
  // panel builds EXACTLY ONCE per dialog lifetime for the prefill path
  // (applySettings) plus once per later explicit applySettings / combo
  // change; the teardown destroys the old editors synchronously, so a
  // stale set can never outlive the rebuild as a findChild-visible
  // zombie (the W-E MSI DEFECT 1 mechanism: deleteLater posted from the
  // constructor fires only when exec()'s nested loop level returns,
  // leaving the dead set as a live child for the whole dialog lifetime).
  QFormLayout* algorithmParamsForm = nullptr;
  // The LIVE editor set of the parameter panel, keyed by the registry
  // parameter key: the ONLY lookup path for parsing and applying (never
  // findChild, whose first-match order can pick a stale, pending-deletion
  // editor over the visible one). Rebuilt with the panel.
  QMap<QString, QWidget*> paramEditors_;
  // True once the parameter panel exists; the constructor's tail uses it
  // to keep the panel at exactly ONE build for the prefill path
  // (applySettings already rebuilt it; the tail covers the no-prefill
  // default selection).
  bool panelBuilt_ = false;
  // The Continue budget carry (setBudgetTotalCarry): written into the
  // accepted setup file's budget_total_evaluations; 0 = a fresh Run (the
  // accepted maxEvals becomes the total).
  quint64 budgetTotalCarry_ = 0;
  // The in-session per-algorithm edit memory: switching algorithms away
  // and back restores the values the user typed (key -> row spelling).
  // Cleared when a stored state is applied (the stored values win).
  QMap<QString, QString> lastParamValues_;
  // The last applied stored state (applySettings): the per-algorithm
  // defaults a mid-dialog rebuild falls back to when no in-session edit
  // exists (a fresh dialog carries the certified defaults).
  AltawrRunSettings appliedSettings_;
  // The MNA solver backend of the run (sparse-default REV 2; one backend
  // per run): the compiled-in registry plus the "default" entry (the
  // runtime default chain klu > openblas > eigen > own — sparse first per
  // the approved direction, own = the certified fallback). Persisted in
  // the run settings (QSettings + the project setup file).
  QComboBox* solverBackendCombo;
  // The budget and the parallel-execution section (run-monitor
  // configuration slice; the parallelization level: executor workers and
  // the per-evaluation frequency threads). The algorithm-specific tunables
  // live in the registry-driven parameter panel above the group.
  QLineEdit* maxEvalsEdit;
  QSpinBox* workersSpin;
  QSpinBox* freqThreadsSpin;
  // The remote-worker section (parallel-remote GUI slice, inside the
  // Parallel execution group): off by default — local execution exactly as
  // before. Enabled, the multistart/archipelago dispatch binds onto the
  // RemoteBackend factory over the endpoint rows (the CLI --remote path).
  QCheckBox* remoteCheck;
  QTableWidget* remoteEndpointsTable;
  QPushButton* addEndpointButton;
  QPushButton* removeEndpointButton;
  QPushButton* probeEndpointsButton;
  bool remoteProbeRunning = false;
  // The additive infeasible-point policy of the Parallel execution group
  // (the A1 fix slice): default ON for the variable-driven document mode
  // (where domain-infeasible points are expected), OFF for the certified
  // element mode (bit-identical legacy default).
  QCheckBox* penaltyCheck;
  // The live-monitoring section (run-monitor extension; OFF by default).
  QCheckBox* monitorCheck;
  QSpinBox* monitorEverySpin;
  QDoubleSpinBox* monitorSecondsSpin;
  QCheckBox* monitorBestCheck;
  QCheckBox* monitorScatterCheck;
  QCheckBox* monitorSCheck;
};

#endif // QUCS_ALTAWR_RUNDIALOG_HPP

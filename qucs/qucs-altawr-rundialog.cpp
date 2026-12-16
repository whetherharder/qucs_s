/***************************************************************************
                           qucs-altawr-rundialog.cpp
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

#include "qucs-altawr-rundialog.hpp"

#include "qucs-altawr-optsetup.hpp"

#include "engine/detail/solver_backend.hpp"
#include "engine/solver_backend.hpp"
#include "remote/remote_backend.hpp"
#include "remote/socket.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QSpinBox>
#include <QTableWidget>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>
#include <QtGlobal>

#include <cmath>

namespace {

// The column order of the Goal table (the W-G-2 per-goal members appended
// after the historical columns; the target stop + sloped checkbox follow the
// target the ramp starts from, the window/exponent/normalized-difference
// columns close the row).
enum GoalColumn {
  GoalKindColumn = 0,
  GoalRowPortColumn,
  GoalColumnPortColumn,
  GoalRuleColumn,
  GoalTargetColumn,
  GoalTargetStopColumn,
  GoalSlopedColumn,
  GoalWeightColumn,
  GoalDbColumn,
  GoalFStartColumn,
  GoalFStopColumn,
  GoalNormColumn,
  GoalNormDiffColumn,
};

// The column order of the Remote workers endpoint table.
enum RemoteEndpointColumn {
  RemoteEndpointColumn = 0,
  RemoteStatusColumn,
};

// The certified measurement kinds of a goal row, in combo order.
struct GoalKindEntry {
  AltawrRunoptGoalKind kind;
  const char* label;
};

const GoalKindEntry GoalKinds[] = {
    {AltawrRunoptGoalKind::SMagnitude, "|S(i,j)|"},
    {AltawrRunoptGoalKind::Vswr, "VSWR(i)"},
    {AltawrRunoptGoalKind::Angle, "Ang(S(i,j))"},
};

} // namespace

AltawrRunDialog::AltawrRunDialog(const AltawrRunoptPreflight& preflightData,
                                 const QString& schematicPath,
                                 QSettings* applicationSettings,
                                 QWidget* parent)
  : QDialog(parent),
    preflight(preflightData),
    schematicPath(schematicPath)
{
  setWindowTitle(tr("Run AltAWR optimization"));
  setModal(true);

  QVBoxLayout* mainLayout = new QVBoxLayout(this);

  // Frequency grid (.SP), prefilled and editable; the run evaluates (and
  // sets every goal window over) exactly this grid. The multi-.SP selector
  // above the grid binds the run to one analysis (the AWR binding model):
  // picking one prefills the grid with that analysis's sweep.
  QGroupBox* gridGroup = new QGroupBox(tr("Frequency grid (.SP)"), this);
  QFormLayout* gridForm = new QFormLayout(gridGroup);
  analysisCombo = new QComboBox(gridGroup);
  analysisCombo->setObjectName(QStringLiteral("altawrAnalysisCombo"));
  for (const AltawrRunoptAnalysis& analysis : preflight.analyses) {
    analysisCombo->addItem(analysis.name, analysis.name);
  }
  analysisNoticeLabel = new QLabel(preflight.analysisNotice, gridGroup);
  analysisNoticeLabel->setObjectName(
      QStringLiteral("altawrAnalysisNotice"));
  gridForm->addRow(tr(".SP analysis"), analysisCombo);
  gridForm->addRow(analysisNoticeLabel);
  const auto analysisSelected = [this]() {
    const QString name = analysisCombo->currentData().toString();
    for (const AltawrRunoptAnalysis& analysis : preflight.analyses) {
      if (analysis.name == name) {
        // The bound analysis's sweep drives the grid fields (an AWR-like
        // binding: selecting another analysis shows its sweep; the fields
        // stay editable exactly like before).
        startEdit->setText(altawrFormatCanonicalSiValue(
            analysis.gridStartHz, QStringLiteral("Hz")));
        stopEdit->setText(altawrFormatCanonicalSiValue(
            analysis.gridStopHz, QStringLiteral("Hz")));
        pointsEdit->setText(QString::number(analysis.gridPoints));
        break;
      }
    }
    analysisNoticeLabel->setText(
        QStringLiteral("analysis '%1' selected of %2")
            .arg(analysisCombo->currentData().toString())
            .arg(analysisCombo->count()));
  };
  connect(analysisCombo, &QComboBox::currentIndexChanged, this,
          analysisSelected);
  startEdit = new QLineEdit(gridGroup);
  stopEdit = new QLineEdit(gridGroup);
  pointsEdit = new QLineEdit(gridGroup);
  startEdit->setText(altawrFormatCanonicalSiValue(preflight.gridStartHz,
                                                  QStringLiteral("Hz")));
  stopEdit->setText(altawrFormatCanonicalSiValue(preflight.gridStopHz,
                                                 QStringLiteral("Hz")));
  pointsEdit->setText(QString::number(preflight.gridPoints));
  gridForm->addRow(tr("Start"), startEdit);
  gridForm->addRow(tr("Stop"), stopEdit);
  gridForm->addRow(tr("Points"), pointsEdit);
  mainLayout->addWidget(gridGroup);

  // The Opt-marked parameters, read-only.
  QGroupBox* variableGroup =
      new QGroupBox(tr("Optimized parameters (AltAWR Opt markings)"), this);
  QVBoxLayout* variableLayout = new QVBoxLayout(variableGroup);
  variableTable = new QTableWidget(variableGroup);
  variableTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
  variableTable->setColumnCount(5);
  variableTable->setHorizontalHeaderLabels(QStringList{
      tr("Component"), tr("Parameter"), tr("Value"), tr("Minimum"),
      tr("Maximum")});
  variableTable->horizontalHeader()->setStretchLastSection(true);
  variableTable->verticalHeader()->setVisible(false);
  variableTable->setRowCount(preflight.variables.size());
  for (int row = 0; row < preflight.variables.size(); ++row) {
    const AltawrRunoptVariable& variable = preflight.variables.at(row);
    variableTable->setItem(row, 0, new QTableWidgetItem(variable.componentName));
    variableTable->setItem(row, 1, new QTableWidgetItem(variable.parameter));
    variableTable->setItem(row, 2, new QTableWidgetItem(variable.valueText));
    variableTable->setItem(row, 3, new QTableWidgetItem(variable.minimumText));
    variableTable->setItem(row, 4, new QTableWidgetItem(variable.maximumText));
  }
  variableTable->resizeColumnsToContents();
  variableLayout->addWidget(variableTable);
  mainLayout->addWidget(variableGroup);

  // Goals: one editable row per objective goal (add/remove rows; per row the
  // certified measurement kind, the one-based S(i,j) ports where applicable,
  // the rule, the target (+ the sloped 2-point ramp: stop value and
  // checkbox), the weight, the dB checkbox of the magnitude kinds, and the
  // W-G-2 per-goal members: the frequency window (empty bounds = the whole
  // run grid), the AWR exponent L and the normalized-difference checkbox).
  QGroupBox* goalGroup = new QGroupBox(tr("Goals"), this);
  QVBoxLayout* goalLayout = new QVBoxLayout(goalGroup);
  goalsTable = new QTableWidget(goalGroup);
  goalsTable->setObjectName(QStringLiteral("altawrGoalsTable"));
  goalsTable->setColumnCount(13);
  goalsTable->setHorizontalHeaderLabels(QStringList{
      tr("Measurement"), tr("Port i"), tr("Port j"), tr("Rule"),
      tr("Target"), tr("Target stop"), tr("Sloped"), tr("Weight"), tr("dB"),
      tr("F start"), tr("F stop"), tr("Norm"), tr("Norm. diff")});
  goalsTable->horizontalHeader()->setStretchLastSection(false);
  goalsTable->verticalHeader()->setVisible(false);
  goalsTable->setMinimumHeight(120);
  goalLayout->addWidget(goalsTable);
  QHBoxLayout* goalButtons = new QHBoxLayout;
  addGoalButton = new QPushButton(tr("Add goal"), goalGroup);
  addGoalButton->setObjectName(QStringLiteral("altawrGoalAdd"));
  removeGoalButton = new QPushButton(tr("Remove goal"), goalGroup);
  removeGoalButton->setObjectName(QStringLiteral("altawrGoalRemove"));
  goalButtons->addWidget(addGoalButton);
  goalButtons->addWidget(removeGoalButton);
  goalButtons->addStretch(1);
  goalLayout->addLayout(goalButtons);
  connect(addGoalButton, &QPushButton::clicked, this,
          [this]() { addGoalRow(); });
  connect(removeGoalButton, &QPushButton::clicked, this, [this]() {
    const int row = goalsTable->currentRow();
    if(goalsTable->rowCount() > 1 && row >= 0) {
      goalsTable->removeRow(row);
    }
  });
  // The historical default: the certified |S(1,1)| goal, equal at target 0.
  addGoalRow();
  mainLayout->addWidget(goalGroup);

  // Algorithm: limited to what the altawr e2e core certifies in this build
  // (the certified parallel algorithms included, each listed only when its
  // library is compiled in), plus the evaluation budget of the run.
  QGroupBox* algorithmGroup = new QGroupBox(tr("Algorithm"), this);
  QFormLayout* algorithmForm = new QFormLayout(algorithmGroup);
  algorithmCombo = new QComboBox(algorithmGroup);
  algorithmCombo->setObjectName(QStringLiteral("altawrAlgorithmCombo"));
  const QList<QPair<AltawrRunoptAlgorithm, QString>> algorithms =
      altawrRunoptAlgorithms();
  const AltawrRunoptAlgorithm defaultAlgorithm = altawrRunoptDefaultAlgorithm();
  int defaultIndex = 0;
  for (int index = 0; index < algorithms.size(); ++index) {
    algorithmCombo->addItem(algorithms.at(index).second,
                            static_cast<int>(algorithms.at(index).first));
    if (algorithms.at(index).first == defaultAlgorithm) {
      defaultIndex = index;
    }
  }
  algorithmCombo->setCurrentIndex(defaultIndex);
  algorithmForm->addRow(tr("Algorithm"), algorithmCombo);
  // The MNA solver backend of the run (sparse-default REV 2, results/
  // sparse-default-20261216/REVIEW.md): the "default" entry is the runtime
  // default chain klu > openblas > eigen > own over the compiled-in
  // backends (the label names what it resolves to in THIS build); the
  // explicit entries are the compiled-in registry (own first = the
  // certified golden carrier for certification runs). One backend is bound
  // per run and the run's provenance carries its solver=<token>.
  solverBackendCombo = new QComboBox(algorithmGroup);
  solverBackendCombo->setObjectName(
      QStringLiteral("altawrSolverBackendCombo"));
  const QString defaultBackendName =
      altawr::engine::solverBackendName(
          altawr::engine::SolverBackend::compiled_default);
  solverBackendCombo->addItem(
      tr("Default (%1 — sparse)").arg(defaultBackendName),
      QStringLiteral("default"));
  for (const altawr::engine::SolverBackend backend :
       altawr::engine::detail::availableSolverBackends()) {
    solverBackendCombo->addItem(
        QLatin1String(altawr::engine::solverBackendName(backend)),
        QLatin1String(altawr::engine::solverBackendName(backend)));
  }
  solverBackendCombo->setCurrentIndex(0);
  solverBackendCombo->setToolTip(tr(
      "The MNA solver backend bound to this run (one backend per run). "
      "\u201cDefault\u201d resolves to the runtime default chain "
      "(KLU > OpenBLAS > Eigen > own over the backends compiled into this "
      "build) — sparse first per the approved AltAWR direction; \u201cown\u201d "
      "is the certified golden carrier. The run report carries the bound "
      "backend as solver=<token> in the provenance."));
  algorithmForm->addRow(tr("MNA solver backend"), solverBackendCombo);
  maxEvalsEdit = new QLineEdit(algorithmGroup);
  maxEvalsEdit->setObjectName(QStringLiteral("altawrMaxEvalsEdit"));
  maxEvalsEdit->setText(QString::number(200)); // the certified e2e default
  algorithmForm->addRow(tr("Budget (evaluations)"), maxEvalsEdit);
  connect(algorithmCombo, &QComboBox::currentIndexChanged, this,
          [this]() { updateAlgorithmVisibility(); });
  mainLayout->addWidget(algorithmGroup);

  // Parallel execution (run-monitor configuration slice): the executor
  // workers and the per-evaluation frequency threads (the P_total rule
  // keeps freq_threads <= workers on the executor algorithms), and the
  // algorithm-specific parameters of the parallel algorithms. Rows that do
  // not apply to the current algorithm stay hidden.
  QGroupBox* parallelGroup = new QGroupBox(tr("Parallel execution"), this);
  QFormLayout* parallelForm = new QFormLayout(parallelGroup);
  workersSpin = new QSpinBox(parallelGroup);
  workersSpin->setObjectName(QStringLiteral("altawrWorkersSpin"));
  workersSpin->setRange(1, 999);
  workersSpin->setValue(1);
  parallelForm->addRow(tr("Workers (Multistart / Archipelago)"), workersSpin);
  freqThreadsSpin = new QSpinBox(parallelGroup);
  freqThreadsSpin->setObjectName(QStringLiteral("altawrFreqThreadsSpin"));
  freqThreadsSpin->setRange(1, 999);
  freqThreadsSpin->setValue(1);
  parallelForm->addRow(tr("Frequency threads per evaluation"), freqThreadsSpin);
  // The remote-worker section (parallel-remote GUI slice): the full
  // parallel-optimization configuration lives in the GUI (the user
  // requirement). Off by default — every algorithm keeps its byte-identical
  // local path. Enabled, the multistart/archipelago dispatch binds onto the
  // RemoteBackend worker factory over the endpoint rows (exactly the
  // refbench CLI --remote path; grid/random/NLopt/pagmo-serial keep their
  // local engines). The probe reuses the RemoteBackend greeting path.
  remoteCheck = new QCheckBox(
      tr("Use remote workers (multistart / archipelago)"), parallelGroup);
  remoteCheck->setObjectName(QStringLiteral("altawrRemoteCheck"));
  remoteCheck->setToolTip(tr(
      "Dispatch the executor algorithms (Multistart, Archipelago) onto "
      "remote worker daemons over host:port endpoints. Off = every run "
      "stays local, exactly as before. Grid, Random, NLopt and the serial "
      "pagmo kernels always stay local. The run connects to every worker "
      "up front — an unreachable endpoint fails the run before any "
      "evaluation."));
  parallelForm->addRow(remoteCheck);
  remoteEndpointsTable = new QTableWidget(0, 2, parallelGroup);
  remoteEndpointsTable->setObjectName(
      QStringLiteral("altawrRemoteEndpointsTable"));
  remoteEndpointsTable->setHorizontalHeaderLabels(QStringList{
      tr("Worker endpoint (host:port)"), tr("Status")});
  remoteEndpointsTable->horizontalHeader()->setStretchLastSection(true);
  remoteEndpointsTable->verticalHeader()->setVisible(false);
  remoteEndpointsTable->setMinimumHeight(64);
  remoteEndpointsTable->setMaximumHeight(120);
  parallelForm->addRow(tr("Worker endpoints"), remoteEndpointsTable);
  QHBoxLayout* remoteButtons = new QHBoxLayout;
  addEndpointButton = new QPushButton(tr("Add endpoint"), parallelGroup);
  addEndpointButton->setObjectName(QStringLiteral("altawrRemoteEndpointAdd"));
  removeEndpointButton = new QPushButton(tr("Remove endpoint"), parallelGroup);
  removeEndpointButton->setObjectName(
      QStringLiteral("altawrRemoteEndpointRemove"));
  probeEndpointsButton = new QPushButton(tr("Check"), parallelGroup);
  probeEndpointsButton->setObjectName(QStringLiteral("altawrRemoteProbe"));
  probeEndpointsButton->setToolTip(tr(
      "Connect to every endpoint and verify the protocol v1 greeting "
      "(protocol + engine version) without starting a run. Reports "
      "OK/FAIL per endpoint inline."));
  remoteButtons->addWidget(addEndpointButton);
  remoteButtons->addWidget(removeEndpointButton);
  remoteButtons->addWidget(probeEndpointsButton);
  remoteButtons->addStretch(1);
  parallelForm->addRow(QStringLiteral(""), remoteButtons);
  const auto updateRemoteEnablement = [this]() {
    const bool enabled = remoteCheck->isChecked();
    remoteEndpointsTable->setEnabled(enabled);
    addEndpointButton->setEnabled(enabled);
    removeEndpointButton->setEnabled(enabled);
    probeEndpointsButton->setEnabled(enabled && !remoteProbeRunning);
  };
  connect(remoteCheck, &QCheckBox::toggled, this, updateRemoteEnablement);
  connect(addEndpointButton, &QPushButton::clicked, this, [this]() {
    const int row = remoteEndpointsTable->rowCount();
    remoteEndpointsTable->insertRow(row);
    remoteEndpointsTable->setItem(row, RemoteEndpointColumn,
                                  new QTableWidgetItem());
    remoteEndpointsTable->setItem(row, RemoteStatusColumn,
                                  new QTableWidgetItem());
    remoteEndpointsTable->editItem(
        remoteEndpointsTable->item(row, RemoteEndpointColumn));
  });
  connect(removeEndpointButton, &QPushButton::clicked, this, [this]() {
    const int row = remoteEndpointsTable->currentRow();
    if(remoteEndpointsTable->rowCount() > 0 && row >= 0) {
      remoteEndpointsTable->removeRow(row);
    }
  });
  connect(probeEndpointsButton, &QPushButton::clicked, this,
          &AltawrRunDialog::slotProbeRemoteWorkers);
  // The default section: one empty editable endpoint row (disabled until
  // the toggle switches on).
  remoteEndpointsTable->insertRow(0);
  remoteEndpointsTable->setItem(0, RemoteEndpointColumn,
                                new QTableWidgetItem());
  remoteEndpointsTable->setItem(0, RemoteStatusColumn,
                                new QTableWidgetItem());
  updateRemoteEnablement();
  multistartKSpin = new QSpinBox(parallelGroup);
  multistartKSpin->setObjectName(QStringLiteral("altawrMultistartKSpin"));
  multistartKSpin->setRange(1, 999);
  multistartKSpin->setValue(4);
  parallelForm->addRow(tr("Multistart starts (k)"), multistartKSpin);
  multistartLocalCombo = new QComboBox(parallelGroup);
  multistartLocalCombo->setObjectName(
      QStringLiteral("altawrMultistartLocalCombo"));
  multistartLocalCombo->addItem(QStringLiteral("LN_SBPLX"));
  multistartLocalCombo->addItem(QStringLiteral("LN_NELDERMEAD"));
  multistartLocalCombo->addItem(QStringLiteral("LD_SLSQP"));
  parallelForm->addRow(tr("Multistart local algorithm"), multistartLocalCombo);
  multistartSeedEdit = new QLineEdit(parallelGroup);
  multistartSeedEdit->setObjectName(QStringLiteral("altawrMultistartSeedEdit"));
  multistartSeedEdit->setText(QStringLiteral("0"));
  parallelForm->addRow(tr("Multistart seed"), multistartSeedEdit);
  archIslandsSpin = new QSpinBox(parallelGroup);
  archIslandsSpin->setObjectName(QStringLiteral("altawrArchIslandsSpin"));
  archIslandsSpin->setRange(2, 999);
  archIslandsSpin->setValue(4);
  parallelForm->addRow(tr("Archipelago islands"), archIslandsSpin);
  archGensSpin = new QSpinBox(parallelGroup);
  archGensSpin->setObjectName(QStringLiteral("altawrArchGensSpin"));
  archGensSpin->setRange(1, 999);
  archGensSpin->setValue(5);
  parallelForm->addRow(tr("Archipelago generations per barrier"), archGensSpin);
  archLocalCombo = new QComboBox(parallelGroup);
  archLocalCombo->setObjectName(QStringLiteral("altawrArchLocalCombo"));
  archLocalCombo->addItem(QStringLiteral("de"));
  archLocalCombo->addItem(QStringLiteral("pso_gen"));
  parallelForm->addRow(tr("Archipelago local algorithm"), archLocalCombo);
  archPopSizesEdit = new QLineEdit(parallelGroup);
  archPopSizesEdit->setObjectName(QStringLiteral("altawrArchPopSizesEdit"));
  archPopSizesEdit->setPlaceholderText(
      tr("empty = 20 per island; or e.g. 12, 16, 12"));
  parallelForm->addRow(tr("Archipelago population sizes"), archPopSizesEdit);
  archSeedEdit = new QLineEdit(parallelGroup);
  archSeedEdit->setObjectName(QStringLiteral("altawrArchSeedEdit"));
  archSeedEdit->setText(QStringLiteral("0"));
  parallelForm->addRow(tr("Archipelago seed"), archSeedEdit);
  pagmoSeedEdit = new QLineEdit(parallelGroup);
  pagmoSeedEdit->setObjectName(QStringLiteral("altawrPagmoSeedEdit"));
  pagmoSeedEdit->setText(QStringLiteral("0"));
  parallelForm->addRow(tr("pagmo seed (sga / sade / de1220)"), pagmoSeedEdit);
  mainLayout->addWidget(parallelGroup);

  // Live monitoring (run-monitor extension): OFF by default — no core
  // monitor callback is set and no live window opens (zero overhead). When
  // enabled, a live plot window opens with the run and refreshes every K
  // committed evaluations (the resource-economical knob) plus once at
  // completion; it remains the results view after the run.
  QGroupBox* monitorGroup = new QGroupBox(tr("Live monitoring"), this);
  QFormLayout* monitorForm = new QFormLayout(monitorGroup);
  monitorCheck = new QCheckBox(tr("Watch the optimization live"), monitorGroup);
  monitorCheck->setObjectName(QStringLiteral("altawrMonitorCheck"));
  monitorForm->addRow(monitorCheck);
  monitorEverySpin = new QSpinBox(monitorGroup);
  monitorEverySpin->setObjectName(QStringLiteral("altawrMonitorEverySpin"));
  monitorEverySpin->setRange(1, 1000000);
  monitorEverySpin->setValue(10);
  monitorEverySpin->setToolTip(tr(
      "Update the live plots every K committed evaluations (and once more "
      "when the run ends). Larger K saves resources during long runs."));
  monitorForm->addRow(tr("Update every K evaluations"), monitorEverySpin);
  monitorBestCheck = new QCheckBox(tr("Best-so-far cost curve"), monitorGroup);
  monitorBestCheck->setObjectName(QStringLiteral("altawrMonitorBestCheck"));
  monitorBestCheck->setChecked(true);
  monitorForm->addRow(monitorBestCheck);
  monitorScatterCheck =
      new QCheckBox(tr("Candidate cost scatter"), monitorGroup);
  monitorScatterCheck->setObjectName(QStringLiteral("altawrMonitorScatterCheck"));
  monitorScatterCheck->setChecked(true);
  monitorForm->addRow(monitorScatterCheck);
  monitorSCheck = new QCheckBox(tr("S curves of the current best"), monitorGroup);
  monitorSCheck->setObjectName(QStringLiteral("altawrMonitorSCheck"));
  monitorSCheck->setToolTip(tr(
      "Plots the exact S curves of the best evaluation found so far. The "
      "curves come from the monitoring feed itself — no extra simulation is "
      "spent. Not available for Multistart and Archipelago."));
  monitorForm->addRow(monitorSCheck);
  mainLayout->addWidget(monitorGroup);

  QDialogButtonBox* buttons = new QDialogButtonBox(
      QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  buttons->button(QDialogButtonBox::Ok)->setText(tr("Run"));
  connect(buttons, &QDialogButtonBox::accepted, this,
          &AltawrRunDialog::slotRun);
  connect(buttons, &QDialogButtonBox::rejected, this,
          &AltawrRunDialog::reject);
  mainLayout->addWidget(buttons);

  // Prefill precedence (explicit resolution order):
  //   1. the project setup file <schematic>.altawr.optsetup.json — what to
  //      optimize for THIS project, shareable with the .sch;
  //   2. the application's last accepted state (QSettings, altawr/runopt);
  //   3. the .SP/Opt defaults above.
  // The stop checkpoint (<schematic>.altawr.optstate.json) never prefills
  // here: it is run-state resume for the Continue action only. A corrupt
  // project setup file warns with its named parse error, is NOT touched
  // (a rewrite requires the explicit Run/Accept) and falls through.
  bool prefilled = false;
  if(!schematicPath.isEmpty() && altawrHasOptSetup(schematicPath)) {
    AltawrRunSettings projectSetup;
    QString loadError;
    if(altawrLoadOptSetup(schematicPath, &projectSetup, &loadError)) {
      applySettings(projectSetup);
      prefilled = true;
    } else {
      setupLoadWarning_ = tr(
          "The AltAWR optimization setup file next to %1 is invalid; the "
          "dialog fell back to the last-used settings and the file is kept "
          "unchanged until you run again.\n%2")
          .arg(QDir::toNativeSeparators(
                   altawrOptSetupPath(schematicPath)),
               loadError);
      // Named and non-fatal: the warning shows once the dialog's event
      // loop runs (headless tests never exec and read setupLoadWarning()
      // directly instead).
      QTimer::singleShot(0, this, [this]() {
        QMessageBox::warning(this, tr("Run AltAWR optimization"),
                             setupLoadWarning_);
      });
    }
  }
  if(!prefilled) {
    // The application's last accepted state (the fork's QSettings("qucs",
    // "qucs_s") idiom); injectable for headless tests. When no valid stored
    // state exists the .SP/Opt defaults stay in place.
    QSettings defaultSettings(QStringLiteral("qucs"), QStringLiteral("qucs_s"));
    QSettings* settings = applicationSettings != nullptr
                              ? applicationSettings
                              : &defaultSettings;
    AltawrRunSettings stored;
    if(altawrLoadRunSettings(*settings, &stored, nullptr)) {
      applySettings(stored);
    }
  }
  updateAlgorithmVisibility();
}

AltawrRunSettings AltawrRunDialog::collectSettings() const
{
  AltawrRunSettings settings;
  // Validation ran in slotRun before any consumer gets here; parse again
  // (never fails for validated fields, the same contract as fillRequest).
  QString ignored;
  double startHz = 0.0;
  double stopHz = 0.0;
  quint64 points = 0;
  parseGrid(&startHz, &stopHz, &points, &ignored);
  settings.gridStartHz = startHz;
  settings.gridStopHz = stopHz;
  settings.gridPoints = points;
  // Same rule as fillRequest: bind explicitly only when the schematic
  // carries a choice (a single-analysis setup file keeps its bytes).
  settings.spAnalysis = preflight.analyses.size() > 1
                            ? analysisCombo->currentData().toString()
                            : QString();
  parseGoals(&settings.goals, &ignored);
  settings.algorithm = static_cast<AltawrRunoptAlgorithm>(
      algorithmCombo->currentData().toInt());
  bool maxEvalsOk = false;
  const qulonglong maxEvals =
      maxEvalsEdit->text().trimmed().toULongLong(&maxEvalsOk);
  settings.maxEvals = (maxEvalsOk && maxEvals >= 1) ? maxEvals : 200;
  settings.solverBackend =
      solverBackendCombo->currentData().toString();
  AltawrRunoptRequest parallelRequest;
  parseParallel(&parallelRequest, &ignored);
  settings.workers = parallelRequest.workers;
  settings.freqThreads = parallelRequest.freqThreads;
  settings.remoteEnabled = parallelRequest.remoteEnabled;
  settings.remoteEndpoints = parallelRequest.remoteEndpoints;
  settings.multistartK = parallelRequest.multistartK;
  settings.multistartLocalAlgorithm = parallelRequest.multistartLocalAlgorithm;
  settings.multistartSeed = parallelRequest.multistartSeed;
  settings.archIslands = parallelRequest.archIslands;
  settings.archGensPerBarrier = parallelRequest.archGensPerBarrier;
  settings.archLocalAlgorithm = parallelRequest.archLocalAlgorithm;
  settings.archPopSizes = parallelRequest.archPopSizes;
  settings.archSeed = parallelRequest.archSeed;
  settings.pagmoSeed = parallelRequest.pagmoSeed;
  AltawrMonitorSetup monitor;
  parseMonitor(&monitor, &ignored);
  settings.monitor = monitor;
  return settings;
}

void AltawrRunDialog::applySettings(const AltawrRunSettings& settings)
{
  // The .SP binding selector first (signals blocked: the stored grid below
  // is authoritative for the fields — it was accepted with this binding).
  {
    QSignalBlocker blocker(analysisCombo);
    const int analysisIndex = analysisCombo->findData(settings.spAnalysis);
    analysisCombo->setCurrentIndex(analysisIndex >= 0 ? analysisIndex : 0);
    analysisNoticeLabel->setText(
        QStringLiteral("analysis '%1' selected of %2")
            .arg(analysisCombo->currentData().toString())
            .arg(analysisCombo->count()));
  }
  startEdit->setText(altawrFormatCanonicalSiValue(settings.gridStartHz,
                                                  QStringLiteral("Hz")));
  stopEdit->setText(altawrFormatCanonicalSiValue(settings.gridStopHz,
                                                 QStringLiteral("Hz")));
  pointsEdit->setText(QString::number(settings.gridPoints));
  rebuildGoalRows(settings.goals);
  const int algorithmIndex =
      algorithmCombo->findData(static_cast<int>(settings.algorithm));
  if(algorithmIndex >= 0) {
    algorithmCombo->setCurrentIndex(algorithmIndex);
  }
  maxEvalsEdit->setText(QString::number(settings.maxEvals));
  const int solverBackendIndex =
      solverBackendCombo->findData(settings.solverBackend);
  // A stored name this build does not compile (settings migrate between
  // machines) keeps the "default" entry — the request validation names the
  // unavailability if the stored explicit name is ever picked up by a
  // non-dialog path; the combo itself can only emit compiled-in names.
  solverBackendCombo->setCurrentIndex(
      solverBackendIndex >= 0 ? solverBackendIndex : 0);
  workersSpin->setValue(static_cast<int>(settings.workers));
  freqThreadsSpin->setValue(static_cast<int>(settings.freqThreads));
  remoteCheck->setChecked(settings.remoteEnabled);
  {
    QSignalBlocker blocker(remoteEndpointsTable);
    while(remoteEndpointsTable->rowCount() > 0) {
      remoteEndpointsTable->removeRow(0);
    }
    QStringList rows = settings.remoteEndpoints;
    if(rows.isEmpty()) {
      rows.append(QString()); // never leave the table without an edit row
    }
    for(const QString& endpoint : rows) {
      const int row = remoteEndpointsTable->rowCount();
      remoteEndpointsTable->insertRow(row);
      remoteEndpointsTable->setItem(row, RemoteEndpointColumn,
                                    new QTableWidgetItem(endpoint));
      remoteEndpointsTable->setItem(row, RemoteStatusColumn,
                                    new QTableWidgetItem());
    }
  }
  multistartKSpin->setValue(static_cast<int>(settings.multistartK));
  const int multistartLocalIndex = multistartLocalCombo->findText(
      settings.multistartLocalAlgorithm);
  if(multistartLocalIndex >= 0) {
    multistartLocalCombo->setCurrentIndex(multistartLocalIndex);
  }
  multistartSeedEdit->setText(QString::number(settings.multistartSeed));
  archIslandsSpin->setValue(static_cast<int>(settings.archIslands));
  archGensSpin->setValue(static_cast<int>(settings.archGensPerBarrier));
  const int archLocalIndex =
      archLocalCombo->findText(settings.archLocalAlgorithm);
  if(archLocalIndex >= 0) {
    archLocalCombo->setCurrentIndex(archLocalIndex);
  }
  QStringList popSizes;
  popSizes.reserve(settings.archPopSizes.size());
  for(const quint64 size : settings.archPopSizes) {
    popSizes.append(QString::number(size));
  }
  archPopSizesEdit->setText(popSizes.join(QStringLiteral(", ")));
  archSeedEdit->setText(QString::number(settings.archSeed));
  pagmoSeedEdit->setText(QString::number(settings.pagmoSeed));
  monitorCheck->setChecked(settings.monitor.enabled);
  monitorEverySpin->setValue(settings.monitor.everyEvaluations);
  monitorBestCheck->setChecked(settings.monitor.plotBestCost);
  monitorScatterCheck->setChecked(settings.monitor.plotScatter);
  monitorSCheck->setChecked(settings.monitor.plotSCurves);
}

void AltawrRunDialog::rebuildGoalRows(const QList<AltawrRunoptGoal>& goals)
{
  if(goals.isEmpty()) {
    return; // never leave the table empty; keep the current rows instead
  }
  QSignalBlocker blocker(goalsTable);
  while(goalsTable->rowCount() > 0) {
    goalsTable->removeRow(0);
  }
  for(const AltawrRunoptGoal& goal : goals) {
    addGoalRow(goal);
  }
}

void AltawrRunDialog::addGoalRow(const AltawrRunoptGoal& goal)
{
  const int row = goalsTable->rowCount();
  goalsTable->insertRow(row);

  auto* kindCombo = new QComboBox(goalsTable);
  for (const GoalKindEntry& entry : GoalKinds) {
    kindCombo->addItem(QLatin1String(entry.label),
                       static_cast<int>(entry.kind));
    if (entry.kind == goal.kind) {
      kindCombo->setCurrentIndex(kindCombo->count() - 1);
    }
  }
  goalsTable->setCellWidget(row, GoalKindColumn, kindCombo);

  auto* rowPortEdit = new QSpinBox(goalsTable);
  rowPortEdit->setRange(1, 999);
  rowPortEdit->setValue(static_cast<int>(goal.rowPort));
  goalsTable->setCellWidget(row, GoalRowPortColumn, rowPortEdit);

  auto* columnPortEdit = new QSpinBox(goalsTable);
  columnPortEdit->setRange(1, 999);
  columnPortEdit->setValue(static_cast<int>(goal.columnPort));
  goalsTable->setCellWidget(row, GoalColumnPortColumn, columnPortEdit);

  auto* ruleCombo = new QComboBox(goalsTable);
  ruleCombo->addItem(tr("equal"), static_cast<int>(AltawrRunoptRule::Equal));
  ruleCombo->addItem(tr("less than"),
                     static_cast<int>(AltawrRunoptRule::LessThan));
  ruleCombo->addItem(tr("greater than"),
                     static_cast<int>(AltawrRunoptRule::GreaterThan));
  const int ruleIndex =
      ruleCombo->findData(static_cast<int>(goal.rule));
  if (ruleIndex >= 0) {
    ruleCombo->setCurrentIndex(ruleIndex);
  }
  goalsTable->setCellWidget(row, GoalRuleColumn, ruleCombo);

  auto* targetEdit = new QLineEdit(goalsTable);
  targetEdit->setText(QString::number(goal.target, 'g', 10));
  goalsTable->setCellWidget(row, GoalTargetColumn, targetEdit);

  // The sloped 2-point ramp (W-G-2): the stop value and the checkbox. The
  // stop value stays at its default while the checkbox is off.
  auto* targetStopEdit = new QLineEdit(goalsTable);
  targetStopEdit->setText(QString::number(goal.targetStop, 'g', 10));
  targetStopEdit->setEnabled(goal.slopedTarget);
  goalsTable->setCellWidget(row, GoalTargetStopColumn, targetStopEdit);

  auto* slopedCheck = new QCheckBox(goalsTable);
  slopedCheck->setChecked(goal.slopedTarget);
  slopedCheck->setToolTip(tr(
      "Sloped goal: the target interpolates linearly from Target (at the "
      "F start bound) to Target stop (at the F stop bound), the AWR "
      "2-point ramp. Off = the flat target."));
  goalsTable->setCellWidget(row, GoalSlopedColumn, slopedCheck);

  auto* weightEdit = new QLineEdit(goalsTable);
  weightEdit->setText(QString::number(goal.weight, 'g', 10));
  goalsTable->setCellWidget(row, GoalWeightColumn, weightEdit);

  auto* dbCheck = new QCheckBox(goalsTable);
  dbCheck->setChecked(goal.db);
  goalsTable->setCellWidget(row, GoalDbColumn, dbCheck);

  // The per-goal frequency window (W-G-2): empty bounds inherit the run
  // grid (the historical whole-grid window).
  auto* fStartEdit = new QLineEdit(goalsTable);
  if (goal.hasFrequencyRange) {
    fStartEdit->setText(altawrFormatCanonicalSiValue(goal.rangeStartHz,
                                                     QStringLiteral("Hz")));
  } else {
    fStartEdit->setPlaceholderText(tr("grid"));
  }
  fStartEdit->setToolTip(tr(
      "The goal's own frequency window start; empty = the run grid's Start. "
      "The window must select at least one run-grid point."));
  goalsTable->setCellWidget(row, GoalFStartColumn, fStartEdit);

  auto* fStopEdit = new QLineEdit(goalsTable);
  if (goal.hasFrequencyRange) {
    fStopEdit->setText(altawrFormatCanonicalSiValue(goal.rangeStopHz,
                                                    QStringLiteral("Hz")));
  } else {
    fStopEdit->setPlaceholderText(tr("grid"));
  }
  fStopEdit->setToolTip(tr(
      "The goal's own frequency window stop; empty = the run grid's Stop. "
      "The window must select at least one run-grid point."));
  goalsTable->setCellWidget(row, GoalFStopColumn, fStopEdit);

  // The AWR goal exponent L (W-G-2): 2 squares the errors, 1 keeps them,
  // any L <= 0 selects the minimax maximum (the core's golden-verified
  // aggregation rules).
  auto* normEdit = new QLineEdit(goalsTable);
  normEdit->setText(QString::number(goal.norm));
  normEdit->setToolTip(tr(
      "The AWR goal exponent L: 2 squares the errors (the default), 1 keeps "
      "them linear, 0 or a negative value selects the minimax maximum."));
  goalsTable->setCellWidget(row, GoalNormColumn, normEdit);

  // The normalized-difference checkbox (W-G-2, AWR "normalized data"): the
  // error becomes 50*|(M-T)/T| (with the +1 shift at a zero target).
  auto* normDiffCheck = new QCheckBox(goalsTable);
  normDiffCheck->setChecked(goal.normalizedDifference);
  normDiffCheck->setToolTip(tr(
      "Normalized data (AWR): the goal error becomes the normalized "
      "difference 50*|(M-T)/T| instead of the plain M-T error."));
  goalsTable->setCellWidget(row, GoalNormDiffColumn, normDiffCheck);

  // Enablement follows the kind: the dB checkbox exists only for the
  // magnitude families, and the VSWR family reads |S_row,row| so its column
  // port is dead. The ramp's stop value follows the sloped checkbox.
  const auto updateEnablement = [kindCombo, columnPortEdit, dbCheck,
                                 slopedCheck, targetStopEdit]() {
    const auto selected =
        static_cast<AltawrRunoptGoalKind>(kindCombo->currentData().toInt());
    const bool magnitude = selected != AltawrRunoptGoalKind::Angle;
    dbCheck->setEnabled(magnitude);
    if (!magnitude) {
      dbCheck->setChecked(false);
    }
    columnPortEdit->setEnabled(selected != AltawrRunoptGoalKind::Vswr);
    targetStopEdit->setEnabled(slopedCheck->isChecked());
  };
  connect(kindCombo, &QComboBox::currentIndexChanged, kindCombo,
          updateEnablement);
  connect(slopedCheck, &QCheckBox::toggled, targetStopEdit,
          &QWidget::setEnabled);
  updateEnablement();
  goalsTable->resizeColumnsToContents();
}

bool AltawrRunDialog::parseGrid(double* startHz, double* stopHz,
                                quint64* points, QString* error) const
{
  bool startOk = false;
  bool stopOk = false;
  *startHz = altawrParseQucsQuantity(startEdit->text(), &startOk);
  *stopHz = altawrParseQucsQuantity(stopEdit->text(), &stopOk);
  bool pointsOk = false;
  const qlonglong parsedPoints = pointsEdit->text().trimmed().toLongLong(&pointsOk);
  if (!startOk || !stopOk || !pointsOk) {
    *error = tr("Start, Stop and Points must be numbers.");
    return false;
  }
  if (*startHz < 0.0 || *stopHz <= *startHz || !qIsFinite(*startHz) ||
      !qIsFinite(*stopHz)) {
    *error = tr("The frequencies must satisfy 0 <= Start < Stop.");
    return false;
  }
  if (parsedPoints < 2) {
    *error = tr("At least two frequency points are required.");
    return false;
  }
  *points = static_cast<quint64>(parsedPoints);
  return true;
}

bool AltawrRunDialog::parseGoals(QList<AltawrRunoptGoal>* goals,
                                 QString* error) const
{
  *goals = QList<AltawrRunoptGoal>();
  for (int row = 0; row < goalsTable->rowCount(); ++row) {
    const QString what = tr("Goal %1 (row %2): ").arg(row + 1).arg(row + 1);
    const auto* kindCombo =
        qobject_cast<const QComboBox*>(goalsTable->cellWidget(row, GoalKindColumn));
    const auto* rowPortEdit =
        qobject_cast<const QSpinBox*>(goalsTable->cellWidget(row, GoalRowPortColumn));
    const auto* columnPortEdit =
        qobject_cast<const QSpinBox*>(goalsTable->cellWidget(row, GoalColumnPortColumn));
    const auto* ruleCombo =
        qobject_cast<const QComboBox*>(goalsTable->cellWidget(row, GoalRuleColumn));
    const auto* targetEdit =
        qobject_cast<const QLineEdit*>(goalsTable->cellWidget(row, GoalTargetColumn));
    const auto* targetStopEdit =
        qobject_cast<const QLineEdit*>(goalsTable->cellWidget(row, GoalTargetStopColumn));
    const auto* slopedCheck =
        qobject_cast<const QCheckBox*>(goalsTable->cellWidget(row, GoalSlopedColumn));
    const auto* weightEdit =
        qobject_cast<const QLineEdit*>(goalsTable->cellWidget(row, GoalWeightColumn));
    const auto* dbCheck =
        qobject_cast<const QCheckBox*>(goalsTable->cellWidget(row, GoalDbColumn));
    const auto* fStartEdit =
        qobject_cast<const QLineEdit*>(goalsTable->cellWidget(row, GoalFStartColumn));
    const auto* fStopEdit =
        qobject_cast<const QLineEdit*>(goalsTable->cellWidget(row, GoalFStopColumn));
    const auto* normEdit =
        qobject_cast<const QLineEdit*>(goalsTable->cellWidget(row, GoalNormColumn));
    const auto* normDiffCheck =
        qobject_cast<const QCheckBox*>(goalsTable->cellWidget(row, GoalNormDiffColumn));
    // The rows are built exclusively by addGoalRow; a missing editor is a
    // programming error, not a user input problem.
    if (!kindCombo || !rowPortEdit || !columnPortEdit || !ruleCombo ||
        !targetEdit || !targetStopEdit || !slopedCheck || !weightEdit ||
        !dbCheck || !fStartEdit || !fStopEdit || !normEdit ||
        !normDiffCheck) {
      *error = tr("%1 the row is incomplete.").arg(what);
      return false;
    }

    AltawrRunoptGoal goal;
    goal.kind = static_cast<AltawrRunoptGoalKind>(kindCombo->currentData().toInt());
    goal.rowPort = static_cast<quint32>(rowPortEdit->value());
    goal.columnPort = static_cast<quint32>(columnPortEdit->value());
    goal.rule = static_cast<AltawrRunoptRule>(ruleCombo->currentData().toInt());
    goal.db = dbCheck->isChecked();
    bool targetOk = false;
    goal.target = targetEdit->text().toDouble(&targetOk);
    if (!targetOk || !qIsFinite(goal.target)) {
      *error = tr("%1 the target \"%2\" must be a finite number.")
                   .arg(what, targetEdit->text());
      return false;
    }
    // The ramp stop target (W-G-2): parsed always (the core validates the
    // member unconditionally), consumed only when the sloped checkbox is on.
    bool targetStopOk = false;
    goal.targetStop = targetStopEdit->text().toDouble(&targetStopOk);
    if (!targetStopOk || !qIsFinite(goal.targetStop)) {
      *error = tr("%1 the target stop \"%2\" must be a finite number.")
                   .arg(what, targetStopEdit->text());
      return false;
    }
    goal.slopedTarget = slopedCheck->isChecked();
    bool weightOk = false;
    goal.weight = weightEdit->text().toDouble(&weightOk);
    if (!weightOk || goal.weight <= 0.0 || !qIsFinite(goal.weight)) {
      *error = tr("%1 the weight \"%2\" must be a positive finite number.")
                   .arg(what, weightEdit->text());
      return false;
    }
    // The per-goal frequency window (W-G-2): both bounds empty = the run
    // grid; exactly one empty or an unparsable spelling fails fast.
    const QString fStartText = fStartEdit->text().trimmed();
    const QString fStopText = fStopEdit->text().trimmed();
    if (fStartText.isEmpty() && fStopText.isEmpty()) {
      goal.hasFrequencyRange = false;
    } else {
      if (fStartText.isEmpty() || fStopText.isEmpty()) {
        *error = tr("%1 the goal window needs both F start and F stop, or "
                    "both empty (the run grid).")
                     .arg(what);
        return false;
      }
      bool startOk = false;
      goal.rangeStartHz = altawrParseQucsQuantity(fStartText, &startOk);
      if (!startOk || !qIsFinite(goal.rangeStartHz)) {
        *error = tr("%1 the F start \"%2\" must be a frequency.")
                     .arg(what, fStartText);
        return false;
      }
      bool stopOk = false;
      goal.rangeStopHz = altawrParseQucsQuantity(fStopText, &stopOk);
      if (!stopOk || !qIsFinite(goal.rangeStopHz)) {
        *error = tr("%1 the F stop \"%2\" must be a frequency.")
                     .arg(what, fStopText);
        return false;
      }
      goal.hasFrequencyRange = true;
    }
    // The AWR exponent L (W-G-2): a plain integer; L <= 0 is the minimax.
    bool normOk = false;
    goal.norm = normEdit->text().trimmed().toInt(&normOk);
    if (!normOk) {
      *error = tr("%1 the norm \"%2\" must be an integer (2 squares the "
                  "errors; 0 or a negative value selects the minimax).")
                   .arg(what, normEdit->text());
      return false;
    }
    goal.normalizedDifference = normDiffCheck->isChecked();
    goals->append(goal);
  }
  // Shared per-row validation (ports, finiteness, the window ordering):
  // fail-fast per row, the messages mirror the core's objective validation.
  return altawrValidateRunoptGoals(*goals, error);
}

QStringList AltawrRunDialog::collectRemoteEndpoints(bool enabled,
                                                    QString* error) const
{
  QStringList endpoints;
  for(int row = 0; row < remoteEndpointsTable->rowCount(); ++row) {
    const QTableWidgetItem* const item =
        remoteEndpointsTable->item(row, RemoteEndpointColumn);
    const QString text = item != nullptr
                             ? item->text().trimmed()
                             : QString();
    if(text.isEmpty()) {
      // An empty row is a formality while the section is disabled (the
      // stored list stays clean) and a named input error when enabled.
      if(enabled) {
        *error = tr("Remote worker endpoint (row %1): enter a host:port "
                    "endpoint or remove the empty row.")
                     .arg(row + 1);
        return QStringList();
      }
      continue;
    }
    endpoints.append(text);
  }
  return endpoints;
}

bool AltawrRunDialog::parseParallel(AltawrRunoptRequest* request,
                                    QString* error) const
{
  request->remoteEnabled = remoteCheck->isChecked();
  request->remoteEndpoints =
      collectRemoteEndpoints(request->remoteEnabled, error);
  if(!error->isEmpty()) {
    return false;
  }
  request->workers = static_cast<quint64>(workersSpin->value());
  request->freqThreads = static_cast<quint64>(freqThreadsSpin->value());
  request->multistartK = static_cast<quint64>(multistartKSpin->value());
  request->multistartLocalAlgorithm = multistartLocalCombo->currentText();
  bool multistartSeedOk = false;
  const qulonglong multistartSeed =
      multistartSeedEdit->text().trimmed().toULongLong(&multistartSeedOk);
  if (!multistartSeedOk) {
    *error = tr("The multistart seed must be a non-negative integer.");
    return false;
  }
  request->multistartSeed = multistartSeed;
  request->archIslands = static_cast<quint64>(archIslandsSpin->value());
  request->archGensPerBarrier = static_cast<quint64>(archGensSpin->value());
  request->archLocalAlgorithm = archLocalCombo->currentText();
  const QString popSizesText = archPopSizesEdit->text().trimmed();
  if (!popSizesText.isEmpty()) {
    const QStringList tokens = popSizesText.split(
        QRegularExpression(QStringLiteral("[,\\s]+")), Qt::SkipEmptyParts);
    for (int index = 0; index < tokens.size(); ++index) {
      bool sizeOk = false;
      const qulonglong size = tokens.at(index).toULongLong(&sizeOk);
      if (!sizeOk || size < 1) {
        *error = tr("The archipelago population sizes must be a comma-"
                    "separated list of positive integers (got \"%1\" at "
                    "position %2).")
                     .arg(tokens.at(index))
                     .arg(index + 1);
        return false;
      }
      request->archPopSizes.append(size);
    }
  }
  bool archSeedOk = false;
  const qulonglong archSeed =
      archSeedEdit->text().trimmed().toULongLong(&archSeedOk);
  if (!archSeedOk) {
    *error = tr("The archipelago seed must be a non-negative integer.");
    return false;
  }
  request->archSeed = archSeed;
  bool pagmoSeedOk = false;
  const qulonglong pagmoSeed =
      pagmoSeedEdit->text().trimmed().toULongLong(&pagmoSeedOk);
  if (!pagmoSeedOk) {
    *error = tr("The pagmo seed must be a non-negative integer.");
    return false;
  }
  request->pagmoSeed = pagmoSeed;
  // The named fail-fasts mirroring the core's rules (the P_total budget
  // rule, the algorithm-specific parameters, the 32-bit pagmo seed range).
  return altawrValidateParallelConfig(*request, error);
}

bool AltawrRunDialog::parseMonitor(AltawrMonitorSetup* setup,
                                   QString* error) const
{
  setup->enabled = monitorCheck->isChecked();
  setup->everyEvaluations = monitorEverySpin->value();
  setup->plotBestCost = monitorBestCheck->isChecked();
  setup->plotScatter = monitorScatterCheck->isChecked();
  setup->plotSCurves = monitorSCheck->isChecked();
  return altawrValidateMonitorSetup(*setup, error);
}

void AltawrRunDialog::updateAlgorithmVisibility()
{
  const auto selected = static_cast<AltawrRunoptAlgorithm>(
      algorithmCombo->currentData().toInt());
  const bool multistart = selected == AltawrRunoptAlgorithm::Multistart;
  const bool archipelago = selected == AltawrRunoptAlgorithm::Archipelago;
  const bool pagmoKernel = selected == AltawrRunoptAlgorithm::PagmoSga ||
                           selected == AltawrRunoptAlgorithm::PagmoSade ||
                           selected == AltawrRunoptAlgorithm::PagmoDe1220;
  // The live S-curve toggle needs the per-evaluation engine results of the
  // monitoring feed, which the multistart/archipelago master commits do not
  // carry (documented); disable it there.
  monitorSCheck->setEnabled(!multistart && !archipelago);
  if (!monitorSCheck->isEnabled()) {
    monitorSCheck->setChecked(false);
  }
  // setRowVisible hides the field together with its form label.
  if (auto* parallelForm = qobject_cast<QFormLayout*>(
          workersSpin->parentWidget()->layout())) {
    parallelForm->setRowVisible(multistartKSpin, multistart);
    parallelForm->setRowVisible(multistartLocalCombo, multistart);
    parallelForm->setRowVisible(multistartSeedEdit, multistart);
    parallelForm->setRowVisible(archIslandsSpin, archipelago);
    parallelForm->setRowVisible(archGensSpin, archipelago);
    parallelForm->setRowVisible(archLocalCombo, archipelago);
    parallelForm->setRowVisible(archPopSizesEdit, archipelago);
    parallelForm->setRowVisible(archSeedEdit, archipelago);
    parallelForm->setRowVisible(pagmoSeedEdit, pagmoKernel);
  }
}

void AltawrRunDialog::slotRun()
{
  double startHz = 0.0;
  double stopHz = 0.0;
  quint64 points = 0;
  QString error;
  if (!parseGrid(&startHz, &stopHz, &points, &error)) {
    QMessageBox::warning(this, tr("Run AltAWR optimization"), error);
    return;
  }
  QList<AltawrRunoptGoal> goals;
  if (!parseGoals(&goals, &error)) {
    QMessageBox::warning(this, tr("Run AltAWR optimization"), error);
    return;
  }
  // The parallel-execution and live-monitoring fields (named fail-fasts
  // mirroring the core's rules; the run gate re-validates).
  AltawrRunoptRequest validation;
  if (!parseParallel(&validation, &error)) {
    QMessageBox::warning(this, tr("Run AltAWR optimization"), error);
    return;
  }
  AltawrMonitorSetup monitorSetup;
  if (!parseMonitor(&monitorSetup, &error)) {
    QMessageBox::warning(this, tr("Run AltAWR optimization"), error);
    return;
  }
  bool budgetOk = false;
  const qulonglong budget =
      maxEvalsEdit->text().trimmed().toULongLong(&budgetOk);
  if (!budgetOk || budget < 1) {
    QMessageBox::warning(
        this, tr("Run AltAWR optimization"),
        tr("The budget must be a positive integer (evaluations)."));
    return;
  }
  const AltawrRunSettings accepted = collectSettings();
  // The project setup file: what to optimize for THIS schematic, written
  // atomically next to it on every accepted run so the goals/grid/algorithm
  // survive close/reopen and travel with the project. A storing failure is
  // named and non-fatal (the run still proceeds; the prefill falls back to
  // the QSettings last-state next time).
  if(!schematicPath.isEmpty()) {
    QString storeError;
    if(!altawrStoreOptSetup(schematicPath, accepted, &storeError)) {
      QMessageBox::warning(
          this, tr("Run AltAWR optimization"),
          tr("Could not save the AltAWR optimization setup file next to "
             "%1; the run proceeds without it.\n%2")
              .arg(QDir::toNativeSeparators(
                       altawrOptSetupPath(schematicPath)),
                   storeError));
    }
  }
  // Accepted inputs also persist as the next open's application-scope
  // prefill (stored before the run itself; a failed run does not undo the
  // prefill — the fields were valid for this schematic family either way).
  QSettings applicationSettings(QStringLiteral("qucs"), QStringLiteral("qucs_s"));
  altawrStoreRunSettings(applicationSettings, accepted);
  accept();
}

void AltawrRunDialog::fillRequest(AltawrRunoptRequest* request) const
{
  double startHz = 0.0;
  double stopHz = 0.0;
  quint64 points = 0;
  // Validation ran in slotRun; parse again (never fails here).
  QString ignored;
  parseGrid(&startHz, &stopHz, &points, &ignored);
  QList<AltawrRunoptGoal> goals;
  parseGoals(&goals, &ignored);

  request->gridStartHz = startHz;
  request->gridStopHz = stopHz;
  request->gridPoints = points;
  // The .SP binding (multi-.SP extension): the combo only offers the
  // analyses the preflight found, so the data is always a valid name. A
  // single-analysis schematic binds NOTHING explicitly: its canonical
  // export carries no analyses list (the byte-stable pre-extension shape),
  // and the core resolves names against that list — the default binding is
  // the analysis itself, so an empty request field is both correct and
  // byte-identical with the pre-extension runs.
  request->spAnalysis = preflight.analyses.size() > 1
                            ? analysisCombo->currentData().toString()
                            : QString();
  request->goals = goals;
  request->algorithm = static_cast<AltawrRunoptAlgorithm>(
      algorithmCombo->currentData().toInt());
  bool budgetOk = false;
  const qulonglong budget =
      maxEvalsEdit->text().trimmed().toULongLong(&budgetOk);
  request->maxEvals = (budgetOk && budget >= 1) ? budget : 200;
  request->solverBackend =
      solverBackendCombo->currentData().toString();
  parseParallel(request, &ignored);
  AltawrMonitorSetup monitorSetup;
  parseMonitor(&monitorSetup, &ignored);
  request->monitor = monitorSetup;
}

void AltawrRunDialog::slotProbeRemoteWorkers()
{
  // One probe flight at a time; the button re-enables when it lands.
  if(remoteProbeRunning || !remoteCheck->isChecked()) {
    return;
  }
  QString error;
  const QStringList endpoints = collectRemoteEndpoints(true, &error);
  if(!error.isEmpty()) {
    QMessageBox::warning(this, tr("Run AltAWR optimization"), error);
    return;
  }
  if(endpoints.isEmpty()) {
    QMessageBox::warning(
        this, tr("Run AltAWR optimization"),
        tr("Add at least one host:port endpoint before checking."));
    return;
  }
  remoteProbeRunning = true;
  probeEndpointsButton->setEnabled(false);
  probeEndpointsButton->setText(tr("Checking..."));
  const int rows = remoteEndpointsTable->rowCount();
  for(int row = 0; row < rows; ++row) {
    QTableWidgetItem* const status =
        remoteEndpointsTable->item(row, RemoteStatusColumn);
    if(status != nullptr) {
      status->setText(tr("checking..."));
    }
  }
  // The flight runs on a worker thread (an unreachable endpoint may take
  // the OS connect timeout). Each result lands via a queued invocation —
  // a queued metacall to a destroyed dialog is dropped by Qt's event
  // cleanup, so a dialog closed mid-probe is safe. The probe itself is the
  // RemoteBackend greeting path: construct (connect + GREETING verify,
  // named failure), report, destroy. batch_size = 0 keeps the pure v1
  // shape; the bounded frame timeout bounds the greeting wait.
  struct ProbeOutcome {
    QString endpoint;
    bool ok;
    QString engineVersion;
    QString workerLabel;
    QString failure;
  };
  const QStringList flight = endpoints;
  QThread* thread = QThread::create([this, flight]() {
    for(int index = 0; index < flight.size(); ++index) {
      const QString& text = flight.at(index);
      ProbeOutcome outcome;
      outcome.endpoint = text;
      outcome.ok = true;
      try {
        altawr::remote::RemoteBackend::Options options;
        options.frame_timeout_ms = 3000;
        options.batch_size = 0; // the pure v1 greeting shape
        altawr::remote::RemoteBackend backend(
            altawr::remote::Endpoint::parse(text.toStdString()), options);
        outcome.engineVersion =
            QLatin1String(backend.greeting().engine_version.c_str());
        outcome.workerLabel =
            QLatin1String(backend.greeting().worker_label.c_str());
      } catch(const std::exception& e) {
        outcome.ok = false;
        outcome.failure = QString::fromUtf8(e.what());
      }
      QMetaObject::invokeMethod(
          this,
          [this, outcome]() {
            // Map the outcome back onto the current table row by the
            // endpoint text (rows can be removed while probing); a
            // surviving match updates its status cell.
            for(int row = 0; row < remoteEndpointsTable->rowCount(); ++row) {
              const QTableWidgetItem* const item = remoteEndpointsTable->item(
                  row, RemoteEndpointColumn);
              if(item != nullptr && item->text().trimmed() == outcome.endpoint) {
                QTableWidgetItem* const status = remoteEndpointsTable->item(
                    row, RemoteStatusColumn);
                if(status != nullptr) {
                  status->setText(
                      outcome.ok
                          ? tr("OK — protocol v%1, engine %2, worker '%3'")
                                .arg(altawr::remote::kProtocolVersion)
                                .arg(outcome.engineVersion,
                                     outcome.workerLabel)
                          : tr("FAIL — %1").arg(outcome.failure));
                }
                break;
              }
            }
          },
          Qt::QueuedConnection);
    }
  });
  connect(thread, &QThread::finished, thread, &QObject::deleteLater);
  connect(thread, &QThread::finished, this, [this]() {
    // The queued outcome posts deliver before this queued finish reset
    // (same-target posted events keep order); the reset also recovers the
    // button when the flight aborted mid-way with an exception.
    remoteProbeRunning = false;
    probeEndpointsButton->setText(tr("Check"));
    probeEndpointsButton->setEnabled(remoteCheck->isChecked());
  });
  thread->start();
}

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
#include <QRegularExpressionValidator>
#include <QSettings>
#include <QDoubleSpinBox>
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

// The object-name prefix of the registry-driven parameter rows: the row
// editor of descriptor key K is findChild-able as "altawrParam_<K>".
const char ParamObjectNamePrefix[] = "altawrParam_";

QString paramObjectName(const QString& key)
{
  return QLatin1String(ParamObjectNamePrefix) + key;
}

// The current algorithm entry of the dialog's combo (null when the build
// somehow carries no certified algorithm — cannot happen: Grid and Random
// are always compiled in).
const AltawrRunoptAlgorithmEntry* currentAlgorithmEntry(
    const QList<AltawrRunoptAlgorithmEntry>& entries, const QComboBox* combo)
{
  const QString selected = combo->currentData().toString();
  for (const AltawrRunoptAlgorithmEntry& entry : entries) {
    if (entry.name == selected) {
      return &entry;
    }
  }
  return nullptr;
}

// The row spelling of one registry parameter key from the stored settings
// ("" = the descriptor default applies / the empty default list).
QString storedParamText(const AltawrRunSettings& settings, const QString& key)
{
  if (key == QLatin1String("multistart_k")) {
    return QString::number(settings.multistartK);
  }
  if (key == QLatin1String("multistart_local_algorithm")) {
    return settings.multistartLocalAlgorithm;
  }
  if (key == QLatin1String("multistart_seed")) {
    return QString::number(settings.multistartSeed);
  }
  if (key == QLatin1String("arch_islands")) {
    return QString::number(settings.archIslands);
  }
  if (key == QLatin1String("arch_gens_per_barrier")) {
    return QString::number(settings.archGensPerBarrier);
  }
  if (key == QLatin1String("arch_local_algorithm")) {
    return settings.archLocalAlgorithm;
  }
  if (key == QLatin1String("arch_pop_sizes")) {
    QStringList sizes;
    sizes.reserve(settings.archPopSizes.size());
    for (const quint64 size : settings.archPopSizes) {
      sizes.append(QString::number(size));
    }
    return sizes.join(QStringLiteral(", "));
  }
  if (key == QLatin1String("arch_seed")) {
    return QString::number(settings.archSeed);
  }
  if (key == QLatin1String("pagmo_seed")) {
    return QString::number(settings.pagmoSeed);
  }
  if (key == QLatin1String("pagmo_population")) {
    return QString::number(settings.pagmoPopulation);
  }
  if (key == QLatin1String("mbh_inner_algorithm")) {
    return settings.mbhInnerAlgorithm;
  }
  if (key == QLatin1String("mbh_inner_generations")) {
    return QString::number(settings.mbhInnerGenerations);
  }
  if (key == QLatin1String("mbh_stop")) {
    return QString::number(settings.mbhStop);
  }
  if (key == QLatin1String("mbh_perturb")) {
    return QString::number(settings.mbhPerturb);
  }
  return QString();
}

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
    // The variable-driven document mode (the A1 fix): an optimize variable
    // of the AltAWR canonical document, not a schematic component property.
    const QString componentCell = variable.variableDriven
        ? tr("VAR (document)")
        : variable.componentName;
    variableTable->setItem(row, 0, new QTableWidgetItem(componentCell));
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

  // Algorithm: the registry-driven combo (the W-J UI overhaul) — the
  // certified algorithms of THIS build, rendered from the altawr core's
  // algorithm registry (the same surface the CLI --algorithm uses). A new
  // core-certified algorithm appears here automatically; nothing in the
  // fork hardcodes the list. The evaluation budget of the run follows.
  algorithmEntries = altawrRunoptAlgorithmEntries();
  QGroupBox* algorithmGroup = new QGroupBox(tr("Algorithm"), this);
  QFormLayout* algorithmForm = new QFormLayout(algorithmGroup);
  algorithmCombo = new QComboBox(algorithmGroup);
  algorithmCombo->setObjectName(QStringLiteral("altawrAlgorithmCombo"));
  const QString defaultAlgorithmName = altawrRunoptDefaultAlgorithmName();
  int defaultIndex = 0;
  for (int index = 0; index < algorithmEntries.size(); ++index) {
    const AltawrRunoptAlgorithmEntry& entry = algorithmEntries.at(index);
    if (!entry.available) {
      continue; // the build does not compile the entry's library
    }
    algorithmCombo->addItem(entry.label, entry.name);
    if (entry.name == defaultAlgorithmName) {
      defaultIndex = algorithmCombo->count() - 1;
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
          [this]() { rebuildAlgorithmParams(); });
  mainLayout->addWidget(algorithmGroup);

  // The registry-driven per-algorithm parameter panel (the W-J UI
  // overhaul): every tunable of the selected certified algorithm, rendered
  // from the core registry's descriptors (seed, population sizes, mbh
  // inner gens/stop/perturb, multistart k, archipelago topology, ...) with
  // the certified defaults, bounds and meanings — nothing fork-side
  // hardcodes the rows. The panel rebuilds on every algorithm change; the
  // parallelization level (workers / frequency threads) stays in the
  // Parallel execution group below.
  QGroupBox* algorithmParamsGroup =
      new QGroupBox(tr("Algorithm parameters"), this);
  algorithmParamsGroup->setObjectName(
      QStringLiteral("altawrAlgorithmParamsGroup"));
  algorithmParamsForm = new QFormLayout(algorithmParamsGroup);
  mainLayout->addWidget(algorithmParamsGroup);

  // Parallel execution (run-monitor configuration slice): the
  // parallelization level of the run — the executor workers and the
  // per-evaluation frequency threads (the P_total rule keeps
  // freq_threads <= workers on the registry's executor algorithms) — plus
  // the remote-worker dispatch. The algorithm-specific tunables moved to
  // the registry-driven parameter panel above.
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
  // The additive infeasible-point policy (the A1 fix slice, the core's
  // E2eConfig::infeasible_penalty): a variable-driven search box over AWR
  // VAR bounds holds points whose derived parameters violate the engine
  // domain (a negative RCCOAX length) — the real Filt6resT2 project dies
  // at evaluation 15 without the policy. Default ON for the
  // variable-driven document mode (where such points are expected), OFF
  // for the certified element mode (bit-identical legacy default).
  penaltyCheck =
      new QCheckBox(tr("Price infeasible points as penalty"), parallelGroup);
  penaltyCheck->setObjectName(
      QStringLiteral("altawrInfeasiblePenaltyCheck"));
  penaltyCheck->setChecked(!preflight.canonicalDocumentPath.isEmpty());
  penaltyCheck->setToolTip(tr(
      "Price domain-infeasible and engine-failed evaluations as a "
      "total-reflection penalty record instead of terminating the run (the "
      "phase-3 guard semantics; the provenance names infeasible-penalty). "
      "A variable-driven document's VAR bounds can hold such points — an "
      "RCCOAX length derived from in-bounds variables can go negative. "
      "Unchecked keeps the certified terminal behavior."));
  parallelForm->addRow(penaltyCheck);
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
  // The time-based update interval (acceptance 5.4 "set the graph update
  // frequency, 1 Hz"): the field survives the dialog reopen through the
  // run-settings store. 1.0 s default = the owner's 1 Hz live graphs.
  monitorSecondsSpin = new QDoubleSpinBox(monitorGroup);
  monitorSecondsSpin->setObjectName(QStringLiteral("altawrMonitorSecondsSpin"));
  monitorSecondsSpin->setRange(0.1, 3600.0);
  monitorSecondsSpin->setDecimals(1);
  monitorSecondsSpin->setSingleStep(0.5);
  monitorSecondsSpin->setValue(1.0);
  monitorSecondsSpin->setToolTip(tr(
      "Publishes the live cost curve and refreshes the project graphs at "
      "most once per this interval, in addition to the K-evaluation "
      "cadence. 1.0 s = the AWR-style 1 Hz live update."));
  monitorForm->addRow(tr("Update interval (seconds)"), monitorSecondsSpin);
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
      "Plots the exact S curves of the best evaluation found so far. On "
      "the serial algorithms the curves come from the monitoring feed "
      "itself — no extra simulation is spent. For Multistart and "
      "Archipelago (and for the variable-driven document mode with any "
      "algorithm) the run re-evaluates the current best point out of band "
      "on publish ticks (throttled to one evaluation per two seconds) "
      "through the run's own engine — the core's documented consumer path "
      "for feeds that carry no engine result."));
  monitorForm->addRow(monitorSCheck);
  if(!preflight.canonicalDocumentPath.isEmpty()) {
    // The variable-driven document mode re-evaluates the best out of band
    // for every algorithm (see the tooltip): the live S curves work there
    // even on the executor algorithms — default them ON so the live
    // window shows the S response without extra clicks.
    monitorSCheck->setChecked(true);
  }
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
  // The parameter panel builds EXACTLY ONCE per dialog lifetime: the
  // prefill path (applySettings above) already rebuilt it for the stored
  // selection; this tail covers the no-prefill default selection. A second
  // build here was the W-E MSI reopen defect's first half (the first
  // editor set then lingered as a pending-deleteLater zombie that shadowed
  // the visible one in objectName lookups); the guarded single build plus
  // the synchronous teardown in rebuildAlgorithmParams remove the whole
  // mechanism class.
  if (!panelBuilt_) {
    rebuildAlgorithmParams();
  }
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
  settings.algorithm = algorithmCombo->currentData().toString();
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
  settings.pagmoPopulation = parallelRequest.pagmoPopulation;
  settings.mbhInnerAlgorithm = parallelRequest.mbhInnerAlgorithm;
  settings.mbhInnerGenerations = parallelRequest.mbhInnerGenerations;
  settings.mbhStop = parallelRequest.mbhStop;
  settings.mbhPerturb = parallelRequest.mbhPerturb;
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
  // The algorithm selection (registry-driven): find the stored certified
  // name in the combo. A stored name this build does not compile keeps the
  // default entry — the request validation names the unavailability if the
  // stored explicit name is ever picked up by a non-dialog path; the combo
  // itself can only emit compiled-in names (the same precedent as the
  // solver backend below).
  {
    QSignalBlocker blocker(algorithmCombo);
    const int algorithmIndex = algorithmCombo->findData(settings.algorithm);
    algorithmCombo->setCurrentIndex(algorithmIndex >= 0
                                        ? algorithmIndex
                                        : algorithmCombo->currentIndex());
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
  monitorCheck->setChecked(settings.monitor.enabled);
  monitorEverySpin->setValue(settings.monitor.everyEvaluations);
  monitorSecondsSpin->setValue(settings.monitor.updateSeconds > 0.0
                                   ? settings.monitor.updateSeconds
                                   : 1.0);
  monitorBestCheck->setChecked(settings.monitor.plotBestCost);
  monitorScatterCheck->setChecked(settings.monitor.plotScatter);
  monitorSCheck->setChecked(settings.monitor.plotSCurves);
  // The registry-driven parameter rows of the stored algorithm, rebuilt
  // LAST (the combo selection was set above with blocked signals): the
  // stored values win over any in-session edits (the memory clears and
  // the rebuild does NOT re-capture the outgoing editors), the executor
  // rule (no live S curves on the multistart/archipelago master commits)
  // wins over a stored S-curve preference — the same order the
  // pre-overhaul constructor applied.
  lastParamValues_.clear();
  appliedSettings_ = settings;
  rebuildAlgorithmParams(false);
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
  // The registry-driven per-algorithm parameter rows (fail-fast per row,
  // the error names the row label; the gates mirror the core's rules).
  if (!parseAlgorithmParams(request, error)) {
    return false;
  }
  // The named fail-fasts mirroring the core's rules (the P_total budget
  // rule, the algorithm-specific parameters, the 32-bit pagmo seed range,
  // the mbh restart gates).
  return altawrValidateParallelConfig(*request, error);
}

bool AltawrRunDialog::parseMonitor(AltawrMonitorSetup* setup,
                                   QString* error) const
{
  setup->enabled = monitorCheck->isChecked();
  setup->everyEvaluations = monitorEverySpin->value();
  setup->updateSeconds = monitorSecondsSpin->value();
  setup->plotBestCost = monitorBestCheck->isChecked();
  setup->plotScatter = monitorScatterCheck->isChecked();
  setup->plotSCurves = monitorSCheck->isChecked();
  return altawrValidateMonitorSetup(*setup, error);
}

void AltawrRunDialog::rebuildAlgorithmParams(bool captureSessionEdits)
{
  if (algorithmParamsForm == nullptr) {
    return;
  }
  // The in-session per-algorithm edit memory: snapshot the LIVE editor map
  // before clearing, so switching algorithms away and back restores the
  // values the user typed. applySettings passes false — its cleared
  // memory must stay cleared, otherwise this snapshot would re-enter the
  // old editor values and silently override the stored state being
  // applied.
  if (captureSessionEdits) {
    for (auto it = paramEditors_.cbegin(); it != paramEditors_.cend(); ++it) {
      const QString& key = it.key();
      if (auto* edit = qobject_cast<QLineEdit*>(it.value())) {
        lastParamValues_.insert(key, edit->text().trimmed());
      } else if (auto* combo = qobject_cast<QComboBox*>(it.value())) {
        lastParamValues_.insert(key, combo->currentText());
      }
    }
  }
  // Clear the previous algorithm's rows and DESTROY the old editors
  // SYNCHRONOUSLY. deleteLater() is wrong here by construction: posted
  // from the constructor (outside any event loop, or inside exec()'s
  // nested level) the deletion fires only when that loop level returns —
  // i.e. never during the dialog's lifetime — so the stale editor set
  // stayed a live child the whole time, and a first-match objectName
  // lookup picked it over the visible set (the W-E MSI reopen defect:
  // typed islands 8, stale 6 ran). Plain delete is safe: nothing holds
  // these pointers beyond this function and the layout rows were already
  // taken (takeRow transferred ownership of the items, not the widgets).
  while (algorithmParamsForm->rowCount() > 0) {
    QFormLayout::TakeRowResult row = algorithmParamsForm->takeRow(0);
    for (QLayoutItem* item : {row.labelItem, row.fieldItem}) {
      if (item == nullptr) {
        continue;
      }
      if (QWidget* widget = item->widget()) {
        delete widget;
      }
      delete item;
    }
  }
  paramEditors_.clear();
  const AltawrRunoptAlgorithmEntry* entry = currentAlgorithmEntry(
      algorithmEntries, algorithmCombo);
  // The live S-curve toggle: the executor algorithms' master commits
  // (multistart/archipelago, the registry's executor flag) carry no
  // per-evaluation engine result — EXCEPT in the variable-driven document
  // mode, where the orchestration re-evaluates the current best out of
  // band on publish ticks (the core's documented consumer path). Disable
  // the toggle only for an element-mode executor run.
  const bool executor = entry != nullptr && entry->executor;
  const bool outOfBandReeval = !preflight.canonicalDocumentPath.isEmpty();
  monitorSCheck->setEnabled(!executor || outOfBandReeval);
  if (!monitorSCheck->isEnabled()) {
    monitorSCheck->setChecked(false);
  }
  if (entry == nullptr || entry->params.isEmpty()) {
    QLabel* empty = new QLabel(
        tr("This algorithm has no tunables of its own (the budget and the "
           "parallelization level below apply)."),
        algorithmParamsForm->parentWidget());
    empty->setObjectName(QStringLiteral("altawrParamsEmptyLabel"));
    algorithmParamsForm->addRow(empty);
    panelBuilt_ = true;
    return;
  }
  for (const AltawrRunoptAlgorithmParam& param : entry->params) {
    QWidget* editor = nullptr;
    switch (param.type) {
    case AltawrRunoptAlgorithmParam::Type::Choice: {
      auto* combo = new QComboBox(algorithmParamsForm->parentWidget());
      combo->addItems(param.choices);
      combo->setObjectName(paramObjectName(param.key));
      combo->setToolTip(param.meaning);
      editor = combo;
      break;
    }
    case AltawrRunoptAlgorithmParam::Type::UintList: {
      auto* edit = new QLineEdit(algorithmParamsForm->parentWidget());
      edit->setObjectName(paramObjectName(param.key));
      edit->setToolTip(param.meaning);
      // empty = the documented default list
      edit->setPlaceholderText(tr("empty = the documented default"));
      editor = edit;
      break;
    }
    case AltawrRunoptAlgorithmParam::Type::Uinteger: {
      auto* edit = new QLineEdit(algorithmParamsForm->parentWidget());
      edit->setObjectName(paramObjectName(param.key));
      edit->setValidator(new QRegularExpressionValidator(
          QRegularExpression(QStringLiteral("[0-9]{1,20}")), edit));
      edit->setProperty("altawrParamDefault",
                        QString::number(param.defaultValue));
      edit->setToolTip(param.meaning);
      editor = edit;
      break;
    }
    case AltawrRunoptAlgorithmParam::Type::Real: {
      auto* edit = new QLineEdit(algorithmParamsForm->parentWidget());
      edit->setObjectName(paramObjectName(param.key));
      edit->setValidator(new QRegularExpressionValidator(
          QRegularExpression(QStringLiteral("[0-9]*\\.?[0-9]+")), edit));
      edit->setToolTip(param.meaning);
      editor = edit;
      break;
    }
    }
    // The row value: the in-session edit memory wins, then the last
    // applied stored state, then the certified descriptor default (the
    // empty spelling each editor starts with).
    const QString value =
        lastParamValues_.contains(param.key)
            ? lastParamValues_.value(param.key)
            : storedParamText(appliedSettings_, param.key);
    algorithmParamsForm->addRow(param.label, editor);
    paramEditors_.insert(param.key, editor);
    applyParamRow(param, value);
  }
  panelBuilt_ = true;
}

void AltawrRunDialog::applyParamRow(const AltawrRunoptAlgorithmParam& param,
                                    const QString& text)
{
  // The LIVE editor of this row (the map the panel registered at build
  // time); never a findChild lookup, whose first-match order could land
  // on a stale editor set.
  QWidget* const editor = paramEditors_.value(param.key);
  if (editor == nullptr) {
    return;
  }
  switch (param.type) {
  case AltawrRunoptAlgorithmParam::Type::Choice: {
    if (auto* combo = qobject_cast<QComboBox*>(editor)) {
      const int index = combo->findText(text);
      combo->setCurrentIndex(index >= 0 ? index : 0);
    }
    break;
  }
  case AltawrRunoptAlgorithmParam::Type::Uinteger: {
    if (auto* edit = qobject_cast<QLineEdit*>(editor)) {
      // Empty = the certified descriptor default (the stored-value rule).
      edit->setText(text.isEmpty()
                        ? edit->property("altawrParamDefault").toString()
                        : text);
    }
    break;
  }
  case AltawrRunoptAlgorithmParam::Type::Real: {
    if (auto* edit = qobject_cast<QLineEdit*>(editor)) {
      edit->setText(text.isEmpty()
                        ? QString::number(param.defaultValue)
                        : text);
    }
    break;
  }
  case AltawrRunoptAlgorithmParam::Type::UintList: {
    if (auto* edit = qobject_cast<QLineEdit*>(editor)) {
      edit->setText(text); // empty = the documented default list
    }
    break;
  }
  }
}

QString AltawrRunDialog::paramRowText(const QString& key) const
{
  QWidget* const editor = paramEditors_.value(key);
  if (editor == nullptr) {
    return QString();
  }
  if (auto* edit = qobject_cast<QLineEdit*>(editor)) {
    return edit->text().trimmed();
  }
  if (auto* combo = qobject_cast<QComboBox*>(editor)) {
    return combo->currentText();
  }
  return QString();
}

bool AltawrRunDialog::parseAlgorithmParams(AltawrRunoptRequest* request,
                                           QString* error) const
{
  const AltawrRunoptAlgorithmEntry* entry = currentAlgorithmEntry(
      algorithmEntries, algorithmCombo);
  if (entry == nullptr) {
    *error = tr("the algorithm selection is not a certified registry entry");
    return false;
  }
  for (const AltawrRunoptAlgorithmParam& param : entry->params) {
    const QString text = paramRowText(param.key);
    switch (param.type) {
    case AltawrRunoptAlgorithmParam::Type::Choice: {
      // The combo can only emit the certified spellings.
      if (param.key == QLatin1String("multistart_local_algorithm")) {
        request->multistartLocalAlgorithm = text;
      } else if (param.key == QLatin1String("arch_local_algorithm")) {
        request->archLocalAlgorithm = text;
      } else if (param.key == QLatin1String("mbh_inner_algorithm")) {
        request->mbhInnerAlgorithm = text;
      }
      break;
    }
    case AltawrRunoptAlgorithmParam::Type::UintList: {
      if (param.key == QLatin1String("arch_pop_sizes")) {
        request->archPopSizes.clear();
        if (!text.isEmpty()) {
          const QStringList tokens = text.split(
              QRegularExpression(QStringLiteral("[,\\s]+")),
              Qt::SkipEmptyParts);
          for (int index = 0; index < tokens.size(); ++index) {
            bool sizeOk = false;
            const qulonglong size = tokens.at(index).toULongLong(&sizeOk);
            if (!sizeOk || size < 1) {
              *error = tr("%1 must be a comma-separated list of positive "
                          "integers (got \"%2\" at position %3).")
                           .arg(param.label, tokens.at(index))
                           .arg(index + 1);
              return false;
            }
            request->archPopSizes.append(size);
          }
        }
      }
      break;
    }
    case AltawrRunoptAlgorithmParam::Type::Uinteger: {
      const QString effective =
          text.isEmpty() ? QString::number(param.defaultValue) : text;
      bool ok = false;
      const qulonglong value = effective.toULongLong(&ok);
      if (!ok) {
        *error = tr("%1 must be a non-negative integer (got \"%2\").")
                     .arg(param.label, effective);
        return false;
      }
      if (param.key == QLatin1String("multistart_k")) {
        if (value < 1) {
          *error = tr("%1 must be at least one.").arg(param.label);
          return false;
        }
        request->multistartK = value;
      } else if (param.key == QLatin1String("multistart_seed")) {
        request->multistartSeed = value;
      } else if (param.key == QLatin1String("arch_islands")) {
        if (value < 2) {
          *error = tr("%1 must be at least two.").arg(param.label);
          return false;
        }
        request->archIslands = value;
      } else if (param.key == QLatin1String("arch_gens_per_barrier")) {
        if (value < 1) {
          *error = tr("%1 must be at least one.").arg(param.label);
          return false;
        }
        request->archGensPerBarrier = value;
      } else if (param.key == QLatin1String("arch_seed")) {
        request->archSeed = value;
      } else if (param.key == QLatin1String("pagmo_seed")) {
        if (value > quint64(0xffffffffULL)) {
          *error = tr("%1 must fit the 32-bit pagmo seed range (max "
                      "4294967295); got %2.")
                       .arg(param.label)
                       .arg(value);
          return false;
        }
        request->pagmoSeed = value;
      } else if (param.key == QLatin1String("pagmo_population")) {
        if (value < 1) {
          *error = tr("%1 must be at least one.").arg(param.label);
          return false;
        }
        request->pagmoPopulation = value;
      } else if (param.key == QLatin1String("mbh_inner_generations")) {
        if (value < 1) {
          *error = tr("%1 must be at least one.").arg(param.label);
          return false;
        }
        request->mbhInnerGenerations = value;
      } else if (param.key == QLatin1String("mbh_stop")) {
        if (value < 1) {
          *error = tr("%1 must be at least one.").arg(param.label);
          return false;
        }
        request->mbhStop = value;
      }
      break;
    }
    case AltawrRunoptAlgorithmParam::Type::Real: {
      const QString effective =
          text.isEmpty() ? QString::number(param.defaultValue) : text;
      bool ok = false;
      const double value = effective.toDouble(&ok);
      if (!ok || !qIsFinite(value)) {
        *error = tr("%1 must be a finite number (got \"%2\").")
                     .arg(param.label, effective);
        return false;
      }
      if (param.key == QLatin1String("mbh_perturb")) {
        // The core's adapter gate: the perturbation window is (0, 1].
        if (value <= 0.0 || value > 1.0) {
          *error = tr("%1 must be in (0, 1].").arg(param.label);
          return false;
        }
        request->mbhPerturb = value;
      }
      break;
    }
    }
  }
  return true;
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
  // The variable-driven document mode (the A1 fix): the request carries the
  // document path (the run consumes the document, not a bridge re-export)
  // and the infeasible-point policy checkbox of the parallel group.
  request->canonicalDocumentPath = preflight.canonicalDocumentPath;
  request->infeasiblePenalty = penaltyCheck->isChecked();
  request->algorithm = algorithmCombo->currentData().toString();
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

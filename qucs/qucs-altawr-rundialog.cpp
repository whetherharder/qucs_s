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
#include <QTimer>
#include <QVBoxLayout>
#include <QtGlobal>

#include <cmath>

namespace {

// The column order of the Goal table.
enum GoalColumn {
  GoalKindColumn = 0,
  GoalRowPortColumn,
  GoalColumnPortColumn,
  GoalRuleColumn,
  GoalTargetColumn,
  GoalWeightColumn,
  GoalDbColumn,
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
  // sets every goal window over) exactly this grid.
  QGroupBox* gridGroup = new QGroupBox(tr("Frequency grid (.SP)"), this);
  QFormLayout* gridForm = new QFormLayout(gridGroup);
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
  // the rule, the flat target, the weight and the dB checkbox of the
  // magnitude kinds). Every goal window covers the whole run grid.
  QGroupBox* goalGroup = new QGroupBox(tr("Goals"), this);
  QVBoxLayout* goalLayout = new QVBoxLayout(goalGroup);
  goalsTable = new QTableWidget(goalGroup);
  goalsTable->setObjectName(QStringLiteral("altawrGoalsTable"));
  goalsTable->setColumnCount(7);
  goalsTable->setHorizontalHeaderLabels(QStringList{
      tr("Measurement"), tr("Port i"), tr("Port j"), tr("Rule"),
      tr("Target"), tr("Weight"), tr("dB")});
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
    addGoalRow(goal.kind, goal.db, goal.rowPort, goal.columnPort, goal.rule,
               goal.target, goal.weight);
  }
}

void AltawrRunDialog::addGoalRow(AltawrRunoptGoalKind kind, bool db,
                                 quint32 rowPort, quint32 columnPort,
                                 AltawrRunoptRule rule, double target,
                                 double weight)
{
  const int row = goalsTable->rowCount();
  goalsTable->insertRow(row);

  auto* kindCombo = new QComboBox(goalsTable);
  for (const GoalKindEntry& entry : GoalKinds) {
    kindCombo->addItem(QLatin1String(entry.label),
                       static_cast<int>(entry.kind));
    if (entry.kind == kind) {
      kindCombo->setCurrentIndex(kindCombo->count() - 1);
    }
  }
  goalsTable->setCellWidget(row, GoalKindColumn, kindCombo);

  auto* rowPortEdit = new QSpinBox(goalsTable);
  rowPortEdit->setRange(1, 999);
  rowPortEdit->setValue(static_cast<int>(rowPort));
  goalsTable->setCellWidget(row, GoalRowPortColumn, rowPortEdit);

  auto* columnPortEdit = new QSpinBox(goalsTable);
  columnPortEdit->setRange(1, 999);
  columnPortEdit->setValue(static_cast<int>(columnPort));
  goalsTable->setCellWidget(row, GoalColumnPortColumn, columnPortEdit);

  auto* ruleCombo = new QComboBox(goalsTable);
  ruleCombo->addItem(tr("equal"), static_cast<int>(AltawrRunoptRule::Equal));
  ruleCombo->addItem(tr("less than"),
                     static_cast<int>(AltawrRunoptRule::LessThan));
  ruleCombo->addItem(tr("greater than"),
                     static_cast<int>(AltawrRunoptRule::GreaterThan));
  const int ruleIndex =
      ruleCombo->findData(static_cast<int>(rule));
  if (ruleIndex >= 0) {
    ruleCombo->setCurrentIndex(ruleIndex);
  }
  goalsTable->setCellWidget(row, GoalRuleColumn, ruleCombo);

  auto* targetEdit = new QLineEdit(goalsTable);
  targetEdit->setText(QString::number(target, 'g', 10));
  goalsTable->setCellWidget(row, GoalTargetColumn, targetEdit);

  auto* weightEdit = new QLineEdit(goalsTable);
  weightEdit->setText(QString::number(weight, 'g', 10));
  goalsTable->setCellWidget(row, GoalWeightColumn, weightEdit);

  auto* dbCheck = new QCheckBox(goalsTable);
  dbCheck->setChecked(db);
  goalsTable->setCellWidget(row, GoalDbColumn, dbCheck);

  // Enablement follows the kind: the dB checkbox exists only for the
  // magnitude families, and the VSWR family reads |S_row,row| so its column
  // port is dead.
  const auto updateEnablement = [kindCombo, columnPortEdit, dbCheck]() {
    const auto selected =
        static_cast<AltawrRunoptGoalKind>(kindCombo->currentData().toInt());
    const bool magnitude = selected != AltawrRunoptGoalKind::Angle;
    dbCheck->setEnabled(magnitude);
    if (!magnitude) {
      dbCheck->setChecked(false);
    }
    columnPortEdit->setEnabled(selected != AltawrRunoptGoalKind::Vswr);
  };
  connect(kindCombo, &QComboBox::currentIndexChanged, kindCombo,
          updateEnablement);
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
    const auto* weightEdit =
        qobject_cast<const QLineEdit*>(goalsTable->cellWidget(row, GoalWeightColumn));
    const auto* dbCheck =
        qobject_cast<const QCheckBox*>(goalsTable->cellWidget(row, GoalDbColumn));
    // The rows are built exclusively by addGoalRow; a missing editor is a
    // programming error, not a user input problem.
    if (!kindCombo || !rowPortEdit || !columnPortEdit || !ruleCombo ||
        !targetEdit || !weightEdit || !dbCheck) {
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
    bool weightOk = false;
    goal.weight = weightEdit->text().toDouble(&weightOk);
    if (!weightOk || goal.weight <= 0.0 || !qIsFinite(goal.weight)) {
      *error = tr("%1 the weight \"%2\" must be a positive finite number.")
                   .arg(what, weightEdit->text());
      return false;
    }
    goals->append(goal);
  }
  // Shared per-row validation (ports, finiteness): fail-fast per row.
  return altawrValidateRunoptGoals(*goals, error);
}

bool AltawrRunDialog::parseParallel(AltawrRunoptRequest* request,
                                    QString* error) const
{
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

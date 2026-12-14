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

  // Algorithm: limited to what the altawr e2e core certifies in this build.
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
  mainLayout->addWidget(algorithmGroup);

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
  request->maxEvals = 200; // the certified e2e default budget
}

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

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QtGlobal>

#include <cmath>

AltawrRunDialog::AltawrRunDialog(const AltawrRunoptPreflight& preflightData,
                                 QWidget* parent)
  : QDialog(parent), preflight(preflightData)
{
  setWindowTitle(tr("Run AltAWR optimization"));
  setModal(true);

  QVBoxLayout* mainLayout = new QVBoxLayout(this);

  // Frequency grid (.SP), prefilled and editable; the run evaluates (and
  // sets the goal window over) exactly this grid.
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

  // Goal: the certified |S(1,1)| measurement with a caller-chosen rule and
  // flat target.
  QGroupBox* goalGroup = new QGroupBox(tr("Goal"), this);
  QFormLayout* goalForm = new QFormLayout(goalGroup);
  goalForm->addRow(tr("Measurement"), new QLabel(QStringLiteral("|S(1,1)|"), goalGroup));
  QHBoxLayout* goalRow = new QHBoxLayout;
  ruleCombo = new QComboBox(goalGroup);
  ruleCombo->setObjectName(QStringLiteral("altawrRuleCombo"));
  ruleCombo->addItem(tr("equal"), static_cast<int>(AltawrRunoptRule::Equal));
  ruleCombo->addItem(tr("less than"),
                     static_cast<int>(AltawrRunoptRule::LessThan));
  ruleCombo->addItem(tr("greater than"),
                     static_cast<int>(AltawrRunoptRule::GreaterThan));
  goalRow->addWidget(ruleCombo);
  targetEdit = new QLineEdit(QStringLiteral("0"), goalGroup);
  goalRow->addWidget(targetEdit);
  dbCheck = new QCheckBox(tr("dB"), goalGroup);
  goalRow->addWidget(dbCheck);
  goalForm->addRow(tr("Rule and target"), goalRow);
  weightEdit = new QLineEdit(QStringLiteral("1"), goalGroup);
  goalForm->addRow(tr("Weight"), weightEdit);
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

bool AltawrRunDialog::parseGoal(double* target, double* weight,
                                QString* error) const
{
  bool targetOk = false;
  bool weightOk = false;
  *target = targetEdit->text().toDouble(&targetOk);
  *weight = weightEdit->text().toDouble(&weightOk);
  if (!targetOk || !qIsFinite(*target)) {
    *error = tr("The goal target must be a finite number.");
    return false;
  }
  if (!weightOk || !(*weight > 0.0) || !qIsFinite(*weight)) {
    *error = tr("The goal weight must be a positive finite number.");
    return false;
  }
  return true;
}

void AltawrRunDialog::slotRun()
{
  double startHz = 0.0;
  double stopHz = 0.0;
  quint64 points = 0;
  double target = 0.0;
  double weight = 0.0;
  QString error;
  if (!parseGrid(&startHz, &stopHz, &points, &error)) {
    QMessageBox::warning(this, tr("Run AltAWR optimization"), error);
    return;
  }
  if (!parseGoal(&target, &weight, &error)) {
    QMessageBox::warning(this, tr("Run AltAWR optimization"), error);
    return;
  }
  accept();
}

void AltawrRunDialog::fillRequest(AltawrRunoptRequest* request) const
{
  double startHz = 0.0;
  double stopHz = 0.0;
  quint64 points = 0;
  double target = 0.0;
  double weight = 0.0;
  // Validation ran in slotRun; parse again (never fails here).
  QString ignored;
  parseGrid(&startHz, &stopHz, &points, &ignored);
  parseGoal(&target, &weight, &ignored);

  request->gridStartHz = startHz;
  request->gridStopHz = stopHz;
  request->gridPoints = points;
  request->rule = static_cast<AltawrRunoptRule>(ruleCombo->currentData().toInt());
  request->target = target;
  request->db = dbCheck->isChecked();
  request->weight = weight;
  request->algorithm = static_cast<AltawrRunoptAlgorithm>(
      algorithmCombo->currentData().toInt());
  request->maxEvals = 200; // the certified e2e default budget
}

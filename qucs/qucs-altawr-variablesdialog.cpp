/***************************************************************************
                        qucs-altawr-variablesdialog.cpp
                              ---------------------
    begin                : Fri Dec 19 2026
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

// See qucs-altawr-variablesdialog.hpp. The row values spell exactly what
// the certified canonical carries: a variable renders its typed value
// (number + unit when it carries one), an equation renders its verbatim
// brace expression. The Revert target is the dialog-open snapshot.

#include "qucs-altawr-variablesdialog.hpp"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

namespace {

// The display text of one canonical typed value (the layout builder's
// spelling: the number plus the unit when it carries one).
QString variableValueText(const QJsonObject& value)
{
  const QString type = value.value(QStringLiteral("type")).toString();
  if(type == QLatin1String("integer") || type == QLatin1String("real")) {
    const QJsonValue number = value.value(QStringLiteral("value"));
    if(!number.isDouble()) return QString();
    QString text = QString::number(number.toDouble(), 'g', 15);
    const QString unit = value.value(QStringLiteral("unit")).toString();
    if(!unit.isEmpty() && unit != QLatin1String("none"))
      text += QLatin1Char(' ') + unit;
    return text;
  }
  if(type == QLatin1String("boolean"))
    return value.value(QStringLiteral("value")).toBool()
               ? QStringLiteral("true")
               : QStringLiteral("false");
  if(type == QLatin1String("text"))
    return value.value(QStringLiteral("value")).toString();
  return QString();
}

QList<AltawrVariableEdit> parseMembers(const QJsonObject& root,
                                       const char* member, bool valueSpelling)
{
  QList<AltawrVariableEdit> out;
  const QJsonArray array = root.value(QLatin1String(member)).toArray();
  for(const QJsonValue& entry : array) {
    const QJsonObject object = entry.toObject();
    AltawrVariableEdit edit;
    edit.name = object.value(QStringLiteral("name")).toString();
    if(valueSpelling)
      edit.text = variableValueText(
          object.value(QStringLiteral("value")).toObject());
    else
      edit.text = object.value(QStringLiteral("expression")).toString();
    out.append(edit);
  }
  return out;
}

} // namespace

AltawrVariablesDialog::AltawrVariablesDialog(QWidget* parent)
  : QDialog(parent)
{
  setWindowTitle(tr("Глобальные переменные AltAWR"));
  setModal(true);
  resize(560, 480);

  QVBoxLayout* layout = new QVBoxLayout(this);
  layout->addWidget(new QLabel(
      tr("Глобальные переменные проекта (имя = значение) и уравнения (имя = "
         "expression), verbatim from the canonical document. Apply "
         "re-resolves the dependent element parameters through the "
         "certified evaluator; a broken expression is a named error and "
         "the document stays untouched."), this));
  layout->addWidget(new QLabel(tr("Переменные"), this));

  table = new QTableWidget(0, 2, this);
  table->setHorizontalHeaderLabels({tr("Имя"), tr("Значение")});
  table->horizontalHeader()->setStretchLastSection(true);
  table->verticalHeader()->setVisible(false);
  layout->addWidget(table, 2);

  layout->addWidget(new QLabel(tr("Уравнения"), this));
  QTableWidget* equationsTable = new QTableWidget(0, 2, this);
  equationsTable->setObjectName(QStringLiteral("altawrEquationsTable"));
  equationsTable->setHorizontalHeaderLabels({tr("Имя"), tr("Выражение")});
  equationsTable->horizontalHeader()->setStretchLastSection(true);
  equationsTable->verticalHeader()->setVisible(false);
  layout->addWidget(equationsTable, 3);

  errorLabel = new QLabel(this);
  errorLabel->setStyleSheet(QStringLiteral("color: #a00000;"));
  errorLabel->setWordWrap(true);
  errorLabel->hide();
  layout->addWidget(errorLabel);

  QHBoxLayout* buttons = new QHBoxLayout();
  QPushButton* apply = new QPushButton(tr("Применить"), this);
  connect(apply, &QPushButton::clicked, this,
          &AltawrVariablesDialog::collectAndApply);
  QPushButton* revert = new QPushButton(tr("Вернуть"), this);
  connect(revert, &QPushButton::clicked, this,
          &AltawrVariablesDialog::revertRequested);
  QPushButton* close = new QPushButton(tr("Закрыть"), this);
  connect(close, &QPushButton::clicked, this, &QDialog::close);
  buttons->addWidget(apply);
  buttons->addWidget(revert);
  buttons->addStretch(1);
  buttons->addWidget(close);
  layout->addLayout(buttons);
}

void AltawrVariablesDialog::loadFrom(const QString& canonicalText,
                                     bool resetSnapshot)
{
  QJsonParseError parseError;
  const QJsonDocument document =
      QJsonDocument::fromJson(canonicalText.toUtf8(), &parseError);
  if(parseError.error != QJsonParseError::NoError || !document.isObject())
    return;
  const QJsonObject root = document.object();

  auto fill = [this](QTableWidget* t, const QList<AltawrVariableEdit>& rows) {
    t->setRowCount(rows.size());
    for(int row = 0; row < rows.size(); ++row) {
      QTableWidgetItem* const name =
          new QTableWidgetItem(rows.at(row).name);
      name->setFlags(name->flags() & ~Qt::ItemIsEditable);
      t->setItem(row, 0, name);
      t->setItem(row, 1, new QTableWidgetItem(rows.at(row).text));
    }
  };

  const QList<AltawrVariableEdit> variables =
      parseMembers(root, "variables", true);
  const QList<AltawrVariableEdit> equations =
      parseMembers(root, "equations", false);
  fill(table, variables);
  fill(findChild<QTableWidget*>(QStringLiteral("altawrEquationsTable")),
       equations);
  errorLabel->hide();

  if(resetSnapshot) {
    snapshotText = canonicalText;
    snapshotVariables = variables;
    snapshotEquations = equations;
  }
}

void AltawrVariablesDialog::showError(const QString& message)
{
  errorLabel->setText(message);
  errorLabel->show();
}

void AltawrVariablesDialog::collectAndApply()
{
  const auto collect = [](QTableWidget* t) {
    QList<AltawrVariableEdit> rows;
    for(int row = 0; row < t->rowCount(); ++row) {
      const QTableWidgetItem* const name = t->item(row, 0);
      const QTableWidgetItem* const value = t->item(row, 1);
      if(name == nullptr || value == nullptr) continue;
      AltawrVariableEdit edit;
      edit.name = name->text().trimmed();
      edit.text = value->text();
      rows.append(edit);
    }
    return rows;
  };
  QTableWidget* equationsTable =
      findChild<QTableWidget*>(QStringLiteral("altawrEquationsTable"));
  emit applyRequested(collect(table), collect(equationsTable));
}

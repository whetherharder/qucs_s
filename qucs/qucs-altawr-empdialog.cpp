/***************************************************************************
                           qucs-altawr-empdialog.cpp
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

// See qucs-altawr-empdialog.hpp. The endpoint persists in the qucs settings
// ("altawrEmpWorkerEndpoint") — the same store the other AltAWR session
// fields use, so a configured VM worker survives restarts.

#include "qucs-altawr-empdialog.hpp"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

#include "settings.h"

AltawrEmpDialog::AltawrEmpDialog(const QString& defaultOutputName,
                                 QWidget* parent)
  : QDialog(parent)
{
  setWindowTitle(tr("Сохранить как проект AWR (.emp)"));
  setModal(true);

  QVBoxLayout* layout = new QVBoxLayout(this);
  QFormLayout* form = new QFormLayout();
  endpointEdit = new QLineEdit(
      _settings::Get().item<QString>(QStringLiteral(
          "altawrEmpWorkerEndpoint")), this);
  endpointEdit->setPlaceholderText(QStringLiteral("127.0.0.1:17001"));
  endpointEdit->setMinimumWidth(220);
  form->addRow(tr("Рабочий процесс AWRDE (host:port)"), endpointEdit);
  nameEdit = new QLineEdit(defaultOutputName, this);
  form->addRow(tr("Имя файла проекта"), nameEdit);
  layout->addLayout(form);

  QLabel* hint = new QLabel(
      tr("Подлинный .emp создаётся на машине рабочего процесса (AWRDE + "
         "emp_export). Without a reachable worker the export fails with a "
         "named message and nothing is written."), this);
  hint->setWordWrap(true);
  layout->addWidget(hint);

  QDialogButtonBox* buttons = new QDialogButtonBox(
      QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  buttons->button(QDialogButtonBox::Ok)->setText(tr("Экспорт"));
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  layout->addWidget(buttons);
}

QString AltawrEmpDialog::endpoint() const
{
  return endpointEdit->text().trimmed();
}

QString AltawrEmpDialog::outputName() const
{
  return nameEdit->text().trimmed();
}

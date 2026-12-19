/***************************************************************************
                        qucs-altawr-variablesdialog.hpp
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

// The global variables editor (import-editability, acceptance 10.B): the
// project tree's Global Equations node opens this dialog listing the
// canonical `variables` and `equations` members verbatim ("name = value"
// rows). The dialog is data-only: Apply emits the edited rows, Revert
// emits the snapshot request; the app performs the certified validation
// (altawrApplyVariablesEdit), writes the sidecar, journals the outcome and
// hands the new canonical text back through loadFrom(). A broken
// expression therefore lands as a named error (journal + the dialog's
// error label) with the canonical untouched.

#ifndef QUCS_ALTAWR_VARIABLESDIALOG_HPP
#define QUCS_ALTAWR_VARIABLESDIALOG_HPP

#include "qucs-altawr-sync.hpp"

#include <QDialog>
#include <QList>
#include <QString>

class QLabel;
class QTableWidget;

class AltawrVariablesDialog : public QDialog {
  Q_OBJECT

public:
  explicit AltawrVariablesDialog(QWidget* parent = nullptr);

  // Rebuilds the rows from the canonical text (the variables section and
  // the equations section, in the canonical order). *snapshot marks the
  // dialog's own Revert target.
  void loadFrom(const QString& canonicalText, bool resetSnapshot);
  // The named error line under the table (a failed Apply).
  void showError(const QString& message);
  // The dialog-open canonical text (the Revert target the app writes back).
  const QString& snapshot() const { return snapshotText; }

signals:
  // The user pressed Apply: the edited rows of both sections.
  void applyRequested(const QList<AltawrVariableEdit>& variables,
                      const QList<AltawrVariableEdit>& equations);
  // The user pressed Revert: the app restores the snapshot canonical.
  void revertRequested();

private:
  void collectAndApply();

  QTableWidget* table;
  QLabel* errorLabel;
  QString snapshotText;
  QList<AltawrVariableEdit> snapshotVariables;
  QList<AltawrVariableEdit> snapshotEquations;
};

#endif // QUCS_ALTAWR_VARIABLESDIALOG_HPP

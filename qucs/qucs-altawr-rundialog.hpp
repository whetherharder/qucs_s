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

#ifndef QUCS_ALTAWR_RUNDIALOG_HPP
#define QUCS_ALTAWR_RUNDIALOG_HPP

#include "qucs-altawr-runopt.hpp"
#include "qucs-altawr-runsettings.hpp"

#include <QDialog>

class QComboBox;
class QLineEdit;
class QPushButton;
class QTableWidget;

class AltawrRunDialog : public QDialog {
  Q_OBJECT
 public:
  explicit AltawrRunDialog(const AltawrRunoptPreflight& preflight,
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
  void applySettings(const AltawrRunSettings& settings);

 private slots:
  void slotRun();

 private:
  bool parseGrid(double* startHz, double* stopHz, quint64* points,
                 QString* error) const;
  // Parses and validates every goal row (fail-fast per row, the error names
  // the one-based row number); fills *goals only on success.
  bool parseGoals(QList<AltawrRunoptGoal>* goals, QString* error) const;
  // Removes every goal row and appends one editable row per settings.goals.
  void rebuildGoalRows(const QList<AltawrRunoptGoal>& goals);

  // Appends one editable goal row (the historical |S(1,1)| equal / target 0
  // default when no arguments are given) and wires the row's kind combo to
  // the dB checkbox and the column-port editor enablement.
  void addGoalRow(AltawrRunoptGoalKind kind = AltawrRunoptGoalKind::SMagnitude,
                  bool db = false, quint32 rowPort = 1, quint32 columnPort = 1,
                  AltawrRunoptRule rule = AltawrRunoptRule::Equal,
                  double target = 0.0, double weight = 1.0);

  AltawrRunoptPreflight preflight;
  QLineEdit* startEdit;
  QLineEdit* stopEdit;
  QLineEdit* pointsEdit;
  QTableWidget* variableTable;
  QTableWidget* goalsTable;
  QPushButton* addGoalButton;
  QPushButton* removeGoalButton;
  QComboBox* algorithmCombo;
};

#endif // QUCS_ALTAWR_RUNDIALOG_HPP

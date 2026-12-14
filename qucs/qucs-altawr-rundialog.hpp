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

#include <QDialog>

class QCheckBox;
class QComboBox;
class QLineEdit;
class QTableWidget;

class AltawrRunDialog : public QDialog {
  Q_OBJECT
 public:
  explicit AltawrRunDialog(const AltawrRunoptPreflight& preflight,
                           QWidget* parent = nullptr);

  // Fills the run request from the (already validated) dialog inputs. The
  // caller supplies the schematic identity; the grid, goal and algorithm
  // fields come from the dialog.
  void fillRequest(AltawrRunoptRequest* request) const;

 private slots:
  void slotRun();

 private:
  bool parseGrid(double* startHz, double* stopHz, quint64* points,
                 QString* error) const;
  bool parseGoal(double* target, double* weight, QString* error) const;

  AltawrRunoptPreflight preflight;
  QLineEdit* startEdit;
  QLineEdit* stopEdit;
  QLineEdit* pointsEdit;
  QTableWidget* variableTable;
  QComboBox* ruleCombo;
  QLineEdit* targetEdit;
  QCheckBox* dbCheck;
  QLineEdit* weightEdit;
  QComboBox* algorithmCombo;
};

#endif // QUCS_ALTAWR_RUNDIALOG_HPP

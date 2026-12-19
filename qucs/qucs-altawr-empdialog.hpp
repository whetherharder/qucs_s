/***************************************************************************
                           qucs-altawr-empdialog.hpp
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

// The Save as -> AWR project (.emp) input dialog (import-editability): the
// worker endpoint (persisted next to the other remote settings) and the
// output file name. The export itself runs in QucsApp::slotAltawrSaveEmpAs
// over the worker EMP_EXPORT job; the dialog only collects the inputs.

#ifndef QUCS_ALTAWR_EMPDIALOG_HPP
#define QUCS_ALTAWR_EMPDIALOG_HPP

#include <QDialog>

class QLineEdit;

class AltawrEmpDialog : public QDialog {
  Q_OBJECT

public:
  explicit AltawrEmpDialog(const QString& defaultOutputName,
                           QWidget* parent = nullptr);

  // The "host:port" of the altawr-worker (EMP_EXPORT capability).
  QString endpoint() const;
  // The output .emp file name (a bare name; saved next to the project).
  QString outputName() const;

private:
  QLineEdit* endpointEdit;
  QLineEdit* nameEdit;
};

#endif // QUCS_ALTAWR_EMPDIALOG_HPP

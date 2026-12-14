/***************************************************************************
                           qucs-altawr-runsettings.hpp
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

// Pure QtCore persistence of the "Run AltAWR optimization" dialog state
// (Feature "persisted Run settings"): the dialog's frequency grid, the goal
// rows and the algorithm, stored per application (not per project) through
// QSettings. The serialization (dialog state <-> QVariantMap <-> QSettings)
// is widget-free and covered headless by altawr_runopt_test; the dialog only
// collects/applies the state around its widgets.

#ifndef QUCS_ALTAWR_RUNSETTINGS_HPP
#define QUCS_ALTAWR_RUNSETTINGS_HPP

#include "qucs-altawr-runopt.hpp"

#include <QList>
#include <QString>
#include <QVariantMap>

class QSettings;

// Everything the run dialog persists between opens: the frequency grid, the
// goal rows (in table order, weights included) and the algorithm selection.
struct AltawrRunSettings {
  double gridStartHz = 0.0;
  double gridStopHz = 0.0;
  quint64 gridPoints = 0;
  QList<AltawrRunoptGoal> goals;
  AltawrRunoptAlgorithm algorithm = AltawrRunoptAlgorithm::Grid;
};

// Pure state <-> QVariantMap serialization (no I/O). The map layout is part
// of the persisted format: scalar keys plus a "goals" QVariantList of
// per-row maps. altawrRunSettingsFromMap validates every field (finite grid,
// points >= 2, certified goal rows, a known algorithm) and returns false
// with a named error instead of accepting a half-valid state.
QVariantMap altawrRunSettingsToMap(const AltawrRunSettings& settings);
bool altawrRunSettingsFromMap(const QVariantMap& map, AltawrRunSettings* out,
                              QString* error);

// QSettings persistence under the group "altawr/runopt" (the application
// scope of the fork's QSettings("qucs", "qucs_s") idiom). Storing replaces
// the previous state; loading returns false when no stored state exists (the
// caller falls back to the .SP/Opt defaults) or when the stored map is
// invalid (a named error names the reason).
void altawrStoreRunSettings(QSettings& settings,
                            const AltawrRunSettings& state);
bool altawrLoadRunSettings(QSettings& settings, AltawrRunSettings* out,
                           QString* error);

#endif // QUCS_ALTAWR_RUNSETTINGS_HPP

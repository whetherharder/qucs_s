/***************************************************************************
                           qucs-altawr-runsettings.cpp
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

#include "qucs-altawr-runsettings.hpp"

#include <QSettings>
#include <QVariant>
#include <QtGlobal>

#include <cmath>

namespace {

// The QSettings group of the persisted run state. Application level (no
// project dimension): per-project overrides are out of scope by design.
const char RunSettingsGroup[] = "altawr/runopt";
const char RunSettingsKey[] = "state";

QVariantMap goalToMap(const AltawrRunoptGoal& goal)
{
  QVariantMap map;
  map.insert(QStringLiteral("kind"), static_cast<int>(goal.kind));
  map.insert(QStringLiteral("db"), goal.db);
  map.insert(QStringLiteral("rowPort"), static_cast<int>(goal.rowPort));
  map.insert(QStringLiteral("columnPort"), static_cast<int>(goal.columnPort));
  map.insert(QStringLiteral("rule"), static_cast<int>(goal.rule));
  map.insert(QStringLiteral("target"), goal.target);
  map.insert(QStringLiteral("weight"), goal.weight);
  return map;
}

bool goalFromMap(const QVariant& value, AltawrRunoptGoal* out, QString* error)
{
  const QVariantMap map = value.toMap();
  if(map.isEmpty()) {
    *error = QStringLiteral("a goal row is not a map");
    return false;
  }
  const int kind = map.value(QStringLiteral("kind")).toInt();
  if(kind < 0 || kind > static_cast<int>(AltawrRunoptGoalKind::Angle)) {
    *error = QStringLiteral("the goal row kind %1 is unknown").arg(kind);
    return false;
  }
  const int rule = map.value(QStringLiteral("rule")).toInt();
  if(rule < 0 || rule > static_cast<int>(AltawrRunoptRule::GreaterThan)) {
    *error = QStringLiteral("the goal row rule %1 is unknown").arg(rule);
    return false;
  }
  out->kind = static_cast<AltawrRunoptGoalKind>(kind);
  out->rule = static_cast<AltawrRunoptRule>(rule);
  out->db = map.value(QStringLiteral("db")).toBool();
  out->rowPort = static_cast<quint32>(
      map.value(QStringLiteral("rowPort")).toInt());
  out->columnPort = static_cast<quint32>(
      map.value(QStringLiteral("columnPort")).toInt());
  out->target = map.value(QStringLiteral("target")).toDouble();
  out->weight = map.value(QStringLiteral("weight")).toDouble();
  return true;
}

} // namespace

QVariantMap altawrRunSettingsToMap(const AltawrRunSettings& settings)
{
  QVariantMap map;
  map.insert(QStringLiteral("gridStartHz"), settings.gridStartHz);
  map.insert(QStringLiteral("gridStopHz"), settings.gridStopHz);
  map.insert(QStringLiteral("gridPoints"),
             static_cast<qulonglong>(settings.gridPoints));
  QVariantList goals;
  goals.reserve(settings.goals.size());
  for(const AltawrRunoptGoal& goal : settings.goals) {
    goals.append(goalToMap(goal));
  }
  map.insert(QStringLiteral("goals"), goals);
  map.insert(QStringLiteral("algorithm"), static_cast<int>(settings.algorithm));
  return map;
}

bool altawrRunSettingsFromMap(const QVariantMap& map, AltawrRunSettings* out,
                              QString* error)
{
  const double startHz = map.value(QStringLiteral("gridStartHz")).toDouble();
  const double stopHz = map.value(QStringLiteral("gridStopHz")).toDouble();
  if(!qIsFinite(startHz) || startHz < 0.0 || !qIsFinite(stopHz) ||
     stopHz <= startHz) {
    *error = QStringLiteral(
        "the stored grid is degenerate; it must satisfy 0 <= Start < Stop");
    return false;
  }
  const qulonglong points =
      map.value(QStringLiteral("gridPoints")).toULongLong();
  if(points < 2) {
    *error = QStringLiteral(
        "the stored grid is degenerate; at least two points are required");
    return false;
  }
  const int algorithm = map.value(QStringLiteral("algorithm")).toInt();
  if(algorithm < 0 || algorithm > static_cast<int>(AltawrRunoptAlgorithm::Nlopt)) {
    *error = QStringLiteral("the stored algorithm %1 is unknown").arg(algorithm);
    return false;
  }
  const QVariantList storedGoals = map.value(QStringLiteral("goals")).toList();
  if(storedGoals.isEmpty()) {
    *error = QStringLiteral("the stored state carries no goal rows");
    return false;
  }
  AltawrRunSettings settings;
  settings.gridStartHz = startHz;
  settings.gridStopHz = stopHz;
  settings.gridPoints = points;
  settings.algorithm = static_cast<AltawrRunoptAlgorithm>(algorithm);
  settings.goals.reserve(storedGoals.size());
  for(const QVariant& entry : storedGoals) {
    AltawrRunoptGoal goal;
    if(!goalFromMap(entry, &goal, error)) {
      return false;
    }
    settings.goals.append(goal);
  }
  // The shared per-row validation (ports, finiteness, positive weights).
  if(!altawrValidateRunoptGoals(settings.goals, error)) {
    return false;
  }
  *out = settings;
  return true;
}

void altawrStoreRunSettings(QSettings& settings,
                            const AltawrRunSettings& state)
{
  settings.beginGroup(QLatin1String(RunSettingsGroup));
  settings.setValue(QLatin1String(RunSettingsKey),
                    altawrRunSettingsToMap(state));
  settings.endGroup();
  settings.sync();
}

bool altawrLoadRunSettings(QSettings& settings, AltawrRunSettings* out,
                           QString* error)
{
  settings.beginGroup(QLatin1String(RunSettingsGroup));
  const QVariant stored =
      settings.value(QLatin1String(RunSettingsKey));
  settings.endGroup();
  if(!stored.isValid() || stored.isNull()) {
    if(error) {
      *error = QStringLiteral("no stored AltAWR run settings exist yet");
    }
    return false;
  }
  AltawrRunSettings loaded;
  QString mapError;
  if(!altawrRunSettingsFromMap(stored.toMap(), &loaded, &mapError)) {
    if(error) {
      *error = QStringLiteral("the stored AltAWR run settings are invalid: %1")
                   .arg(mapError);
    }
    return false;
  }
  *out = loaded;
  return true;
}

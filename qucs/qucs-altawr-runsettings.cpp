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

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QVariant>
#include <QtGlobal>

#include <cmath>
#include <iterator>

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
  // The W-G-2 per-goal members (additive; every load treats them as
  // optional keys absent from pre-slice stored states).
  map.insert(QStringLiteral("slopedTarget"), goal.slopedTarget);
  map.insert(QStringLiteral("targetStop"), goal.targetStop);
  map.insert(QStringLiteral("normalizedDifference"), goal.normalizedDifference);
  map.insert(QStringLiteral("hasFrequencyRange"), goal.hasFrequencyRange);
  map.insert(QStringLiteral("rangeStartHz"), goal.rangeStartHz);
  map.insert(QStringLiteral("rangeStopHz"), goal.rangeStopHz);
  map.insert(QStringLiteral("norm"), goal.norm);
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
  // The W-G-2 per-goal members: OPTIONAL (absent keeps the certified
  // defaults, so pre-slice stored states load unchanged). The ramp stop
  // value and the explicit window bounds must be present when their flags
  // are on (a half-stored row is a named error, never a silent default).
  out->slopedTarget =
      map.value(QStringLiteral("slopedTarget"), false).toBool();
  out->targetStop = map.value(QStringLiteral("targetStop"), 0.0).toDouble();
  if(out->slopedTarget && !map.contains(QStringLiteral("targetStop"))) {
    *error = QStringLiteral(
        "the goal row carries a sloped target without a stored target stop");
    return false;
  }
  out->normalizedDifference =
      map.value(QStringLiteral("normalizedDifference"), false).toBool();
  out->hasFrequencyRange =
      map.value(QStringLiteral("hasFrequencyRange"), false).toBool();
  out->rangeStartHz =
      map.value(QStringLiteral("rangeStartHz"), 0.0).toDouble();
  out->rangeStopHz = map.value(QStringLiteral("rangeStopHz"), 0.0).toDouble();
  if(out->hasFrequencyRange &&
     (!map.contains(QStringLiteral("rangeStartHz")) ||
      !map.contains(QStringLiteral("rangeStopHz")))) {
    *error = QStringLiteral(
        "the goal row carries an explicit frequency window without both "
        "stored bounds");
    return false;
  }
  bool normOk = false;
  const int norm = map.value(QStringLiteral("norm"), 2).toInt(&normOk);
  if(!normOk) {
    *error = QStringLiteral("the goal row norm must be an integer");
    return false;
  }
  out->norm = norm;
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
  // The algorithm identity (registry-driven, the W-J UI overhaul): stored
  // as the canonical registry name string. Loads of pre-overhaul states
  // still accept the legacy numeric spellings 0..9 (the old enum order).
  map.insert(QStringLiteral("algorithm"), settings.algorithm);
  // The additive run-monitor configuration slice keys. Every store writes
  // them; loads of pre-slice states fall back to the certified defaults
  // (the keys are optional on load).
  map.insert(QStringLiteral("maxEvals"),
             static_cast<qulonglong>(settings.maxEvals));
  // The additive Continue budget carry (0 = absent keeps the legacy
  // meaning; the key is optional on load, so pre-wave-3 stored states load
  // unchanged).
  map.insert(QStringLiteral("budgetTotalEvaluations"),
             static_cast<qulonglong>(settings.budgetTotalEvaluations));
  map.insert(QStringLiteral("workers"),
             static_cast<qulonglong>(settings.workers));
  map.insert(QStringLiteral("freqThreads"),
             static_cast<qulonglong>(settings.freqThreads));
  map.insert(QStringLiteral("multistartK"),
             static_cast<qulonglong>(settings.multistartK));
  map.insert(QStringLiteral("multistartLocalAlgorithm"),
             settings.multistartLocalAlgorithm);
  map.insert(QStringLiteral("multistartSeed"),
             static_cast<qulonglong>(settings.multistartSeed));
  map.insert(QStringLiteral("archIslands"),
             static_cast<qulonglong>(settings.archIslands));
  map.insert(QStringLiteral("archGensPerBarrier"),
             static_cast<qulonglong>(settings.archGensPerBarrier));
  map.insert(QStringLiteral("archLocalAlgorithm"),
             settings.archLocalAlgorithm);
  QVariantList popSizes;
  popSizes.reserve(settings.archPopSizes.size());
  for(const quint64 size : settings.archPopSizes) {
    popSizes.append(static_cast<qulonglong>(size));
  }
  map.insert(QStringLiteral("archPopSizes"), popSizes);
  map.insert(QStringLiteral("archSeed"),
             static_cast<qulonglong>(settings.archSeed));
  map.insert(QStringLiteral("pagmoSeed"),
             static_cast<qulonglong>(settings.pagmoSeed));
  // The W-P population knob (registry-driven, additive): stored on every
  // save; loads of pre-wave states fall back to the certified default 20
  // (the key is optional on load).
  map.insert(QStringLiteral("pagmoPopulation"),
             static_cast<qulonglong>(settings.pagmoPopulation));
  // The §5.1 MBH-restart surface (registry-driven, additive): every store
  // writes the map; loads of pre-overhaul states fall back to the certified
  // defaults (the key is optional on load).
  QVariantMap mbh;
  mbh.insert(QStringLiteral("innerAlgorithm"), settings.mbhInnerAlgorithm);
  mbh.insert(QStringLiteral("innerGenerations"),
             static_cast<qulonglong>(settings.mbhInnerGenerations));
  mbh.insert(QStringLiteral("stop"), static_cast<qulonglong>(settings.mbhStop));
  mbh.insert(QStringLiteral("perturb"), settings.mbhPerturb);
  map.insert(QStringLiteral("mbh"), mbh);
  map.insert(QStringLiteral("solverBackend"), settings.solverBackend);
  // The .SP binding (multi-.SP extension, optional on load like every
  // additive key): the exact .SP component name, "" = the default first
  // analysis. Against the schematic it is matched at preflight time (a
  // stored name that no longer matches falls back to the first, marked in
  // the notice), so the stored value is carried verbatim here.
  map.insert(QStringLiteral("spAnalysis"), settings.spAnalysis);
  // The additive parallel-remote slice keys. Every store writes them; loads
  // of pre-slice states fall back to the disabled/local defaults (the keys
  // are optional on load).
  map.insert(QStringLiteral("remoteEnabled"), settings.remoteEnabled);
  QVariantList remoteEndpoints;
  remoteEndpoints.reserve(settings.remoteEndpoints.size());
  for(const QString& endpoint : settings.remoteEndpoints) {
    remoteEndpoints.append(endpoint);
  }
  map.insert(QStringLiteral("remoteEndpoints"), remoteEndpoints);
  map.insert(QStringLiteral("monitorEnabled"), settings.monitor.enabled);
  map.insert(QStringLiteral("monitorEveryEvaluations"),
             settings.monitor.everyEvaluations);
  map.insert(QStringLiteral("monitorUpdateSeconds"),
             settings.monitor.updateSeconds);
  map.insert(QStringLiteral("monitorPlotBestCost"),
             settings.monitor.plotBestCost);
  map.insert(QStringLiteral("monitorPlotScatter"),
             settings.monitor.plotScatter);
  map.insert(QStringLiteral("monitorPlotSCurves"),
             settings.monitor.plotSCurves);
  // The page scope stamp (the run-dialog grid-scope fix): stored on every
  // save; loads of pre-scope states keep the empty members (the dialog
  // treats an unstamped state as foreign and keeps its own defaults).
  map.insert(QStringLiteral("scopePagePath"), settings.scopePagePath);
  map.insert(QStringLiteral("scopePageHash"), settings.scopePageHash);
  return map;
}

namespace {

// The legacy numeric algorithm spellings of the pre-overhaul stored states
// (the removed AltawrRunoptAlgorithm enum order, values 0..9): mapped onto
// their canonical registry names, so an old QSettings state loads unchanged.
const char* LegacyAlgorithmNames[] = {
    "grid",              // 0 (Grid)
    "random",            // 1 (Random)
    "nlopt_ln_sbplx",    // 2 (Nlopt)
    "multistart",        // 3 (Multistart)
    "archipelago",       // 4 (Archipelago)
    "nlopt_GN_MLSL_LDS", // 5 (NloptGnMlslLds)
    "nlopt_LD_CCSAQ",    // 6 (NloptLdCcsaq)
    "pagmo_sga",         // 7 (PagmoSga)
    "pagmo_sade",        // 8 (PagmoSade)
    "pagmo_de1220",      // 9 (PagmoDe1220)
};

// Positive-count sanity of an optional stored scalar; the certified default
// applies when the key is absent (pre-slice states).
bool optionalPositive(const QVariantMap& map, const char* key, quint64* out,
                      quint64 fallback, QString* error)
{
  const QVariant value = map.value(QLatin1String(key));
  if(!value.isValid() || value.isNull()) {
    *out = fallback;
    return true;
  }
  bool ok = false;
  const qulonglong parsed = value.toULongLong(&ok);
  if(!ok || parsed < 1) {
    *error = QStringLiteral("the stored %1 must be a positive integer").arg(
        QLatin1String(key));
    return false;
  }
  *out = parsed;
  return true;
}

bool optionalStringChoice(const QVariantMap& map, const char* key,
                          const QStringList& choices, const QString& fallback,
                          QString* out, QString* error)
{
  const QVariant value = map.value(QLatin1String(key));
  if(!value.isValid() || value.isNull()) {
    *out = fallback;
    return true;
  }
  const QString parsed = value.toString();
  if(!choices.contains(parsed)) {
    *error = QStringLiteral("the stored %1 '%2' is not one of %3")
                 .arg(QLatin1String(key), parsed, choices.join(
                     QStringLiteral(", ")));
    return false;
  }
  *out = parsed;
  return true;
}

} // namespace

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
  // The algorithm identity (registry-driven): the stored value is the
  // canonical registry name string; a pre-overhaul numeric spelling
  // (0..9, the old enum order) still loads, mapped onto its name. A value
  // that is neither fails the named load (the whole stored state is then
  // rejected and the dialog falls back to the .SP/Opt defaults — the same
  // contract as every other invalid stored field).
  const QVariant storedAlgorithm = map.value(QStringLiteral("algorithm"));
  QString algorithmName;
  if(!storedAlgorithm.isValid() || storedAlgorithm.isNull()) {
    algorithmName = QStringLiteral("grid");
  } else {
    algorithmName = storedAlgorithm.toString();
    if(!altawrIsCertifiedAlgorithmName(algorithmName)) {
      // The legacy numeric spellings of the pre-overhaul stored states
      // (the removed AltawrRunoptAlgorithm enum order, values 0..9):
      // a plain number maps onto its canonical registry name.
      bool legacyOk = false;
      const int legacy = storedAlgorithm.toInt(&legacyOk);
      if(legacyOk && legacy >= 0 &&
         legacy < static_cast<int>(std::size(LegacyAlgorithmNames))) {
        algorithmName = QLatin1String(LegacyAlgorithmNames[legacy]);
      }
    }
  }
  if(!altawrIsCertifiedAlgorithmName(algorithmName)) {
    *error = QStringLiteral("the stored algorithm '%1' is not a certified "
                            "registry name")
                 .arg(algorithmName);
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
  settings.algorithm = algorithmName;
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
  // The additive run-monitor configuration slice (all keys optional: a
  // pre-slice stored state keeps the certified defaults).
  if(!optionalPositive(map, "maxEvals", &settings.maxEvals, 200, error)) {
    return false;
  }
  // The additive Continue budget carry: 0 (the absent-key default) keeps
  // the legacy meaning.
  settings.budgetTotalEvaluations =
      map.value(QStringLiteral("budgetTotalEvaluations")).toULongLong();
  if(!optionalPositive(map, "workers", &settings.workers, 1, error)) {
    return false;
  }
  if(!optionalPositive(map, "freqThreads", &settings.freqThreads, 1, error)) {
    return false;
  }
  if(!optionalPositive(map, "multistartK", &settings.multistartK, 4, error)) {
    return false;
  }
  if(!optionalStringChoice(map, "multistartLocalAlgorithm",
                           {QStringLiteral("LN_SBPLX"),
                            QStringLiteral("LN_NELDERMEAD"),
                            QStringLiteral("LD_SLSQP")},
                           QStringLiteral("LN_SBPLX"),
                           &settings.multistartLocalAlgorithm, error)) {
    return false;
  }
  settings.multistartSeed =
      map.value(QStringLiteral("multistartSeed")).toULongLong();
  if(!optionalPositive(map, "archIslands", &settings.archIslands, 4, error)) {
    return false;
  }
  if(!optionalPositive(map, "archGensPerBarrier",
                       &settings.archGensPerBarrier, 5, error)) {
    return false;
  }
  if(!optionalStringChoice(map, "archLocalAlgorithm",
                           {QStringLiteral("de"), QStringLiteral("pso_gen")},
                           QStringLiteral("de"),
                           &settings.archLocalAlgorithm, error)) {
    return false;
  }
  const QVariantList storedPopSizes =
      map.value(QStringLiteral("archPopSizes")).toList();
  for(const QVariant& size : storedPopSizes) {
    bool ok = false;
    const qulonglong parsed = size.toULongLong(&ok);
    if(!ok || parsed < 1) {
      *error = QStringLiteral(
          "the stored archipelago population sizes must be positive integers");
      return false;
    }
    settings.archPopSizes.append(parsed);
  }
  settings.archSeed = map.value(QStringLiteral("archSeed")).toULongLong();
  // The solver backend (sparse-default REV 2): an optional stored key —
  // absent keeps the runtime default chain ("default") so pre-slice stored
  // states load unchanged. The spelling set is the registry's ("default" +
  // own/eigen/openblas/klu; "mkl" is a documented extension point the core
  // never compiles); availability against this build is the named request
  // validation's job (altawrValidateParallelConfig).
  if(!optionalStringChoice(map, "solverBackend",
                           {QStringLiteral("default"),
                            QStringLiteral("own"),
                            QStringLiteral("eigen"),
                            QStringLiteral("openblas"),
                            QStringLiteral("klu")},
                           QStringLiteral("default"),
                           &settings.solverBackend, error)) {
    return false;
  }
  settings.pagmoSeed = map.value(QStringLiteral("pagmoSeed")).toULongLong();
  if(settings.pagmoSeed > quint64(0xffffffffULL)) {
    *error = QStringLiteral(
        "the stored pagmo seed must fit the 32-bit pagmo seed range");
    return false;
  }
  // The W-P population knob (optional on load: absent = the certified
  // default 20; present = a positive integer, the per-kernel minimums stay
  // the core adapter's run-time authority).
  const QVariant storedPopulation = map.value(QStringLiteral("pagmoPopulation"));
  if(storedPopulation.isValid()) {
    bool populationOk = false;
    const qulonglong population = storedPopulation.toULongLong(&populationOk);
    if(!populationOk || population < 1) {
      *error = QStringLiteral(
          "the stored pagmo population must be a positive integer");
      return false;
    }
    settings.pagmoPopulation = population;
  }
  // The §5.1 MBH-restart surface (registry-driven, additive): every member
  // optional, absent = the certified default (pre-overhaul states load
  // unchanged). The gate values mirror the core's adapter fail-fasts; the
  // spelling set mirrors the mbh inner-algorithm gate.
  const QVariantMap storedMbh = map.value(QStringLiteral("mbh")).toMap();
  if(!storedMbh.isEmpty()) {
    if(!optionalStringChoice(storedMbh, "innerAlgorithm",
                             {QStringLiteral("de"), QStringLiteral("pso_gen"),
                              QStringLiteral("sga"), QStringLiteral("sade"),
                              QStringLiteral("de1220")},
                             QStringLiteral("de"),
                             &settings.mbhInnerAlgorithm, error)) {
      return false;
    }
    bool gensOk = false;
    const qulonglong innerGenerations =
        storedMbh.value(QStringLiteral("innerGenerations"), 1)
            .toULongLong(&gensOk);
    if(!gensOk || innerGenerations < 1) {
      *error = QStringLiteral(
          "the stored mbh inner generations must be at least one");
      return false;
    }
    settings.mbhInnerGenerations = innerGenerations;
    bool stopOk = false;
    const qulonglong stop =
        storedMbh.value(QStringLiteral("stop"), 5).toULongLong(&stopOk);
    if(!stopOk || stop < 1) {
      *error = QStringLiteral("the stored mbh stop must be at least one");
      return false;
    }
    settings.mbhStop = stop;
    bool perturbOk = false;
    const double perturb =
        storedMbh.value(QStringLiteral("perturb"), 0.01).toDouble(&perturbOk);
    if(!perturbOk || !qIsFinite(perturb) || perturb <= 0.0 || perturb > 1.0) {
      *error = QStringLiteral("the stored mbh perturb must be in (0, 1]");
      return false;
    }
    settings.mbhPerturb = perturb;
  }
  // The .SP binding (multi-.SP extension, optional stored key): absent
  // keeps the default first analysis. The name is matched against the
  // schematic at preflight time, not here.
  const QVariant spAnalysis = map.value(QStringLiteral("spAnalysis"));
  if(spAnalysis.isValid() && !spAnalysis.isNull()) {
    settings.spAnalysis = spAnalysis.toString();
  }
  // The parallel-remote slice (all keys optional: a pre-slice stored state
  // keeps the disabled/local defaults). The endpoint format is validated
  // only when the section is enabled — a disabled section is never
  // consumed, so its stored rows stay inert.
  const QVariant remoteEnabled = map.value(QStringLiteral("remoteEnabled"));
  if(remoteEnabled.isValid() && !remoteEnabled.isNull()) {
    settings.remoteEnabled = remoteEnabled.toBool();
  }
  const QVariantList storedRemoteEndpoints =
      map.value(QStringLiteral("remoteEndpoints")).toList();
  for(const QVariant& entry : storedRemoteEndpoints) {
    if(!entry.isValid() || entry.isNull() || entry.toString().isEmpty()) {
      *error = QStringLiteral(
          "the stored remote worker endpoints must be non-empty host:port "
          "strings");
      return false;
    }
    settings.remoteEndpoints.append(entry.toString());
  }
  if(settings.remoteEnabled) {
    if(settings.remoteEndpoints.isEmpty()) {
      *error = QStringLiteral(
          "the stored state enables remote workers but carries no endpoint");
      return false;
    }
    if(!altawrValidateRemoteEndpoints(settings.remoteEndpoints, error)) {
      return false;
    }
  }
  const QVariant enabled = map.value(QStringLiteral("monitorEnabled"));
  if(enabled.isValid() && !enabled.isNull()) {
    settings.monitor.enabled = enabled.toBool();
  }
  const QVariant updateSeconds =
      map.value(QStringLiteral("monitorUpdateSeconds"));
  if(updateSeconds.isValid()) {
    const double seconds = updateSeconds.toDouble();
    settings.monitor.updateSeconds = seconds > 0.0 ? seconds : 1.0;
  }
  const QVariant every = map.value(QStringLiteral("monitorEveryEvaluations"));
  if(every.isValid() && !every.isNull()) {
    bool ok = false;
    const int parsed = every.toInt(&ok);
    if(!ok || parsed < 1) {
      *error = QStringLiteral(
          "the stored monitoring update frequency must be at least one "
          "evaluation");
      return false;
    }
    settings.monitor.everyEvaluations = parsed;
  }
  const QVariant plotBest = map.value(QStringLiteral("monitorPlotBestCost"));
  if(plotBest.isValid() && !plotBest.isNull()) {
    settings.monitor.plotBestCost = plotBest.toBool();
  }
  const QVariant plotScatter = map.value(QStringLiteral("monitorPlotScatter"));
  if(plotScatter.isValid() && !plotScatter.isNull()) {
    settings.monitor.plotScatter = plotScatter.toBool();
  }
  const QVariant plotSCurves =
      map.value(QStringLiteral("monitorPlotSCurves"));
  if(plotSCurves.isValid() && !plotSCurves.isNull()) {
    settings.monitor.plotSCurves = plotSCurves.toBool();
  }
  if(!altawrValidateMonitorSetup(settings.monitor, error)) {
    return false;
  }
  // The page scope stamp (optional on load, like every additive key): a
  // pre-scope legacy state keeps the empty members — an unstamped state
  // never matches a page, so the dialog keeps its own defaults.
  const QVariant scopePath = map.value(QStringLiteral("scopePagePath"));
  if(scopePath.isValid() && !scopePath.isNull()) {
    settings.scopePagePath = scopePath.toString();
  }
  const QVariant scopeHash = map.value(QStringLiteral("scopePageHash"));
  if(scopeHash.isValid() && !scopeHash.isNull()) {
    settings.scopePageHash = scopeHash.toString();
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

namespace {

// The page content hash of the scope stamp (the QCryptographicHash::Sha1
// hex of the file bytes). An unreadable page yields an empty string — the
// caller treats it as no identity at all.
QString pageContentHash(const QString& path)
{
  QFile page(path);
  if(!page.open(QIODevice::ReadOnly)) {
    return QString();
  }
  QCryptographicHash hash(QCryptographicHash::Sha1);
  char buffer[64 * 1024];
  for(;;) {
    const qint64 read = page.read(buffer, sizeof(buffer));
    if(read < 0) {
      return QString();
    }
    if(read == 0) {
      break;
    }
    hash.addData(buffer, read);
  }
  return QString::fromLatin1(hash.result().toHex());
}

} // namespace

void altawrStampRunSettingsScope(AltawrRunSettings& settings,
                                 const QString& schematicPath)
{
  if(schematicPath.isEmpty()) {
    return;
  }
  const QFileInfo info(schematicPath);
  settings.scopePagePath = info.absoluteFilePath();
  settings.scopePageHash = pageContentHash(settings.scopePagePath);
}

bool altawrRunSettingsMatchesPage(const AltawrRunSettings& settings,
                                  const QString& schematicPath)
{
  if(settings.scopePagePath.isEmpty() || settings.scopePageHash.isEmpty() ||
     schematicPath.isEmpty()) {
    return false;
  }
  const QFileInfo info(schematicPath);
  const QString path = info.absoluteFilePath();
  return path == settings.scopePagePath &&
         pageContentHash(path) == settings.scopePageHash;
}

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
#include <QStringList>
#include <QVariantMap>

class QSettings;

// Everything the run dialog persists between opens: the frequency grid, the
// goal rows (in table order, weights included, plus the W-G-2 per-goal
// window/exponent/slope members), the algorithm selection, the budget, and
// the parallel-execution + live-monitoring configuration of the run-monitor
// configuration slice (additive members with the certified e2e defaults).
struct AltawrRunSettings {
  double gridStartHz = 0.0;
  double gridStopHz = 0.0;
  quint64 gridPoints = 0;
  QList<AltawrRunoptGoal> goals;
  // The algorithm of the run: the canonical registry name ("grid",
  // "nlopt_ln_sbplx", "pagmo_mbh", ... — the certified core vocabulary).
  // Stored as the name string; loads of pre-overhaul stored states accept
  // the legacy numeric spellings 0..9 (the old enum order, mapped onto the
  // same names). A stored name that is not a certified registry name fails
  // the named load; a certified name this build does not compile still
  // loads (availability is the named request validation's job, exactly
  // like the solver backend).
  QString algorithm = QStringLiteral("grid");
  quint64 maxEvals = 200;
  // The TOTAL evaluation budget of the run chain (acceptance 7-D2, the
  // Continue budget carry): a continued run's budget field shows the
  // REMAINING evaluations (total - the checkpoint's evaluations_consumed)
  // and this member keeps the total, so Stop -> Continue -> Stop chains
  // subtract each run's own evaluation count only. 0 = absent (a fresh
  // Run defines the total as its accepted maxEvals; a pre-wave-3 stored
  // state keeps the legacy behavior — the continue budget falls back to
  // maxEvals). OPTIONAL stored/setup key; absent keeps 0.
  quint64 budgetTotalEvaluations = 0;
  quint64 workers = 1;
  quint64 freqThreads = 1;
  quint64 multistartK = 4;
  QString multistartLocalAlgorithm = QStringLiteral("LN_SBPLX");
  quint64 multistartSeed = 0;
  quint64 archIslands = 4;
  quint64 archGensPerBarrier = 5;
  QString archLocalAlgorithm = QStringLiteral("de");
  QList<quint64> archPopSizes;
  quint64 archSeed = 0;
  quint64 pagmoSeed = 0;
  // The W-P population knob (registry-driven; the key is OPTIONAL on load:
  // an absent key keeps the certified default 20). Consumed by every pagmo
  // algorithm.
  quint64 pagmoPopulation = 20;
  // The §5.1 MBH-restart surface (registry-driven, additive; every key
  // OPTIONAL on load: an absent key keeps the certified default, so
  // pre-overhaul stored states load unchanged). Consumed only by the
  // pagmo_mbh kernel.
  QString mbhInnerAlgorithm = QStringLiteral("de");
  quint64 mbhInnerGenerations = 1;
  quint64 mbhStop = 5;
  double mbhPerturb = 0.01;
  // The MNA solver backend of the run (sparse-default REV 2): the registry
  // spelling "own"/"eigen"/"openblas"/"klu", or "default" = the runtime
  // default chain (klu > openblas > eigen > own over the compiled-in
  // backends — sparse first per the approved direction). Stored in the
  // application state; a stored explicit name that this build does not
  // compile fails the named request validation (never silently swapped).
  QString solverBackend = QStringLiteral("default");
  // The .SP analysis binding (multi-.SP extension, the AWR binding model):
  // the exact .SP component name the run binds, "" = the default first
  // analysis. OPTIONAL stored key (absent keeps the default, so pre-slice
  // stored states load unchanged); a stored name that no longer matches
  // the schematic falls back to the first at preflight time, marked in the
  // preflight notice (never a silent choice).
  QString spAnalysis;
  // The remote-worker section (parallel-remote GUI slice): disabled by
  // default. Stored additively (every key OPTIONAL on load: an absent key
  // keeps this default, so pre-slice stored states load unchanged). The
  // endpoint rows are "host:port" spellings; their format is validated only
  // when the section is enabled — a disabled section is never consumed, so
  // work-in-progress rows stay inert.
  bool remoteEnabled = false;
  QStringList remoteEndpoints;
  AltawrMonitorSetup monitor;
  // The page scope stamp (the run-dialog grid-scope fix): the .sch page
  // this state was last accepted FOR — the absolute page path plus the
  // page content hash (the QCryptographicHash::Sha1 hex of the file
  // bytes). The dialog applies a stored state as the prefill ONLY for the
  // same page bytes; a different page — canonical mode included — keeps
  // its own defaults instead of inheriting the foreign grid/goals (the
  // LPF acceptance defect: a foreign application-scope grid arrived on a
  // page without a project setup file). OPTIONAL stored keys: absent
  // (a pre-scope legacy state) keeps the empty members, and an unstamped
  // state never matches — the next accepted Run re-stamps it.
  QString scopePagePath;
  QString scopePageHash;
};

// Pure state <-> QVariantMap serialization (no I/O). The map layout is part
// of the persisted format: scalar keys plus a "goals" QVariantList of
// per-row maps, plus the additive run-monitor keys (the budget and the
// parallel-execution/monitoring members) and the additive mbh map (the
// §5.1 restart surface). To stay compatible with states stored by pre-slice
// builds, every additive key is OPTIONAL on load: an absent key keeps its
// certified default (a "legacy" numeric stored algorithm value still loads,
// mapped onto its canonical registry name). altawrRunSettingsFromMap
// validates every field (finite grid, points >= 2, certified goal rows, a
// certified algorithm name, the parallel rules of the run gate) and returns
// false with a named error instead of accepting a half-valid state.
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

// The page-scope helpers of the stored state (pure QtCore, headless
// testable). altawrStampRunSettingsScope reads the page file and stamps
// its identity (the absolute path + the content hash) into the settings —
// the accepted Run calls it before altawrStoreRunSettings.
// altawrRunSettingsMatchesPage checks a stored stamp against the CURRENT
// page: the same absolute path AND the same bytes. An empty page path, an
// unstamped (pre-scope legacy) state, or an unreadable page never
// matches, so the caller keeps its own defaults.
void altawrStampRunSettingsScope(AltawrRunSettings& settings,
                                 const QString& schematicPath);
bool altawrRunSettingsMatchesPage(const AltawrRunSettings& settings,
                                  const QString& schematicPath);

#endif // QUCS_ALTAWR_RUNSETTINGS_HPP

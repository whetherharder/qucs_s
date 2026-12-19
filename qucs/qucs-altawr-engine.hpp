/***************************************************************************
                           qucs-altawr-engine.hpp
                              ---------------------
    begin                : Sat Dec 19 2026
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

// GUI-free QtCore plumbing of the AltAWR engine as the GUI simulator (the
// sidecar-backed Simulate route of imported pages). Everything the
// QucsApp::slotSimulate route needs besides the widget layer, headless
// (altawr_engine_test exercises it):
//
//   1. the page <-> canonical document association (the sidecar): one
//      <AltawrCanonical=NAME> property line in the page's <Properties>
//      block — the qucs property convention (loadProperties/saveDocument
//      parse the line; NAME is a bare file name resolved against the page
//      directory exactly like <DataSet>). The import injects it into the
//      built page text; opening a page restores it; Save keeps it.
//   2. the engine dataset targets of a canonical project
//      (altawrEngineDatasetTargets): the "<dataset>.dat" files the W-O
//      restored graph windows bind through the qucs
//      "<dataset>:<expression>" Var syntax — the dataset names the engine route writes so curves appear
//      on the restored graph pages.
//   3. the certified single evaluation (altawrEngineEvaluate): the
//      canonical document at nominal variables over its embedded
//      frequency_grid through the core's evaluateCanonicalS — no optimizer
//      loop, one evaluation, the same engine selection the certified
//      routes run. The RCCOAX RLGC library resolves like the Run dialog
//      (installed copy -> baked build-tree path -> environment).
//
// The dataset text itself is the established altawrLivePageDatasetText
// grammar (one <indep frequency N> block plus one <dep> per variable);
// altawrEngineDatasetText adds the four raw S[i,j] variables of the qucs
// dataset convention on top of the page-bound expressions.

#ifndef QUCS_ALTAWR_ENGINE_HPP
#define QUCS_ALTAWR_ENGINE_HPP

#include "qucs-altawr-project.hpp"
#include "qucs-altawr-resultplot.hpp"

#include <QMap>
#include <QString>
#include <QStringList>

// The property key of the sidecar line ("AltawrCanonical").
QString altawrSidecarPropertyKey();

// The <AltawrCanonical=NAME> property line for a non-empty sidecar file
// name ("  <AltawrCanonical=NAME>\n"); an empty name yields an empty
// string (native pages carry no line at all).
QString altawrSidecarPropertyLine(const QString& jsonFileName);

// Injects the sidecar line into a built page text (right before the
// "</Properties>" closer, where loadProperties ends the block). Fails with
// a named *error when the text carries no <Properties> block.
bool altawrInjectSidecarProperty(const QString& schText,
                                 const QString& jsonFileName, QString* out,
                                 QString* error);

// Reads the sidecar property of a schematic text: *jsonFileName carries
// the stored value when the line is present; a page without the line
// yields present = false and an empty *jsonFileName. The FIRST line wins
// (one page, one sidecar).
bool altawrSidecarFromSchematicText(const QString& schText,
                                    QString* jsonFileName, bool* present,
                                    QString* error);

// Resolves the stored sidecar value against the page directory (the qucs
// bare-name convention): a bare name lands next to the page, an absolute
// path passes through unchanged. Fails with a named *error naming the
// referenced file when it does not exist.
bool altawrResolveSidecarPath(const QString& schPath,
                              const QString& storedValue,
                              QString* resolvedPath, QString* error);

// The engine dataset targets of a canonical project: dataset name -> the
// unique trace expressions bound to it across the project's graphs (the
// "<dataset>:<expression>" page bindings the W-O restore wrote; expressions
// are normalized to the dataset-variable spelling, spaces removed). An
// empty project (no graphs) yields an empty map — the engine route then
// writes the page's own dataset only.
QMap<QString, QStringList> altawrEngineDatasetTargets(
    const AltawrCanonicalProject& project);

// The qucs dataset text of one engine-simulated dataset: the four raw
// S[i,j] variables (the qucs dataset convention) plus the given trace
// expressions, all computed from the curves through
// altawrLivePageDatasetText (one <indep frequency N> block, one <dep>
// block per variable). Fails with a named *error on empty curves, an
// unsupported expression or a non-finite value.
bool altawrEngineDatasetText(const AltawrRunoptSCurves& curves,
                             const QStringList& expressions, QString* text,
                             QString* error);

// Evaluates the canonical document at its nominal variables over the
// document's embedded frequency grid through the core's evaluateCanonicalS
// (single certified evaluation, no optimizer loop; the RCCOAX RLGC library
// resolves like the Run dialog: the installed copy next to the binary, the
// baked build-tree path, then the environment variable). *provenanceLine
// carries the engine + solver provenance of the result
// ("<engine>, solver <solver>, <N> points, <T> s"). Fails with a named
// *error naming the input (load, import, engine selection or evaluation
// failure alike).
bool altawrEngineEvaluate(const QString& sidecarPath,
                          AltawrRunoptSCurves* curves, QString* provenanceLine,
                          QString* error);

#endif // QUCS_ALTAWR_ENGINE_HPP

/***************************************************************************
                           qucs-altawr-resultplot.hpp
                              ---------------------
    begin                : Mon Dec 14 2026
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

// Pure QtCore logic of the "AltAWR optimization results" view: the complex
// before/after S-parameter curves of a finished run, the dB magnitude
// conversion, and the byte-stable Qucs dataset text that feeds the native
// diagram classes (RectDiagram + Graph::loadDatFile). GUI-free on purpose
// (exercised headless by altawr_runopt_test); the widget layer lives in
// qucs-altawr-resultview.

#ifndef QUCS_ALTAWR_RESULTPLOT_HPP
#define QUCS_ALTAWR_RESULTPLOT_HPP

#include <QList>
#include <QString>
#include <QStringList>

#include <array>
#include <complex>

// One complex S-parameter sample of a run: the full two-port matrix on one
// grid frequency, at engine precision.
struct AltawrRunoptSPoint {
  double frequencyHz = 0.0;
  // Order: S[1,1], S[2,1], S[1,2], S[2,2].
  std::array<std::complex<double>, 4> s;
};

// The before/after curves of one finished run: the initial-value and
// best-value S-parameters of the schematic on the exact run grid, evaluated
// through the same engine the run optimized with.
struct AltawrRunoptSCurves {
  QList<AltawrRunoptSPoint> points;
};

// The two-port S-parameter index order of AltawrRunoptSPoint::s.
constexpr int AltawrS11Index = 0;
constexpr int AltawrS21Index = 1;
constexpr int AltawrS12Index = 2;
constexpr int AltawrS22Index = 3;

// DB(|S|) = 20*log10(|S|); |S| == 0 yields negative infinity (the exact
// dB convention of the diagram layer's Axis::dbUnits / qucs::num2db).
double altawrSMagnitudeDb(const std::complex<double>& s);

// Collects the initial/best S-parameter curves of a finished run: evaluates
// the exported canonical JSON (initial values) and the patched canonical JSON
// (best values) of the run on the given fallback grid through the altawr
// core's evaluateCanonicalS entry (the run's own engine selection; the
// embedded grid of both files is the run grid anyway). Returns false with
// *error carrying a named message ("S-curve evaluation of ... failed: ...")
// when either evaluation fails; the caller keeps the finished run's report
// and simply shows no curves. Pure; GUI-free.
bool altawrCollectResultCurves(const QString& canonicalBeforePath,
                               const QString& canonicalAfterPath,
                               double gridStartHz, double gridStopHz,
                               quint64 gridPoints,
                               AltawrRunoptSCurves* before,
                               AltawrRunoptSCurves* after, QString* error);

// Builds the Qucs dataset text of the before/after curves: one
// <indep frequency N> block plus eight <dep> blocks, the four two-port
// parameters of each stage ("S[1,1].opt_before" ... "S[2,2].opt_after"),
// spelled exactly like the Qucs dataset format the native diagram classes
// read (Graph::loadDatFile): complex values as "+re+jim" / "+re-jim" with
// full round-trip precision. Deterministic and byte-stable: identical input
// curves produce identical bytes. Fails fast (returns false with a named
// *error) when a curve list is empty, a grid is not strictly ascending, the
// before and after grids differ, or a value is non-finite.
bool altawrResultDatasetText(const AltawrRunoptSCurves& before,
                             const AltawrRunoptSCurves& after,
                             QString* text, QString* error);

// The legend entry names of the eight dataset variables, in dataset order
// ("S[1,1] before", "S[1,1] after", ..., "S[2,2] after").
QStringList altawrResultLegendLabels();

#endif // QUCS_ALTAWR_RESULTPLOT_HPP

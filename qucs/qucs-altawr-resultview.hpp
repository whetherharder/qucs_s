/***************************************************************************
                           qucs-altawr-resultview.hpp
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

// The widget layer of the "AltAWR optimization results" view: a non-modal
// dialog embedding a native RectDiagram (the schematic diagram classes,
// fed with the before/after curves through a dataset file written by the
// pure qucs-altawr-resultplot logic), plus the per-project in-memory store
// the "File -> Show last AltAWR optimization results" action reads. Only
// built when ALTAWR_CORE_DIR is set.

#ifndef QUCS_ALTAWR_RESULTVIEW_HPP
#define QUCS_ALTAWR_RESULTVIEW_HPP

#include "diagrams/rectdiagram.h"
#include "qucs-altawr-resultplot.hpp"
#include "qucs-altawr-runopt.hpp"

#include <QTemporaryDir>
#include <QWidget>

// The plot host of the results dialog: renders the eight before/after
// S-parameter magnitude curves with a native RectDiagram. The dataset file
// backing the graphs lives in a private temporary directory for this
// widget's lifetime.
class AltawrResultPlotWidget : public QWidget {
  Q_OBJECT
 public:
  enum class Mode { Db, Linear };

  explicit AltawrResultPlotWidget(QWidget* parent = nullptr);

  // Builds the dataset from the run's before/after curves and loads it into
  // the diagram. Returns false with a named *error when the curves cannot be
  // plotted (the dialog shows the message instead of the plot).
  bool setCurves(const AltawrRunoptSCurves& before,
                 const AltawrRunoptSCurves& after, QString* error);

  // Switches the magnitude display: dB (logarithmic axis with dB tick
  // labels, the diagram layer's Axis::dbUnits) or linear (linear axis, |S|).
  void setMode(Mode mode);

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  void rebuildGraphData();

  RectDiagram diagram;
  QTemporaryDir temporaryDirectory;
  Mode mode = Mode::Db;
};

// Stores the last optimization results of a project, in memory only. The
// key identifies the project (its name when one is open, otherwise the
// schematic path); a new run replaces the stored result of its project.
void altawrStoreRunResults(const QString& key,
                           const AltawrRunoptReport& report);

// True when the given key has stored results (the "Show last AltAWR
// optimization results" action stays available while the app runs).
bool altawrHasStoredRunResults(const QString& key);

// Shows the results dialog of the given report (non-modal, delete-on-close;
// an existing dialog of the same parent is closed first). The parent is the
// main window.
void altawrShowResultDialog(QWidget* parent, const AltawrRunoptReport& report);

// Convenience of the "Show last AltAWR optimization results" action: shows
// the stored results of the given key; returns false (and shows nothing)
// when the key has no stored results.
bool altawrShowStoredResultDialog(QWidget* parent, const QString& key);

#endif // QUCS_ALTAWR_RESULTVIEW_HPP

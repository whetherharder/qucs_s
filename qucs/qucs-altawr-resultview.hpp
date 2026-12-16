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
#include "qucs-altawr-goalvis.hpp"
#include "qucs-altawr-plotwidgets.hpp"
#include "qucs-altawr-resultplot.hpp"
#include "qucs-altawr-runopt.hpp"

#include <QTemporaryDir>

#include <memory>
#include <vector>

// The plot host of the results dialog: renders the eight before/after
// S-parameter magnitude curves with a native RectDiagram, plus the G1 goal
// visualization — each goal's target line on its measurement-family panel
// (dB |S| goals and linear |S| goals on the main panel per the display
// mode, VSWR/VSWR-dB/Angle goals on their own stacked panels with the
// before/after measured curves), styled by the rule and colored by the
// goal palette of qucs-altawr-goalvis. The dataset files backing the
// graphs live in a private temporary directory for this widget's lifetime.
//
// This is the NATIVE fallback implementation of AltawrResultPlotBase (the
// Qt Charts default lives in qucs-altawr-resultchart); the Mode enum and
// the widget surface are the base's, shared with the chart renderer.
class AltawrResultPlotWidget : public AltawrResultPlotBase {
  Q_OBJECT
 public:
  explicit AltawrResultPlotWidget(QWidget* parent = nullptr);

  // Builds the dataset from the run's before/after curves and loads it into
  // the diagram. Returns false with a named *error when the curves cannot be
  // plotted (the dialog shows the message instead of the plot).
  bool setCurves(const AltawrRunoptSCurves& before,
                 const AltawrRunoptSCurves& after, QString* error) override;

  // The G1 goal visualization: stores the run's goal definitions and the
  // run grid, appends the goal target lines onto the main panel per the
  // display mode and builds the VSWR/VSWR-dB/Angle goal panels (before/
  // after measured curves + target lines). Call after setCurves; a failure
  // names its panel-local error while the main panel keeps plotting.
  bool setGoals(const QList<AltawrRunoptGoal>& goals, double gridStartHz,
                double gridStopHz, QString* error) override;

  // Switches the magnitude display: dB (logarithmic axis with dB tick
  // labels, the diagram layer's Axis::dbUnits) or linear (linear axis, |S|).
  // The main panel's goal target lines follow the mode: dB goals draw in
  // the dB display, linear goals in the linear display.
  void setMode(Mode mode) override;

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  struct GoalPanel {
    AltawrGoalPanelKind kind;
    std::unique_ptr<RectDiagram> diagram;
  };

  // Rewrites the main panel's dataset (the legacy before/after layout plus
  // the current mode's goal target blocks) and reloads the graphs.
  bool rebuildMainDataset(QString* error);
  // Creates the graph list of the main panel (the eight before/after
  // curves plus the current mode's goal target lines).
  void buildMainGraphs();
  // Recomputes the main panel's axis configuration from the display mode.
  void rebuildGraphData();

  RectDiagram diagram;
  QTemporaryDir temporaryDirectory;
  Mode mode = Mode::Db;
  AltawrRunoptSCurves curvesBefore_;
  AltawrRunoptSCurves curvesAfter_;
  bool curvesStored_ = false;
  QList<AltawrRunoptGoal> goals_;
  double gridStartHz_ = 0.0;
  double gridStopHz_ = 0.0;
  std::vector<GoalPanel> goalPanels; // the VSWR/VSWR-dB/Angle kind panels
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

/***************************************************************************
                           qucs-altawr-plotwidgets.hpp
                              ---------------------
    begin                : Tue Dec 16 2026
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

// The plot-widget abstraction of the two AltAWR surfaces (the results view
// and the live monitor): the Qt-Charts-based widgets (qucs-altawr-resultchart
// / qucs-altawr-monitorchart, the W-F slice — Qt Charts is the adopted
// plotting platform for the AltAWR graph surface, all future graph features
// land on the library's tested feature set) behind the SAME entry points the
// native RectDiagram widgets have served since the resultplots/monitor
// slices. The native widgets (qucs-altawr-resultview /
// qucs-altawr-monitordialog) remain the built-in fallback, so both entry
// points keep working no matter how the fork was built:
//
//   - build time: CMake ALTAWR_QTCHARTS (default ON when the Qt6 Charts
//     module is found) decides whether the Qt Charts widget code is compiled
//     at all (ALTAWR_WITH_QTCHARTS);
//   - run time: environment ALTAWR_USE_NATIVE_DIAGRAMS=1 forces the native
//     RectDiagram widgets back (a rollback that needs no rebuild; any value
//     except 1/true/on/yes keeps Qt Charts).
//
// The dialogs consult the factories of this header and drive the widgets
// through the two abstract bases only, and skip their G3 chip legends when
// the widget answers hasBuiltInLegend() (the chart widgets render the
// library's own QLegend instead).

#ifndef QUCS_ALTAWR_PLOTWIDGETS_HPP
#define QUCS_ALTAWR_PLOTWIDGETS_HPP

#include "qucs-altawr-goalvis.hpp"
#include "qucs-altawr-monitor.hpp"
#include "qucs-altawr-runopt.hpp"
#include "qucs-altawr-resultplot.hpp"

#include <QWidget>

// True when the Qt Charts widgets are compiled in (ALTAWR_WITH_QTCHARTS)
// and the environment does not force the native diagrams back
// (ALTAWR_USE_NATIVE_DIAGRAMS is not one of 1/true/on/yes).
bool altawrQtChartsPlotsActive();

// The plot host of the results dialog: either the Qt Charts widget
// (AltawrResultChartWidget) or the native RectDiagram widget
// (AltawrResultPlotWidget), per altawrQtChartsPlotsActive(). The caller
// parents the returned widget (standard Qt ownership).
class AltawrResultPlotBase;
AltawrResultPlotBase* altawrCreateResultPlotWidget(QWidget* parent);

// The live plot host of the monitor dialog (same selection rule).
class AltawrMonitorPlotBase;
AltawrMonitorPlotBase* altawrCreateMonitorPlotWidget(
    const AltawrMonitorSetup& setup, const QList<AltawrRunoptGoal>& goals,
    double gridStartHz, double gridStopHz, QWidget* parent);

// The results-view plot interface shared by the native and the Qt Charts
// widgets. Mode and every method mirror the native AltawrResultPlotWidget
// surface the dialogs (and altawr_runopt_test) already drive.
class AltawrResultPlotBase : public QWidget {
  Q_OBJECT
 public:
  enum class Mode { Db, Linear };

  explicit AltawrResultPlotBase(QWidget* parent = nullptr)
    : QWidget(parent)
  {
  }

  // Builds the plots from the run's before/after curves. Returns false with
  // a named *error when the curves cannot be plotted (the dialog shows the
  // message instead of the plot).
  virtual bool setCurves(const AltawrRunoptSCurves& before,
                         const AltawrRunoptSCurves& after, QString* error) = 0;

  // The G1 goal visualization: stores the run's goal definitions and the
  // run grid, appends the goal target lines onto the main panel per the
  // display mode and builds the VSWR/VSWR-dB/Angle goal panels. Call after
  // setCurves; a failure names its panel-local error while the main panel
  // keeps plotting.
  virtual bool setGoals(const QList<AltawrRunoptGoal>& goals,
                        double gridStartHz, double gridStopHz,
                        QString* error) = 0;

  // Switches the magnitude display: dB (the default) or linear |S|. The
  // main panel's goal target lines follow the mode.
  virtual void setMode(Mode mode) = 0;

  // True when the widget renders its own legend (the chart widgets' QLegend
  // replaces the G3 chip legend of the dialogs on these panels). The dialog
  // skips building the chip legends then.
  virtual bool hasBuiltInLegend() const { return false; }

  // The per-trace point markers (the G3 default on the AltAWR panels is
  // OFF; the native widget keeps them off, the chart widgets draw the
  // points of every series via QXYSeries::setPointsVisible).
  virtual void setMarkersVisible(bool visible)
  {
    Q_UNUSED(visible);
  }
};

// The live-monitor plot interface shared by the native and the Qt Charts
// widgets: the Objective panel (best-so-far cost + candidate scatter, log
// scale with the documented linear fallback) plus the goal panels.
class AltawrMonitorPlotBase : public QWidget {
  Q_OBJECT
 public:
  explicit AltawrMonitorPlotBase(QWidget* parent = nullptr)
    : QWidget(parent)
  {
  }

  // Rebuilds the plots from the snapshot and repaints.
  virtual void applySnapshot(const AltawrMonitorSnapshot& snapshot) = 0;

  virtual bool hasBuiltInLegend() const { return false; }

  // The completion transition's per-goal final cost (the feed carries the
  // total cost only; the report's per-goal cost list is the certified
  // surface). The native widget ignores it (the dialog's chips show the
  // costs); the chart widgets fold it into the goal target series' legend
  // labels.
  virtual void setGoalFinalCost(int goalIndex, double cost)
  {
    Q_UNUSED(goalIndex);
    Q_UNUSED(cost);
  }
};

#endif // QUCS_ALTAWR_PLOTWIDGETS_HPP

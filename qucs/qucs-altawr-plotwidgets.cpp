/***************************************************************************
                           qucs-altawr-plotwidgets.cpp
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

// The plot-widget selection of the two AltAWR surfaces; see the header.
// The Qt Charts widgets are the default when compiled in
// (ALTAWR_WITH_QTCHARTS, the CMake ALTAWR_QTCHARTS option); the native
// RectDiagram widgets are the built-in fallback — forced wholesale by the
// environment ALTAWR_USE_NATIVE_DIAGRAMS=1 (a rollback that needs no
// rebuild) and the only path when the fork was built without the Qt Charts
// module.

#include "qucs-altawr-plotwidgets.hpp"

#ifdef ALTAWR_WITH_QTCHARTS
#include "qucs-altawr-monitorchart.hpp"
#include "qucs-altawr-resultchart.hpp"
#endif
#include "qucs-altawr-monitordialog.hpp"
#include "qucs-altawr-monitor.hpp"
#include "qucs-altawr-resultview.hpp"

#include <QtGlobal>

bool altawrQtChartsPlotsActive()
{
#ifdef ALTAWR_WITH_QTCHARTS
  const QString overrideVar =
      qEnvironmentVariable("ALTAWR_USE_NATIVE_DIAGRAMS");
  if(overrideVar.compare(QLatin1String("1"), Qt::CaseInsensitive) == 0 ||
     overrideVar.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0 ||
     overrideVar.compare(QLatin1String("on"), Qt::CaseInsensitive) == 0 ||
     overrideVar.compare(QLatin1String("yes"), Qt::CaseInsensitive) == 0) {
    return false;
  }
  return true;
#else
  return false;
#endif
}

AltawrResultPlotBase* altawrCreateResultPlotWidget(QWidget* parent)
{
#ifdef ALTAWR_WITH_QTCHARTS
  if(altawrQtChartsPlotsActive()) {
    return new AltawrResultChartWidget(parent);
  }
#endif
  return new AltawrResultPlotWidget(parent);
}

AltawrMonitorPlotBase* altawrCreateMonitorPlotWidget(
    const AltawrMonitorSetup& setup, const QList<AltawrRunoptGoal>& goals,
    double gridStartHz, double gridStopHz, QWidget* parent)
{
#ifdef ALTAWR_WITH_QTCHARTS
  if(altawrQtChartsPlotsActive()) {
    return new AltawrMonitorChartWidget(setup, goals, gridStartHz,
                                        gridStopHz, parent);
  }
#endif
  return new AltawrMonitorPlotWidget(setup, goals, gridStartHz, gridStopHz,
                                     parent);
}

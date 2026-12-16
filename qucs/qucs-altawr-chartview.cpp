/***************************************************************************
                           qucs-altawr-chartview.cpp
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

// The QChartView host of the AltAWR Qt Charts panels; see the header.

#include "qucs-altawr-chartview.hpp"

#include <QMouseEvent>
#include <QWheelEvent>

AltawrChartView::AltawrChartView(QChart* chart, QWidget* parent)
  : QChartView(chart, parent)
{
  // The library's rubber-band zoom on the plain left drag.
  setRubberBand(QChartView::RectangleRubberBand);
  setRenderHint(QPainter::Antialiasing);
  setObjectName(QStringLiteral("altawrChartView"));
}

void AltawrChartView::wheelEvent(QWheelEvent* event)
{
  const int delta = event->angleDelta().y();
  if(delta == 0) {
    QChartView::wheelEvent(event);
    return;
  }
  if(event->modifiers() & Qt::ControlModifier) {
    // Ctrl+wheel: zoom around the chart center (the library's zoom step;
    // factor > 1 zooms in).
    chart()->zoom(delta > 0 ? 1.25 : 0.8);
  } else {
    // Wheel pans vertically, Shift+wheel horizontally (the AWR mapping).
    const qreal dx = (event->modifiers() & Qt::ShiftModifier)
                         ? static_cast<qreal>(-delta)
                         : 0.0;
    const qreal dy = (event->modifiers() & Qt::ShiftModifier)
                         ? 0.0
                         : static_cast<qreal>(delta);
    chart()->scroll(dx, dy);
  }
  event->accept();
}

void AltawrChartView::mouseDoubleClickEvent(QMouseEvent* event)
{
  // The zoom reset restores the library's saved pre-zoom state.
  chart()->zoomReset();
  QChartView::mouseDoubleClickEvent(event);
}

void AltawrChartView::mousePressEvent(QMouseEvent* event)
{
  if(event->button() == Qt::LeftButton &&
     (event->modifiers() & Qt::AltModifier)) {
    // Alt+left drag pans (the rubber band resumes afterwards).
    panning_ = true;
    panLast_ = event->pos();
    setRubberBand(QChartView::NoRubberBand);
    event->accept();
    return;
  }
  QChartView::mousePressEvent(event);
}

void AltawrChartView::mouseMoveEvent(QMouseEvent* event)
{
  if(panning_) {
    // The official Qt Charts pan mapping: screen-down moves the visible
    // area down (the content follows the mouse).
    const QPoint delta = event->pos() - panLast_;
    chart()->scroll(static_cast<qreal>(-delta.x()),
                    static_cast<qreal>(delta.y()));
    panLast_ = event->pos();
    event->accept();
    return;
  }
  QChartView::mouseMoveEvent(event);
}

void AltawrChartView::mouseReleaseEvent(QMouseEvent* event)
{
  if(panning_) {
    panning_ = false;
    setRubberBand(QChartView::RectangleRubberBand);
    event->accept();
  }
  QChartView::mouseReleaseEvent(event);
}

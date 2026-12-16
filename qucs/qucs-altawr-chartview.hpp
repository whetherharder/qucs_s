/***************************************************************************
                           qucs-altawr-chartview.hpp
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

// The QChartView host of the AltAWR Qt Charts panels: every interactive
// capability rides the library's own tested primitives (rubber-band zoom,
// QChart::zoom/scroll/zoomReset) — nothing is re-implemented from scratch,
// per the adopted platform decision (Qt Charts ONCE, all future graph
// features land on the library's feature set).
//
// Mouse surface (the AWR-parity mapping of results/wave-wd-graphs-20261216):
//   - left drag          -> rubber-band zoom-in (QChartView::RectangleRubberBand)
//   - double click       -> zoom reset (QChart::zoomReset)
//   - wheel              -> vertical pan (QChart::scroll); Shift+wheel ->
//                           horizontal pan (the AWR §7.1.4.7 mapping)
//   - Ctrl+wheel         -> zoom in/out around the chart center
//                           (QChart::zoom; the AWR Ctrl+wheel zoom)
//   - Alt+left drag      -> pan (QChart::scroll, the AWR "pan" idiom); the
//                           plain left drag stays the rubber-band zoom
// A zoom step and a scroll step are library calls only; this class holds no
// data and is shared by both AltAWR chart widgets. (Qt 6's QChartView only
// overrides wheelEvent on macOS — the wheel handling here is the cross-
// platform surface; QChartView carries no wheel behavior on Linux/Windows.)

#ifndef QUCS_ALTAWR_CHARTVIEW_HPP
#define QUCS_ALTAWR_CHARTVIEW_HPP

#include <QMouseEvent>
#include <QWheelEvent>

#include <QtCharts/QChartView>

// The AltAWR chart view: QChartView with the wheel/double-click/Alt-drag
// additions above. No Q_OBJECT (no signals of its own).
class AltawrChartView : public QChartView {
 public:
  explicit AltawrChartView(QChart* chart, QWidget* parent);

 public:
  // The headless-test delivery entry (altawr_qtcharts_test): the wheel/
  // double-click handlers are delivered directly (they are protected
  // virtuals of the view, callable from it); Qt's own dispatch pipeline
  // for real user input stays the library's tested surface. (The detours
  // through QWidget::event()/QApplication::notify do not reach
  // wheelEvent for a scroll-area view in Qt 6.4 — the scroll-area wheel
  // plumbing reroutes them internally.)
  void deliverTestEvent(QEvent* delivered)
  {
    if(delivered->type() == QEvent::Wheel) {
      wheelEvent(static_cast<QWheelEvent*>(delivered));
      return;
    }
    if(delivered->type() == QEvent::MouseButtonDblClick) {
      mouseDoubleClickEvent(static_cast<QMouseEvent*>(delivered));
      return;
    }
    event(delivered);
  }

 protected:
  void wheelEvent(QWheelEvent* event) override;
  void mouseDoubleClickEvent(QMouseEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;

 private:
  bool panning_ = false;
  QPoint panLast_;
};

#endif // QUCS_ALTAWR_CHARTVIEW_HPP

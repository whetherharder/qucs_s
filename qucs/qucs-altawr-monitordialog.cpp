/***************************************************************************
                           qucs-altawr-monitordialog.cpp
                              ---------------------
    begin                : Mon Dec 15 2026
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

// Widget layer of the live AltAWR optimization monitor; see the header.
// The plots are native RectDiagrams of qucs/diagrams fed through dataset
// files written by the pure qucs-altawr-monitor logic — the same classes a
// schematic diagram uses, hosted in a plain widget (the results-view
// precedent). Cross-thread delivery: the worker calls publishSnapshot,
// which re-invokes applySnapshot on this object's thread through a queued
// connection carrying the snapshot by value.

#include "qucs-altawr-monitordialog.hpp"

#include "diagrams/rectdiagram.h"
#include "qucs-altawr-resultview.hpp"

#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFrame>
#include <QGridLayout>
#include <QPainter>
#include <QVBoxLayout>
#include <QtGlobal>

namespace {

// The live-curve colors: the best-so-far cost red solid, the candidate
// scatter blue dots; the S curves reuse the results view's per-parameter
// colors.
constexpr int BestCostColor = 0xc00000;
constexpr int ScatterColor = 0x0000ff;

// Writes the dataset text to the widget's private directory and returns the
// path; named error on failure.
QString writeDataset(const QTemporaryDir& directory, const QString& fileName,
                     const QString& text, QString* error)
{
  const QString datasetPath = directory.filePath(fileName);
  QFile file(datasetPath);
  if(!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    *error = QStringLiteral("Cannot write %1: %2")
                 .arg(QDir::toNativeSeparators(datasetPath), file.errorString());
    return QString();
  }
  const QByteArray data = text.toUtf8();
  if(file.write(data) != static_cast<qint64>(data.size())) {
    *error = QStringLiteral("Cannot write %1: %2")
                 .arg(QDir::toNativeSeparators(datasetPath), file.errorString());
    return QString();
  }
  file.close();
  return datasetPath;
}

} // namespace

AltawrMonitorPlotWidget::AltawrMonitorPlotWidget(const AltawrMonitorSetup& setup,
                                                 QWidget* parent)
  : QWidget(parent), setup_(setup), costDiagram(64, 260)
{
  setObjectName(QStringLiteral("altawrMonitorPlot"));
  costDiagram.x2 = 586; // the plot area of the diagram, in diagram units
  costDiagram.y2 = 210;
  costDiagram.xAxis.Label = QStringLiteral("evaluation");
  costDiagram.yAxis.Label = QStringLiteral("cost");
  if(setup_.plotSCurves) {
    sDiagram = std::make_unique<RectDiagram>(64, 260);
    sDiagram->x2 = 586;
    sDiagram->y2 = 210;
    sDiagram->xAxis.Label = QStringLiteral("frequency");
    sDiagram->yAxis.Label = QStringLiteral("|S|");
  }
  setMinimumSize(715, setup_.plotSCurves ? 560 : 300);
}

void AltawrMonitorPlotWidget::applySnapshot(
    const AltawrMonitorSnapshot& snapshot)
{
  if(!temporaryDirectory.isValid()) {
    return; // the named failure of the dataset write cannot show mid-run
    // without a private directory; the live view stays empty instead
  }
  // The cost diagram: best-so-far curve and candidate scatter rebuilt whole
  // from the accumulated history (nothing is dropped between publishes).
  QString error;
  QString costDataset;
  if(!altawrMonitorCostDatasetText(snapshot, &costDataset, &error)) {
    return; // before the first successful commit there is nothing to plot
  }
  const QString costPath = writeDataset(
      temporaryDirectory, QStringLiteral("altawr_live_cost.dat"), costDataset,
      &error);
  if(costPath.isEmpty()) {
    return;
  }
  qDeleteAll(costDiagram.Graphs);
  costDiagram.Graphs.clear();
  if(setup_.plotBestCost && !snapshot.bestCostCurve.isEmpty()) {
    auto* bestGraph = new Graph(&costDiagram, QStringLiteral("cost.best"));
    bestGraph->Color = BestCostColor;
    bestGraph->Thick = 0;
    bestGraph->Style = GRAPHSTYLE_SOLID;
    costDiagram.Graphs.append(bestGraph);
  }
  if(setup_.plotScatter && !snapshot.scatterCurve.isEmpty()) {
    auto* scatterGraph = new Graph(&costDiagram, QStringLiteral("cost.eval"));
    scatterGraph->Color = ScatterColor;
    scatterGraph->Thick = 0;
    scatterGraph->Style = GRAPHSTYLE_DOT;
    costDiagram.Graphs.append(scatterGraph);
  }
  costDiagram.loadGraphData(costPath);

  // The S diagram of the best-so-far commit (only when enabled and the feed
  // carried an engine result for the best commit so far).
  if(sDiagram && snapshot.hasSCurves) {
    QString sDataset;
    if(altawrMonitorSDatasetText(snapshot.bestSCurves, &sDataset, &error)) {
      const QString sPath = writeDataset(
          temporaryDirectory, QStringLiteral("altawr_live_s.dat"), sDataset,
          &error);
      if(!sPath.isEmpty()) {
        qDeleteAll(sDiagram->Graphs);
        sDiagram->Graphs.clear();
        static const char* variables[] = {
            "S[1,1]", "S[2,1]", "S[1,2]", "S[2,2]"};
        static const int colors[4] = {0x0000ff, 0xff0000, 0x00a000, 0xc000c0};
        for(int s = 0; s < 4; ++s) {
          auto* graph = new Graph(sDiagram.get(),
                                  QStringLiteral("%1.live").arg(
                                      QLatin1String(variables[s])));
          graph->Color = colors[s];
          graph->Thick = 0;
          graph->Style = GRAPHSTYLE_SOLID;
          sDiagram->Graphs.append(graph);
        }
        sDiagram->loadGraphData(sPath);
        hasSCurves = true;
      }
    }
  }
  update();
}

void AltawrMonitorPlotWidget::paintEvent(QPaintEvent*)
{
  QPainter painter(this);
  painter.fillRect(rect(), QColor(0xff, 0xff, 0xff));
  // paintDiagram flips y internally (schematic coordinates grow upward), so
  // the diagram origin sits at the bottom-left of its area.
  costDiagram.paintDiagram(&painter);
  if(sDiagram && hasSCurves) {
    painter.translate(0, 280);
    sDiagram->paintDiagram(&painter);
    painter.resetTransform();
  }
}

AltawrMonitorDialog::AltawrMonitorDialog(const AltawrMonitorSetup& setup,
                                         QWidget* parent)
  : QDialog(parent), setup_(setup)
{
  setAttribute(Qt::WA_DeleteOnClose);
  setWindowTitle(QObject::tr("AltAWR live monitoring"));
  setProperty("altawrResultDialog", true);
  setModal(false);

  auto* layout = new QVBoxLayout(this);
  statusLabel = new QLabel(QObject::tr("Waiting for the first evaluations..."),
                           this);
  statusLabel->setObjectName(QStringLiteral("altawrMonitorStatusLabel"));
  layout->addWidget(statusLabel);

  plot = new AltawrMonitorPlotWidget(setup, this);
  layout->addWidget(plot);

  // The Close button stays hidden while the worker thread publishes into
  // this window (the queued snapshots must never race a user-driven
  // destruction); it reappears when the run completes.
  buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  buttons->setVisible(false);
  layout->addWidget(buttons);
}

void AltawrMonitorDialog::publishSnapshot(const AltawrMonitorSnapshot& snapshot)
{
  // Queued marshalling to this object's thread: the functor carries the
  // snapshot by value and is dropped safely when this dialog was closed
  // before delivery.
  QMetaObject::invokeMethod(
      this,
      [this, snapshot]() {
        if(statusLabel == nullptr) return;
        if(snapshot.hasBest) {
          statusLabel->setText(QObject::tr(
              "Evaluation %1 | best cost: %2")
              .arg(snapshot.evaluations)
              .arg(QString::number(snapshot.bestCost, 'g', 10)));
        } else {
          statusLabel->setText(QObject::tr("Evaluation %1")
                                   .arg(snapshot.evaluations));
        }
        plot->applySnapshot(snapshot);
      },
      Qt::QueuedConnection);
}

void AltawrMonitorDialog::showFinalResults(const AltawrRunoptReport& report)
{
  // The completion transition: this window remains open and gains the
  // final before/after results panel (the results view) below the live
  // plots. The worker is joined by now, so closing is safe again.
  if(finalPanel != nullptr) return;
  if(buttons != nullptr) buttons->setVisible(true);
  setWindowTitle(QObject::tr("AltAWR optimization results"));
  auto* layout = qobject_cast<QVBoxLayout*>(this->layout());
  if(layout == nullptr || !report.curvesError.isEmpty()) {
    // The before/after collection failed (or the layout is unexpected):
    // the live plots and the status line stay; the named curves failure
    // joins the status line.
    if(statusLabel != nullptr && !report.curvesError.isEmpty()) {
      statusLabel->setText(statusLabel->text() + QLatin1Char('\n') +
                           report.curvesError);
    }
    return;
  }
  finalPanel = new QWidget(this);
  auto* panelLayout = new QVBoxLayout(finalPanel);
  panelLayout->setContentsMargins(0, 0, 0, 0);
  // The plot widget of the results view: the eight before/after curves.
  auto* resultPlot = new AltawrResultPlotWidget(finalPanel);
  QString error;
  if(!resultPlot->setCurves(report.curvesBefore, report.curvesAfter,
                            &error)) {
    delete finalPanel;
    finalPanel = nullptr;
    statusLabel->setText(statusLabel->text() + QLatin1Char('\n') + error);
    return;
  }
  panelLayout->addWidget(resultPlot);
  layout->addWidget(finalPanel);
  finalPanel->show();
}

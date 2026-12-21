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
// files written by the pure qucs-altawr-monitor and qucs-altawr-goalvis
// logic — the same classes a schematic diagram uses, hosted in a plain
// widget (the results-view precedent). Cross-thread delivery: the worker
// calls publishSnapshot, which re-invokes applySnapshot on this object's
// thread through a queued connection carrying the snapshot by value.

#include "qucs-altawr-monitordialog.hpp"

#include "diagrams/rectdiagram.h"
#include "qucs-altawr-goalvis.hpp"
#include "qucs-altawr-resultview.hpp"

#include <QCloseEvent>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QScrollArea>
#include <QVBoxLayout>
#include <QtGlobal>

namespace {

// The live-curve colors: the best-so-far cost red solid, the candidate
// scatter blue dots; the S curves reuse the results view's per-parameter
// colors; the goal lines/chips take the goal palette of qucs-altawr-goalvis.
constexpr int BestCostColor = 0xc00000;
constexpr int ScatterColor = 0x0000ff;

// The stacked geometry of one panel, in diagram units (the run-monitor
// slice's layout: 586x210 plot area on a 715x280 pitch).
constexpr int PanelX = 64;
constexpr int PanelY2 = 210;
constexpr int PanelX2 = 586;
constexpr int PanelPitch = 280;
constexpr int PanelWidth = 715;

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

AltawrMonitorPlotWidget::AltawrMonitorPlotWidget(
    const AltawrMonitorSetup& setup, const QList<AltawrRunoptGoal>& goals,
    double gridStartHz, double gridStopHz, QWidget* parent)
  : AltawrMonitorPlotBase(parent), setup_(setup), goals_(goals),
    gridStartHz_(gridStartHz), gridStopHz_(gridStopHz),
    objectiveDiagram(PanelX, 260)
{
  setObjectName(QStringLiteral("altawrMonitorPlot"));
  objectiveDiagram.x2 = PanelX2;
  objectiveDiagram.y2 = PanelY2;
  // The live window documents its curves with the chip legend below the
  // panels (the G1 slice), so the in-plot legend stays off here.
  objectiveDiagram.showLegend = false;
  objectiveDiagram.xAxis.Label = QStringLiteral("evaluation");
  objectiveDiagram.yAxis.Label = QStringLiteral("Objective: cost");

  // The goal panels, in panel order: the legacy linear |S| view (the
  // run-monitor slice) when the S toggle is on or a linear goal routes
  // there, then one panel per goal measurement family with routed goals —
  // a goal's kind is always among the plotted panels, with or without
  // curve data (the G1 rule).
  const bool linearPanel =
      setup_.plotSCurves ||
      altawrPanelHasGoals(AltawrGoalPanelKind::SMagnitudeLinear, goals_);
  const struct {
    AltawrGoalPanelKind kind;
    bool exists;
  } panelPlan[] = {
      {AltawrGoalPanelKind::SMagnitudeLinear, linearPanel},
      {AltawrGoalPanelKind::SMagnitudeDb,
       altawrPanelHasGoals(AltawrGoalPanelKind::SMagnitudeDb, goals_)},
      {AltawrGoalPanelKind::VswrLinear,
       altawrPanelHasGoals(AltawrGoalPanelKind::VswrLinear, goals_)},
      {AltawrGoalPanelKind::VswrDb,
       altawrPanelHasGoals(AltawrGoalPanelKind::VswrDb, goals_)},
      {AltawrGoalPanelKind::Angle,
       altawrPanelHasGoals(AltawrGoalPanelKind::Angle, goals_)},
  };
  for(const auto& entry : panelPlan) {
    if(!entry.exists) {
      continue;
    }
    GoalPanel panel;
    panel.kind = entry.kind;
    panel.diagram = std::make_unique<RectDiagram>(PanelX, 260);
    panel.diagram->x2 = PanelX2;
    panel.diagram->y2 = PanelY2;
    panel.diagram->showLegend = false; // the chip legend documents the goals
    panel.diagram->xAxis.Label = QStringLiteral("frequency");
    panel.diagram->yAxis.Label = altawrGoalPanelLabel(entry.kind);
    if(altawrGoalPanelIsDb(entry.kind)) {
      // The diagram layer's dB convention: log axis, linear-magnitude
      // dataset, dB tick labels (the results view's idiom).
      panel.diagram->yAxis.log = true;
      panel.diagram->yAxis.Units = Axis::dbUnits;
    }
    goalPanels.push_back(std::move(panel));
  }
  setMinimumSize(
      PanelWidth,
      (1 + static_cast<int>(goalPanels.size())) * PanelPitch + 20);
}

void AltawrMonitorPlotWidget::applySnapshot(
    const AltawrMonitorSnapshot& snapshot)
{
  if(!temporaryDirectory.isValid()) {
    return; // the named failure of the dataset write cannot show mid-run
    // without a private directory; the live view stays empty instead
  }
  QString error;

  // The Objective panel: best-so-far curve and candidate scatter rebuilt
  // whole from the accumulated history (nothing is dropped between
  // publishes). Log-scale y (the G1 dedicated improving-objective curve)
  // whenever every plotted cost is positive — a single non-positive cost
  // has no logarithm, so the panel falls back to the linear scale and
  // keeps rendering.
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
  bool logScale = true;
  if(setup_.plotBestCost) {
    for(const AltawrMonitorPoint& point : snapshot.bestCostCurve) {
      if(point.y <= 0.0) logScale = false;
    }
  }
  if(setup_.plotScatter) {
    for(const AltawrMonitorPoint& point : snapshot.scatterCurve) {
      if(point.y <= 0.0) logScale = false;
    }
  }
  objectiveDiagram.yAxis.log = logScale;
  objectiveDiagram.yAxis.Label =
      logScale ? QStringLiteral("Objective: cost")
               : QStringLiteral("Objective: cost (linear)");
  qDeleteAll(objectiveDiagram.Graphs);
  objectiveDiagram.Graphs.clear();
  if(setup_.plotBestCost && !snapshot.bestCostCurve.isEmpty()) {
    auto* bestGraph = new Graph(&objectiveDiagram, QStringLiteral("cost.best"));
    bestGraph->Color = BestCostColor;
    bestGraph->Thick = 0;
    bestGraph->Style = GRAPHSTYLE_SOLID;
    objectiveDiagram.Graphs.append(bestGraph);
  }
  if(setup_.plotScatter && !snapshot.scatterCurve.isEmpty()) {
    auto* scatterGraph =
        new Graph(&objectiveDiagram, QStringLiteral("cost.eval"));
    scatterGraph->Color = ScatterColor;
    scatterGraph->Thick = 0;
    scatterGraph->Style = GRAPHSTYLE_DOT;
    objectiveDiagram.Graphs.append(scatterGraph);
  }
  objectiveDiagram.loadGraphData(costPath);

  // The goal panels: one dataset per panel, rebuilt whole per publish. The
  // curve stage is the best-so-far commit's S curves when the feed carried
  // them and the setup asked for them; the goal target lines draw
  // regardless (the G1 rule).
  const AltawrGoalPanelStage curveStage = [&]() {
    AltawrGoalPanelStage stage;
    if(setup_.plotSCurves && snapshot.hasSCurves) {
      stage.curves = &snapshot.bestSCurves;
      stage.variableSuffix = QStringLiteral(".live");
    }
    return stage;
  }();

  for(std::size_t panelIndex = 0; panelIndex < goalPanels.size();
      ++panelIndex) {
    GoalPanel& panel = goalPanels[panelIndex];
    const bool legacyLinear =
        panel.kind == AltawrGoalPanelKind::SMagnitudeLinear &&
        curveStage.curves != nullptr;
    QString dataset;
    bool built = false;
    if(legacyLinear) {
      // The legacy all-four live S dataset (byte-stable run-monitor
      // layout) with the linear goals' target blocks appended; the goals'
      // measured curves ride the four legacy curves.
      if(altawrMonitorSDatasetText(snapshot.bestSCurves, &dataset, &error)) {
        QString blocks;
        if(altawrGoalTargetBlocksText(panel.kind, goals_, gridStartHz_,
                                      gridStopHz_, &blocks, &error)) {
          dataset += blocks;
          built = true;
        }
      }
    } else {
      const AltawrGoalPanelStage stage =
          legacyLinear ? AltawrGoalPanelStage{} : curveStage;
      built = altawrGoalPanelDatasetText(panel.kind, goals_, gridStartHz_,
                                         gridStopHz_, {stage}, &dataset,
                                         &error);
    }
    if(!built) {
      continue; // the named failure stays panel-local: the other panels
      // and the Objective panel keep plotting
    }
    const QString datasetPath = writeDataset(
        temporaryDirectory,
        QStringLiteral("altawr_live_goal_%1.dat").arg(panelIndex), dataset,
        &error);
    if(datasetPath.isEmpty()) {
      continue;
    }
    qDeleteAll(panel.diagram->Graphs);
    panel.diagram->Graphs.clear();
    if(legacyLinear) {
      // The four legacy S-parameter curves (the run-monitor slice's
      // per-parameter colors).
      static const char* variables[] = {
          "S[1,1]", "S[2,1]", "S[1,2]", "S[2,2]"};
      static const int colors[4] = {0x0000ff, 0xff0000, 0x00a000, 0xc000c0};
      for(int s = 0; s < 4; ++s) {
        auto* graph = new Graph(panel.diagram.get(),
                                QStringLiteral("%1.live").arg(
                                    QLatin1String(variables[s])));
        graph->Color = colors[s];
        graph->Thick = 0;
        graph->Style = GRAPHSTYLE_SOLID;
        panel.diagram->Graphs.append(graph);
      }
    }
    const QList<int> routed = altawrGoalIndicesForPanel(panel.kind, goals_);
    for(int goalIndex : routed) {
      const AltawrRunoptGoal& goal = goals_.at(goalIndex);
      if(!legacyLinear && curveStage.curves != nullptr &&
          altawrGoalHasPlottableSample(goal)) {
        auto* measured =
            new Graph(panel.diagram.get(),
                      altawrGoalCurveVariable(goal, QStringLiteral(".live")));
        measured->Color = altawrGoalColor(goalIndex);
        measured->Thick = 0;
        measured->Style = GRAPHSTYLE_SOLID;
        panel.diagram->Graphs.append(measured);
      }
      auto* target = new Graph(panel.diagram.get(),
                               altawrGoalTargetVariable(goalIndex));
      target->Color = altawrGoalColor(goalIndex);
      target->Thick = 1; // the target line is the thicker goal element
      target->Style = static_cast<graphstyle_t>(
          altawrGoalRuleStyle(goal.rule));
      panel.diagram->Graphs.append(target);
    }
    panel.diagram->loadGraphData(datasetPath);
  }
  update();
}

void AltawrMonitorPlotWidget::paintPanel(QPainter& painter,
                                         RectDiagram& diagram)
{
  diagram.paintDiagram(&painter);
}

void AltawrMonitorPlotWidget::paintEvent(QPaintEvent*)
{
  QPainter painter(this);
  painter.fillRect(rect(), QColor(0xff, 0xff, 0xff));
  // paintDiagram flips y internally (schematic coordinates grow upward), so
  // the diagram origin sits at the bottom-left of its area.
  paintPanel(painter, objectiveDiagram);
  int offset = PanelPitch;
  for(const GoalPanel& panel : goalPanels) {
    painter.save();
    painter.translate(0, offset);
    paintPanel(painter, *panel.diagram);
    painter.restore();
    offset += PanelPitch;
  }
}

AltawrMonitorDialog::AltawrMonitorDialog(const AltawrMonitorSetup& setup,
                                         const QList<AltawrRunoptGoal>& goals,
                                         double gridStartHz, double gridStopHz,
                                         QWidget* parent)
  : QDialog(parent), setup_(setup), goals_(goals),
    gridStartHz_(gridStartHz), gridStopHz_(gridStopHz)
{
  setAttribute(Qt::WA_DeleteOnClose);
  setWindowTitle(QObject::tr("Живой мониторинг AltAWR"));
  setProperty("altawrResultDialog", true);
  setModal(false);

  // The wall-clock publish cadence (the acceptance wave-2 stage-6 fix): a
  // positive update interval drives the repeating timer; the snapshots the
  // worker publishes coalesce into the pending slot and the timer applies
  // the latest one. 0/negative = the legacy evaluation-driven cadence
  // (every publish applies immediately).
  if(setup_.updateSeconds > 0.0) {
    publishTimer_.setInterval(
        qMax(1, static_cast<int>(setup_.updateSeconds * 1000.0)));
    connect(&publishTimer_, &QTimer::timeout, this,
            &AltawrMonitorDialog::applyPendingSnapshot);
    publishTimer_.start();
  }

  auto* layout = new QVBoxLayout(this);
  statusLabel = new QLabel(QObject::tr("Ожидание первых оценок..."),
                           this);
  statusLabel->setObjectName(QStringLiteral("altawrMonitorStatusLabel"));
  layout->addWidget(statusLabel);
  // The live performance readout (the owner's requirement: «там же должно
  // быть указано число итераций в секунду и максимальное время итерации» —
  // the mean and trailing-window rates plus the elapsed time, refreshed
  // per publish from the snapshot's accumulator timings).
  perfLabel = new QLabel(QObject::tr("оценок/с: —"), this);
  perfLabel->setObjectName(QStringLiteral("altawrMonitorPerfLabel"));
  layout->addWidget(perfLabel);

  // The plots stack vertically (Objective panel first, then the goal
  // panels) and scroll when the goal families exceed the window height.
  // The plot host: the Qt Charts panels when compiled in (the W-F platform
  // default), the native RectDiagrams otherwise or when the environment
  // forces them back (ALTAWR_USE_NATIVE_DIAGRAMS=1).
  auto* scroll = new QScrollArea(this);
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);
  auto* content = new QWidget(scroll);
  plotsLayout = new QVBoxLayout(content);
  plotsLayout->setContentsMargins(0, 0, 0, 0);
  plot = altawrCreateMonitorPlotWidget(setup, goals, gridStartHz,
                                       gridStopHz, content);
  plotsLayout->addWidget(plot);

  // The Objective panel's per-goal chips (the G1 per-goal legend): one
  // color chip + legend label per goal, in goal order. The monitoring feed
  // carries the total cost only, so the costs fill in at completion from
  // the run report's per-goal cost list (E2eSummary::goals consumed).
  // Skipped when the plot renders its own legend (the Qt Charts QLegend
  // replaces the chip legend; the costs fold into the target series'
  // legend labels instead).
  if(!goals_.isEmpty() && !plot->hasBuiltInLegend()) {
    auto* legend = new QWidget(content);
    legend->setObjectName(QStringLiteral("altawrObjectiveGoalLegend"));
    auto* legendGrid = new QGridLayout(legend);
    legendGrid->setContentsMargins(8, 4, 8, 4);
    for(int index = 0; index < goals_.size(); ++index) {
      auto* chip = new QFrame(legend);
      chip->setFixedSize(28, 12);
      chip->setAutoFillBackground(true);
      QPalette chipPalette = chip->palette();
      chipPalette.setColor(QPalette::Window, QColor(altawrGoalColor(index)));
      chip->setPalette(chipPalette);
      legendGrid->addWidget(chip, index, 0);
      auto* label = new QLabel(altawrGoalLegendLabel(goals_.at(index), index),
                               legend);
      goalChipLabels.append(label);
      legendGrid->addWidget(label, index, 1);
    }
    legendGrid->setColumnStretch(2, 1);
    plotsLayout->addWidget(legend);
  }
  scroll->setWidget(content);
  layout->addWidget(scroll);

  // The Close button stays hidden while the worker thread publishes into
  // this window (the queued snapshots must never race a user-driven
  // destruction); it reappears when the run completes. Hiding the button is
  // the visible half of the contract; closeEvent()/reject() below are the
  // enforcing half (the title-bar X and Escape never reach QDialog while
  // the run is in flight).
  buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
  connect(buttons, &QDialogButtonBox::rejected, this,
          &AltawrMonitorDialog::reject);
  buttons->setVisible(false);
  layout->addWidget(buttons);
}

AltawrMonitorDialog::~AltawrMonitorDialog()
{
  // The worker may be inside publishThrough() right now: take the gate's
  // lock, so that call has returned before any member of this object dies,
  // and null the pointer so no later publish reaches this window.
  if(sinkGate_) {
    std::lock_guard<std::mutex> lock(sinkGate_->mutex);
    sinkGate_->dialog = nullptr;
  }
}

void AltawrMonitorDialog::setSinkGate(const std::shared_ptr<SinkGate>& gate)
{
  std::lock_guard<std::mutex> lock(gate->mutex);
  sinkGate_ = gate;
  gate->dialog = this;
}

void AltawrMonitorDialog::publishThrough(
    const std::shared_ptr<SinkGate>& gate, const AltawrMonitorSnapshot& snapshot)
{
  if(gate == nullptr) return;
  std::lock_guard<std::mutex> lock(gate->mutex);
  if(gate->dialog != nullptr) gate->dialog->publishSnapshot(snapshot);
}

void AltawrMonitorDialog::setWorkerFinished()
{
  workerFinished_ = true;
}

void AltawrMonitorDialog::closeEvent(QCloseEvent* event)
{
  if(!workerFinished_) {
    // The same contract as the progress dialog ("the dialog only ever
    // closes when the worker thread has finished"): the worker publishes
    // into this window, destroying it now is the 6-D7 use-after-free.
    event->ignore();
    return;
  }
  QDialog::closeEvent(event);
}

void AltawrMonitorDialog::reject()
{
  if(!workerFinished_) return;
  QDialog::reject();
}

void AltawrMonitorDialog::publishSnapshot(const AltawrMonitorSnapshot& snapshot)
{
  // Queued marshalling to this object's thread: the functor carries the
  // snapshot by value and is dropped safely when this dialog was closed
  // before delivery.
  QMetaObject::invokeMethod(
      this,
      [this, snapshot]() {
        // The timer-driven cadence (the wave-2 stage-6 fix): with a set
        // interval the snapshot lands in the pending slot — the wall clock
        // applies the latest one, so the bursty feed arrivals (the
        // archipelago barrier commits) neither stretch the cadence nor
        // pile up GUI work. The completion flush bypasses the timer (the
        // final state must reach the window at once).
        if(snapshot.finalFlush || setup_.updateSeconds <= 0.0) {
          applySnapshotNow(snapshot);
          return;
        }
        pendingSnapshot_ = snapshot;
        hasPendingSnapshot_ = true;
      },
      Qt::QueuedConnection);
}

void AltawrMonitorDialog::applyPendingSnapshot()
{
  if(!hasPendingSnapshot_)
    return;
  const AltawrMonitorSnapshot snapshot = pendingSnapshot_;
  hasPendingSnapshot_ = false;
  applySnapshotNow(snapshot);
}

void AltawrMonitorDialog::applySnapshotNow(
    const AltawrMonitorSnapshot& snapshot)
{
  if(statusLabel == nullptr) return;
  if(snapshot.hasBest) {
    statusLabel->setText(QObject::tr(
        "Оценка %1 | лучшая стоимость: %2")
        .arg(snapshot.evaluations)
        .arg(QString::number(snapshot.bestCost, 'g', 10)));
  } else {
    statusLabel->setText(QObject::tr("Оценка %1")
                             .arg(snapshot.evaluations));
  }
  if(perfLabel != nullptr) {
    const int minutes = static_cast<int>(snapshot.elapsedSeconds) / 60;
    const int seconds =
        static_cast<int>(snapshot.elapsedSeconds) % 60;
    perfLabel->setText(QObject::tr(
        "оценок/с: среднее %1 | последние 10 с %2 | прошло %3:%4")
        .arg(QString::number(snapshot.meanEvalsPerSecond, 'f', 2),
             QString::number(snapshot.windowEvalsPerSecond, 'f', 2))
        .arg(minutes, 2, 10, QLatin1Char('0'))
        .arg(seconds, 2, 10, QLatin1Char('0')));
  }
  if(plot != nullptr) plot->applySnapshot(snapshot);
  // The live project-graphs publisher (the main window's slot,
  // connected by altawrRunAsync): refreshes the open display pages'
  // live datasets with THIS snapshot on the GUI thread.
  emit snapshotPublished(snapshot);
}

void AltawrMonitorDialog::showFinalResults(const AltawrRunoptReport& report)
{
  // The run is over: the coalescing timer has nothing left to deliver (the
  // final flush applied immediately on the publish path).
  publishTimer_.stop();
  // The worker is joined before this call: closing is safe again (the
  // Close button reappears below; closeEvent/reject accept from now on).
  workerFinished_ = true;
  // The completion transition: this window remains open and gains the
  // final before/after results panel (the results view) below the live
  // plots. The worker is joined by now, so closing is safe again. The
  // Objective panel's goal chips gain each goal's final cost (the feed
  // carried the total cost only; the report's per-goal cost list is the
  // certified per-goal surface).
  if(buttons != nullptr) buttons->setVisible(true);
  // The per-goal final costs: the native path updates the chip labels; the
  // Qt Charts path folds them into the goal target series' legend labels.
  if(plot != nullptr && plot->hasBuiltInLegend()) {
    for(int index = 0;
        index < report.goals.size() && index < report.goalCosts.size();
        ++index) {
      plot->setGoalFinalCost(index, report.goalCosts.at(index).cost);
    }
  }
  for(int index = 0;
      index < goalChipLabels.size() && index < report.goalCosts.size();
      ++index) {
    goalChipLabels.at(index)->setText(
        goalChipLabels.at(index)->text() +
        QObject::tr(" — стоимость %1")
            .arg(QString::number(report.goalCosts.at(index).cost, 'g', 10)));
  }
  if(finalPanel != nullptr) return;
  setWindowTitle(QObject::tr("Результаты оптимизации AltAWR"));
  if(plotsLayout == nullptr || !report.curvesError.isEmpty()) {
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
  // The plot widget of the results view (the same factory the results
  // dialog uses — the live window stays the results view): the eight
  // before/after curves.
  auto* resultPlot = altawrCreateResultPlotWidget(finalPanel);
  QString error;
  if(!resultPlot->setCurves(report.curvesBefore, report.curvesAfter,
                            &error)) {
    delete resultPlot;
    delete finalPanel;
    finalPanel = nullptr;
    statusLabel->setText(statusLabel->text() + QLatin1Char('\n') + error);
    return;
  }
  if(!report.goals.isEmpty()) {
    resultPlot->setGoals(report.goals, gridStartHz_, gridStopHz_, &error);
  }
  panelLayout->addWidget(resultPlot);
  plotsLayout->addWidget(finalPanel);
  finalPanel->show();
}

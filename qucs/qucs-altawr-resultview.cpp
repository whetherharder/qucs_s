/***************************************************************************
                           qucs-altawr-resultview.cpp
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

// Widget layer of the "AltAWR optimization results" view; see the header.
// The plot is a native RectDiagram of qucs/diagrams fed through the dataset
// file written by the pure qucs-altawr-resultplot logic — the same classes a
// schematic diagram uses, hosted in a plain widget without a schematic view.

#include "qucs-altawr-resultview.hpp"

#include "diagrams/rectdiagram.h"
#include "misc.h"

#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPainter>
#include <QRadioButton>
#include <QTemporaryDir>
#include <QVBoxLayout>
#include <QtGlobal>

#include <map>

#include <iterator>

namespace {

// The colors of the eight curves: one color per S-parameter, the initial
// values solid and the optimized values dashed, so every before/after pair
// reads as one family.
const int CurveColor[4] = {0x0000ff, 0xff0000, 0x00a000, 0xc000c0};

// The dataset variable of one curve: "<S[i,j]>.opt_before" / "<S[i,j]>.opt_after".
QString curveVariable(int sIndex, bool before)
{
  static const char* variables[] = {"S[1,1]", "S[2,1]", "S[1,2]", "S[2,2]"};
  return QStringLiteral("%1.%2")
      .arg(QLatin1String(variables[sIndex]),
           QLatin1String(before ? "opt_before" : "opt_after"));
}

// The stacked geometry of a goal panel, in diagram units (the live
// window's layout).
constexpr int GoalPanelX = 64;
constexpr int GoalPanelY2 = 210;
constexpr int GoalPanelX2 = 586;
constexpr int GoalPanelPitch = 280;

// Writes the dataset text to the widget's private directory and returns the
// path; named error on failure.
QString writeDatasetFile(const QTemporaryDir& directory,
                         const QString& fileName, const QString& text,
                         QString* error)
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

AltawrResultPlotWidget::AltawrResultPlotWidget(QWidget* parent)
  : AltawrResultPlotBase(parent), diagram(64, 415)
{
  setObjectName(QStringLiteral("altawrResultPlot"));
  diagram.x2 = 586; // the plot area of the diagram, in diagram units
  diagram.y2 = 355;
  diagram.xAxis.Label = QStringLiteral("frequency");
  diagram.yAxis.Label = QStringLiteral("|S|");
  // This view documents its curves with the chip legend below the panels
  // (the G1 slice), so the in-plot legend stays off here.
  diagram.showLegend = false;
  setMinimumSize(715, 460);
}

void AltawrResultPlotWidget::buildMainGraphs()
{
  qDeleteAll(diagram.Graphs);
  diagram.Graphs.clear();
  // Four colors (one per S-parameter), solid before, dashed after; the
  // graphs load their data from the dataset file by variable name.
  for(int stage = 0; stage < 2; ++stage) {
    const bool isBefore = (stage == 0);
    for(int s = 0; s < 4; ++s) {
      auto* graph = new Graph(&diagram, curveVariable(s, isBefore));
      graph->Color = CurveColor[s];
      graph->Thick = 0;
      graph->Style = isBefore ? GRAPHSTYLE_SOLID : GRAPHSTYLE_DASH;
      diagram.Graphs.append(graph);
    }
  }
  // The main panel's goal target lines, per the display mode: dB goals
  // draw in the dB display, linear |S| goals in the linear display (the
  // VSWR/VSWR-dB/Angle goals live on their own panels).
  const AltawrGoalPanelKind routedKind =
      (mode == Mode::Db) ? AltawrGoalPanelKind::SMagnitudeDb
                         : AltawrGoalPanelKind::SMagnitudeLinear;
  for(int goalIndex : altawrGoalIndicesForPanel(routedKind, goals_)) {
    const AltawrRunoptGoal& goal = goals_.at(goalIndex);
    auto* target = new Graph(&diagram, altawrGoalTargetVariable(goalIndex));
    target->Color = altawrGoalColor(goalIndex);
    target->Thick = 1; // the target line is the thicker goal element
    target->Style =
        static_cast<graphstyle_t>(altawrGoalRuleStyle(goal.rule));
    diagram.Graphs.append(target);
  }
}

bool AltawrResultPlotWidget::rebuildMainDataset(QString* error)
{
  QString text;
  if(!altawrResultDatasetText(curvesBefore_, curvesAfter_, &text, error)) {
    return false;
  }
  if(!goals_.isEmpty()) {
    // The current mode's goal target blocks appended onto the legacy
    // dataset (the goal panels carry their own datasets).
    const AltawrGoalPanelKind routedKind =
        (mode == Mode::Db) ? AltawrGoalPanelKind::SMagnitudeDb
                           : AltawrGoalPanelKind::SMagnitudeLinear;
    QString blocks;
    if(!altawrGoalTargetBlocksText(routedKind, goals_, gridStartHz_,
                                   gridStopHz_, &blocks, error)) {
      return false;
    }
    text += blocks;
  }
  const QString datasetPath =
      writeDatasetFile(temporaryDirectory,
                       QStringLiteral("altawr_results.dat"), text, error);
  if(datasetPath.isEmpty()) {
    return false;
  }
  // The axis configuration must match the display mode BEFORE the load:
  // loadGraphData derives the axis limits from the fresh data and DROPS the
  // graph data entirely when the (stale) axis configuration rejects it — a
  // zero-valued goal target on the dB log axis would otherwise blank the
  // whole panel (the linear goal's target 0 is only valid on the linear
  // axis, and vice versa the load itself must see the right axis kind).
  rebuildGraphData();
  buildMainGraphs();
  // Diagram::loadGraphData reads every graph's variable from the dataset
  // file, computes the axis limits and recalculates the screen data.
  diagram.loadGraphData(datasetPath);
  return true;
}

bool AltawrResultPlotWidget::setCurves(const AltawrRunoptSCurves& before,
                                       const AltawrRunoptSCurves& after,
                                       QString* error)
{
  QString text;
  if(!altawrResultDatasetText(before, after, &text, error)) {
    return false;
  }
  if(!temporaryDirectory.isValid()) {
    *error = tr("cannot create a temporary directory for the results "
                "dataset");
    return false;
  }
  curvesBefore_ = before;
  curvesAfter_ = after;
  curvesStored_ = true;
  return rebuildMainDataset(error);
}

bool AltawrResultPlotWidget::setGoals(const QList<AltawrRunoptGoal>& goals,
                                      double gridStartHz, double gridStopHz,
                                      QString* error)
{
  goals_ = goals;
  gridStartHz_ = gridStartHz;
  gridStopHz_ = gridStopHz;

  // The VSWR/VSWR-dB/Angle goal panels (the G1 rule: a goal's measurement
  // family is always among the plotted panels). Each carries the before/
  // after measured curves of its goals plus the target lines; without
  // curve data the target lines still draw on the two-point run grid.
  goalPanels.clear();
  const struct {
    AltawrGoalPanelKind kind;
  } panelPlan[] = {
      {AltawrGoalPanelKind::VswrLinear},
      {AltawrGoalPanelKind::VswrDb},
      {AltawrGoalPanelKind::Angle},
  };
  for(const auto& entry : panelPlan) {
    if(!altawrPanelHasGoals(entry.kind, goals_)) {
      continue;
    }
    GoalPanel panel;
    panel.kind = entry.kind;
    panel.diagram = std::make_unique<RectDiagram>(GoalPanelX, 260);
    panel.diagram->x2 = GoalPanelX2;
    panel.diagram->y2 = GoalPanelY2;
    panel.diagram->showLegend = false; // the chip legend documents the goals
    panel.diagram->xAxis.Label = QStringLiteral("frequency");
    panel.diagram->yAxis.Label = altawrGoalPanelLabel(entry.kind);
    if(altawrGoalPanelIsDb(entry.kind)) {
      panel.diagram->yAxis.log = true;
      panel.diagram->yAxis.Units = Axis::dbUnits;
    }
    goalPanels.push_back(std::move(panel));
  }
  const int totalHeight =
      460 + static_cast<int>(goalPanels.size()) * GoalPanelPitch;
  setMinimumSize(715, totalHeight);

  // Rebuild the main panel's dataset (the mode's target blocks) and the
  // goal panels' datasets. A panel-local failure is named in *error but
  // does not discard the rest of the view.
  bool ok = true;
  if(curvesStored_) {
    if(!rebuildMainDataset(error)) {
      ok = false;
    }
  }
  const AltawrGoalPanelStage stages[] = {
      [&]() {
        AltawrGoalPanelStage stage;
        stage.curves = curvesStored_ ? &curvesBefore_ : nullptr;
        stage.variableSuffix = QStringLiteral(".opt_before");
        return stage;
      }(),
      [&]() {
        AltawrGoalPanelStage stage;
        stage.curves = curvesStored_ ? &curvesAfter_ : nullptr;
        stage.variableSuffix = QStringLiteral(".opt_after");
        return stage;
      }(),
  };
  for(std::size_t panelIndex = 0; panelIndex < goalPanels.size();
      ++panelIndex) {
    GoalPanel& panel = goalPanels[panelIndex];
    QString dataset;
    if(!altawrGoalPanelDatasetText(panel.kind, goals_, gridStartHz_,
                                   gridStopHz_,
                                   QList<AltawrGoalPanelStage>(
                                       std::begin(stages), std::end(stages)),
                                   &dataset, error)) {
      ok = false;
      continue;
    }
    const QString datasetPath = writeDatasetFile(
        temporaryDirectory,
        QStringLiteral("altawr_results_goal_%1.dat").arg(panelIndex), dataset,
        error);
    if(datasetPath.isEmpty()) {
      ok = false;
      continue;
    }
    qDeleteAll(panel.diagram->Graphs);
    panel.diagram->Graphs.clear();
    for(int goalIndex :
        altawrGoalIndicesForPanel(panel.kind, goals_)) {
      const AltawrRunoptGoal& goal = goals_.at(goalIndex);
      if(altawrGoalHasPlottableSample(goal)) {
        for(const QString& suffix :
            {QStringLiteral(".opt_before"),
             QStringLiteral(".opt_after")}) {
          auto* measured = new Graph(
              panel.diagram.get(), altawrGoalCurveVariable(goal, suffix));
          measured->Color = altawrGoalColor(goalIndex);
          measured->Thick = 0;
          measured->Style =
              (suffix == QLatin1String(".opt_before")) ? GRAPHSTYLE_SOLID
                                                       : GRAPHSTYLE_DASH;
          panel.diagram->Graphs.append(measured);
        }
      }
      auto* target = new Graph(panel.diagram.get(),
                               altawrGoalTargetVariable(goalIndex));
      target->Color = altawrGoalColor(goalIndex);
      target->Thick = 1;
      target->Style =
          static_cast<graphstyle_t>(altawrGoalRuleStyle(goal.rule));
      panel.diagram->Graphs.append(target);
    }
    panel.diagram->loadGraphData(datasetPath);
  }
  update();
  return ok;
}

void AltawrResultPlotWidget::setMode(Mode newMode)
{
  mode = newMode;
  if(goals_.isEmpty() || !curvesStored_ || !temporaryDirectory.isValid()) {
    rebuildGraphData(); // no goal visualization yet: the plain axis switch
    update();
    return;
  }
  // The mode switch swaps the main panel's goal target blocks (dB goals
  // <-> linear goals), so the dataset is rebuilt and reloaded whole.
  QString ignored;
  rebuildMainDataset(&ignored);
  update();
}

void AltawrResultPlotWidget::rebuildGraphData()
{
  // The dB display is the diagram layer's own convention: logarithmic y axis
  // with Axis::dbUnits tick labels (20*log10 of the magnitude).
  diagram.yAxis.log = (mode == Mode::Db);
  diagram.yAxis.Units = (mode == Mode::Db) ? Axis::dbUnits : Axis::NoUnits;
  diagram.yAxis.Label =
      (mode == Mode::Db) ? QStringLiteral("|S|, dB") : QStringLiteral("|S|");
  diagram.recalcGraphData();
}

void AltawrResultPlotWidget::paintEvent(QPaintEvent*)
{
  QPainter painter(this);
  painter.fillRect(rect(), QColor(0xff, 0xff, 0xff));
  // paintDiagram flips y internally (schematic coordinates grow upward), so
  // the diagram origin sits at the bottom-left of this widget.
  diagram.paintDiagram(&painter);
  int offset = 460; // below the main panel's widget area
  for(const GoalPanel& panel : goalPanels) {
    painter.save();
    painter.translate(0, offset);
    panel.diagram->paintDiagram(&painter);
    painter.restore();
    offset += GoalPanelPitch;
  }
}

// -----------------------------------------------------------------------
// The per-project, in-memory results store.

namespace {

std::map<QString, AltawrRunoptReport>& storedResults()
{
  static std::map<QString, AltawrRunoptReport> store;
  return store;
}

// The non-modal results dialog of one finished run. No Q_OBJECT: it only
// wires lambdas to the shared widgets.
class AltawrResultDialog : public QDialog {
 public:
  AltawrResultDialog(QWidget* parent, const AltawrRunoptReport& report)
    : QDialog(parent)
  {
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(tr("Результаты оптимизации AltAWR"));
    setProperty("altawrResultDialog", true);
    // Non-modal: the user keeps working on the schematic with the curves
    // visible. An already-open dialog of this window is closed by
    // altawrShowResultDialog before this one shows.
    setModal(false);

    auto* layout = new QVBoxLayout(this);

    const QString summary =
        QStringLiteral("%1 | %2 | %3 | cost %4 -> %5 | %6 evaluation(s)")
            .arg(report.engine, report.algorithm, report.termination,
                 QString::number(report.initialCost, 'g', 10),
                 QString::number(report.bestCost, 'g', 10))
            .arg(report.evaluations);
    layout->addWidget(new QLabel(summary, this));

    if(!report.curvesError.isEmpty()) {
      auto* errorLabel = new QLabel(report.curvesError, this);
      errorLabel->setWordWrap(true);
      QPalette warningPalette = errorLabel->palette();
      warningPalette.setColor(QPalette::WindowText, Qt::darkRed);
      errorLabel->setPalette(warningPalette);
      layout->addWidget(errorLabel);
    }

    // The plot: the Qt Charts panel when compiled in (the W-F platform
    // default), the native RectDiagram otherwise or when the environment
    // forces it back (ALTAWR_USE_NATIVE_DIAGRAMS=1) — the shared entry
    // point of qucs-altawr-plotwidgets.
    plot = altawrCreateResultPlotWidget(this);
    layout->addWidget(plot);

    // Mode selector (dB magnitude is the default display).
    auto* modeRow = new QHBoxLayout;
    auto* dbButton = new QRadioButton(tr("Величина, дБ"), this);
    dbButton->setObjectName(QStringLiteral("altawrResultsModeDb"));
    auto* linearButton = new QRadioButton(tr("Линейная величина"), this);
    linearButton->setObjectName(QStringLiteral("altawrResultsModeLinear"));
    dbButton->setChecked(true);
    connect(dbButton, &QRadioButton::toggled, plot,
            [this](bool checked) {
              if(checked) {
                plot->setMode(AltawrResultPlotBase::Mode::Db);
              }
            });
    connect(linearButton, &QRadioButton::toggled, plot,
            [this](bool checked) {
              if(checked) {
                plot->setMode(AltawrResultPlotBase::Mode::Linear);
              }
            });
    modeRow->addWidget(dbButton);
    modeRow->addWidget(linearButton);
    modeRow->addStretch(1);
    layout->addLayout(modeRow);

    // Legend: one chip per curve (before solid, after dashed, one color per
    // S-parameter), in the dataset order of altawrResultLegendLabels.
    // Skipped when the plot renders its own legend (the Qt Charts QLegend
    // replaces the G3 chip legend on those panels).
    if(!plot->hasBuiltInLegend()) {
    auto* legend = new QWidget(this);
    auto* legendGrid = new QGridLayout(legend);
    legendGrid->setContentsMargins(8, 4, 8, 4);
    const QStringList labels = altawrResultLegendLabels();
    for(int index = 0; index < labels.size(); ++index) {
      const int s = index % 4;
      const bool isBefore = index < 4;
      auto* chip = new QFrame(legend);
      chip->setFixedSize(28, 12);
      chip->setAutoFillBackground(true);
      QPalette chipPalette = chip->palette();
      chipPalette.setColor(QPalette::Window, QColor(CurveColor[s]));
      chip->setPalette(chipPalette);
      QString label = labels.at(index);
      if(!isBefore) {
        label += tr(" (dashed)");
      }
      legendGrid->addWidget(chip, s, isBefore ? 0 : 2);
      legendGrid->addWidget(new QLabel(label, legend), s, isBefore ? 1 : 3);
    }
    layout->addWidget(legend);

    // The goal legend (the G1 slice): one chip + label per goal in the
    // goal palette, with the rule implied by the label's glyph and the
    // goal's final cost appended when the report carries the per-goal
    // costs.
    if(!report.goals.isEmpty()) {
      auto* goalLegend = new QWidget(this);
      goalLegend->setObjectName(QStringLiteral("altawrResultsGoalLegend"));
      auto* goalGrid = new QGridLayout(goalLegend);
      goalGrid->setContentsMargins(8, 4, 8, 4);
      for(int index = 0; index < report.goals.size(); ++index) {
        auto* chip = new QFrame(goalLegend);
        chip->setFixedSize(28, 12);
        chip->setAutoFillBackground(true);
        QPalette chipPalette = chip->palette();
        chipPalette.setColor(QPalette::Window,
                             QColor(altawrGoalColor(index)));
        chip->setPalette(chipPalette);
        goalGrid->addWidget(chip, index, 0);
        QString label = altawrGoalLegendLabel(report.goals.at(index), index);
        if(index < report.goalCosts.size()) {
          label += tr(" — cost %1")
                       .arg(QString::number(
                           report.goalCosts.at(index).cost, 'g', 10));
        }
        goalGrid->addWidget(new QLabel(label, goalLegend), index, 1);
      }
      goalGrid->setColumnStretch(2, 1);
      layout->addWidget(goalLegend);
    }
    } // the chip legends (curve + goal) of the native-fallback path

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
  }

  // Loads the curves after construction (named error handled by the caller).
  AltawrResultPlotBase* plotWidget() const { return plot; }

  // The named, non-fatal goal-visualization failure of setGoals joins the
  // dialog below the summary (the rest of the view keeps plotting).
  void appendGoalError(const QString& message)
  {
    auto* errorLabel = new QLabel(message, this);
    errorLabel->setWordWrap(true);
    QPalette warningPalette = errorLabel->palette();
    warningPalette.setColor(QPalette::WindowText, Qt::darkRed);
    errorLabel->setPalette(warningPalette);
    qobject_cast<QVBoxLayout*>(layout())->insertWidget(2, errorLabel);
  }

 private:
  AltawrResultPlotBase* plot;
};

} // namespace

void altawrStoreRunResults(const QString& key,
                           const AltawrRunoptReport& report)
{
  storedResults()[key] = report;
}

bool altawrHasStoredRunResults(const QString& key)
{
  return storedResults().find(key) != storedResults().end();
}

bool altawrShowStoredResultDialog(QWidget* parent, const QString& key)
{
  const auto iterator = storedResults().find(key);
  if(iterator == storedResults().end()) {
    return false;
  }
  altawrShowResultDialog(parent, iterator->second);
  return true;
}

void altawrShowResultDialog(QWidget* parent, const AltawrRunoptReport& report)
{
  // Close the previous results dialog of this window, if any.
  if(parent) {
    const auto children = parent->findChildren<QWidget*>();
    for (QWidget* child : children) {
      if (child->property("altawrResultDialog").toBool()) {
        child->close();
      }
    }
  }

  auto* dialog = new AltawrResultDialog(parent, report);
  // When the run's curve collection failed, the dialog still opens: the red
  // error label carries the named message and the rest of the report is
  // complete ("report still shown").
  if(report.curvesError.isEmpty()) {
    QString error;
    if(!dialog->plotWidget()->setCurves(report.curvesBefore,
                                        report.curvesAfter, &error)) {
      delete dialog;
      QMessageBox::warning(parent, QObject::tr("Результаты оптимизации AltAWR"),
                           error);
      return;
    }
    // The G1 goal visualization: the target lines and the VSWR/Angle goal
    // panels. A panel-local failure is non-fatal — the named message joins
    // the dialog's error label and the rest of the view keeps plotting.
    if(!report.goals.isEmpty()) {
      QString goalError;
      if(!dialog->plotWidget()->setGoals(report.goals, report.gridStartHz,
                                         report.gridStopHz, &goalError)) {
        dialog->appendGoalError(goalError);
      }
    }
  }
  dialog->show();
  dialog->raise();
  dialog->activateWindow();
}

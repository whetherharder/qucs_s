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

} // namespace

AltawrResultPlotWidget::AltawrResultPlotWidget(QWidget* parent)
  : QWidget(parent), diagram(64, 415)
{
  setObjectName(QStringLiteral("altawrResultPlot"));
  diagram.x2 = 586; // the plot area of the diagram, in diagram units
  diagram.y2 = 355;
  diagram.xAxis.Label = QStringLiteral("frequency");
  diagram.yAxis.Label = QStringLiteral("|S|");
  setMinimumSize(715, 460);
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
  const QString datasetPath = temporaryDirectory.filePath(
      QStringLiteral("altawr_results.dat"));
  QFile file(datasetPath);
  if(!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    *error = QStringLiteral("Cannot write %1: %2")
                 .arg(QDir::toNativeSeparators(datasetPath), file.errorString());
    return false;
  }
  const QByteArray data = text.toUtf8();
  if(file.write(data) != static_cast<qint64>(data.size())) {
    *error = QStringLiteral("Cannot write %1: %2")
                 .arg(QDir::toNativeSeparators(datasetPath), file.errorString());
    return false;
  }
  file.close();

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
  // Diagram::loadGraphData reads every graph's variable from the dataset
  // file, computes the axis limits and recalculates the screen data.
  diagram.loadGraphData(datasetPath);
  rebuildGraphData();
  update();
  return true;
}

void AltawrResultPlotWidget::setMode(Mode newMode)
{
  mode = newMode;
  rebuildGraphData();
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
    setWindowTitle(tr("AltAWR optimization results"));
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

    // The plot: native RectDiagram with the eight before/after curves.
    plot = new AltawrResultPlotWidget(this);
    layout->addWidget(plot);

    // Mode selector (dB magnitude is the default display).
    auto* modeRow = new QHBoxLayout;
    auto* dbButton = new QRadioButton(tr("dB magnitude"), this);
    dbButton->setObjectName(QStringLiteral("altawrResultsModeDb"));
    auto* linearButton = new QRadioButton(tr("Linear magnitude"), this);
    linearButton->setObjectName(QStringLiteral("altawrResultsModeLinear"));
    dbButton->setChecked(true);
    connect(dbButton, &QRadioButton::toggled, plot,
            [this](bool checked) {
              if(checked) {
                plot->setMode(AltawrResultPlotWidget::Mode::Db);
              }
            });
    connect(linearButton, &QRadioButton::toggled, plot,
            [this](bool checked) {
              if(checked) {
                plot->setMode(AltawrResultPlotWidget::Mode::Linear);
              }
            });
    modeRow->addWidget(dbButton);
    modeRow->addWidget(linearButton);
    modeRow->addStretch(1);
    layout->addLayout(modeRow);

    // Legend: one chip per curve (before solid, after dashed, one color per
    // S-parameter), in the dataset order of altawrResultLegendLabels.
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

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
  }

  // Loads the curves after construction (named error handled by the caller).
  AltawrResultPlotWidget* plotWidget() const { return plot; }

 private:
  AltawrResultPlotWidget* plot;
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
      QMessageBox::warning(parent, QObject::tr("AltAWR optimization results"),
                           error);
      return;
    }
  }
  dialog->show();
  dialog->raise();
  dialog->activateWindow();
}

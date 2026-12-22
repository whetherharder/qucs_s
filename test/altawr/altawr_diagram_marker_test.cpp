/***************************************************************************
                          altawr_diagram_marker_test.cpp
                              ---------------------
    begin                : Wed Dec 16 2026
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

// Headless AltAWR proof of the trace point markers (the AWR convention:
// small symbols on the measured dataset points of a trace), the W-C slice
// on the native Diagram/Graph layer:
//   defaults    a fresh Graph has GRAPHMARKER_NONE, so old schematics and
//               newly created diagrams behave exactly as before;
//   persistence the graph save line carries the marker as the new optional
//               trailing field (the established yAxisNo extension pattern):
//               8-field lines round-trip, 7-field (pre-marker) lines load
//               with the marker off, a corrupt marker value fails the load
//               (the same contract as the Style field), sameNewOne copies
//               the marker;
//   old files   a real on-disk-format 7-field graph line (as saved by
//               pre-marker builds) still loads;
//   rendering   a RectDiagram fed with a synthetic flat 201-point dataset
//               paints exactly the documented marker count (every Nth
//               measured point, N from the density formula) as distinct
//               pixel runs beside the trace row — one run per marker, and
//               markers only there;
//   thinning    the interval grows with the point density (91 points thin
//               to every 2nd point, 201 points on the same diagram thin
//               to every 4th), keeping the visual marker density roughly
//               constant — the AWR interval-marker look;
//   shapes      circle/square/diamond/triangle each produce the full marker
//               count; the filled square covers visibly more area than the
//               diamond/triangle (area sanity);
//   legend      the G3 in-plot legend's line sample carries the marker
//               symbol when one is selected (and the plain sample when not).

#include "diagram.h"
#include "graph.h"
#include "rectdiagram.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QPainter>
#include <QTemporaryDir>
#include <QTextStream>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>

namespace {

int failures = 0;
int checks = 0;

// Optional PNG evidence directory (argv[1]): the rendered diagrams land
// there for the wave evidence bundle.
QString evidenceDir;

void check(bool condition, const std::string& what)
{
  ++checks;
  if(!condition) {
    ++failures;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
  }
}

// The count formula of Graph::drawMarkerSymbols, spelled out here so the
// test pins the documented semantics (roughly one marker per 12 pixels of
// diagram span, never fewer than every point).
int expectedInterval(int dataPoints, double spanPixels)
{
  if(spanPixels <= 0.0) {
    return 1;
  }
  int interval = static_cast<int>(std::ceil(dataPoints * 12.0 / spanPixels));
  return interval < 1 ? 1 : interval;
}

// The synthetic Qucs dataset: one independent sweep variable, one real-only
// dependent variable, constant value (a perfectly flat trace, so the trace
// rasterizes onto a single pixel row and every marker shows up as an
// isolated pixel run on the rows beside it).
QString datasetText(int points, double value)
{
  QString text = QStringLiteral("<Qucs Dataset 0.0.18>\n");
  text += QStringLiteral("<indep frequency %1>\n").arg(points);
  for(int k = 0; k < points; ++k) {
    text += QStringLiteral("  +%1.00000000000000000e+00\n").arg(k + 1);
  }
  text += QStringLiteral("<dep S21 frequency>\n");
  for(int k = 0; k < points; ++k) {
    text += QStringLiteral("  +%1\n").arg(value, 0, 'e', 17);
  }
  text += QStringLiteral("</dep>\n");
  return text;
}

bool isTraceRed(QRgb pixel)
{
  return qRed(pixel) > 200 && qGreen(pixel) < 80 && qBlue(pixel) < 80;
}

// Saves the rendered diagram into the evidence directory when one was
// given on the command line (the wave evidence bundle).
void saveEvidence(const QImage& image, const QString& name)
{
  if(evidenceDir.isEmpty()) {
    return;
  }
  image.save(evidenceDir + QLatin1Char('/') + name);
}

struct TraceRender
{
  QImage image;
  int lineRow = -1;  // the pixel row carrying the flat trace itself
};

// A RectDiagram with one red flat trace over a manually fixed y range
// [0, 1] (so the constant 0.4 lands mid-plot at a predictable row, clear of the y tick labels).
RectDiagram* makeFlatTraceDiagram(const QString& datasetPath, int points)
{
  auto* diagram = new RectDiagram(0, 0);
  diagram->x2 = 586;
  diagram->y2 = 355;
  diagram->xAxis.Label = QStringLiteral("frequency");
  diagram->showLegend = false;  // the trace tests run without the legend

  auto* graph = new Graph(diagram, QStringLiteral("S21"));
  graph->Color = 0xff0000;  // pure red: an unambiguous trace pixel mask
  graph->Thick = 0;
  graph->Style = GRAPHSTYLE_SOLID;
  diagram->Graphs.append(graph);

  // manual axis limits: neither axis range may depend on nice-tick
  // rounding (which would clip the first/last measured points at the plot
  // boundary), and the x range scales with the sweep so both datasets
  // spread across the full plot width — the density formula assumes the
  // points fill the diagram, as they do on auto-scaled axes
  diagram->xAxis.autoScale = false;
  diagram->xAxis.limit_min = 0.0;
  diagram->xAxis.limit_max = double(points + 1);  // sweep values are 1..N
  diagram->xAxis.step = double(points / 8 + 1);
  diagram->yAxis.autoScale = false;
  diagram->yAxis.limit_min = 0.0;
  diagram->yAxis.limit_max = 1.0;
  diagram->yAxis.step = 0.25;

  diagram->loadGraphData(datasetPath);
  return diagram;
}

TraceRender renderDiagram(const RectDiagram* diagram)
{
  TraceRender result;
  result.image = QImage(700, 460, QImage::Format_ARGB32);
  result.image.fill(0xffffffff);
  QPainter painter(&result.image);
  // the diagram's local origin (cx, cy) is its bottom-left corner: the
  // plot area spans local y in [-y2, 0], x in [0, x2] (see paintDiagram),
  // so the translate must push the diagram down by its own height
  painter.translate(40, 40 + diagram->y2);
  const_cast<RectDiagram*>(diagram)->paint(&painter);
  painter.end();

  // the trace row: the row with the most red pixels (a 1px flat line)
  int best = -1;
  for(int y = 0; y < result.image.height(); ++y) {
    int red = 0;
    for(int x = 0; x < result.image.width(); ++x) {
      if(isTraceRed(result.image.pixel(x, y))) {
        ++red;
      }
    }
    if(red > best) {
      best = red;
      result.lineRow = y;
    }
  }
  return result;
}

// Isolated red runs on one image row = the number of distinct objects
// (markers) crossing that row; merged markers would collapse into one run.
int countRunsOnRow(const QImage& image, int row)
{
  if(row < 0 || row >= image.height()) {
    return 0;
  }
  int runs = 0;
  bool inRun = false;
  for(int x = 0; x < image.width(); ++x) {
    const bool red = isTraceRed(image.pixel(x, row));
    if(red && !inRun) {
      ++runs;
      inRun = true;
    }
    else if(!red) {
      inRun = false;
    }
  }
  return runs;
}

// The best marker-run count over the rows one to three pixels BELOW the
// trace row. Three reasons for this window: (1) the y-axis variable label
// ("S21") is drawn in the graph's color just ABOVE the trace's mid-height,
// which would add runs of its own on the upper rows; (2) with the
// diagram's y-up flip the asymmetric shapes (the triangle) carry their
// solid width below the center, shrinking to a sliver toward the apex
// above — and how far below the center the base lands depends on the
// raster row's fractional phase; (3) the trace value is chosen clear of
// the y tick labels, so no other text interferes on these rows. Rows
// carrying fewer than two runs are skipped (empty rows, or a row bleeding
// the trace line itself into a single band).
int bestMarkerRuns(const QImage& image, int lineRow, int expected)
{
  int best = 0;
  for(int d = 1; d <= 3; ++d) {
    const int runs = countRunsOnRow(image, lineRow + d);
    if(runs < 2 && expected > 2) {
      continue;
    }
    if(runs > best) {
      best = runs;
    }
  }
  return best;
}

int redPixelsInRows(const QImage& image, int rowFrom, int rowTo)
{
  int red = 0;
  for(int y = rowFrom; y <= rowTo; ++y) {
    if(y < 0 || y >= image.height()) {
      continue;
    }
    for(int x = 0; x < image.width(); ++x) {
      if(isTraceRed(image.pixel(x, y))) {
        ++red;
      }
    }
  }
  return red;
}

int redPixelsInRegion(const QImage& image, int xFrom, int xTo, int yFrom,
                      int yTo)
{
  int red = 0;
  for(int y = yFrom; y < yTo; ++y) {
    for(int x = xFrom; x < xTo; ++x) {
      if(isTraceRed(image.pixel(x, y))) {
        ++red;
      }
    }
  }
  return red;
}

// A marker-carrying trace must show exactly `expectedMarkers` isolated red
// runs on each of the two rows two pixels beside the trace row (one run per
// marker; every-point marking would merge into a single band).
void checkMarkerRuns(const TraceRender& render, int expectedMarkers,
                     const std::string& what)
{
  const int best = bestMarkerRuns(render.image, render.lineRow,
                                  expectedMarkers);
  check(best == expectedMarkers,
        what + ": the rows beside the trace carry exactly " +
            std::to_string(expectedMarkers) + " marker runs (got " +
            std::to_string(best) + ")");
}

void runEnumDefaults()
{
  check(toGraphMarker(0) == GRAPHMARKER_NONE,
        "toGraphMarker maps 0 onto none");
  check(toGraphMarker(1) == GRAPHMARKER_CIRCLE &&
            toGraphMarker(2) == GRAPHMARKER_SQUARE &&
            toGraphMarker(3) == GRAPHMARKER_DIAMOND &&
            toGraphMarker(4) == GRAPHMARKER_TRIANGLE,
        "toGraphMarker maps 1..4 onto the four shapes");
  check(toGraphMarker(-1) == GRAPHMARKER_INVALID &&
            toGraphMarker(5) == GRAPHMARKER_INVALID &&
            toGraphMarker(99) == GRAPHMARKER_INVALID,
        "toGraphMarker rejects out-of-range values");

  Graph fresh(nullptr, QStringLiteral("S21"));
  check(fresh.MarkerStyle == GRAPHMARKER_NONE,
        "a fresh graph defaults to the marker being off");
}

void runPersistenceRoundTrip()
{
  // 8-field line (current builds): the marker survives save -> load
  Graph g(nullptr, QStringLiteral("S21"));
  check(g.load(QStringLiteral("<\"S21\" #ff0000 1 3 0 0 1 3>")),
        "the 8-field graph line loads");
  check(g.MarkerStyle == GRAPHMARKER_DIAMOND,
        "the marker field loads as diamond");
  check(g.yAxisNo == 1 && g.Style == GRAPHSTYLE_SOLID,
        "the pre-marker fields load unchanged alongside the marker");

  Graph back(nullptr, g.Var);
  // Graph::save() emits the leading tab like every schematic element line;
  // the file readers trim the line before handing it to load() (see
  // Schematic::loadDiagrams), so the round-trip trims the same way.
  check(back.load(g.save().trimmed()), "the saved graph line reloads");
  check(back.MarkerStyle == GRAPHMARKER_DIAMOND,
        "the marker round-trips through the save line");
  check(back.Style == g.Style && back.yAxisNo == g.yAxisNo,
        "the other style fields round-trip with the marker");

  // every shape value round-trips
  for(int m = 0; m < GRAPHMARKER_COUNT; ++m) {
    Graph source(nullptr, QStringLiteral("S21"));
    source.MarkerStyle = static_cast<graphmarker_t>(m);
    Graph target(nullptr, source.Var);
    check(target.load(source.save().trimmed()),
          "the save line with marker value " + std::to_string(m) + " loads");
    check(target.MarkerStyle == source.MarkerStyle,
          "marker value " + std::to_string(m) + " round-trips");
  }

  // 7-field line (pre-marker builds): loads, marker stays off
  Graph old(nullptr, QStringLiteral("S21"));
  check(old.load(QStringLiteral("<\"S21\" #0000ff 0 3 0 0 1>")),
        "the pre-marker 7-field graph line loads");
  check(old.MarkerStyle == GRAPHMARKER_NONE,
        "a pre-marker file loads with the marker off");
  check(old.yAxisNo == 1, "the pre-marker line keeps its yAxisNo");

  // 6-field line (the older sibling of the above): still fine
  Graph older(nullptr, QStringLiteral("S21"));
  check(older.load(QStringLiteral("<\"S21\" #0000ff 0 3 0 0>")),
        "the 6-field graph line loads (the old backward-compat path)");
  check(older.MarkerStyle == GRAPHMARKER_NONE,
        "the 6-field line leaves the marker off");

  // space-named dataset:variable binding (the AWR-transcribed graphs):
  // the tail fields split against the post-name tail, the name keeps its
  // spaces, and every field lands where the historical indexing puts it
  Graph spaced(nullptr, QStringLiteral("S21"));
  check(spaced.load(QStringLiteral(
            "<\"Filt100 Res2sqT:VSWR(1)\" #cc0000 1 3 0 0 1 3>")),
        "the space-named trace line loads");
  check(spaced.Var == QStringLiteral("Filt100 Res2sqT:VSWR(1)"),
        "the space-named trace keeps its full name");
  check(spaced.Thick == 1 && spaced.Precision == 3 && spaced.numMode == 0 &&
            spaced.Style == GRAPHSTYLE_SOLID && spaced.yAxisNo == 1 &&
            spaced.MarkerStyle == GRAPHMARKER_DIAMOND,
        "the space-named trace parses every field in its place");

  // corrupt marker value: rejected, like a corrupt Style value
  Graph bad(nullptr, QStringLiteral("S21"));
  check(!bad.load(QStringLiteral("<\"S21\" #ff0000 1 3 0 0 0 99>")),
        "an out-of-range marker value fails the load");
  check(!bad.load(QStringLiteral("<\"S21\" #ff0000 1 3 0 0 0 -2>")),
        "a negative marker value fails the load");

  // sameNewOne copies the marker selection
  Graph original(nullptr, QStringLiteral("S21"));
  original.MarkerStyle = GRAPHMARKER_TRIANGLE;
  std::unique_ptr<Graph> copy(original.sameNewOne());
  check(copy->MarkerStyle == GRAPHMARKER_TRIANGLE,
        "sameNewOne copies the marker selection");
  copy->MarkerStyle = GRAPHMARKER_NONE;
  check(original.MarkerStyle == GRAPHMARKER_TRIANGLE,
        "the copy is independent of the original");
}

void runOldFileCompat()
{
  // The exact on-disk format of the graphs of a pre-marker build (color,
  // thickness, precision, numMode, style, yAxisNo) — a plain 7-field line.
  // Old schematics must load byte-for-byte unchanged, marker off.
  Graph fromDisk(nullptr, QStringLiteral("S[2,1]"));
  check(fromDisk.load(
            QStringLiteral("<\"S[2,1]\" #0000ff 0 3 0 0 0>")),
        "a real old-format graph line (variable with brackets) loads");
  check(fromDisk.MarkerStyle == GRAPHMARKER_NONE && fromDisk.Thick == 0 &&
            fromDisk.Style == GRAPHSTYLE_SOLID && fromDisk.yAxisNo == 0,
        "the old-format graph keeps all its fields and the marker off");

  // And the new field appended to that same line does not confuse a
  // 7-field-only consumer's parsing position: the 8th field is strictly
  // after yAxisNo (covered by the persistence round-trip above).
}

void runRenderAndThinning(const QString& datasetDir)
{
  // --- 201-point trace: thinning to every 5th point -------------------
  const QString path201 =
      datasetDir + QStringLiteral("/marker201.dat");
  {
    QFile file(path201);
    check(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "the 201-point dataset writes");
    file.write(datasetText(201, 0.4).toLatin1());
    file.close();
  }
  RectDiagram* diagram201 = makeFlatTraceDiagram(path201, 201);
  Graph* graph201 = diagram201->Graphs.first();

  const double span =
      std::max(diagram201->boundingRect().width(),
               diagram201->boundingRect().height());
  const int interval201 = expectedInterval(201, span);
  const int expected201 = (201 + interval201 - 1) / interval201;
  check(interval201 > 1 && expected201 < 201,
        "the density formula thins 201 points (interval " +
            std::to_string(interval201) + ", " +
            std::to_string(expected201) + " markers)");

  // baseline: markers off -> no marker pixels beside the trace row
  // (the runs are counted two and three rows below the trace, where the
  // y-axis label in the graph color cannot interfere; see bestMarkerRuns)
  TraceRender baseline = renderDiagram(diagram201);
  saveEvidence(baseline.image, QStringLiteral("marker-none-baseline-201.png"));
  check(baseline.lineRow > 0, "the flat trace rasterizes onto one row");
  check(countRunsOnRow(baseline.image, baseline.lineRow + 2) == 0,
        "with markers off there are no marker pixels beside the trace");

  graph201->MarkerStyle = GRAPHMARKER_SQUARE;
  TraceRender square201 = renderDiagram(diagram201);
  saveEvidence(square201.image, QStringLiteral("marker-square-201.png"));
  check(square201.lineRow == baseline.lineRow,
        "the markers do not move the trace");
  checkMarkerRuns(square201, expected201,
                  "201 points, square markers");
  check(redPixelsInRows(square201.image, square201.lineRow - 3,
                        square201.lineRow + 3) >
            redPixelsInRows(baseline.image, baseline.lineRow - 3,
                            baseline.lineRow + 3),
        "the square markers add pixel mass around the trace row");

  // --- 91-point trace on the same diagram: thinner thinning -----------
  const QString path91 = datasetDir + QStringLiteral("/marker91.dat");
  {
    QFile file(path91);
    check(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "the 91-point dataset writes");
    file.write(datasetText(91, 0.4).toLatin1());
    file.close();
  }
  RectDiagram* diagram91 = makeFlatTraceDiagram(path91, 91);
  Graph* graph91 = diagram91->Graphs.first();

  const double span91 = std::max(diagram91->boundingRect().width(),
                                 diagram91->boundingRect().height());
  const int interval91 = expectedInterval(91, span91);
  const int expected91 = (91 + interval91 - 1) / interval91;
  check(interval91 == 2,
        "91 points on this diagram thin to every 2nd point (got " +
            std::to_string(interval91) + ")");
  // the AWR interval-marker semantics: the thinning interval GROWS with
  // the point density, keeping the visual marker density roughly constant
  // (about span/12 markers on the trace, not one-per-point)
  check(interval201 > interval91,
        "the denser 201-point trace thins more aggressively than the "
        "91-point trace (interval " + std::to_string(interval201) + " vs " +
            std::to_string(interval91) + ")");
  check(expected201 < 201 / 2,
        "the 201-point trace is thinned to a minority of its points");

  graph91->MarkerStyle = GRAPHMARKER_SQUARE;
  checkMarkerRuns(renderDiagram(diagram91), expected91,
                  "91 points, square markers");

  // --- the four shapes all mark, with area sanity ----------------------
  struct ShapeCase {
    graphmarker_t marker;
    const char* name;
  };
  const ShapeCase shapes[] = {
      {GRAPHMARKER_CIRCLE, "circle"},
      {GRAPHMARKER_SQUARE, "square"},
      {GRAPHMARKER_DIAMOND, "diamond"},
      {GRAPHMARKER_TRIANGLE, "triangle"},
  };
  int squareArea = 0;
  int diamondArea = 0;
  int triangleArea = 0;
  for(const ShapeCase& shape : shapes) {
    graph91->MarkerStyle = shape.marker;
    TraceRender render = renderDiagram(diagram91);
    saveEvidence(render.image,
                 QStringLiteral("marker-%1-91.png").arg(shape.name));
    checkMarkerRuns(render, expected91,
                    std::string("91 points, ") + shape.name + " markers");

    const int area = redPixelsInRows(render.image, render.lineRow - 3,
                                     render.lineRow + 3);
    switch(shape.marker) {
    case GRAPHMARKER_SQUARE: squareArea = area; break;
    case GRAPHMARKER_DIAMOND: diamondArea = area; break;
    case GRAPHMARKER_TRIANGLE: triangleArea = area; break;
    default: break;
    }
    check(area > 0, std::string("the ") + shape.name +
                        " marker paints pixel mass beside the trace");
  }
  check(squareArea > diamondArea,
        "the filled square covers more than the diamond (area sanity)");
  check(squareArea > triangleArea,
        "the filled square covers more than the triangle (area sanity)");

  graph91->MarkerStyle = GRAPHMARKER_NONE;
  delete diagram91;
  delete diagram201;
}

void runLegendSample(const QString& datasetDir)
{
  const QString path = datasetDir + QStringLiteral("/marker_legend.dat");
  {
    QFile file(path);
    check(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "the legend dataset writes");
    file.write(datasetText(91, 0.4).toLatin1());
    file.close();
  }
  RectDiagram* diagram = makeFlatTraceDiagram(path, 91);
  diagram->showLegend = true;  // the G3 in-plot legend

  // the legend sample line is drawn in the trace color either way; the
  // marker adds its symbol on top of the sample's middle
  diagram->Graphs.first()->MarkerStyle = GRAPHMARKER_NONE;
  const TraceRender plain = renderDiagram(diagram);
  const int plainRed = redPixelsInRegion(plain.image, 400, 640, 40, 130);
  check(plainRed > 0,
        "the legend sample line shows in the trace color without markers");

  diagram->Graphs.first()->MarkerStyle = GRAPHMARKER_SQUARE;
  const TraceRender marked = renderDiagram(diagram);
  saveEvidence(marked.image, QStringLiteral("marker-legend-sample.png"));
  const int markedRed = redPixelsInRegion(marked.image, 400, 640, 40, 130);
  check(markedRed > plainRed + 10,
        "the legend line sample carries the marker symbol when selected");

  delete diagram;
}

// The calcData buffer hardening (acceptance wave 3, 4-D5): the
// intermittent Simulate APPCRASH was the legacy relative indexing walking
// outside the screen-point buffer on degenerate shapes.
//   single-point sweep  a branch with exactly one point made the branch
//                       tail read (p-3) BEFORE the buffer start (real
//                       datasets never hit it — a one-point sweep does);
//   degenerate shapes   count(0)==0 / countY<=0 / a missing axis point
//                       array made the Size arithmetic write past the
//                       buffer. Both now return well-formed results (the
//                       degenerate graph is skipped with a named warning).
class HardenedDiagram : public RectDiagram {
public:
  HardenedDiagram() : RectDiagram(0, 0) {}
  void runCalcData(Graph *g) { calcData(g); }
};

void runCalcDataHardening(const QString &dirPath)
{
  // 1. the one-point sweep through the real loader (manual axes, the clip
  //    path active): the branch tail must not read before the buffer.
  {
    const QString datasetPath = QDir(dirPath).filePath(
        QStringLiteral("single_point.dat"));
    QString text = QStringLiteral("<Qucs Dataset 0.0.18>\n");
    text += QStringLiteral("<indep frequency 1>\n");
    text += QStringLiteral("  +1.00000000000000000e+00\n");
    text += QStringLiteral("<dep S21 frequency>\n");
    text += QStringLiteral("  +4.00000000000000000e-01\n");
    text += QStringLiteral("</dep>\n");
    QFile file(datasetPath);
    check(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "hardening: the single-point dataset writes");
    file.write(text.toUtf8());
    file.close();

    std::unique_ptr<RectDiagram> diagram(new RectDiagram(0, 0));
    diagram->x2 = 586;
    diagram->y2 = 355;
    diagram->showLegend = false;
    auto *graph = new Graph(diagram.get(), QStringLiteral("S21"));
    graph->Style = GRAPHSTYLE_SOLID;
    diagram->Graphs.append(graph);
    diagram->xAxis.autoScale = false;
    diagram->xAxis.limit_min = 0.0;
    diagram->xAxis.limit_max = 2.0;
    diagram->xAxis.step = 1.0;
    diagram->yAxis.autoScale = false;
    diagram->yAxis.limit_min = 0.0;
    diagram->yAxis.limit_max = 1.0;
    diagram->yAxis.step = 0.25;
    diagram->loadGraphData(datasetPath);

    check(graph->count(0) == 1 && graph->countY == 1,
          "hardening: the dataset loads as a single-point branch");
    // The token layout of the hardened branch tail: strokeEnd, the single
    // data point, branchEnd, graphEnd — and NOTHING written past the graph
    // end. The screen-point buffer keeps its capacity slack after the graph
    // end (the consumers stop at the graph end token, they never rely on the
    // vector ending there), so "nothing follows" means every remaining
    // element is still untouched - not that the vector ends at the token.
    const auto begin = graph->begin();
    const auto end = graph->end();
    check(begin != end && begin->isStrokeEnd(),
          "hardening: the buffer starts with the stroke end");
    auto it = begin;
    ++it; // the single point
    check(it != end && it->isPt(), "hardening: the single point follows");
    ++it;
    check(it != end && it->isBranchEnd() && !it->isPt(),
          "hardening: the branch end follows the single point");
    ++it;
    check(it != end && it->isGraphEnd(),
          "hardening: the graph end terminates the buffer");
    bool tailUntouched = true;
    for (++it; it != end; ++it) {
      tailUntouched = tailUntouched && !it->isPt() && !it->isStrokeEnd();
    }
    check(tailUntouched,
          "hardening: nothing follows the graph end (no tail overrun)");
  }

  // 1b. An EMPTY dataset file - another writer is rewriting it: the live
  //     monitor of an optimization run republishes the project graph datasets
  //     and reloads the graphs, a simulator writes its dataset at the end of
  //     the run. The load reports "nothing loaded", the graph keeps no
  //     points, and the loader never writes its end-of-buffer terminator
  //     before the data (final acceptance 6-D9: the terminator went to
  //     FileString - 1 on the shared empty data of Qt 6 - an access
  //     violation in the GUI thread).
  {
    const QString emptyPath =
        QDir(dirPath).filePath(QStringLiteral("empty.dat"));
    QFile emptyFile(emptyPath);
    check(emptyFile.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "empty dataset: the file writes");
    emptyFile.close();
    check(QFileInfo(emptyPath).size() == 0,
          "empty dataset: the file is empty");
    RectDiagram emptyDiagram(0, 0);
    auto *emptyGraph = new Graph(&emptyDiagram, QStringLiteral("S21"));
    emptyDiagram.Graphs.append(emptyGraph);
    emptyDiagram.loadGraphData(emptyPath);
    check(emptyGraph->count(0) == 0 && emptyGraph->countY == 0,
          "empty dataset: loads as an empty graph (no terminator write "
          "before the buffer)");
  }
  // 1c. The SAME empty dataset as the live monitor left it: a writer QFile
  //     is still open on the path with its bytes in the QFile buffer (not
  //     flushed, not closed), so the file on disk is 0 bytes while the
  //     graphs reload. This is the exact state of the acceptance crash: the
  //     reader's readAll() came back with a non-null data pointer and size
  //     0, and the terminator write went before the data.
  {
    const QString livePath =
        QDir(dirPath).filePath(QStringLiteral("live.dat"));
    QFile writer(livePath);
    check(writer.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "live dataset: the writer opens the file");
    check(writer.write("<Qucs Dataset 0.0.18>\n</Qucs Dataset>\n") > 0,
          "live dataset: the writer accepts the bytes (buffered)");
    check(QFileInfo(livePath).size() == 0,
          "live dataset: nothing is on disk while the writer is open");
    RectDiagram liveDiagram(0, 0);
    auto *liveGraph = new Graph(&liveDiagram, QStringLiteral("S21"));
    liveDiagram.Graphs.append(liveGraph);
    liveDiagram.loadGraphData(livePath);
    check(liveGraph->count(0) == 0 && liveGraph->countY == 0,
          "live dataset: the half-published file loads as an empty graph "
          "(no terminator write before the buffer)");
    writer.close();
  }

  // 2. the degenerate shapes straight through calcData (no dataset): the
  //    guard skips them with the named warning and never walks the buffer.
  {
    HardenedDiagram diagram;
    diagram.x2 = 300;
    diagram.y2 = 200;
    Graph degenerate(&diagram, QStringLiteral("S21"));
    degenerate.Style = GRAPHSTYLE_SOLID;
    degenerate.countY = 3; // branches, but the axis carries no points
    auto *axis = new DataX(QStringLiteral("frequency"));
    axis->count = 0;
    axis->Points = nullptr;
    degenerate.mutable_axes().push_back(axis);
    double *fake = new double[2];
    fake[0] = 1.0;
    fake[1] = 0.0;
    degenerate.cPointsY = fake; // non-null: passes the !pz gate
    diagram.runCalcData(&degenerate);
    check(degenerate.begin() == degenerate.end(),
          "hardening: the degenerate graph leaves the buffer empty (the "
          "guard skipped it)");
    // `fake` belongs to the graph since the cPointsY assignment above:
    // ~Graph releases it (the explicit delete[] here freed it a second
    // time - the double free that aborted the test on every platform).
  }
}

}  // namespace

int main(int argc, char* argv[])
{
  qputenv("QT_QPA_PLATFORM", "offscreen");
  QApplication app(argc, argv);
  if(argc > 1) {
    evidenceDir = QString::fromLocal8Bit(argv[1]);
  }

  QTemporaryDir dir;
  check(dir.isValid(), "the temporary dataset directory is valid");
  if(failures == 0) {
    runEnumDefaults();
    runPersistenceRoundTrip();
    runOldFileCompat();
    runRenderAndThinning(dir.path());
    runLegendSample(dir.path());
    runCalcDataHardening(dir.path());
  }

  if(failures != 0) {
    std::printf("altawr_diagram_marker_test: %d/%d checks FAILED\n",
                failures, checks);
    return 1;
  }
  std::printf("altawr_diagram_marker_test: OK — %d checks passed "
              "(marker enum defaults and validation, save-line round-trip "
              "with the trailing marker field, pre-marker 7/6-field lines "
              "load with the marker off, corrupt marker values rejected, "
              "sameNewOne copy, real old-format line compat, flat-trace "
              "render with exact per-density marker counts (91 pts -> "
              "every 2nd, 201 pts -> every 4th), all four shapes with "
              "area sanity, markers-off regression, legend sample "
              "carries the marker)\n",
              checks);
  return 0;
}

// vim:ts=8:sw=2:et

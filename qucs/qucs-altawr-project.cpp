/***************************************************************************
                           qucs-altawr-project.cpp
                              ---------------------
    begin                : Wed Dec 17 2026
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

// See qucs-altawr-project.hpp for the design. Implementation notes:
// - The display-document parsing mirrors qucs Diagram::load /
//   Graph::load (qucs/diagrams/diagram.cpp) on the token subset the
//   named-graph model carries: the diagram type token, the axis fields at
//   their fixed save positions (Diagram::save writes them for every
//   diagram type) and the <"Var" ...> graph records. Unmodeled attributes
//   (position, pens, markers, rotation, notation) are ignored, and the
//   version-dependent tail tokens (notation/units) are skipped the same
//   way Diagram::load skips them — by not reading past the axis fields.
// - Graph names use the fork convention "<display-base>#<1-based index>",
//   so restoring regroups by the '#' prefix and re-exporting synthesizes
//   the same names.
// - Trace bindings carry the qucs "<dataset>:<expression>" Var syntax on
//   the restored pages; the parse direction strips the prefix back into
//   the (expression, dataset) pair. A Var without the colon binds to the
//   display page's default dataset (its base name, exactly the
//   Schematic::setName rule a_DataSet = base + ".dat").

#include "qucs-altawr-project.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QStringList>
#include <QtGlobal>
#include <algorithm>

// The <Qucs Schematic ...> header of the generated display documents. Any
// version the reading app accepts as "same or older" works; the literal is
// the fork's package version at the time this slice was written.
#ifndef ALTAWR_DPL_VERSION
#define ALTAWR_DPL_VERSION "26.1.1"
#endif

namespace {

const char* graphTypeNames[] = {
    "rectangular", "smith", "admittance_smith", "polar", "ps", "sp",
    "tabular",     "rect3d", "locus",           "timing", "truth"};

const int graphTypeCount =
    static_cast<int>(sizeof(graphTypeNames) / sizeof(graphTypeNames[0]));

// The qucs diagram save names ("Rect", "ySmith", ...) mapped to the
// canonical graph_type vocabulary. Rect3D is matched before Rect (the
// section token of a Rect3D line is "<Rect3D").
QString qucsNameToGraphType(const QString& qucsName) {
  if (qucsName == QLatin1String("Rect")) return QLatin1String("rectangular");
  if (qucsName == QLatin1String("Smith")) return QLatin1String("smith");
  if (qucsName == QLatin1String("ySmith"))
    return QLatin1String("admittance_smith");
  if (qucsName == QLatin1String("Polar")) return QLatin1String("polar");
  if (qucsName == QLatin1String("PS")) return QLatin1String("ps");
  if (qucsName == QLatin1String("SP")) return QLatin1String("sp");
  if (qucsName == QLatin1String("Tab")) return QLatin1String("tabular");
  if (qucsName == QLatin1String("Rect3D")) return QLatin1String("rect3d");
  if (qucsName == QLatin1String("Curve")) return QLatin1String("locus");
  if (qucsName == QLatin1String("Time")) return QLatin1String("timing");
  if (qucsName == QLatin1String("Truth")) return QLatin1String("truth");
  return QString();
}

QString graphTypeToQucsName(const QString& graphType) {
  if (graphType == QLatin1String("rectangular")) return QLatin1String("Rect");
  if (graphType == QLatin1String("smith")) return QLatin1String("Smith");
  if (graphType == QLatin1String("admittance_smith"))
    return QLatin1String("ySmith");
  if (graphType == QLatin1String("polar")) return QLatin1String("Polar");
  if (graphType == QLatin1String("ps")) return QLatin1String("PS");
  if (graphType == QLatin1String("sp")) return QLatin1String("SP");
  if (graphType == QLatin1String("tabular")) return QLatin1String("Tab");
  if (graphType == QLatin1String("rect3d")) return QLatin1String("Rect3D");
  if (graphType == QLatin1String("locus")) return QLatin1String("Curve");
  if (graphType == QLatin1String("timing")) return QLatin1String("Time");
  if (graphType == QLatin1String("truth")) return QLatin1String("Truth");
  return QString();
}

// The graph types whose canonical model carries axes, with their allowed
// axis names (the qucs Axis roles: y = left, y2 = right).
bool axisAllowed(const QString& graphType, const QString& axisName) {
  if (graphType == QLatin1String("rectangular"))
    return axisName == QLatin1String("x") || axisName == QLatin1String("y") ||
           axisName == QLatin1String("y2");
  if (graphType == QLatin1String("rect3d"))
    return axisName == QLatin1String("x") || axisName == QLatin1String("y") ||
           axisName == QLatin1String("z");
  return false; // the grid types carry no configurable axes
}

// Splits a qucs graph Var into the (expression, dataset name) pair: the
// qucs dataset-binding syntax is "<dataset>:<expression>" (the
// DiagramDialog writes ChooseData->currentText() + ':' + varName, and
// Graph::loadDatFile resolves exactly that — the part BEFORE the ':' is
// the <dataset>.dat file, the part after it the variable); without the
// suffix the display page's default dataset is the binding.
void splitVar(const QString& var, const QString& defaultDatasetName,
              QString* expression, QString* dataset) {
  const int position = var.indexOf(QLatin1Char(':'));
  if (position > 0) {
    *dataset = var.left(position);
    *expression = var.mid(position + 1);
  } else {
    *expression = var;
    *dataset = defaultDatasetName;
  }
}

QString joinVar(const AltawrGraphTrace& trace) {
  if (trace.dataset.isEmpty()) return trace.expression;
  return trace.dataset + QLatin1Char(':') + trace.expression;
}

// ---- canonical JSON reading (the "project" member) -----------------------

bool requireString(const QJsonObject& object, const QString& key,
                   const QString& context, QString* out, QString* error) {
  const QJsonValue value = object.value(key);
  if (!value.isString()) {
    *error = QObject::tr("%1: field '%2' must be a string")
                 .arg(context, key);
    return false;
  }
  *out = value.toString();
  return true;
}

bool requireBool(const QJsonObject& object, const QString& key,
                 const QString& context, bool* out, QString* error) {
  const QJsonValue value = object.value(key);
  if (!value.isBool()) {
    *error = QObject::tr("%1: field '%2' must be a boolean")
                 .arg(context, key);
    return false;
  }
  *out = value.toBool();
  return true;
}

bool requireDouble(const QJsonObject& object, const QString& key,
                   const QString& context, double* out, QString* error) {
  const QJsonValue value = object.value(key);
  if (!value.isDouble()) {
    *error = QObject::tr("%1: field '%2' must be a number")
                 .arg(context, key);
    return false;
  }
  *out = value.toDouble();
  return true;
}

bool parseProjectItems(const QJsonArray& array, const QString& fieldPath,
                       QList<AltawrProjectItem>* items, QString* error) {
  for (int index = 0; index < array.size(); ++index) {
    const QString context =
        QStringLiteral("%1[%2]").arg(fieldPath).arg(index);
    if (!array.at(index).isObject()) {
      *error = QObject::tr("%1 must be an object").arg(context);
      return false;
    }
    const QJsonObject object = array.at(index).toObject();
    AltawrProjectItem item;
    if (!requireString(object, QStringLiteral("name"), context, &item.name,
                       error) ||
        !requireString(object, QStringLiteral("file"), context, &item.file,
                       error)) {
      return false;
    }
    items->append(item);
  }
  return true;
}

bool parseGraphAxes(const QJsonArray& array, const QString& graphType,
                    const QString& fieldPath, QList<AltawrGraphAxis>* axes,
                    QString* error) {
  for (int index = 0; index < array.size(); ++index) {
    const QString context =
        QStringLiteral("%1[%2]").arg(fieldPath).arg(index);
    if (!array.at(index).isObject()) {
      *error = QObject::tr("%1 must be an object").arg(context);
      return false;
    }
    const QJsonObject object = array.at(index).toObject();
    AltawrGraphAxis axis;
    if (!requireString(object, QStringLiteral("name"), context, &axis.name,
                       error) ||
        !requireBool(object, QStringLiteral("log"), context, &axis.log,
                     error) ||
        !requireBool(object, QStringLiteral("auto"), context,
                     &axis.autoScale, error) ||
        !requireDouble(object, QStringLiteral("minimum"), context,
                       &axis.minimum, error) ||
        !requireDouble(object, QStringLiteral("maximum"), context,
                       &axis.maximum, error) ||
        !requireDouble(object, QStringLiteral("step"), context, &axis.step,
                       error) ||
        !requireString(object, QStringLiteral("label"), context,
                       &axis.label, error)) {
      return false;
    }
    if (!axisAllowed(graphType, axis.name)) {
      *error = QObject::tr("%1: axis '%2' is not allowed for graph type "
                           "'%3'")
                   .arg(context, axis.name, graphType);
      return false;
    }
    axes->append(axis);
  }
  return true;
}

bool parseGraphTraces(const QJsonArray& array, const QString& fieldPath,
                      QList<AltawrGraphTrace>* traces, QString* error) {
  for (int index = 0; index < array.size(); ++index) {
    const QString context =
        QStringLiteral("%1[%2]").arg(fieldPath).arg(index);
    if (!array.at(index).isObject()) {
      *error = QObject::tr("%1 must be an object").arg(context);
      return false;
    }
    const QJsonObject object = array.at(index).toObject();
    AltawrGraphTrace trace;
    if (!requireString(object, QStringLiteral("expression"), context,
                       &trace.expression, error) ||
        !requireString(object, QStringLiteral("dataset"), context,
                       &trace.dataset, error)) {
      return false;
    }
    // The optional display members (acceptance wave 2): the AWR axis side
    // and the curve color. Unknown spellings of axis_side fall back to the
    // left axis; a non-#rrggbb color string falls back to the builder
    // default — the model never rejects a document over them.
    const QJsonValue axisSide = object.value(QStringLiteral("axis_side"));
    if (axisSide.isString()) trace.axisSide = axisSide.toString();
    const QJsonValue color = object.value(QStringLiteral("color"));
    if (color.isString()) trace.color = color.toString();
    traces->append(trace);
  }
  return true;
}

bool parseNamedGraphs(const QJsonArray& array, const QString& fieldPath,
                      QList<AltawrNamedGraph>* graphs, QString* error) {
  for (int index = 0; index < array.size(); ++index) {
    const QString context =
        QStringLiteral("%1[%2]").arg(fieldPath).arg(index);
    if (!array.at(index).isObject()) {
      *error = QObject::tr("%1 must be an object").arg(context);
      return false;
    }
    const QJsonObject object = array.at(index).toObject();
    AltawrNamedGraph graph;
    if (!requireString(object, QStringLiteral("name"), context, &graph.name,
                       error) ||
        !requireString(object, QStringLiteral("graph_type"), context,
                       &graph.graphType, error) ||
        !requireString(object, QStringLiteral("dataset"), context,
                       &graph.dataset, error)) {
      return false;
    }
    bool known = false;
    for (int type = 0; type < graphTypeCount; ++type) {
      if (graph.graphType == QLatin1String(graphTypeNames[type])) {
        known = true;
        break;
      }
    }
    if (!known) {
      *error = QObject::tr("%1: unknown graph type '%2'")
                   .arg(context, graph.graphType);
      return false;
    }
    const QJsonValue axes = object.value(QStringLiteral("axes"));
    if (!axes.isUndefined()) {
      if (!axes.isArray()) {
        *error = QObject::tr("%1: field 'axes' must be an array")
                     .arg(context);
        return false;
      }
      if (!parseGraphAxes(axes.toArray(), graph.graphType,
                          context + QStringLiteral(".axes"), &graph.axes,
                          error)) {
        return false;
      }
    }
    const QJsonValue traces = object.value(QStringLiteral("traces"));
    if (!traces.isArray()) {
      *error = QObject::tr("%1: field 'traces' must be an array")
                   .arg(context);
      return false;
    }
    if (!parseGraphTraces(traces.toArray(),
                          context + QStringLiteral(".traces"),
                          &graph.traces, error)) {
      return false;
    }
    graphs->append(graph);
  }
  return true;
}

// ---- qucs display document parsing ---------------------------------------

// Trims the diagram record line and reports the first token (the "<Type").
QString diagramTypeToken(const QString& line) {
  const int end = line.indexOf(QLatin1Char(' '));
  if (end <= 0) return line;
  return line.left(end);
}

// The axis field triplet "auto min step max" of one canonical axis of the
// graph, in the qucs save spelling; axis name resolution follows the graph
// type's canonical axis names ("y2" is the qucs right axis for rectangular
// graphs, "z" the 3rd axis of Rect3D).
QString axisFieldOf(const AltawrNamedGraph& graph, const QString& name) {
  for (const AltawrGraphAxis& axis : graph.axes) {
    if (axis.name == name) {
      return QStringLiteral("%1 %2 %3 %4")
          .arg(axis.autoScale ? 1 : 0)
          .arg(axis.minimum, 0, 'g', 17)
          .arg(axis.step, 0, 'g', 17)
          .arg(axis.maximum, 0, 'g', 17);
    }
  }
  return QStringLiteral("1 0 0 0"); // qucs auto-scale placeholders
}

bool axisIsLog(const AltawrNamedGraph& graph, const QString& name) {
  for (const AltawrGraphAxis& axis : graph.axes) {
    if (axis.name == name && axis.log) return true;
  }
  return false;
}

QString axisLabelOf(const AltawrNamedGraph& graph, const QString& name) {
  for (const AltawrGraphAxis& axis : graph.axes) {
    if (axis.name == name) return axis.label;
  }
  return QString();
}

// The qucs axis role names of the canonical graph: (x, y, y2/z).
void axisRoles(const AltawrNamedGraph& graph, QString* third) {
  *third = graph.graphType == QLatin1String("rect3d")
               ? QStringLiteral("z")
               : QStringLiteral("y2");
}

} // namespace

// ---- public API ----------------------------------------------------------

bool altawrParseCanonicalProject(const QString& jsonText,
                                 AltawrCanonicalProject* project,
                                 bool* present, QString* error) {
  *present = false;
  *project = AltawrCanonicalProject();

  QJsonParseError parseError;
  const QJsonDocument document =
      QJsonDocument::fromJson(jsonText.toUtf8(), &parseError);
  if (parseError.error != QJsonParseError::NoError) {
    *error = QObject::tr("malformed canonical JSON at offset %1: %2")
                 .arg(parseError.offset)
                 .arg(parseError.errorString());
    return false;
  }
  if (!document.isObject()) {
    *error = QObject::tr("canonical JSON must be an object");
    return false;
  }
  const QJsonValue root = document.object().value(QStringLiteral("project"));
  if (root.isUndefined() || root.isNull()) {
    return true; // absent member: no project section, no error
  }
  if (!root.isObject()) {
    *error = QObject::tr("canonical JSON: field 'project' must be an object");
    return false;
  }
  const QJsonObject object = root.toObject();

  AltawrCanonicalProject parsed;
  if (!requireString(object, QStringLiteral("name"),
                     QStringLiteral("project"), &parsed.name, error)) {
    return false;
  }
  const QJsonValue schematics = object.value(QStringLiteral("schematics"));
  if (!schematics.isArray()) {
    *error = QObject::tr("project: field 'schematics' must be an array");
    return false;
  }
  if (!parseProjectItems(schematics.toArray(),
                         QStringLiteral("project.schematics"),
                         &parsed.schematics, error)) {
    return false;
  }
  const QJsonValue datasets = object.value(QStringLiteral("datasets"));
  if (!datasets.isArray()) {
    *error = QObject::tr("project: field 'datasets' must be an array");
    return false;
  }
  if (!parseProjectItems(datasets.toArray(),
                         QStringLiteral("project.datasets"),
                         &parsed.datasets, error)) {
    return false;
  }
  const QJsonValue graphs = object.value(QStringLiteral("graphs"));
  if (!graphs.isArray()) {
    *error = QObject::tr("project: field 'graphs' must be an array");
    return false;
  }
  if (!parseNamedGraphs(graphs.toArray(), QStringLiteral("project.graphs"),
                        &parsed.graphs, error)) {
    return false;
  }

  *project = parsed;
  *present = true;
  return true;
}

bool altawrGraphsFromDisplayText(const QString& displayText,
                                 const QString& displayBase,
                                 const QString& defaultDatasetName,
                                 QList<AltawrNamedGraph>* graphs,
                                 QString* error) {
  *graphs = QList<AltawrNamedGraph>();

  const QStringList lines = displayText.split(QLatin1Char('\n'));
  bool inDiagrams = false;
  bool inDiagram = false;
  int index = 0;
  int graphIndex = 0;
  QString diagramName;
  AltawrNamedGraph current; // built up; pushed when the record closes
  QList<AltawrGraphAxis> axes;

  for (const QString& rawLine : lines) {
    ++index;
    const QString line = rawLine.trimmed();
    if (line.isEmpty()) continue;

    if (!inDiagrams) {
      if (line == QLatin1String("<Diagrams>")) inDiagrams = true;
      continue;
    }
    if (!inDiagram) {
      if (line == QLatin1String("</Diagrams>")) return true;
      if (!line.startsWith(QLatin1Char('<'))) {
        *error = QObject::tr("%1:%2: expected a diagram record, got \"%3\"")
                     .arg(displayBase).arg(index).arg(line);
        return false;
      }
      diagramName = diagramTypeToken(line).mid(1);
      const QString graphType = qucsNameToGraphType(diagramName);
      if (graphType.isEmpty()) {
        *error = QObject::tr("%1:%2: unknown diagram type \"%3\"")
                     .arg(displayBase).arg(index).arg(diagramName);
        return false;
      }
      current = AltawrNamedGraph();
      current.graphType = graphType;
      axes.clear();
      // The axis fields sit at fixed save positions (the shared
      // Diagram::save format; see qucs/diagrams/diagram.cpp):
      //   token 8  = three characters xlog | ylog bit | zlog bit
      //   token 9  = x auto, tokens 10/11/12 = x min/step/max
      //   token 13 = y auto, tokens 14/15/16 = y min/step/max
      //   token 17 = z auto, tokens 18/19/20 = z min/step/max
      // with the quoted axis labels at the line's end (the sections
      // between quote pairs, exactly how Diagram::load reads them).
      if (graphType == QLatin1String("rectangular") ||
          graphType == QLatin1String("rect3d")) {
        const QStringList tokens =
            line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (tokens.size() < 21) {
          *error = QObject::tr("%1:%2: diagram record too short")
                       .arg(displayBase).arg(index);
          return false;
        }
        const QString logField = tokens.at(8);
        const QStringList quoted = line.split(QLatin1Char('"'));
        // The log field spellings this reader accepts: the fork builder's
        // historical three characters (x | y | z) and the qucs-canonical
        // two characters (x | yz packed: bit 1 = y log, bit 2 = z log) the
        // shared Diagram::save writes (the wave-2 builder emits the
        // canonical packing).
        const bool yLogBit = logField.size() > 1 &&
            ((logField.at(1).toLatin1() - '0') & 1) == 1;
        const bool zLogBit = (logField.size() > 1 &&
            ((logField.at(1).toLatin1() - '0') & 2) == 2) ||
            (logField.size() > 2 && logField.at(2).toLatin1() == '1');
        const auto appendAxis = [&](const QString& name, bool log,
                                    int autoPosition, int minimumPosition,
                                    int stepPosition, int maximumPosition,
                                    int labelSection) {
          AltawrGraphAxis axis;
          axis.name = name;
          axis.log = log;
          axis.autoScale = tokens.at(autoPosition) == QLatin1String("1");
          axis.minimum = tokens.at(minimumPosition).toDouble();
          axis.step = tokens.at(stepPosition).toDouble();
          axis.maximum = tokens.at(maximumPosition).toDouble();
          axis.label = quoted.size() > labelSection
                           ? quoted.at(labelSection)
                           : QString();
          axes.append(axis);
        };
        appendAxis(QStringLiteral("x"),
                   logField.size() > 0 &&
                       logField.at(0).toLatin1() != '0',
                   9, 10, 11, 12, 1);
        appendAxis(QStringLiteral("y"), yLogBit, 13, 14, 15, 16, 3);
        appendAxis(graphType == QLatin1String("rectangular")
                       ? QStringLiteral("y2")
                       : QStringLiteral("z"),
                   zLogBit, 17, 18, 19, 20, 5);
      }
      inDiagram = true;
      continue;
    }
    // inside a diagram record
    if (line == QLatin1String("</") + diagramName + QLatin1String(">")) {
      ++graphIndex;
      current.name =
          displayBase + QLatin1Char('#') + QString::number(graphIndex);
      current.dataset = defaultDatasetName;
      current.axes = axes;
      graphs->append(current);
      inDiagram = false;
      continue;
    }
    if (line.startsWith(QLatin1String("<Mkr"))) continue; // marker record
    // a graph record: \t<"Var" color thick precision numMode style
    //                 yAxisNo markerStyle>
    if (!line.startsWith(QLatin1String("<\""))) {
      *error = QObject::tr("%1:%2: expected a graph record, got \"%3\"")
                   .arg(displayBase)
                   .arg(index)
                   .arg(line);
      return false;
    }
    const int varEnd = line.indexOf(QLatin1Char('"'), 2);
    if (varEnd <= 2) {
      *error = QObject::tr("%1:%2: malformed graph record")
                   .arg(displayBase)
                   .arg(index);
      return false;
    }
    AltawrGraphTrace trace;
    splitVar(line.mid(2, varEnd - 2), defaultDatasetName, &trace.expression,
             &trace.dataset);
    if (trace.expression.trimmed().isEmpty()) {
      *error =
          QObject::tr("%1:%2: graph record has an empty expression")
              .arg(displayBase)
              .arg(index);
      return false;
    }
    // The record tail after the closing quote (the Graph::load field
    // order): Color Thick Precision numMode Style yAxisNo MarkerStyle.
    // The color rides into the model (the AWR curve colors round-trip) and
    // yAxisNo = 1 reads back as the canonical right axis side.
    const QStringList tail =
        line.mid(varEnd + 1).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (tail.size() > 0) {
      const QString color = tail.at(0);
      if (color.startsWith(QLatin1Char('#')))
        trace.color = color;
    }
    if (tail.size() > 5 && tail.at(5) == QLatin1String("1"))
      trace.axisSide = QStringLiteral("right");
    current.traces.append(trace);
  }
  if (inDiagrams) {
    *error =
        QObject::tr("%1: the <Diagrams> section is not closed")
            .arg(displayBase);
    return false;
  }
  return true;
}

QStringList altawrBuildDisplayTexts(const AltawrCanonicalProject& project,
                                    QStringList* pageNames) {
  // Regroup the named graphs by their '#' name prefix: one display page
  // per prefix (a name without '#' gets a page named after the graph).
  QMap<QString, QList<AltawrNamedGraph>> pages;
  for (const AltawrNamedGraph& graph : project.graphs) {
    const int separator = graph.name.indexOf(QLatin1Char('#'));
    const QString page =
        separator > 0 ? graph.name.left(separator) : graph.name;
    pages[page].append(graph);
  }

  // The deterministic layout of the page's diagrams (acceptance wave 2,
  // stage 4 FAIL: every diagram used to land at (0,0) with 600x400, so two
  // AWR graphs on one page overlapped and the top axis labels clipped at
  // the page edge). The cell reserves the diagram's own label zones (the
  // Rect type draws its labels up to ~33 px above the frame): a single
  // column, the top margin 40 px, the vertical stride 440 px — no overlap
  // at any diagram count, and the <View> window covers the whole stack so
  // the first open shows every diagram of the AWR window (the AWR window
  // geometry itself is not carried by the canonical model — the reflow is
  // the deterministic substitute).
  constexpr int DiagramWidth = 600;
  constexpr int DiagramHeight = 400;
  constexpr int LayoutTopMargin = 40;
  constexpr int LayoutStrideY = 440;
  constexpr int PageWidth = 800;

  QStringList texts;
  for (auto page = pages.constBegin(); page != pages.constEnd(); ++page) {
    if (pageNames) pageNames->append(page.key());
    QString text;
    text += QStringLiteral("<Qucs Schematic " ALTAWR_DPL_VERSION ">\n");
    text += QStringLiteral("<Properties>\n");
    const int contentHeight = LayoutTopMargin +
        page.value().size() * LayoutStrideY;
    text += QStringLiteral("  <View=0,0,%1,%2,1,0,0>\n")
                .arg(PageWidth)
                .arg(qMax(600, contentHeight));
    text += QStringLiteral("  <Grid=10,10,0>\n");
    text += QStringLiteral("  <DataSet=%1.dat>\n").arg(page.key());
    text += QStringLiteral("  <DataDisplay=%1.sch>\n").arg(page.key());
    text += QStringLiteral("  <OpenDisplay=1>\n");
    text += QStringLiteral("  <showFrame=0>\n");
    text += QStringLiteral("</Properties>\n");
    text += QStringLiteral("<Symbol>\n</Symbol>\n");
    text += QStringLiteral("<Components>\n</Components>\n");
    text += QStringLiteral("<Wires>\n</Wires>\n");
    text += QStringLiteral("<Diagrams>\n");
    int diagramIndex = 0;
    for (const AltawrNamedGraph& graph : page.value()) {
      const int cy = LayoutTopMargin + diagramIndex * LayoutStrideY;
      ++diagramIndex;
      // The shared Diagram::save line: type, geometry, the flags/grid
      // fields, the packed axis-log characters (qucs packs y/z into ONE
      // character: bit 1 = y log, bit 2 = z log), the per-axis fields, the
      // rotation/notation/units tail and the quoted labels. Auto-scaled
      // axes carry qucs's 1 0 0 0 placeholders; a manual axis writes
      // limits and step.
      QString third;
      axisRoles(graph, &third);
      const QChar xLog = axisIsLog(graph, QStringLiteral("x")) ? QLatin1Char('1')
                                                              : QLatin1Char('0');
      const int yzLog = (axisIsLog(graph, QStringLiteral("y")) ? 1 : 0) +
                        (axisIsLog(graph, third) ? 2 : 0);
      QString line = QStringLiteral("<%1 0 %2 %3 %4 3 #c0c0c0 1 ")
                         .arg(graphTypeToQucsName(graph.graphType))
                         .arg(cy)
                         .arg(DiagramWidth)
                         .arg(DiagramHeight);
      line += xLog + QString::number(yzLog) + QLatin1Char(' ');
      line += axisFieldOf(graph, QStringLiteral("x")) + QLatin1Char(' ');
      line += axisFieldOf(graph, QStringLiteral("y")) + QLatin1Char(' ');
      line += axisFieldOf(graph, third) + QLatin1Char(' ');
      line += QStringLiteral("0 0 0 1 0 0 \"");
      line += axisLabelOf(graph, QStringLiteral("x"));
      line += QStringLiteral("\" \"");
      line += axisLabelOf(graph, QStringLiteral("y"));
      line += QStringLiteral("\" \"");
      line += axisLabelOf(graph, third);
      line += QStringLiteral("\">\n");
      text += line;
      for (const AltawrGraphTrace& trace : graph.traces) {
        // The trace color: the canonical #rrggbb when present (the AWR
        // curve colors), the historical builder default otherwise.
        QString color = QStringLiteral("#cc0000");
        if (trace.color.startsWith(QLatin1Char('#')))
          color = trace.color;
        // The axis side (acceptance wave 2): a canonical "right" trace of
        // a rectangular graph rides the qucs right axis (yAxisNo = 1, the
        // zAxis the Rect diagram draws on the right); every other shape
        // keeps the left axis.
        const int yAxisNo =
            trace.axisSide.compare(QLatin1String("right"),
                                   Qt::CaseInsensitive) == 0 &&
                    graph.graphType == QLatin1String("rectangular")
                ? 1
                : 0;
        text += QStringLiteral("\t<\"%1\" %2 1 3 0 0 %3 0>\n")
                    .arg(joinVar(trace), color)
                    .arg(yAxisNo);
      }
      text += QStringLiteral("  </%1>\n")
                  .arg(graphTypeToQucsName(graph.graphType));
    }
    text += QStringLiteral("</Diagrams>\n");
    text += QStringLiteral("<Paintings>\n</Paintings>\n");
    texts.append(text);
  }
  return texts;
}

bool altawrCollectProject(const QString& schPath,
                          AltawrCanonicalProject* project, QString* error) {
  *project = AltawrCanonicalProject();

  const QFileInfo schInfo(schPath);
  if (!schInfo.isFile()) {
    *error = QObject::tr("cannot collect the project tree: %1 is not a file")
                 .arg(schPath);
    return false;
  }
  const QDir dir = schInfo.dir();
  // The qucs project directory convention (<name>_prj): the project name
  // is the directory name without the suffix; a bare directory keeps its
  // name (standalone schematics still export a valid tree).
  const QString dirName = dir.dirName();
  project->name = dirName.endsWith(QStringLiteral("_prj"))
                      ? dirName.left(dirName.size() - 4)
                      : dirName;

  const auto addItems = [](const QList<QFileInfo>& files,
                           QList<AltawrProjectItem>* items) {
    QList<QFileInfo> sorted = files;
    std::sort(sorted.begin(), sorted.end(),
              [](const QFileInfo& lhs, const QFileInfo& rhs) {
                return lhs.fileName() < rhs.fileName();
              });
    for (const QFileInfo& info : sorted) {
      AltawrProjectItem item;
      item.name = info.completeBaseName();
      item.file = info.fileName();
      items->append(item);
    }
  };

  addItems(
      dir.entryInfoList(QStringList{QStringLiteral("*.sch")}, QDir::Files),
      &project->schematics);
  addItems(
      dir.entryInfoList(QStringList{QStringLiteral("*.dat")}, QDir::Files),
      &project->datasets);

  const QList<QFileInfo> displays =
      dir.entryInfoList(QStringList{QStringLiteral("*.dpl")}, QDir::Files);
  QList<QFileInfo> sortedDisplays = displays;
  std::sort(sortedDisplays.begin(), sortedDisplays.end(),
            [](const QFileInfo& lhs, const QFileInfo& rhs) {
              return lhs.fileName() < rhs.fileName();
            });
  for (const QFileInfo& display : sortedDisplays) {
    QFile file(display.absoluteFilePath());
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
      *error = QObject::tr("cannot open %1: %2")
                   .arg(display.fileName(), file.errorString());
      return false;
    }
    const QString displayBase = display.completeBaseName();
    QList<AltawrNamedGraph> graphs;
    if (!altawrGraphsFromDisplayText(QString::fromUtf8(file.readAll()),
                                     displayBase, displayBase, &graphs,
                                     error)) {
      return false;
    }
    project->graphs.append(graphs);
  }

  // Synthesize the datasets the graphs reference but the directory does
  // not have yet (the AWR model: a graph can exist before its first
  // simulation; the file will be <name>.dat).
  for (const AltawrNamedGraph& graph : project->graphs) {
    const auto ensureDataset = [&project](const QString& name) {
      if (name.isEmpty()) return;
      for (const AltawrProjectItem& item : project->datasets) {
        if (item.name == name) return;
      }
      AltawrProjectItem item;
      item.name = name;
      item.file = name + QStringLiteral(".dat");
      project->datasets.append(item);
    };
    ensureDataset(graph.dataset);
    for (const AltawrGraphTrace& trace : graph.traces) {
      ensureDataset(trace.dataset);
    }
  }
  return true;
}

QString altawrResolveCanonicalSchematicPage(const QString& directory,
                                            const QStringList& knownPaths) {
  // The known page paths first (the import recorded exactly the page it
  // built), then the sorted directory scan. A candidate counts only when
  // it exists and its text carries the sidecar property line — the same
  // marker loadProperties restores into Schematic::getAltawrCanonical.
  QStringList candidates;
  const auto addCandidate = [&candidates](const QString& path) {
    if (path.isEmpty()) return;
    if (candidates.contains(path)) return;
    candidates.append(path);
  };
  for (const QString& known : knownPaths) addCandidate(known);
  const QFileInfo dirInfo(directory);
  if (dirInfo.isDir()) {
    const QList<QFileInfo> schematics =
        QDir(directory).entryInfoList(QStringList{QStringLiteral("*.sch")},
                                      QDir::Files, QDir::Name);
    for (const QFileInfo& entry : schematics)
      addCandidate(entry.absoluteFilePath());
  }
  for (const QString& candidate : candidates) {
    if (!QFileInfo::exists(candidate)) continue;
    QFile page(candidate);
    if (!page.open(QIODevice::ReadOnly)) continue;
    const bool sidecar = QString::fromUtf8(page.readAll())
                             .contains(QStringLiteral("<AltawrCanonical="));
    page.close();
    if (sidecar) return candidate;
  }
  return QString();
}

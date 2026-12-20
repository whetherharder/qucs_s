/***************************************************************************
                           qucs-altawr-project.hpp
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

// GUI-free QtCore model of the AltAWR canonical JSON "project" member: the
// AWR-parity project tree (named schematics/datasets/graphs) with named
// graphs referencing their datasets by NAME — the graph data itself stays
// in the .dat files, nothing here carries sample data (W-O slice).
//
// Three responsibilities, all headless (altawr_bridge_test exercises them):
//   1. parse the "project" member out of a canonical JSON text
//      (altawrParseCanonicalProject);
//   2. read the named graphs of a qucs Data Display document
//      (altawrGraphsFromDisplayText) and build such a document from a
//      parsed project (altawrBuildDisplayText) — the display page is the
//      fork's carrier of named graph windows, one <Dia> per graph, traces
//      bound to datasets through the qucs "<dataset>:<expression>" Var
//      syntax (the DiagramDialog spelling Graph::loadDatFile resolves);
//   3. collect the tree of the schematic's project directory
//      (altawrCollectProject): sorted .sch/.dat enumeration plus the graphs
//      of every .dpl display page, dataset names referenced by graphs
//      synthesized into the list so a graph can exist before its first
//      simulation (the AWR model; the entry's file is <name>.dat).
//
// The bridge export (qucs-altawr-bridge.cpp) converts the collected model
// into the altawr core ProjectTree type and the core canonical writer emits
// it as the additive optional top-level "project" member; the canonical
// import (QucsApp::slotAltawrImportCanonicalJson) rebuilds the display
// pages and the project tree dock from the parsed model. Graph names use
// the fork convention "<display-base>#<1-based index>" — the name encodes
// the display page the graph lives on, so restoring regroups by the '#'
// prefix and re-exporting synthesizes the same names (round-trip stable).

#ifndef QUCS_ALTAWR_PROJECT_HPP
#define QUCS_ALTAWR_PROJECT_HPP

#include <QList>
#include <QString>

// One configurable axis of a named graph (the canonical "graph_axis").
struct AltawrGraphAxis {
  QString name;   // "x" / "y" / "y2" / "z"
  bool log = false;
  bool autoScale = true;
  double minimum = 0.0;
  double maximum = 0.0;
  double step = 0.0;
  QString label;
};

// One measurement of a named graph (the canonical "graph_trace").
struct AltawrGraphTrace {
  QString expression; // the qucs data expression WITHOUT the ':' suffix
  QString dataset;    // dataset name (an AltawrProjectItem of "datasets")
  // The canonical "axis_side" of the trace ("left" default / "right"): the
  // right side routes the trace onto the qucs Rect diagram's second y axis
  // (yAxisNo = 1; the acceptance wave-2 stage 4: the dB21 curve of the
  // canonical fixture is a right-axis trace and was invisible on the left
  // axis scale). Non-rectangular graphs keep the left axis.
  QString axisSide;
  // The canonical trace color (#rrggbb) when the document carries one; the
  // display-page builder uses it verbatim (the AWR curve colors), empty =
  // the historical builder default.
  QString color;
};

// One named graph (the canonical "named_graph"): an AWR-style plot window.
struct AltawrNamedGraph {
  QString name;     // fork convention "<display-base>#<index>"
  QString graphType; // the canonical graph_type names (see below)
  QString dataset;  // the window's default dataset binding
  QList<AltawrGraphAxis> axes;
  QList<AltawrGraphTrace> traces;
};

// One named file-backed tree object (the canonical "project_item").
struct AltawrProjectItem {
  QString name;
  QString file;
};

// The canonical graph_type vocabulary (one-to-one with the altawr core
// GraphType enum and the fork's diagram classes): rectangular (Rect),
// smith (Smith), admittance_smith (ySmith), polar (Polar), ps (PS),
// sp (SP), tabular (Tab), rect3d (Rect3D), locus (Curve), timing (Time),
// truth (Truth).
//
// The canonical "project" member (absent member = empty model).
struct AltawrCanonicalProject {
  QString name;
  QList<AltawrProjectItem> schematics;
  QList<AltawrProjectItem> datasets;
  QList<AltawrNamedGraph> graphs;
};

// Parses the optional top-level "project" member out of a canonical JSON
// text. *present is false (and *project cleared) when the member is absent.
// Malformed JSON fails with *error naming the byte offset; missing or
// mistyped required fields fail with *error naming the JSON path (the
// altawrParseCanonicalElements style). Unknown extra keys are tolerated.
bool altawrParseCanonicalProject(const QString& jsonText,
                                 AltawrCanonicalProject* project,
                                 bool* present, QString* error);

// Reads the named graphs of a qucs Data Display document text (any qucs
// schematic text with a <Diagrams> section): every diagram becomes one
// AltawrNamedGraph named "<displayBase>#<1-based index>". Unmodeled
// diagram attributes (position, pens, markers, rotation) are ignored — the
// model carries the AWR-parity surface only. Fails with *error naming the
// line for malformed diagram records.
bool altawrGraphsFromDisplayText(const QString& displayText,
                                 const QString& displayBase,
                                 const QString& defaultDatasetName,
                                 QList<AltawrNamedGraph>* graphs,
                                 QString* error);

// Builds one full qucs Data Display document text per distinct '#' name
// prefix of the parsed project's graphs (the inverse of the naming
// convention; a name without '#' lands on a display named after the graph
// itself). *pageNames receives the display base names in the same order
// (sorted). Every trace carries the qucs "<dataset>:<expression>" Var
// spelling.
QStringList altawrBuildDisplayTexts(const AltawrCanonicalProject& project,
                                    QStringList* pageNames);

// Collects the project tree of the directory containing schPath: the
// sorted .sch/.dat enumeration (name = complete base name) plus the named
// graphs of every .dpl display page. Dataset names referenced by the
// collected graphs are synthesized into the datasets list (file
// <name>.dat) when no such file exists, so reference resolution always
// passes. Fails with *error naming the problem file.
bool altawrCollectProject(const QString& schPath,
                          AltawrCanonicalProject* project, QString* error);

// Resolves the sidecar-bearing schematic page of a project directory
// (acceptance wave 2, stage 3: the project-tree schematic row restores the
// imported page on demand, even when its tab is closed): the knownPaths
// candidates first (the import recorded the page it built), then the
// sorted *.sch scan of the directory. Returns the first existing .sch whose
// text carries the <AltawrCanonical= property line, or an empty string when
// none does. Pure QtCore (the bridge tests exercise it headless).
QString altawrResolveCanonicalSchematicPage(const QString& directory,
                                            const QStringList& knownPaths);

#endif // QUCS_ALTAWR_PROJECT_HPP

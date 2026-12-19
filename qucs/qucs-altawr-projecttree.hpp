/***************************************************************************
                          qucs-altawr-projecttree.hpp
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

// The AltAWR project tree dock: the AWR-style named-object view of the
// canonical JSON "project" member (W-O). Sections Schematics / Datasets /
// Graphs list the named tree objects; every graph row shows its type and
// its dataset binding. Double-clicking a graph row asks the main window to
// open the display page the graph lives on (the '#' name prefix, the fork
// naming convention of qucs-altawr-project.hpp). The dock is populated on
// "Export AltAWR canonical JSON..." and on the canonical import.

#ifndef QUCS_ALTAWR_PROJECTTREE_HPP
#define QUCS_ALTAWR_PROJECTTREE_HPP

#include "qucs-altawr-project.hpp"

#include <QDockWidget>

class QTreeWidget;
class QTreeWidgetItem;

class AltawrProjectTreeDock : public QDockWidget {
  Q_OBJECT

public:
  explicit AltawrProjectTreeDock(QWidget* parent = nullptr);

  // Rebuilds the tree from the parsed canonical project member. An empty
  // project clears the rows (the dock keeps the section headers) AND the
  // Global Equations section.
  void setProject(const AltawrCanonicalProject& project);
  // Fills the Global Equations section (import-editability): the canonical
  // variables ("name = value") and equations ("name = expression"), the
  // AWR global variables of the project. Double-clicking the section (or
  // any row) asks for the variables editor.
  void setGlobalEquations(const QList<QPair<QString, QString>>& variables,
                          const QList<QPair<QString, QString>>& equations);

signals:
  // The user activated a graph row; the argument is the display page base
  // name the graph lives on ("lpf_graphs" for "lpf_graphs#2").
  void displayRequested(const QString& displayBase);
  // The user activated the Global Equations section (the variables
  // editor entry point, acceptance 10.10).
  void variablesRequested();
  // The user activated a schematic row (acceptance 2.4/3.6): open the
  // schematic page of that project schematic.
  void schematicRequested(const QString& schematicName);

private:
  QTreeWidget* tree;
  QTreeWidgetItem* globalEquationsItem = nullptr;
};

#endif // QUCS_ALTAWR_PROJECTTREE_HPP

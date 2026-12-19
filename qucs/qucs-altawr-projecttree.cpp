/***************************************************************************
                          qucs-altawr-projecttree.cpp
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

#include "qucs-altawr-projecttree.hpp"

#include <QBrush>
#include <QColor>
#include <QHeaderView>
#include <QTreeWidgetItem>
#include <QTreeWidget>

AltawrProjectTreeDock::AltawrProjectTreeDock(QWidget* parent)
  : QDockWidget(tr("AltAWR Project"), parent)
{
  setObjectName(QStringLiteral("altawrProjectTreeDock"));

  tree = new QTreeWidget(this);
  tree->setObjectName(QStringLiteral("altawrProjectTreeWidget"));
  tree->setColumnCount(3);
  tree->setHeaderLabels(QStringList() << tr("Name") << tr("Type")
                                      << tr("Dataset"));
  tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
  tree->setRootIsDecorated(true);
  tree->setUniformRowHeights(true);

  setWidget(tree);

  // Activating a graph row (double-click, or platform Enter equivalent)
  // asks the main window to open the display page the graph lives on.
  // Activating the Global Equations section (or any of its rows) opens the
  // variables editor.
  connect(tree, &QTreeWidget::itemActivated, this,
          [this](QTreeWidgetItem *item, int) {
            if(!item) return;
            if(item->data(0, Qt::UserRole).toString() ==
               QStringLiteral("globalEquations")) {
              emit variablesRequested();
              return;
            }
            // A schematic row asks for the SCHEMATIC page (the acceptance
            // 2.4/3.6 flow "open the main schematic from the tree"); the
            // page may carry the sidecar under a derived name (the import
            // names the page after the input file), so the resolution of
            // the name to a page is the main window's job.
            if(item->data(0, Qt::UserRole + 1).toString() ==
               QStringLiteral("schematic")) {
              emit schematicRequested(item->text(0));
              return;
            }
            const QString displayBase =
                item->data(0, Qt::UserRole).toString();
            if(!displayBase.isEmpty())
              emit displayRequested(displayBase);
          });
}

void AltawrProjectTreeDock::setGlobalEquations(
    const QList<QPair<QString, QString>>& variables,
    const QList<QPair<QString, QString>>& equations)
{
  delete globalEquationsItem;
  globalEquationsItem = new QTreeWidgetItem();
  globalEquationsItem->setText(0, tr("Global Equations"));
  globalEquationsItem->setText(1, tr("%1 var(s), %2 eqn(s)")
                                   .arg(variables.size())
                                   .arg(equations.size()));
  globalEquationsItem->setData(0, Qt::UserRole,
                               QStringLiteral("globalEquations"));
  globalEquationsItem->setExpanded(true);
  // The AWR order: the global equations sit at the TOP of the tree (the
  // first node the user sees, the variables-editor entry point).
  tree->insertTopLevelItem(0, globalEquationsItem);
  for(const auto& entry : variables) {
    auto *row = new QTreeWidgetItem(globalEquationsItem);
    row->setText(0, entry.first);
    row->setText(1, entry.second);
    row->setData(0, Qt::UserRole, QStringLiteral("globalEquations"));
  }
  for(const auto& entry : equations) {
    auto *row = new QTreeWidgetItem(globalEquationsItem);
    row->setText(0, entry.first);
    row->setText(1, entry.second);
    row->setData(0, Qt::UserRole, QStringLiteral("globalEquations"));
  }
}

void AltawrProjectTreeDock::setProject(const AltawrCanonicalProject& project)
{
  tree->clear();
  globalEquationsItem = nullptr; // cleared with the tree

  auto *schematics = new QTreeWidgetItem(tree);
  schematics->setText(0, tr("Schematics"));
  schematics->setExpanded(true);
  for (const AltawrProjectItem& item : project.schematics) {
    auto *row = new QTreeWidgetItem(schematics);
    row->setText(0, item.name);
    row->setText(1, tr("schematic"));
    row->setText(2, item.file);
    // The schematic-page marker: activation opens the SCHEMATIC page
    // (UserRole+1 distinguishes it from the graph rows' display base in
    // UserRole).
    row->setData(0, Qt::UserRole + 1, QStringLiteral("schematic"));
    row->setData(0, Qt::UserRole, item.file);
  }

  auto *datasets = new QTreeWidgetItem(tree);
  datasets->setText(0, tr("Datasets"));
  datasets->setExpanded(true);
  for (const AltawrProjectItem& item : project.datasets) {
    auto *row = new QTreeWidgetItem(datasets);
    row->setText(0, item.name);
    row->setText(1, tr("dataset"));
    row->setText(2, item.file);
  }

  auto *graphs = new QTreeWidgetItem(tree);
  graphs->setText(0, tr("Graphs"));
  graphs->setExpanded(true);
  for (const AltawrNamedGraph& graph : project.graphs) {
    auto *row = new QTreeWidgetItem(graphs);
    row->setText(0, graph.name);
    row->setText(1, graph.graphType);
    row->setText(2, graph.dataset);
    // The '#'-prefix display page (the fork naming convention); a name
    // without the separator is a page named after the graph itself.
    const int separator = graph.name.indexOf(QLatin1Char('#'));
    const QString displayBase =
        separator > 0 ? graph.name.left(separator) : graph.name;
    row->setData(0, Qt::UserRole, displayBase);
    row->setForeground(1, QBrush(QColor(110, 110, 110)));
  }
}

/***************************************************************************
                                 qucs.cpp
                                ----------
    begin                : Thu Aug 28 2003
    copyright            : (C) 2003, 2004, 2005, 2006 by Michael Margraf
    email                : michael.margraf@alumni.tu-berlin.de
 ***************************************************************************/

/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 ***************************************************************************/

#ifdef HAVE_CONFIG_H
# include <config.h>
#endif

#include <QModelIndex>
#include <QAction>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QDockWidget>
#include <QLineEdit>
#include <QPushButton>
#include <QListWidget>
#include <QComboBox>
#include <QMenu>
#include <QMessageBox>
#include <QFileDialog>
#include <QStatusBar>
#include <QShortcut>
#include <QApplication>
#include <QClipboard>
#include <QInputDialog>
#include <QDesktopServices>
#include <QFileSystemModel>
#include <QSortFilterProxyModel>
#include <QUrl>
#include <QSettings>
#include <QVariant>
#include <QDebug>
#include <QPointer>
#include <QPair>
#include <QSaveFile>
#include <QTimer>

#include "main.h"
#include "qucs.h"
#include "qucsdoc.h"
#include "textdoc.h"
#include "schematic.h"
#include "mouseactions.h"
#include "messagedock.h"
#include "settings.h"
#include "wire.h"
#include "module.h"
#include "projectView.h"
#if ALTAWR_BRIDGE
#include "qucs-altawr-bridge.hpp"
#include "qucs-altawr-layout.hpp"
#include "qucs-altawr-canonical.hpp"
#include "qucs-altawr-engine.hpp"
#include "qucs-altawr-empdialog.hpp"
#include "qucs-altawr-export.hpp"
#include "qucs-altawr-monitordialog.hpp"
#include "qucs-altawr-optsetup.hpp"
#include "qucs-altawr-project.hpp"
#include "qucs-altawr-projecttree.hpp"
#include "qucs-altawr-resultview.hpp"
#include "qucs-altawr-sync.hpp"
#include "qucs-altawr-variablesdialog.hpp"

#include <remote/emp_export_client.hpp>
#include "qucs-altawr-runopt.hpp"
#include "qucs-altawr-rundialog.hpp"
#include "qucs-altawr-runsettings.hpp"
#include <QDialog>
#include <QEvent>
#include <QKeyEvent>
#include <QThread>
#include <QVBoxLayout>
#include <atomic>
#include <functional>
#include <memory>
#include <map>
#include <set>
#endif
#include "components/component.h"
#include "components/vacomponent.h"
#include "components/vhdlfile.h"
#include "components/verilogfile.h"
#include "components/subcircuit.h"
#include "dialogs/savedialog.h"
#include "dialogs/newprojdialog.h"
#include "dialogs/settingsdialog.h"
#include "dialogs/digisettingsdialog.h"
#include "dialogs/vasettingsdialog.h"
#include "dialogs/qucssettingsdialog.h"
#include "dialogs/searchdialog.h"
#include "dialogs/sweepdialog.h"
#include "dialogs/labeldialog.h"
#include "dialogs/matchdialog.h"
#include "dialogs/simmessage.h"
#include "dialogs/exportdialog.h"
#include "dialogs/displaydialog.h"
#include "extsimkernels/externsimdialog.h"
#include "dialogs/tuner.h"
#include "octave_window.h"
#include "printerwriter.h"
#include "imagewriter.h"
#include "qucslib_common.h"
#include "misc.h"
#include "extsimkernels/verilogawriter.h"
#include "extsimkernels/CdlNetlistWriter.h"
#include "extsimkernels/simsettingsdialog.h"
#include "symbolwidget.h"
#include "diagram.h"
#include "extsimkernels/CdlSettingsDialog.h"

QucsApp::QucsApp(bool netlist2Console) :
  a_netlist2Console(netlist2Console)
{
  windowTitle = misc::getWindowTitle();
  setWindowTitle(windowTitle);

  QucsSettings.hasDarkTheme = misc::isDarkTheme();

  // Instantiate settings singleton and restore window geometry.
  const auto geometry = _settings::Get().item<QByteArray>("MainWindowGeometry");

  if (!geometry.isEmpty()) {
    qDebug() << "Saved geometry is: " << geometry;
    restoreGeometry(geometry);
  }
  // Set a default size and position if geometry does not yet exist.
  else {
    QSize size = QGuiApplication::primaryScreen()->size();
    int w = size.width();
    int h = size.height();
    setGeometry (w * 0.25, h * 0.25, w * 0.5, h * 0.5);
  }

  QucsFileFilter =
    tr("Schematic") + " (*.sch);;" +
    tr("Symbol only") + " (*.sym);;" +
    tr("Data Display") + " (*.dpl);;" +
    tr("Qucs Documents") + " (*.sch *.dpl);;" +
    tr("VHDL Sources") + " (*.vhdl *.vhd);;" +
    tr("Verilog Sources") + " (*.v);;" +
    tr("Verilog-A Sources") + " (*.va);;" +
    tr("Octave Scripts") + " (*.m *.oct);;" +
    tr("Spice Files") + QStringLiteral(" (") + QucsSettings.spiceExtensions.join(" ") + QStringLiteral(");;") +
    tr("Any File")+" (*)";

  //updateSchNameHash();
  //updateSpiceNameHash();

  MouseMoveAction = nullptr;
  MousePressAction = nullptr;
  MouseReleaseAction = nullptr;
  MouseDoubleClickAction = nullptr;

  initView();
  initActions();
  initMenuBar();
  fillSimulatorsComboBox();
  initToolBar();
  initStatusBar();
  viewBrowseDock->setChecked(true);
  slotViewOctaveDock(false);
  slotUpdateRecentFiles();
  slotUpdateRecentProjects();
  initCursorMenu();
  setDefaultShortcut();
  //Module::registerModules ();

  // instance of small text search dialog
  SearchDia = new SearchDialog(this);
  TuningMode = false;

  // creates a document called "untitled"
  Schematic *d = new Schematic(this, "");
  int i = addDocumentTab(d);
  DocumentTab->setCurrentIndex(i);
#if ALTAWR_BRIDGE
  altawrUpdateContinueAction(); // File -> Continue... starts disabled (no checkpoint yet)
#endif

  select->setChecked(true);  // switch on the 'select' action
  switchSchematicDoc(true);  // "untitled" document is schematic
  QDir homeDir       = QDir::homePath();
  lastExportFilename = homeDir.absoluteFilePath("export.png");

  // load documents given as command line arguments
  for(int z=1; z<qApp->arguments().size(); z++) {
    QString arg = qApp->arguments()[z];
    QByteArray ba = arg.toLatin1();
    const char *c_arg = ba.data();
    if(*(c_arg) != '-') {
      QFileInfo Info(arg);
      QucsSettings.QucsWorkDir.setPath(Info.absoluteDir().absolutePath());
      arg = QucsSettings.QucsWorkDir.filePath(Info.fileName());
      gotoPage(arg);
    }
  }

  QDir QucsBinDir(QucsSettings.BinDir);
  if (QucsSettings.firstRun) { // try to find Ngspice
      QString ngspice_exe_name = "ngspice";
#ifdef Q_OS_WIN
      ngspice_exe_name+="_con";
#endif
      /* search own path */
#ifdef Q_OS_MACOS
      QString ngspice_exe1 = QStandardPaths::findExecutable(ngspice_exe_name,{"/opt/homebrew/bin"});
#else
      QString ngspice_exe1 = QStandardPaths::findExecutable(ngspice_exe_name,{QucsBinDir.absolutePath()});
#endif

      /* search system path */
      QString ngspice_exe2 = QStandardPaths::findExecutable(ngspice_exe_name);

      /* search own path */
      QString qucsator_exe1 = QStandardPaths::findExecutable("qucsator_rf",{QucsBinDir.absolutePath()});
      /* search system path */
      QString qucsator_exe2 = QStandardPaths::findExecutable("qucsator_rf");

      QString ngspice_exe;
      bool ngspice_found = false;
      if(!ngspice_exe1.isEmpty()){
          ngspice_found = true;
          ngspice_exe = ngspice_exe1;
      }else if(!ngspice_exe2.isEmpty()){
          ngspice_found = true;
          ngspice_exe = ngspice_exe2;
      }

      QString qucsator_exe;
      bool qucsator_found = false;
      if(!qucsator_exe1.isEmpty()){
          qucsator_found = true;
          qucsator_exe = qucsator_exe1;
      }else if(!qucsator_exe2.isEmpty()){
          qucsator_found = true;
          qucsator_exe = qucsator_exe2;
      }

      if (ngspice_found) {
          QucsSettings.DefaultSimulator  = spicecompat::simNgspice;
          QucsSettings.NgspiceExecutable = ngspice_exe;
      }

      if(qucsator_found){
          QucsSettings.Qucsator = qucsator_exe;
      }

      if (!ngspice_found && qucsator_found) {
          QucsSettings.DefaultSimulator = spicecompat::simQucsator;
      }
      // The fresh-start policy (acceptance stage 1.1 — zero startup
      // dialogs): the first-run detection runs SILENTLY. A found simulator
      // is adopted, a missing one keeps the compiled default executable
      // name; neither a "Set simulator" dialog nor a settings-dialog trap
      // blocks the first run any more. Native pages simulate with qucsator
      // (the DefaultSimulator default); the AltAWR sidecar pages route to
      // the AltAWR engine regardless. Everything stays selectable in
      // Simulation -> Simulators Settings.
      fillSimulatorsComboBox();
      QucsSettings.firstRun = false;
  } else {
      if (!QucsSettings.Qucsator.contains("qucsator_rf")) {
          QucsSettings.Qucsator = QStandardPaths::findExecutable("qucsator_rf",{QucsBinDir.absolutePath()});
          // The re-found path is adopted silently (the startup
          // "QucsatorRF found at" dialog is gone with the fresh-start
          // dialog policy).
      }
  }

//  fillLibrariesTreeView();
}

QucsApp::~QucsApp()
{
  Module::unregisterModules ();
}


// #######################################################################
// ##########                                                   ##########
// ##########     Creates the working area (QTabWidget etc.)    ##########
// ##########                                                   ##########
// #######################################################################
/**
 * @brief QucsApp::initView Setup the layour of all widgets
 */
void QucsApp::initView()
{
  // set application icon
  // APPLE sets the QApplication icon with Info.plist
#ifndef __APPLE__
  setWindowIcon (QPixmap(QStringLiteral(":/bitmaps/hicolor/scalable/apps/qucs.svg")));
#else
  // setUnifiedTitleAndToolBarOnMac(true);
  setStyleSheet("QToolButton { padding: 0px; }");
#endif

  DocumentTab = new ContextMenuTabWidget(this);
#if __APPLE__
  DocumentTab->setDocumentMode(true);
#endif
  setCentralWidget(DocumentTab);

  connect(DocumentTab,
          SIGNAL(currentChanged(int)), SLOT(slotChangeView()));

  // Give every tab a close button, and connect the button's signal to
  // slotFileClose
  DocumentTab->setTabsClosable(true);
  connect(DocumentTab,
          SIGNAL(tabCloseRequested(int)), SLOT(slotFileClose(int)));
#ifdef HAVE_QTABWIDGET_SETMOVABLE
  // make tabs draggable if supported
  DocumentTab->setMovable (true);
#endif

  dock = new QDockWidget(tr("Main Dock"),this);
  TabView = new QTabWidget(dock);
  TabView->setTabPosition(QTabWidget::West);
#if __APPLE__
  TabView->setDocumentMode(true);
#endif

  connect(dock, SIGNAL(visibilityChanged(bool)), SLOT(slotToggleDock(bool)));

  view = new MouseActions(this);

  editText = new QLineEdit(this);  // for editing component properties
  editText->setFrame(false);
  editText->setHidden(true);

  QPalette p = palette();
  p.setColor(backgroundRole(), QucsSettings.BGColor);
  editText->setPalette(p);

  connect(editText, SIGNAL(returnPressed()), SLOT(slotApplyCompText()));
  connect(editText, SIGNAL(textChanged(const QString&)),
          SLOT(slotResizePropEdit(const QString&)));
  connect(editText, SIGNAL(editingFinished()), SLOT(slotHideEdit()));

  // ----------------------------------------------------------
  // "Project Tab" of the left QTabWidget
  QWidget *ProjGroup = new QWidget();
  QVBoxLayout *ProjGroupLayout = new QVBoxLayout();
  QWidget *ProjButts = new QWidget();
  QPushButton *ProjNew = new QPushButton(tr("New"));
  connect(ProjNew, SIGNAL(clicked()), SLOT(slotButtonProjNew()));
  QPushButton *ProjOpen = new QPushButton(tr("Open"));
  connect(ProjOpen, SIGNAL(clicked()), SLOT(slotButtonProjOpen()));
  QPushButton *ProjDel = new QPushButton(tr("Delete"));
  connect(ProjDel, SIGNAL(clicked()), SLOT(slotButtonProjDel()));

  QHBoxLayout *ProjButtsLayout = new QHBoxLayout();
  ProjButtsLayout->addWidget(ProjNew);
  ProjButtsLayout->addWidget(ProjOpen);
  ProjButtsLayout->addWidget(ProjDel);
  ProjButts->setLayout(ProjButtsLayout);

#if __APPLE__
  ProjGroupLayout->setContentsMargins(0, 0, 0, 0);
  ProjGroupLayout->setSpacing(0);
  ProjButtsLayout->setContentsMargins(5, 0, 5, 0);
  ProjButtsLayout->setSpacing(5);
#endif

  ProjGroupLayout->addWidget(ProjButts);

  Projects = new QListView();

  ProjGroupLayout->addWidget(Projects);
  ProjGroup->setLayout(ProjGroupLayout);

  TabView->addTab(ProjGroup, tr("Projects"));
  TabView->setTabToolTip(TabView->indexOf(ProjGroup), tr("content of project directory"));

  connect(Projects, SIGNAL(doubleClicked(const QModelIndex &)),
          this, SLOT(slotListProjOpen(const QModelIndex &)));

  // ----------------------------------------------------------
  // "Content" Tab of the left QTabWidget
  Content = new ProjectView(this);
  Content->setContextMenuPolicy(Qt::CustomContextMenu);

  TabView->addTab(Content, tr("Content"));
  TabView->setTabToolTip(TabView->indexOf(Content), tr("content of current project"));

  connect(Content, SIGNAL(clicked(const QModelIndex &)),
          SLOT(slotSelectSubcircuit(const QModelIndex &)));

  connect(Content, SIGNAL(doubleClicked(const QModelIndex &)),
          SLOT(slotOpenContent(const QModelIndex &)));

  // ----------------------------------------------------------
  // "Component" Tab of the left QTabWidget
  QWidget *CompGroup  = new QWidget();
  QVBoxLayout *CompGroupLayout = new QVBoxLayout();
  QHBoxLayout *CompSearchLayout = new QHBoxLayout();

  simulatorsCombobox = new QComboBox(this);
  simulatorsCombobox->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
  connect(simulatorsCombobox, SIGNAL(activated(int)), SLOT(slotChangeSimulator(int)));

  CompChoose = new QComboBox(this);
  CompComps = new QListWidget(this);
  CompComps->setViewMode(QListView::IconMode);
  CompComps->setGridSize(QSize(110,90));
  CompComps->setResizeMode(QListView::Adjust);
  CompComps->setIconSize(QSize(64,64));
  CompComps->setAcceptDrops(false);

  const QString itemStyle = R"(
      QListWidget {
          background: white;
          color: black;
          outline: none;
          padding: 0px;
          margin: 0px;
      }

      QListWidget::item {
          position: relative;
          margin-top: 0px;
          margin-left: 3px;
          margin-right: 3px;
          margin-bottom: 0px;
          border: none;
          border-radius: 2px;
          outline: none;
          background-color: transparent;
      }

      QListWidget::item:hover {
          background-color: rgba(220, 242, 255, 0.75);
      }

      QListWidget::item:selected {
          position: relative;
          background-color: rgba(181, 227, 255, 0.75);
          border: none;
          color: black;
          margin: 0px;
      }

      QListWidget::item:selected:focus {
          position: relative;
          background-color: rgba(181, 227, 255, 0.75);
          border: none;
          color: black;
          margin: 0px;
      }

      QListWidget::item:selected:!focus {
          position: relative;
          background-color: rgba(222, 222, 223, 0.75);
          border: none;
          color: black;
          margin: 0px;
      }

      QListWidget::item:selected:hover {
          position: relative;
          border: 1px solid black; /* Black border when selected and hovered */
          padding-top:-1px;
      }

      QListWidget::item:focus {
          outline: none; /* Remove the default focus outline */
      }
  )";

  CompComps->setStyleSheet(itemStyle);

  // Setup component search box and button.
  CompSearch = new QLineEdit(this);
  CompSearch->setPlaceholderText(tr("Search Components"));
  CompSearchClear = new QPushButton(tr("Clear"));
  CompSearchLayout->addWidget(CompSearch);
  CompSearchLayout->addWidget(CompSearchClear);

  // Setup the component chooser widgets.
  CompGroupLayout->setSpacing(5);
  CompGroupLayout->addLayout(CompSearchLayout);
  CompGroupLayout->addWidget(CompChoose);
  CompGroupLayout->addWidget(CompComps);
  CompGroup->setLayout(CompGroupLayout);

#if __APPLE__
  CompGroupLayout->setContentsMargins(0, 0, 0, 0);
  CompGroupLayout->setSpacing(0);
  CompSearchLayout->setContentsMargins(5, 0, 5, 0);
  CompSearchLayout->setSpacing(5);
#endif

  TabView->addTab(CompGroup,tr("Components"));
  TabView->setTabToolTip(TabView->indexOf(CompGroup), tr("components and diagrams"));

  connect(CompChoose, SIGNAL(activated(int)), SLOT(slotSetCompView(int)));
  connect(CompComps, SIGNAL(itemActivated(QListWidgetItem*)), SLOT(slotSelectComponent(QListWidgetItem*)));
  connect(CompComps, SIGNAL(itemPressed(QListWidgetItem*)), SLOT(slotSelectComponent(QListWidgetItem*)));
  connect(CompSearch, SIGNAL(textEdited(const QString &)), SLOT(slotSearchComponent(const QString &)));
  connect(CompSearchClear, SIGNAL(clicked()), SLOT(slotSearchClear()));

  // ----------------------------------------------------------
  // "Libraries" Tab of the left QTabWidget
  QWidget *LibGroup = new QWidget ();
  QVBoxLayout *LibGroupLayout = new QVBoxLayout ();

  LibCompSearch = new QLineEdit(this);
  LibCompSearch->setPlaceholderText(tr("Search Lib Components"));
  QPushButton *LibCompSearchClear = new QPushButton(tr("Clear"));
  connect(LibCompSearch, SIGNAL(textEdited(const QString &)), SLOT(slotSearchLibComponent(const QString &)));
  connect(LibCompSearchClear, SIGNAL(clicked()), SLOT(slotSearchLibClear()));

  QHBoxLayout *LibCompSearchLayout = new QHBoxLayout;
  LibCompSearchLayout->addWidget(LibCompSearch);
  LibCompSearchLayout->addWidget(LibCompSearchClear);
  LibGroupLayout->addLayout(LibCompSearchLayout);

#if __APPLE__
  LibGroupLayout->setContentsMargins(0, 0, 0, 0);
  LibGroupLayout->setSpacing(0);
  LibCompSearchLayout->setContentsMargins(5, 0, 5, 0);
  LibCompSearchLayout->setSpacing(5);
#endif

  libTreeWidget = new QTreeWidget (this);
  libTreeWidget->setColumnCount (1);
  QStringList headers;
  headers.clear ();
  headers << tr ("Libraries");
  libTreeWidget->setHeaderLabels (headers);

  LibGroupLayout->addWidget (libTreeWidget,6);

  btnShowModel = new QPushButton(tr("Show model"));
  connect(btnShowModel,SIGNAL(clicked(bool)),this,SLOT(slotShowModel()));
  LibGroupLayout->addWidget(btnShowModel);

  CompDescr = new QTextEdit;
  CompDescr->setReadOnly(true);
  LibGroupLayout->addWidget(CompDescr,2);

  Symbol = new SymbolWidget;
  Symbol->disableDragNDrop();
  LibGroupLayout->addWidget(Symbol);

  LibGroup->setLayout (LibGroupLayout);

  //fillLibrariesTreeView ();
  fillComboBox(true);
  slotSetCompView(0);

  TabView->addTab (LibGroup, tr("Libraries"));
  TabView->setTabToolTip (TabView->indexOf (CompGroup), tr ("system and user component libraries"));

  connect(libTreeWidget, SIGNAL(itemPressed (QTreeWidgetItem*, int)),
           SLOT(slotSelectLibComponent (QTreeWidgetItem*)));

  // ----------------------------------------------------------
  // put the tab widget in the dock
  dock->setWidget(TabView);
  dock->setAllowedAreas(Qt::LeftDockWidgetArea);
  this->addDockWidget(Qt::LeftDockWidgetArea, dock);
  TabView->setCurrentIndex(2);

#if __APPLE__
  QWidgetList widgets = TabView->findChildren<QWidget*>();
  foreach(QWidget* widget, widgets) {
    widget->setAttribute(Qt::WA_MacShowFocusRect, false);
  }
#endif

  // ----------------------------------------------------------
  // Octave docking window
  octDock = new QDockWidget(tr("Octave Dock"));

  connect(octDock, SIGNAL(visibilityChanged(bool)), SLOT(slotToggleOctave(bool)));
  octave = new OctaveWindow(octDock);
  this->addDockWidget(Qt::BottomDockWidgetArea, octDock);
  this->setCorner(Qt::BottomLeftCorner  , Qt::LeftDockWidgetArea);

#if ALTAWR_BRIDGE
  // ----------------------------------------------------------
  // AltAWR project tree dock (W-O): the AWR-style named-object tree
  // (Schematics / Datasets / Graphs) fed by the canonical JSON
  // export/import.
  altawrProjectDock = new AltawrProjectTreeDock(this);
  this->addDockWidget(Qt::LeftDockWidgetArea, altawrProjectDock);
  connect(altawrProjectDock, &AltawrProjectTreeDock::displayRequested,
          this, &QucsApp::altawrOpenProjectDisplay);
  connect(altawrProjectDock, &AltawrProjectTreeDock::variablesRequested,
          this, &QucsApp::slotAltawrEditVariables);
  connect(altawrProjectDock, &AltawrProjectTreeDock::schematicRequested,
          this, &QucsApp::altawrOpenProjectSchematic);
#endif

  // ............................................

  messageDock = new MessageDock(this);

    // initial projects directory model
    a_homeDirModel = new QucsFileSystemModel(this);
    a_proxyModel = new QucsSortFilterProxyModel();
    //a_proxyModel->setDynamicSortFilter(true);
    // show all directories (project and non-project)
    a_homeDirModel->setFilter(QDir::NoDot | QDir::AllDirs);

    // ............................................
    QString path = QucsSettings.qucsWorkspaceDir.absolutePath();
    QDir ProjDir(path);
    // initial projects directory is the Qucs home directory
    QucsSettings.projsDir.setPath(path);

    // create home dir if not exist
    if(!ProjDir.exists()) {
        if(!ProjDir.mkdir(path)) {
            QMessageBox::warning(this, tr("Warning"),
                                 tr("Cannot create work directory !"));
            return;
        }
    }

  // ............................................
  readProjects(); // reads all projects and inserts them into the ListBox
}

// Put all available libraries into ComboBox.
void QucsApp::fillLibrariesTreeView ()
{
    QList<QTreeWidgetItem *> topitems;

    libTreeWidget->clear();

    // make the system libraries section header
    QTreeWidgetItem* newitem = new QTreeWidgetItem((QTreeWidget*)0, QStringList("System Libraries"));
    newitem->setChildIndicatorPolicy (QTreeWidgetItem::DontShowIndicator);
    QFont sectionFont = newitem->font(0);
    sectionFont.setItalic (true);
    sectionFont.setBold (true);
    newitem->setFont (0, sectionFont);
//    newitem->setBackground
    topitems.append (newitem);

    populateLibTreeFromDir(QucsSettings.LibDir, topitems, true);

    // make the user libraries section header
    newitem = new QTreeWidgetItem((QTreeWidget*)0, QStringList("User Libraries"));
    newitem->setChildIndicatorPolicy (QTreeWidgetItem::DontShowIndicator);
    newitem->setFont (0, sectionFont);
    topitems.append (newitem);

    QString UserLibDirPath = QucsSettings.qucsWorkspaceDir.canonicalPath () + "/user_lib/";
    populateLibTreeFromDir(UserLibDirPath, topitems);

    // make the user libraries section header
    newitem = new QTreeWidgetItem((QTreeWidget*)0, QStringList("Project Libraries"));
    newitem->setChildIndicatorPolicy (QTreeWidgetItem::DontShowIndicator);
    newitem->setFont (0, sectionFont);
    topitems.append (newitem);
    if (!ProjName.isEmpty()) {
        populateLibTreeFromDir(QucsSettings.QucsWorkDir.absolutePath(), topitems, true);
    }

    libTreeWidget->insertTopLevelItems(0, topitems);
}


bool QucsApp::populateLibTreeFromDir(const QString &LibDirPath, QList<QTreeWidgetItem *> &topitems, bool relpath)
{
    QDir LibDir(LibDirPath);
    QStringList LibFiles = LibDir.entryList(QStringList("*.lib"), QDir::Files, QDir::Name);
    QStringList blacklist = getBlacklistedLibraries(QucsSettings.LibDir);
    for (const QString& ss: blacklist) { // exclude blacklisted files
        LibFiles.removeAll(ss);
    }
    // create top level library items, base on the library names
    for(auto it = LibFiles.begin(); it != LibFiles.end(); it++)
    {
        QString libPath(LibDir.absoluteFilePath(*it));
        libPath.chop(4); // remove extension

        ComponentLibrary parsedlibrary;

        int result = parseComponentLibrary (libPath , parsedlibrary, QUCS_COMP_LIB_FULL, relpath);
        QStringList nameAndFileName;
        nameAndFileName.append (parsedlibrary.name);
        nameAndFileName.append (LibDirPath + *it);

        QTreeWidgetItem* newlibitem = new QTreeWidgetItem((QTreeWidget*)nullptr, nameAndFileName);

        switch (result)
        {
            case QUCS_COMP_LIB_IO_ERROR:
            {
                QString filename = getLibAbsPath(libPath);
                QMessageBox::critical(nullptr, tr ("Error"), tr("Cannot open \"%1\".").arg (filename));
                return false;
            }
            case QUCS_COMP_LIB_CORRUPT:
                QMessageBox::critical(nullptr, tr("Error"), tr("Library is corrupt."));
                return false;
            default:
                break;
        }

        for (int i = 0; i < parsedlibrary.components.count (); i++)
        {
            QStringList compNameAndDefinition;

            compNameAndDefinition.append (parsedlibrary.components[i].name);

            QString s = "<Qucs Schematic " PACKAGE_VERSION ">\n";

            s +=  "<Components>\n  " +
                  parsedlibrary.components[i].modelString + "\n" +
                  "</Components>\n";

            compNameAndDefinition.append (s);
            compNameAndDefinition.append(parsedlibrary.components[i].definition);
            compNameAndDefinition.append(libPath);

            QTreeWidgetItem* newcompitem = new QTreeWidgetItem(newlibitem, compNameAndDefinition);

            // Silence warning from the compiler about unused variable newcompitem
            // we pass the pointer to the parent item in the constructor
            Q_UNUSED( newcompitem )
        }

        topitems.append (newlibitem);
    }
    return true;
}

// ---------------------------------------------------------------
// Returns a pointer to the QucsDoc object whose number is "No".
// If No < 0 then a pointer to the current document is returned.
QucsDoc* QucsApp::getDoc(int No)
{
  QWidget *w;
  if(No < 0)
    w = DocumentTab->currentWidget();
  else
    w = DocumentTab->widget(No);

  if(w) {
    if(isTextDocument (w))
      return (QucsDoc*) ((TextDoc*)w);
    else
      return (QucsDoc*) ((Schematic*)w);
  }

  return 0;
}

// ---------------------------------------------------------------
// Returns a pointer to the QucsDoc object whose file name is "Name".
QucsDoc * QucsApp::findDoc (QString File, int * Pos)
{
  QucsDoc * d;
  int No = 0;
  File = QDir::toNativeSeparators (File);
  while ((d = getDoc (No++)) != nullptr)
    if (QDir::toNativeSeparators (d->getDocName()) == File) {
      if (Pos) *Pos = No - 1;
      return d;
    }
  return 0;
}

// ---------------------------------------------------------------
// Put the component groups into the ComboBox. It is possible to
// only put the paintings in it, because of "symbol painting mode".

// if setAll, add all categories to combobox
// if not, set just paintings (symbol painting mode)
// return stored index
int QucsApp::fillComboBox(bool setAll) {
    fillLibrariesTreeView(); // заполняем библиотеки
    //CompChoose->setMaxVisibleItems (13); // Increase this if you add items below.
    auto currentText = CompChoose->currentText();

    CompChoose->clear();
    CompSearch->clear(); // clear the search box, in case search was active...

    Module::unregisterModules();
    Module::registerModules();
    Module::registerDynamicComponents();
    int idx = 0;
    if (!setAll) {
        CompChoose->insertItem(CompChoose->count(), QObject::tr("paintings"));
    } else {
        QStringList cats = Category::getCategories();
        for (const QString &it: cats) {
            CompChoose->insertItem(CompChoose->count(), it);
        }
        idx = CompChoose->findText(currentText);
        //CompChoose->setCurrentIndex(idx == -1 ? 0 : idx);
    }
    return idx == -1 ? 0 : idx;
}

void QucsApp::fillSimulatorsComboBox() {

    simulatorsCombobox->clear();
    //simulatorsCombobox->addItem(spicecompat::getDefaultSimulatorName(spicecompat::simNotSpecified), 0);

    if (misc::simulatorExists(QucsSettings.NgspiceExecutable)) {
        QucsSettings.NgspiceExecutable = misc::unwrapExePath(QucsSettings.NgspiceExecutable);
        simulatorsCombobox->addItem(spicecompat::getDefaultSimulatorName(spicecompat::simNgspice), 1);
    }
    if (misc::simulatorExists(QucsSettings.XyceExecutable)) {
        QucsSettings.XyceExecutable = misc::unwrapExePath(QucsSettings.XyceExecutable);
        simulatorsCombobox->addItem(spicecompat::getDefaultSimulatorName(spicecompat::simXyce), 2);
    }
    if (misc::simulatorExists(QucsSettings.SpiceOpusExecutable)) {
        QucsSettings.SpiceOpusExecutable = misc::unwrapExePath(QucsSettings.SpiceOpusExecutable);
        simulatorsCombobox->addItem(spicecompat::getDefaultSimulatorName(spicecompat::simSpiceOpus), 4);
    }
    if (misc::simulatorExists(QucsSettings.Qucsator)) {
        QucsSettings.Qucsator = misc::unwrapExePath(QucsSettings.Qucsator);
        simulatorsCombobox->addItem(spicecompat::getDefaultSimulatorName(spicecompat::simQucsator), 8);
    }

    bool anySimulatorsFound = simulatorsCombobox->count() > 0;

    if (anySimulatorsFound) {
        QString current = spicecompat::getDefaultSimulatorName(QucsSettings.DefaultSimulator);
        int idx = simulatorsCombobox->findText(current);
        idx = idx < 0 ? 0 : idx;
        simulatorsCombobox->setCurrentIndex(idx);
        QucsSettings.DefaultSimulator = simulatorsCombobox->itemData(idx).toInt();
    } else {
        QucsSettings.DefaultSimulator = spicecompat::simNotSpecified;
        QMessageBox::critical(this,tr("Error"),
                              tr("No simulation backend found! Simulaiton not possible.\n"
                                 "This may happen by the following reasons:\n\n"
                                 "1. You are using portable version and have moved installation directory.\n"
                                 "2. The simulators were removed from system or the paths configured wrong.\n\n"
                                 "Please configure simulator paths in Simulation->Simulator settings menu.\n"));
    }

    simulate->setEnabled(anySimulatorsFound);
    simulatorsCombobox->setEnabled(anySimulatorsFound);
}


void QucsApp::slotChangeSimulator(int index) {
    int simu = spicecompat::simNotSpecified;
    int idx = simulatorsCombobox->itemData(index).toInt();
    switch (idx) {
        case 1:
            simu = spicecompat::simNgspice;
            break;
        case 2:
            simu = spicecompat::simXyce;
            break;
        case 4:
            simu = spicecompat::simSpiceOpus;
            break;
        case 8:
            simu = spicecompat::simQucsator;
            break;
        default:
            break;
    }

    if (QucsSettings.DefaultSimulator == simu) {
      return;
    }

    QucsSettings.DefaultSimulator = simu;
    saveApplSettings();

    int idx1 = fillComboBox(true);
    slotSetCompView(idx1);

    // Call update() to update subcircuit symbols in current Schematic document.
    // TextDoc has no viewport, it needs no update.
    QString tabType = DocumentTab->currentWidget()->metaObject()->className();

    if (tabType == "Schematic") {
        ((Q3ScrollView*)DocumentTab->currentWidget())->viewport()->update();
    }
    //SimulatorLabel->setText(spicecompat::getDefaultSimulatorName(QucsSettings.DefaultSimulator));
}

// ----------------------------------------------------------
// Whenever the Component Library ComboBox is changed, this slot fills the
// Component IconView with the appropriate components.
void QucsApp::slotSetCompView (int index)
{
  //qDebug() << "QucsApp::slotSetCompView(" << index << ")";

  editText->setHidden (true); // disable text edit of component property

  QList<Module *> Comps;
  if (CompChoose->count () <= 0) return;

  // was in "search mode" ?
  if (CompChoose->itemText(0) == tr("Search results")) {
    if (index == 0) // user selected "Search results" item
      return;
    CompChoose->removeItem(0);
    CompSearch->clear(); // clear the search box
    --index; // adjust requested index since item 0 was removed
  }

  while (CompComps->count() > 0) {
    QListWidgetItem * item = CompComps->takeItem(0);
    if (item != nullptr) {
      delete item;
    }
  }
  CompComps->clear ();   // clear the IconView

  // make sure the right index is selected
  //  (might have been called by a cleared search and not by user action)
  CompChoose->setCurrentIndex(index);
  int compIdx;
  QString item = CompChoose->itemText (index);
  int catIdx = Category::getModulesNr(item);

  Comps = Category::getModules(item);
  QString Name;
  pInfoFunc Infos = nullptr;

  // if something was registered dynamically, get and draw icons into dock
  if (item == QObject::tr("verilog-a user devices")) {

    compIdx = 0;
    QMapIterator<QString, QString> i(Module::vaComponents);
    while (i.hasNext()) {
      i.next();

      // default icon initially matches the module name
      //Name = i.key();

      // Just need path to bitmap, do not create an object
      QString vaBitmap;
      Component * c = (Component *)
              vacomponent::info (Name, vaBitmap, false, i.value());
      if (c) delete c;

      // check if icon exists, fall back to default
      QString iconPath = QucsSettings.QucsWorkDir.filePath(vaBitmap+".png");

      QFile iconFile(iconPath);
      QPixmap vaIcon;

      if(iconFile.exists())
      {
        // load bitmap defined on the JSON symbol file
        vaIcon = QPixmap(iconPath);
      }
      else
      {
        QMessageBox::information(this, tr("Info"),
                     tr("Default icon not found:\n %1.png").arg(vaBitmap));
        // default icon
        vaIcon = QPixmap(":/bitmaps/editdelete.png");
      }
      QListWidgetItem *icon = new QListWidgetItem(vaIcon, Name);
      icon->setToolTip(Name);
      icon->setData(Qt::UserRole + 1, catIdx);
      icon->setData(Qt::UserRole + 2, compIdx);
      CompComps->addItem(icon);
      compIdx++;
    }
  } else {
    // static components
    char * File;
    // Populate list of component bitmaps
    compIdx = 0;
    QList<Module *>::const_iterator it;
    for (it = Comps.constBegin(); it != Comps.constEnd(); it++) {
      Infos = (*it)->info;
      if (Infos) {
        /// \todo warning: expression result unused, can we rewrite this?
        //(void) *((*it)->info) (Name, File, false);
        Component* c = (Component*)Infos(Name, File, true);
        if (c) delete c;
        QString icon_path = misc::getIconPath(QString (File));
        QListWidgetItem *icon = new QListWidgetItem(Name);
        if (QFileInfo::exists(icon_path)) {
            icon->setIcon(QPixmap(icon_path));
        } else {
            icon->setIcon(*(*it)->icon);
        }
        icon->setToolTip(Name);
        icon->setData(Qt::UserRole + 1, catIdx);
        icon->setData(Qt::UserRole + 2, compIdx);
        CompComps->addItem(icon);
      }
      compIdx++;
    }
  }
}

// ------------------------------------------------------------------
// When CompSearch is being edited, create a temp page show the
// search result
void QucsApp::slotSearchComponent(const QString &searchText)
{
  // qDebug() << "User search: " << searchText;
  CompComps->clear ();   // clear the IconView

  // not already in "search mode"
  if (CompChoose->itemText(0) != tr("Search results")) {
    ccCurIdx = CompChoose->currentIndex(); // remember current panel
    // insert "Search results" at the beginning, so that it is visible
    CompChoose->insertItem(-1, tr("Search results"));
    CompChoose->setCurrentIndex(0);
  }

  if (searchText.isEmpty()) {
    slotSetCompView(CompChoose->currentIndex());
  } else {
    CompChoose->setCurrentIndex(0); // make sure the "Search results" category is selected
    editText->setHidden (true); // disable text edit of component property

    //traverse all component and match searchText with name
    QString Name;
    char * File;
    QList<Module *> Comps;

    QStringList cats = Category::getCategories ();
    int catIdx = 0;
    for (const QString& it : cats) {
      // this will go also over the "verilog-a user devices" category, if present
      //   but since modules there have no 'info' function it won't handle them
      Comps = Category::getModules(it);
      QList<Module *>::const_iterator modit;
      int compIdx = 0;
      for (modit = Comps.constBegin(); modit != Comps.constEnd(); modit++) {
        if ((*modit)->info) {
          /// \todo warning: expression result unused, can we rewrite this?
          (void) *((*modit)->info) (Name, File, false);

          if((Name.indexOf(searchText, 0, Qt::CaseInsensitive)) != -1) {
            //match
            QString icon_path = misc::getIconPath(QString (File));
            QListWidgetItem *icon = new QListWidgetItem(Name);
            if (QFileInfo::exists(icon_path)) {
                icon->setIcon(QPixmap(icon_path));
            } else {
                icon->setIcon(*(*modit)->icon);
            }
            icon->setToolTip(it + ": " + Name);
            // add component category and module indexes to the icon
            icon->setData(Qt::UserRole + 1, catIdx);
            icon->setData(Qt::UserRole + 2, compIdx);
            CompComps->addItem(icon);
          }
        }
        compIdx++;
      }
      catIdx++;
    }
    // the "verilog-a user devices" is the last category, if present
    QMapIterator<QString, QString> i(Module::vaComponents);
    int compIdx = 0;
    while (i.hasNext()) {
      i.next();
      // Just need path to bitmap, do not create an object
      QString vaName, vaBitmap;
      vacomponent::info (vaName, vaBitmap, false, i.value());

      if((vaName.indexOf(searchText, 0, Qt::CaseInsensitive)) != -1) {
        //match

        // check if icon exists, fall back to default
        QString iconPath = QucsSettings.QucsWorkDir.filePath(vaBitmap+".png");

        QFile iconFile(iconPath);
        QPixmap vaIcon;

        if(iconFile.exists())
        {
          // load bitmap defined on the JSON symbol file
          vaIcon = QPixmap(iconPath);
        }
        else
        {
          // default icon
          vaIcon = QPixmap(":/bitmaps/editdelete.png");
        }

        // Add icon an name tag to dock
        QListWidgetItem *icon = new QListWidgetItem(vaIcon, vaName);
        icon->setToolTip(tr("verilog-a user devices") + ": " + vaName);
        // Verilog-A is the last category
        icon->setData(Qt::UserRole + 1, catIdx-1);
        icon->setData(Qt::UserRole + 2, compIdx);
        CompComps->addItem(icon);
      }
      compIdx++;
    }
  }
}

// ------------------------------------------------------------------
void QucsApp::slotSearchClear()
{
  // was in "search mode" ?
  if (CompChoose->itemText(0) == tr("Search results")) {
    CompChoose->removeItem(0); // remove the added "Search results" item
    CompSearch->clear();
    // go back to the panel selected before search started
    slotSetCompView(ccCurIdx);
    // the added "Search results" panel text will be removed by slotSetCompView()
  }
}

// ------------------------------------------------------------------
// Is called when the mouse is clicked within the Component QIconView.
void QucsApp::slotSelectComponent(QListWidgetItem *item)
{
  slotHideEdit(); // disable text edit of component property

  // delete previously selected elements
  if(view->selElem != nullptr)  delete view->selElem;
  view->selElem  = nullptr;   // no component/diagram/painting selected

  if(item == nullptr) {   // mouse button pressed not over an item ?
    CompComps->clearSelection();  // deselect component in ViewList
    return;
  }

  //if(view->drawn)
  //  ((Q3ScrollView*)DocumentTab->currentWidget())->viewport()->update();
  //view->drawn = false;

  // toggle last toolbar button off
  if(activeAction) {
    activeAction->blockSignals(true); // do not call toggle slot
    activeAction->setChecked(false);       // set last toolbar button off
    activeAction->blockSignals(false);
  }
  activeAction = nullptr;

  MouseMoveAction = &MouseActions::MMoveElement;
  MousePressAction = &MouseActions::MPressElement;
  MouseReleaseAction = nullptr;
  MouseDoubleClickAction = nullptr;

  pInfoFunc Infos = nullptr;
  pInfoVAFunc InfosVA = nullptr;

  int i = CompComps->row(item);
  QList<Module *> Comps;

  // if symbol mode, only paintings are enabled.
  Comps = Category::getModules(CompChoose->currentText());

  QString name = CompComps->item(i)->text();
  QString CompName;
  QString CompFile_qstr;
  char *CompFile_cptr;

  qDebug() << "pressed CompComps id" << i << name;
  int catIdx =  CompComps->item(i)->data(Qt::UserRole + 1).toInt();
  int compIdx =  CompComps->item(i)->data(Qt::UserRole + 2).toInt();
  qDebug() << "slotSelectComponent()" << catIdx << compIdx;

  Category* cat = Category::Categories.at(catIdx);
  Module *mod = cat->Content.at(compIdx);
  qDebug() << "mod->info" << mod->info;
  qDebug() << "mod->infoVA" << mod->infoVA;
  Infos = mod->info;
  if (Infos) {
    // static component
    view->selElem = (*mod->info) (CompName, CompFile_cptr, true);
  } else {
    // Verilog-A component
    InfosVA = mod->infoVA;
    // get JSON file out of item name on widgetitem
    QString filename = Module::vaComponents[name];
    if (InfosVA) {
      view->selElem = (*InfosVA) (CompName, CompFile_qstr, true, filename);
    }
  }

  // in "search mode" ?
  if (CompChoose->itemText(0) == tr("Search results")) {
    if (Infos || InfosVA) {
      // change currently selected category, so the user will
      //   see where the component comes from
      CompChoose->setCurrentIndex(catIdx+1); // +1 due to the added "Search Results" item
      ccCurIdx = catIdx; // remember the category to select when exiting search
      //!! comment out the above two lines if you would like that the search
      //!!   returns back to the last selected category instead
    }
  }
}

// ####################################################################
// #####  Functions for the menu that appears when right-clicking #####
// #####  on a file in the "Content" ListView.                    #####
// ####################################################################

void QucsApp::initCursorMenu()
{
  ContentMenu = new QMenu(this);
#define APPEND_MENU(action, slot, text) \
  { \
  action = new QAction(tr(text), ContentMenu); \
  connect(action, SIGNAL(triggered()), SLOT(slot())); \
  ContentMenu->addAction(action); \
  }

  APPEND_MENU(ActionCMenuOpen, slotCMenuOpen, "Open")
  APPEND_MENU(ActionCMenuCopy, slotCMenuCopy, "Duplicate")
  APPEND_MENU(ActionCMenuRename, slotCMenuRename, "Rename")
  APPEND_MENU(ActionCMenuDelete, slotCMenuDelete, "Delete")
  APPEND_MENU(ActionCMenuInsert, slotCMenuInsert, "Insert")

#undef APPEND_MENU
  connect(Content, SIGNAL(customContextMenuRequested(const QPoint&)), SLOT(slotShowContentMenu(const QPoint&)));
}

// ----------------------------------------------------------
// Shows the menu.
void QucsApp::slotShowContentMenu(const QPoint& pos)
{
  QModelIndex idx = Content->indexAt(pos);
  if (idx.isValid() && idx.parent().isValid()) {
    QItemSelectionModel *selectionModel = Content->selectionModel();
    bool multipleSelected = selectionModel->selectedRows().count() > 1;

    ActionCMenuInsert->setVisible(
        idx.sibling(idx.row(), 1).data().toString().contains(tr("-port"))
        );

    // Disable Duplicate and Rename when multiple files are selected
    ActionCMenuCopy->setEnabled(!multipleSelected);
    ActionCMenuRename->setEnabled(!multipleSelected);

    ContentMenu->popup(Content->mapToGlobal(pos));
  }
}

// ----------------------------------------------------------
QString QucsApp::fileType (const QString& Ext)
{
  QString Type = tr("unknown");
  if (Ext == "v")
    Type = tr("Verilog source");
  else if (Ext == "va")
    Type = tr("Verilog-A source");
  else if (Ext == "vhd" || Ext == "vhdl")
    Type = tr("VHDL source");
  else if (Ext == "dat")
    Type = tr("data file");
  else if (Ext == "dpl")
    Type = tr("data display");
  else if (Ext == "sch")
    Type = tr("schematic");
  else if (Ext == "sym")
    Type = tr("symbol");
  else if (Ext == "vhdl.cfg" || Ext == "vhd.cfg")
    Type = tr("VHDL configuration");
  else if (Ext == "cfg")
    Type = tr("configuration");
  return Type;
}

void QucsApp::slotCMenuOpen()
{
  slotOpenContent(Content->currentIndex());
}

void QucsApp::slotCMenuCopy()
{
  QModelIndex idx = Content->currentIndex();

  //test the item is valid
  if (!idx.isValid() || !idx.parent().isValid()) { return; }

  QString filename = idx.sibling(idx.row(), 0).data().toString();
  QDir dir(QucsSettings.QucsWorkDir);
  QString file(dir.filePath(filename));
  QFileInfo fileinfo(file);

  //check changed file save
  int z = 0; //search if the doc is loaded
  QucsDoc *d = findDoc(file, &z);
  if (d != nullptr && d->getDocChanged()) {
    DocumentTab->setCurrentIndex(z);
    int ret = QMessageBox::question(this, tr("Copying Qucs document"),
        tr("The document contains unsaved changes!\n") +
        tr("Do you want to save the changes before copying?"),
        QMessageBox::Ignore|QMessageBox::Save);
    if (ret == QMessageBox::Save) {
      d->save();
    }
  }

  QString suffix = fileinfo.suffix();
  QString base = fileinfo.completeBaseName();
  if(base.isEmpty()) {
    base = filename;
  }

  bool exists = true;   //generate unique name
  int i = 0;
  QString defaultName;
  while (exists) {
    ++i;
    defaultName = base + "_copy" + QString::number(i) + "." + suffix;
    exists = QFile::exists(dir.filePath(defaultName));
  }

  bool ok;
  QString s = QInputDialog::getText(this, tr("Copy file"), tr("Enter new name:"), QLineEdit::Normal, defaultName, &ok);

  if(ok && !s.isEmpty()) {
    if (!s.endsWith(suffix)) {
      s += QStringLiteral(".") + suffix;
    }

    if (QFile::exists(dir.filePath(s))) {  //check New Name exists
      QMessageBox::critical(this, tr("error"), tr("Cannot copy file to identical name: %1").arg(filename));
      return;
    }

    if (!QFile::copy(dir.filePath(filename), dir.filePath(s))) {
      QMessageBox::critical(this, tr("Error"), tr("Cannot copy schematic: %1").arg(filename));
      return;
    }
    //TODO: maybe require disable edit here

    // refresh the schematic file path
    //this->updateSchNameHash();
    //this->updateSpiceNameHash();

    slotUpdateTreeview();
  }
}

void QucsApp::slotCMenuRename()
{
  QModelIndex idx = Content->currentIndex();

  //test the item is valid
  if (!idx.isValid() || !idx.parent().isValid()) { return; }

  QString filename = idx.sibling(idx.row(), 0).data().toString();
  QString file(QucsSettings.QucsWorkDir.filePath(filename));
  QFileInfo fileinfo(file);

  if (findDoc(file)) {
    QMessageBox::critical(this, tr("Error"),
        tr("Cannot rename an open file!"));
    return;
  }

  QString suffix = fileinfo.suffix();
  QString base = fileinfo.completeBaseName();
  if(base.isEmpty()) {
    base = filename;
  }

  bool ok;
  QString s = QInputDialog::getText(this, tr("Rename file"), tr("Enter new filename:"), QLineEdit::Normal, base, &ok);

  if(ok && !s.isEmpty()) {
    if (!s.endsWith(suffix)) {
      s += QStringLiteral(".") + suffix;
    }
    QDir dir(QucsSettings.QucsWorkDir.path());
    if(!dir.rename(filename, s)) {
      QMessageBox::critical(this, tr("Error"), tr("Cannot rename file: %1").arg(filename));
      return;
    }

    slotUpdateTreeview();
  }
}

void QucsApp::slotCMenuDelete()
{
  QItemSelectionModel *selectionModel = Content->selectionModel();
  QModelIndexList selected = selectionModel->selectedIndexes();

         // We only want column 0 items (file names)
  QSet<QString> filesToDelete; // Use QSet to avoid duplicates
  for (const QModelIndex &index : selected) {
    if (index.column() == 0 && index.parent().isValid()) {
      QString filename = index.sibling(index.row(), 0).data().toString();
      filesToDelete.insert(filename);
    }
  }

  if (filesToDelete.isEmpty()) {
    QMessageBox::information(this, tr("Info"), tr("No files selected for deletion!"));
    return;
  }

  QString message;
  if (filesToDelete.size() > 1) {
    message = tr("This will delete %1 files permanently! Continue?").arg(filesToDelete.size());
  } else {
    message = tr("This will delete the file permanently! Continue?");
  }

  int response = QMessageBox::warning(this, tr("Warning"),
                                      message,
                                      QMessageBox::No | QMessageBox::Yes);

  if (response != QMessageBox::Yes) {
    return;
  }

  QDir dir(QucsSettings.QucsWorkDir.path());
  bool allDeleted = true;
  QStringList failedFiles;

  for (const QString &filename : filesToDelete) {
    QString filePath = dir.filePath(filename);

    if (findDoc(filePath)) {
      failedFiles << filename + " (" + tr("file is open") + ")";
      allDeleted = false;
      continue;
    }

    if (!QFile::remove(filePath)) {
      failedFiles << filename;
      allDeleted = false;
    }
  }

  if (!allDeleted) {
    QString errorMsg = tr("Could not delete the following files:\n") +
                       failedFiles.join("\n");
    QMessageBox::critical(this, tr("Error"), errorMsg);
  }

  slotUpdateTreeview();
}

void QucsApp::slotCMenuInsert()
{
  slotSelectSubcircuit(Content->currentIndex());
}

// ################################################################
// #####    Functions that handle the project operations.     #####
// ################################################################

// Checks for qucs directory and reads all existing Qucs projects.
void QucsApp::readProjects()
{
    QString path = QucsSettings.projsDir.absolutePath();
    QString homepath = QucsSettings.qucsWorkspaceDir.absolutePath();

    if (path == homepath) {
        // in Qucs Home, disallow further up in the dirs tree
        a_homeDirModel->setFilter(QDir::NoDotAndDotDot | QDir::AllDirs);
    } else {
        a_homeDirModel->setFilter(QDir::NoDot | QDir::AllDirs);
    }

    // set the root path
    QModelIndex rootModelIndex = a_homeDirModel->setRootPath(path);
    // assign the model to the proxy and the proxy to the view
    a_proxyModel->setSourceModel(a_homeDirModel);
    a_proxyModel->setSortCaseSensitivity(Qt::CaseInsensitive);
    // sort by first column (file name, only column show in the QListView)
    a_proxyModel->sort(0);
    Projects->setModel(a_proxyModel);
    // fix the listview on the root path of the model
    Projects->setRootIndex(a_proxyModel->mapFromSource(rootModelIndex));
}

// ----------------------------------------------------------
// Is called, when "Create New Project" button is pressed.
void QucsApp::slotButtonProjNew()
{
  slotHideEdit(); // disable text edit of component property

  NewProjDialog *d = new NewProjDialog(this);
  if(d->exec() != QDialog::Accepted) return;

  QDir projDir(QucsSettings.projsDir.path());
  QString name = d->ProjName->text();
  bool open = d->OpenProj->isChecked();

  if (!name.endsWith("_prj")) {
    name += "_prj";
  }

  if(!projDir.mkdir(name)) {
    QMessageBox::information(this, tr("Info"),
        tr("Cannot create project directory !"));
  }
  if(open) {
    openProject(QucsSettings.projsDir.filePath(name));
  }
}

// ----------------------------------------------------------
// Opens an existing project.
void QucsApp::openProject(const QString& Path)
{
  // this will also remove the path from recent projects if the directory doesn't exist.
  updateRecentProjectsList(Path);

  slotHideEdit(); // disable text edit of component property

  QDir ProjDir(QDir::cleanPath(Path)); // the full path
  QString openProjName = ProjDir.dirName(); // only the project directory name

  if(!ProjDir.exists() || !ProjDir.isReadable()) { // check project directory
    QMessageBox::critical(this, tr("Error"),
                          tr("Cannot access project directory: %1").arg(Path));
    return;
  }

  if (!openProjName.endsWith("_prj")) { // should not happen
    QMessageBox::critical(this, tr("Error"),
                          tr("Project directory name does not end in '_prj'(%1)").arg(openProjName));
    return;
  }

  if(!closeAllFiles()) return;   // close files and ask for saving them
  Schematic *d = new Schematic(this, "");
  int i = addDocumentTab(d);
  DocumentTab->setCurrentIndex(i);

  slotResetWarnings();

  QucsSettings.QucsWorkDir.setPath(ProjDir.path());
  octave->adjustDirectory();

  Content->setProjPath(QucsSettings.QucsWorkDir.absolutePath());

  TabView->setCurrentIndex(1);   // switch to "Content"-Tab

  openProjName.chop(4); // remove "_prj" from name
  ProjName = openProjName;   // remember the name of project
  QDir parentDir = QucsSettings.QucsWorkDir;
  parentDir.cdUp();
    // show name in title of main window
  setWindowTitle( tr("Project: ") + ProjName + " (" +  parentDir.absolutePath() + ") - " + windowTitle);
  fillLibrariesTreeView();
}

// ----------------------------------------------------------
// Is called when the open project menu is called.
void QucsApp::slotMenuProjOpen()
{
  QString d = QFileDialog::getExistingDirectory(
      this, tr("Choose Project Directory for Opening"),
      QucsSettings.qucsWorkspaceDir.path(),
      QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
  if(d.isEmpty()) return;

  openProject(d);
}

// ----------------------------------------------------------
// Is called, when "Open Project" button is pressed.
void QucsApp::slotButtonProjOpen()
{
  slotHideEdit();

  QModelIndex idx = Projects->currentIndex();
  if (!idx.isValid()) {
    QMessageBox::information(this, tr("Info"),
      tr("No project is selected !"));
  } else {
    slotListProjOpen(idx);
  }
}

// ----------------------------------------------------------
// Is called when project is double-clicked to open it.
void QucsApp::slotListProjOpen(const QModelIndex &idx)
{
    QString dName = idx.data().toString();
    if (dName.endsWith("_prj")) { // it's a Qucs project
        openProject(QucsSettings.projsDir.filePath(dName));
    } else { // it's a normal directory
        // change projects directory to the selected one
        QucsSettings.projsDir.setPath(QucsSettings.projsDir.filePath(dName));
        readProjects();
        //repaint();
    }
}

// ----------------------------------------------------------
// Is called when the close project menu is called.
void QucsApp::slotMenuProjClose()
{
  slotHideEdit(); // disable text edit of component property

  if(!closeAllFiles()) return;   // close files and ask for saving them
  Schematic *d = new Schematic(this, "");
  int i = addDocumentTab(d);
  DocumentTab->setCurrentIndex(i);

  slotResetWarnings();
  setWindowTitle(windowTitle);
  QucsSettings.QucsWorkDir.setPath(QucsSettings.qucsWorkspaceDir.absolutePath());
  octave->adjustDirectory();

  Content->setProjPath("");

  TabView->setCurrentIndex(0);   // switch to "Projects"-Tab
  ProjName = "";
  fillLibrariesTreeView();
}

// remove a directory recursively
bool QucsApp::recurRemove(const QString &Path)
{
  QDir projDir = QDir(Path);
  return projDir.removeRecursively();
}

// ----------------------------------------------------------
bool QucsApp::deleteProject(const QString& Path)
{
  slotHideEdit();

  if(Path.isEmpty()) return false;

  QString delProjName = QDir(Path).dirName(); // only project directory name

  if (!delProjName.endsWith("_prj")) { // should not happen
    QMessageBox::critical(this, tr("Error"),
                          tr("Project directory name does not end in '_prj' (%1)").arg(delProjName));
    return false;
  }

  delProjName.chop(4); // remove "_prj" from name

  if(delProjName == ProjName) {
    QMessageBox::information(this, tr("Info"),
        tr("Cannot delete an open project !"));
    return false;
  }

  // first ask, if really delete project ?
  if(QMessageBox::warning(this, tr("Warning"),
      tr("This will destroy all the project files permanently ! Continue ?"),
      QMessageBox::Yes|QMessageBox::No) == QMessageBox::No)  return false;

  if (!recurRemove(Path)) {
    QMessageBox::information(this, tr("Info"),
        tr("Cannot remove project directory!"));
    return false;
  }
  return true;
}

// ----------------------------------------------------------
// Is called, when "Delete Project" menu is activated.
void QucsApp::slotMenuProjDel()
{
  QString d = QFileDialog::getExistingDirectory(
      this, tr("Choose Project Directory for Deleting"),
      QucsSettings.qucsWorkspaceDir.path(),
      QFileDialog::ShowDirsOnly
      | QFileDialog::DontResolveSymlinks);

  deleteProject(d);
}

// ----------------------------------------------------------
// Is called, when "Delete Project" button is pressed.
void QucsApp::slotButtonProjDel()
{
  QModelIndex idx = Projects->currentIndex();
  if(!idx.isValid()) {
    QMessageBox::information(this, tr("Info"),
        tr("No project is selected!"));
    return;
  }

  deleteProject(QucsSettings.projsDir.filePath(idx.data().toString()));
}


// ################################################################
// #####  Functions that handle the file operations for the   #####
// #####  documents.                                          #####
// ################################################################

void QucsApp::slotFileNew()
{
  statusBar()->showMessage(tr("Creating new schematic..."));
  slotHideEdit(); // disable text edit of component property

  Schematic *d = new Schematic(this, "");
  int i = addDocumentTab(d);
  DocumentTab->setCurrentIndex(i);

  statusBar()->showMessage(tr("Ready."));
}

void QucsApp::slotSymbolNew()
{
  statusBar()->showMessage(tr("Creating new schematic..."));
  slotHideEdit(); // disable text edit of component property

  Schematic *d = new Schematic(this, "");
  int i = addDocumentTab(d);
  DocumentTab->setCurrentIndex(i);
  slotSymbolEdit();
  d->setIsSymbolOnly(true);
  statusBar()->showMessage(tr("Ready."));
}

// --------------------------------------------------------------
void QucsApp::slotTextNew()
{
  statusBar()->showMessage(tr("Creating new text editor..."));
  slotHideEdit(); // disable text edit of component property
  TextDoc *d = new TextDoc(this, "");
  int i = addDocumentTab(d);
  DocumentTab->setCurrentIndex(i);

  statusBar()->showMessage(tr("Ready."));
}

// --------------------------------------------------------------
// Changes to the document "Name". If already open then it goes to it
// directly, otherwise it loads it.
bool QucsApp::gotoPage(const QString& Name, bool reloadPage)
{
  int No = DocumentTab->currentIndex();

  int i = 0;
  QucsDoc * d = findDoc (Name, &i);  // search, if page is already loaded

  if(d) {   // open page found ?
    d->becomeCurrent(true);
    DocumentTab->setCurrentIndex(i);  // make new document the current
    // if reloadPage is set AND it's a textDocument AND it has changed on disk -> reload
    if (reloadPage) {
      QWidget *w = DocumentTab->currentWidget();
      if (isTextDocument(w)) {
        TextDoc *tDoc = dynamic_cast<TextDoc*>(w);
        if (tDoc->hasFileChangedOnDisk()) {
          if(!tDoc -> reload()) {
            return false;
          }
          qDebug() << "Successfully reloaded textDocument";
        }
      }
    }
    return true;
  }

  QFileInfo Info(Name);
  bool is_sch = false;
  if(Info.suffix() == "sch" || Info.suffix() == "dpl" ||
     Info.suffix() == "sym") {
    d = new Schematic(this, Name);
    i = addDocumentTab((Schematic *)d, Info.fileName());
    is_sch = true;
  }
  else {
    d = new TextDoc(this, Name);
    i = addDocumentTab((TextDoc *)d, Info.fileName());
  }
  DocumentTab->setCurrentIndex(i);

  if (!Info.isWritable()) {
      QMessageBox::warning(this,tr("Open file"),
                           tr("Document opened in read-only mode! "
                           "Simulation will not work. Please copy the document "
                           "to the directory where you have write permission!"));
      statusBar()->showMessage("Read only");
  }

  if(!d->load()) {    // load document if possible
    delete d;
    DocumentTab->setCurrentIndex(No);
    return false;
  }
  slotChangeView();
  if (Info.suffix() == "sym") {
    // We dealing with a file containing *only* a symbol definition.
    // Because of that we want to switch straight to symbol editing mode
    // and skip any actions performed with a usual schematic.
    Schematic *sch = (Schematic *)d;
    slotSymbolEdit();
    sch->setIsSymbolOnly(true);
  } else if (is_sch) {
      Schematic *sch = (Schematic *)d;
      if (sch->checkDplAndDatNames()) sch->setChanged(true,true);
  }

  // The kill-recovery offer (acceptance 13.1): a freshly loaded schematic
  // with a valid checkpoint next to it offers the Continue flow once per
  // path per session.
  altawrOfferCheckpointResume(Name);

  // if only an untitled document was open -> close it
  if(getDoc(0)->getDocName().isEmpty())
    if(!getDoc(0)->getDocChanged())
      delete DocumentTab->widget(0);

  return true;
}

QString lastDirOpenSave; // to remember last directory and file

// --------------------------------------------------------------
void QucsApp::slotFileOpen()
{
  slotHideEdit(); // disable text edit of component property

  statusBar()->showMessage(tr("Opening file..."));

  QString s = QFileDialog::getOpenFileName(this, tr("Enter a Schematic Name"),
    lastDirOpenSave.isEmpty() ? QString(QDir::homePath()) : lastDirOpenSave, QucsFileFilter);

  if(s.isEmpty())
    statusBar()->showMessage(tr("Opening aborted"), 2000);
  else {
    updateRecentFilesList(s);

    gotoPage(s);
    lastDirOpenSave = s;   // remember last directory and file

    statusBar()->showMessage(tr("Ready."));
  }
}

// --------------------------------------------------------------
bool QucsApp::saveFile(QucsDoc *Doc)
{
  if(!Doc)
    Doc = getDoc();

  if(Doc->getDocName().isEmpty())
    return saveAs();

  int Result = Doc->save();
  if(Result < 0)  return false;

#if ALTAWR_BRIDGE
  // The import-editability save path: a sidecar-backed page syncs its
  // canonical document from the just-saved page text (the .sch itself is
  // untouched; failures are named journal lines). Display pages (.dpl)
  // NEVER sync: a canonical-sync attempt on a data display was the false
  // "canonical document was not updated" journal line of the acceptance
  // wave-2 .dpl save — only an actual schematic-page sync attempt journals.
  if(Schematic *AltawrPage = dynamic_cast<Schematic*>(Doc))
    if(!AltawrPage->getAltawrCanonical().isEmpty() &&
       !Doc->getDocName().endsWith(QStringLiteral(".dpl"),
                                   Qt::CaseInsensitive))
      altawrSyncSidecarAfterSave(AltawrPage);
#endif

  // It's assumed that *.sym files contain *only* a symbol
  // definition. We don't want these files to be subject
  // of any activities or "optimizations" which may change
  // the symbol.
  if (!Doc->getDocName().endsWith(".sym")) {
    updatePortNumber(Doc, Result);
  }
  slotUpdateTreeview();
  return true;
}

// --------------------------------------------------------------
void QucsApp::slotFileSave()
{
  statusBar()->showMessage(tr("Saving file..."));
  DocumentTab->blockSignals(true);   // no user interaction during that time
  slotHideEdit(); // disable text edit of component property

  if(!saveFile()) {
    DocumentTab->blockSignals(false);
    statusBar()->showMessage(tr("Saving aborted"), 2000);
    statusBar()->showMessage(tr("Ready."));
    return;
  }

  DocumentTab->blockSignals(false);
  statusBar()->showMessage(tr("Ready."));

  if(!ProjName.isEmpty())
    slotUpdateTreeview();
}

#if ALTAWR_BRIDGE
// --------------------------------------------------------------
// File -> Export AltAWR canonical JSON...
// Saves the current document to its file (so the export reflects the
// current state), runs the altawr core importer on the saved .sch and
// writes the canonical JSON next to it as <name>.sch.altawr.json.
void QucsApp::slotAltawrExportCanonicalJson()
{
  QucsDoc *Doc = getDoc();
  if(!Doc)
    return;

  statusBar()->showMessage(tr("Saving file..."));
  DocumentTab->blockSignals(true);   // no user interaction during that time
  slotHideEdit(); // disable text edit of component property
  bool saved = saveFile();          // prompts with Save As if the document is new
  DocumentTab->blockSignals(false);

  if(!saved || Doc->getDocName().isEmpty()) {
    statusBar()->showMessage(tr("Saving aborted"), 2000);
    statusBar()->showMessage(tr("Ready."));
    return;
  }
  statusBar()->showMessage(tr("Ready."));

  QString schPath = Doc->getDocName();
  QString jsonPath = schPath + ".altawr.json";
  QString error = altawrBridgeExportCanonicalJson(schPath, jsonPath);
  if(error.isEmpty()) {
    // W-O: show the exported project tree (named schematics/datasets/
    // graphs) in the AltAWR project dock, reading back the member the
    // bridge wrote.
    QFile exported(jsonPath);
    if(exported.open(QIODevice::ReadOnly)) {
      AltawrCanonicalProject project;
      bool present = false;
      QString projectError;
      if(altawrParseCanonicalProject(QString::fromUtf8(exported.readAll()),
                                     &project, &present, &projectError) &&
         present) {
        altawrShowProjectTree(project);
      }
    }
    QMessageBox::information(this, tr("Экспорт канонического JSON AltAWR"),
        tr("Канонический JSON экспортирован в:\n%1").arg(QDir::toNativeSeparators(jsonPath)));
  } else {
    QMessageBox::warning(this, tr("Экспорт канонического JSON AltAWR"), error);
  }
}

#if ALTAWR_BRIDGE
// --------------------------------------------------------------
// AltAWR project tree dock (W-O): populates the dock from the parsed
// canonical "project" member and shows the dock.
void QucsApp::altawrShowProjectTree(const AltawrCanonicalProject& project)
{
  if(!altawrProjectDock)
    return;
  altawrProjectDock->setProject(project);
  altawrProjectDock->setVisible(true);
  altawrProjectDock->raise();
}

// --------------------------------------------------------------
// Restores the named graph windows of the imported canonical project
// member: one Data Display page per '#' name prefix, written next to the
// current schematic. Existing pages of the same name are overwritten
// (import restores the serialized project state).
bool QucsApp::altawrRestoreProjectPages(const QString& schPath,
                                        const AltawrCanonicalProject& project,
                                        QStringList* restoredPages,
                                        QString* error)
{
  QStringList pageNames;
  const QStringList texts = altawrBuildDisplayTexts(project, &pageNames);
  QFileInfo info(schPath);
  for (int index = 0; index < texts.size(); ++index) {
    const QString pagePath = info.path() + QDir::separator() +
                             pageNames.at(index) + QStringLiteral(".dpl");
    QFile page(pagePath);
    if(!page.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
      *error = tr("Cannot write %1: %2")
                   .arg(QDir::toNativeSeparators(pagePath),
                        page.errorString());
      return false;
    }
    const QByteArray data = texts.at(index).toUtf8();
    if(page.write(data) != data.size()) {
      *error = tr("Cannot write %1: %2")
                   .arg(QDir::toNativeSeparators(pagePath),
                        page.errorString());
      return false;
    }
    restoredPages->append(pageNames.at(index));
  }
  return true;
}

// --------------------------------------------------------------
// The live project-graphs publisher (the live project-graphs slice, qucs_s
// nb/varopt-run-dialog): every publish tick of a monitored run refreshes
// the OPEN display pages' live datasets with the current best's S response
// and reloads the pages, so the PROJECT graphs bound to those datasets move
// during the run — the owner requirement «графики проекта обновляются
// живьём». The dataset files are the pages' OWN trace bindings
// ("Filt554Res6sqT_CL:VSWR1" resolves to <page dir>/Filt554Res6sqT_CL.dat,
// the qucs external-dataset convention: the part BEFORE the ':' is the
// dataset), written under the page's own
// variable names computed from the snapshot curves (altawrLivePageDatasetText
// — the same queued-snapshot cadence as the live window, GUI thread).
//
// The final-result protection: a dataset file is written ONLY when it does
// not exist yet or was created by THIS run (altawrLiveOwnedDatasets) — a
// pre-existing user dataset (a qucsator simulation result, a placed
// run artifact) is never clobbered; such a page keeps its data and the
// final write lands exactly as before. Unsupported trace spellings drop
// the whole page's dataset silently at the first tick (plotting is
// auxiliary and must never stop the optimization or nag per tick).
void QucsApp::altawrLiveProjectPageUpdate(const QString& schematicPath,
                                          const AltawrMonitorSnapshot& snapshot)
{
#if ALTAWR_BRIDGE
  if(!snapshot.hasSCurves || schematicPath.isEmpty())
    return;
  const QDir schematicDir(QFileInfo(schematicPath).absolutePath());
  for(int index = 0; index < DocumentTab->count(); ++index) {
    QWidget* tab = DocumentTab->widget(index);
    if(tab == nullptr || isTextDocument(tab))
      continue;
    Schematic* page = dynamic_cast<Schematic*>(tab);
    if(page == nullptr)
      continue;
    const QString pagePath = page->getDocName();
    if(!pagePath.endsWith(QStringLiteral(".dpl"), Qt::CaseInsensitive))
      continue;
    // The trace expressions of the page's graphs, grouped by their bound
    // dataset name (the qucs "<dataset>:<expression>" spelling — the part
    // BEFORE the ':' is the <dataset>.dat binding Graph::loadDatFile
    // resolves; a graph without the colon binds the page's own DataSet —
    // not a live target).
    QMap<QString, QStringList> datasetTraces;
    for(Diagram* diagram : *page->a_Diagrams) {
      for(Graph* graph : diagram->Graphs) {
        const int separator = graph->Var.indexOf(QLatin1Char(':'));
        if(separator <= 0)
          continue;
        const QString dataset = graph->Var.left(separator).simplified();
        const QString expression = graph->Var.mid(separator + 1).simplified();
        if(dataset.isEmpty() || expression.isEmpty())
          continue;
        if(!datasetTraces[dataset].contains(expression))
          datasetTraces[dataset].append(expression);
      }
    }
    for(auto entry = datasetTraces.constBegin();
        entry != datasetTraces.constEnd(); ++entry) {
      const QString datasetPath = schematicDir.filePath(
          entry.key() + QStringLiteral(".dat"));
      QFileInfo datasetInfo(datasetPath);
      if(datasetInfo.exists() && !altawrLiveOwnedDatasets.contains(datasetPath))
        continue; // never clobber a pre-existing dataset
      QString text;
      QString error;
      if(!altawrLivePageDatasetText(snapshot.bestSCurves, entry.value(),
                                    &text, &error)) {
        continue; // an unsupported trace spelling drops the dataset
      }
      const bool owned = altawrLiveOwnedDatasets.contains(datasetPath);
      // The dataset is published ATOMICALLY (write to a temporary in the same
      // directory, then rename over the target) and is complete on disk
      // BEFORE the graphs reload. A plain QFile kept the bytes in its own
      // buffer until it went out of scope - after the reload below: the
      // re-loading graph opened the freshly created, still EMPTY file and
      // Graph::loadDatFile wrote its end-of-buffer terminator one byte
      // before the empty data (an access violation in the GUI thread, the
      // canonical-page acceptance run with the live monitor).
      QSaveFile file(datasetPath);
      if(!owned && datasetInfo.exists()) {
        continue; // raced into existence between the check and here
      }
      if(!file.open(QIODevice::WriteOnly)) {
        continue;
      }
      const QByteArray data = text.toUtf8();
      if(file.write(data) != static_cast<qint64>(data.size())) {
        file.cancelWriting();
        continue;
      }
      if(!file.commit()) {
        continue;
      }
      altawrLiveOwnedDatasets.append(datasetPath);
      // Reload the page's diagrams: the ':'-suffixed graphs read their
      // dataset from the page directory (the freshness check compares
      // lastModified, so the fresh write re-loads).
      for(Diagram* diagram : *page->a_Diagrams) {
        diagram->loadGraphData(datasetPath);
      }
      page->viewport()->update();
    }
  }
#else
  Q_UNUSED(schematicPath);
  Q_UNUSED(snapshot);
#endif // ALTAWR_BRIDGE
}

// --------------------------------------------------------------
// Opens the display page an activated graph row lives on (the '#' name
// prefix; slotChangePage creates the page when it does not exist yet).
// A schematic row activation (acceptance 2.4/3.6 "open the main schematic
// from the tree"): open "<name>.sch" next to the current document when it
// exists; otherwise restore the imported canonical page ON DEMAND — the
// import builds ONE page for the canonical circuit and names it after the
// input file, so the AWR schematic names rarely match a file and the page
// may be closed at click time. The candidates are the session's known
// canonical page paths (recorded at import) plus a directory scan for
// sidecar-bearing .sch files; slotChangePage loads a closed page from disk
// and the <AltawrCanonical> property line restores the engine route. Named
// status message when neither resolves — never silent.
void QucsApp::altawrOpenProjectSchematic(const QString& schematicName)
{
  const QucsDoc *Doc = getDoc();
  const QString dir = Doc && !Doc->getDocName().isEmpty()
                          ? QFileInfo(Doc->getDocName()).absolutePath()
                          : QStringLiteral(".");
  const QString pagePath = dir + QLatin1Char('/') + schematicName +
                           QStringLiteral(".sch");
  if(QFileInfo::exists(pagePath)) {
    slotChangePage(pagePath, QFileInfo(pagePath).fileName());
    return;
  }
  for(int i = 0; i < DocumentTab->count(); ++i) {
    auto *Sch = dynamic_cast<Schematic*>(DocumentTab->widget(i));
    if(Sch != nullptr && !Sch->getAltawrCanonical().isEmpty()) {
      slotChangePage(Sch->getDocName(), Sch->getDocName());
      statusBar()->showMessage(
          tr("Project schematic %1: showing the imported canonical page %2")
              .arg(schematicName,
                   QFileInfo(Sch->getDocName()).fileName()),
          5000);
      return;
    }
  }
  // The closed-page restore (acceptance wave 2, stage 3 FAIL): the known
  // canonical page paths first (the import recorded them), then a scan of
  // the current document's directory for a sidecar-bearing .sch — the
  // single sidecar-backed page IS the project schematic's content.
  const QString restored =
      altawrResolveCanonicalSchematicPage(dir, altawrCanonicalPagePaths);
  if(!restored.isEmpty()) {
    slotChangePage(restored, QFileInfo(restored).fileName());
    statusBar()->showMessage(
        tr("Project schematic %1: the page %2 was reopened from disk")
            .arg(schematicName, QFileInfo(restored).fileName()),
        5000);
    return;
  }
  statusBar()->showMessage(
      tr("No page for project schematic %1 (import the project first)")
          .arg(schematicName),
      5000);
}

void QucsApp::altawrOpenProjectDisplay(const QString& displayBase)
{
  QucsDoc *Doc = getDoc();
  if(!Doc || displayBase.isEmpty())
    return;
  slotChangePage(Doc->getDocName(), displayBase + QStringLiteral(".dpl"));
}

// --------------------------------------------------------------
// The AltAWR journal (the message log): appends the named message to the
// message dock's AltAWR tab — the never-modal error surface of the AltAWR
// routes (a failure lands in the journal, never in a dialog; the
// fresh-start acceptance runs with zero startup dialogs).
void QucsApp::altawrJournalMessage(const QString& message)
{
  if(messageDock != nullptr)
    messageDock->altawrMessage(message);
}

// --------------------------------------------------------------
// Simulate on a sidecar-backed AltAWR page (the GUI simulator of the
// imported pages): ONE certified evaluation of the page's canonical
// document at nominal variables over the document's frequency_grid,
// in-process (evaluateCanonicalS — no optimizer loop, no netlister, no
// external process), then the qucs datasets the restored graph windows
// bind ("<dataset>.dat" next to the page — the W-O restore's
// "<dataset>:<expression>" binding) plus the page's own dataset. The provenance
// (engine + solver + points + wall time) lands on the status line and in
// the journal. ZERO dialogs by construction: every failure — a
// missing/corrupt sidecar, an evaluation fail-fast, a dataset write error
// — lands as a named message in the journal; on any failure the previous
// datasets stay untouched (the reads and the project parse run BEFORE the
// first write). The #44 guard in slotSimulate remains the last resort for
// imported pages WITHOUT a working sidecar.
void QucsApp::altawrEngineSimulate(Schematic* page)
{
  const QString schPath = page->getDocName();
  const QString statusFail =
      tr("AltAWR engine: simulation failed (see the AltAWR journal)");

  // 1) the sidecar: the <AltawrCanonical> property (restored on open),
  //    resolved against the page directory.
  QString sidecarPath, resolveError;
  if(!altawrResolveSidecarPath(schPath, page->getAltawrCanonical(),
                               &sidecarPath, &resolveError)) {
    altawrJournalMessage(tr("AltAWR engine: %1").arg(resolveError));
    statusBar()->showMessage(statusFail);
    return;
  }

  statusBar()->showMessage(tr("AltAWR engine: evaluating %1...")
                               .arg(QFileInfo(sidecarPath).fileName()));

  // 2) the sidecar text + its project member (the W-O dataset targets) —
  //    read BEFORE the evaluation, so a corrupt sidecar never touches the
  //    previous datasets.
  QString jsonText;
  {
    QFile file(sidecarPath);
    if(!file.open(QIODevice::ReadOnly)) {
      altawrJournalMessage(tr("AltAWR engine: cannot open %1: %2")
                               .arg(sidecarPath, file.errorString()));
      statusBar()->showMessage(statusFail);
      return;
    }
    jsonText = QString::fromUtf8(file.readAll());
  }
  AltawrCanonicalProject project;
  bool projectPresent = false;
  QString projectError;
  if(!altawrParseCanonicalProject(jsonText, &project, &projectPresent,
                                  &projectError)) {
    altawrJournalMessage(tr("AltAWR engine: %1").arg(projectError));
    statusBar()->showMessage(statusFail);
    return;
  }
  const QMap<QString, QStringList> targets =
      projectPresent ? altawrEngineDatasetTargets(project)
                     : QMap<QString, QStringList>();

  // 3) the certified single evaluation (nominal variables, the document's
  //    embedded frequency grid; the provenance names engine, solver,
  //    point count and wall time).
  AltawrRunoptSCurves curves;
  QString provenance, evalError;
  if(!altawrEngineEvaluate(sidecarPath, &curves, &provenance, &evalError)) {
    altawrJournalMessage(tr("AltAWR engine: %1").arg(evalError));
    statusBar()->showMessage(statusFail);
    return;
  }

  // 4) the datasets: the page's own dataset first (the qucs Simulate
  //    convention: this page's simulation result), then every trace-bound
  //    "<dataset>.dat" of the restored project windows. A failure aborts
  //    with the named journal error; the files written so far stay (each
  //    dataset is one complete-file write).
  const QDir pageDir(QFileInfo(schPath).absolutePath());
  QList<QPair<QString, QString>> written; // dataset name -> written path
  const auto writeDataset = [&](const QString& datasetName,
                                const QString& datasetPath,
                                const QStringList& expressions,
                                QString* error) -> bool {
    QString text, textError;
    if(!altawrEngineDatasetText(curves, expressions, &text, &textError)) {
      *error = textError;
      return false;
    }
    QFile file(datasetPath);
    if(!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
      *error = tr("cannot write %1: %2")
                   .arg(QDir::toNativeSeparators(datasetPath),
                        file.errorString());
      return false;
    }
    const QByteArray data = text.toUtf8();
    if(file.write(data) != static_cast<qint64>(data.size())) {
      *error = tr("cannot write %1: %2")
                   .arg(QDir::toNativeSeparators(datasetPath),
                        file.errorString());
      return false;
    }
    written.append({datasetName, datasetPath});
    return true;
  };

  QString writeError;
  const QString pageDatasetPath = pageDir.filePath(page->getDataSet());
  if(!writeDataset(page->getDataSet(), pageDatasetPath, QStringList(),
                   &writeError)) {
    altawrJournalMessage(tr("AltAWR engine: %1").arg(writeError));
    statusBar()->showMessage(statusFail);
    return;
  }
  QStringList targetNames;
  for(auto target = targets.constBegin(); target != targets.constEnd();
      ++target) {
    const QString datasetPath =
        pageDir.filePath(target.key() + QStringLiteral(".dat"));
    if(!writeDataset(target.key(), datasetPath, target.value(),
                     &writeError)) {
      altawrJournalMessage(tr("AltAWR engine: %1").arg(writeError));
      statusBar()->showMessage(statusFail);
      return;
    }
    targetNames.append(target.key());
  }

  // 5) reload the open pages that bind the written datasets (the live
  //    publisher pattern: the ':'-suffixed graphs read their dataset from
  //    the page directory; the freshness check compares lastModified, so
  //    the fresh writes re-load), then the page's own graphs.
  QMap<QString, QString> writtenPaths;
  for(const auto& entry : written)
    writtenPaths[entry.first] = entry.second;
  for(int index = 0; index < DocumentTab->count(); ++index) {
    QWidget* tab = DocumentTab->widget(index);
    if(tab == nullptr || isTextDocument(tab))
      continue;
    Schematic* schematic = dynamic_cast<Schematic*>(tab);
    if(schematic == nullptr)
      continue;
    if(schematic == page) {
      page->reloadGraphs(); // the page's own dataset (written above)
      continue;
    }
    if(!schematic->getDocName().endsWith(QStringLiteral(".dpl"),
                                         Qt::CaseInsensitive))
      continue;
    QMap<QString, QStringList> pageBindings;
    for(Diagram* diagram : *schematic->a_Diagrams) {
      for(Graph* graph : diagram->Graphs) {
        const int separator = graph->Var.indexOf(QLatin1Char(':'));
        if(separator <= 0)
          continue;
        const QString dataset = graph->Var.left(separator).simplified();
        if(dataset.isEmpty() || !writtenPaths.contains(dataset))
          continue;
        if(!pageBindings.contains(dataset))
          pageBindings[dataset] = QStringList();
      }
    }
    if(pageBindings.isEmpty())
      continue;
    for(auto binding = pageBindings.constBegin();
        binding != pageBindings.constEnd(); ++binding) {
      for(Diagram* diagram : *schematic->a_Diagrams)
        diagram->loadGraphData(writtenPaths.value(binding.key()));
    }
    schematic->viewport()->update();
  }

  // 6) the provenance line (engine + solver + points + wall time) on the
  //    status line and in the journal, with the datasets written.
  QString journalLine = provenance;
  if(!targetNames.isEmpty())
    journalLine += QStringLiteral("; ") +
                   tr("datasets written: %1").arg(targetNames.join(", "));
  altawrJournalMessage(journalLine);
  statusBar()->showMessage(tr("%1 — %2 dataset(s) written")
                               .arg(provenance)
                               .arg(written.size()),
                           10000);
}
#endif // ALTAWR_BRIDGE

// --------------------------------------------------------------
// File -> Import AltAWR canonical JSON (patched)...
// Reads a patched canonical JSON (as written by the AltAWR optimizer),
// matches its elements to the schematic components by the export identity
// (element id == component name), asks for confirmation and applies the
// optimized values to the open document. The document is left unsaved so
// the user can review and save. All pure logic lives in
// qucs-altawr-canonical.cpp and is exercised headless by altawr_bridge_test.
void QucsApp::slotAltawrImportCanonicalJson()
{
  QucsDoc *Doc = getDoc();
  if(!Doc)
    return;

  const QString title = tr("Импорт канонического JSON AltAWR (исправленный)");
  Schematic *Sch = dynamic_cast<Schematic*>(Doc);
  if(!Sch) {
    QMessageBox::warning(this, title,
        tr("Текущий документ — не схема."));
    return;
  }

  statusBar()->showMessage(tr("Importing AltAWR canonical JSON..."));
  slotHideEdit(); // disable text edit of component property

  QString fileName = QFileDialog::getOpenFileName(this, title,
      lastDirOpenSave.isEmpty() ? QString(QDir::homePath()) : lastDirOpenSave,
      tr("AltAWR canonical JSON (*.json);;All files (*)"));
  if(fileName.isEmpty()) {
    statusBar()->showMessage(tr("Importing aborted"), 2000);
    statusBar()->showMessage(tr("Ready."));
    return;
  }

  QFile file(fileName);
  if(!file.open(QIODevice::ReadOnly)) {
    statusBar()->showMessage(tr("Ready."));
    QMessageBox::warning(this, title,
        tr("Cannot open %1: %2").arg(QDir::toNativeSeparators(fileName),
                                     file.errorString()));
    return;
  }
  const QString jsonText = QString::fromUtf8(file.readAll());

  // snapshot the live components; only L/C components can receive values
  QList<AltawrComponentSnapshot> components;
  for (Component *Comp : *Sch->a_Components) {
    AltawrComponentSnapshot snapshot;
    snapshot.name = Comp->Name;
    snapshot.model = Comp->Model;
    for (Property *Prop : Comp->Props) {
      if (!snapshot.properties.contains(Prop->Name))
        snapshot.properties.insert(Prop->Name, Prop->Value);
    }
    components.append(snapshot);
  }

  QList<AltawrCanonicalElement> elements;
  QString error;
  if(!altawrParseCanonicalElements(jsonText, &elements, &error)) {
    statusBar()->showMessage(tr("Ready."));
    QMessageBox::warning(this, title, error);
    return;
  }

  // W-O: the canonical project member — the AWR-style tree with named
  // graphs referencing their datasets by name. When the file carries one,
  // the graph windows are restored below as Data Display pages next to
  // this schematic and the project tree dock is populated; the value-
  // apply flow is unchanged when the member is absent (legacy files).
  AltawrCanonicalProject project;
  bool projectPresent = false;
  QString projectParseError;
  if(!altawrParseCanonicalProject(jsonText, &project, &projectPresent,
                                  &projectParseError)) {
    statusBar()->showMessage(tr("Ready."));
    QMessageBox::warning(this, title, projectParseError);
    return;
  }

  const AltawrImportPlan plan =
      altawrPlanCanonicalImport(elements, components);

  QString details;
  for (const AltawrValueUpdate &Update : plan.updates) {
    details += tr("%1: %2 -> %3")
                   .arg(Update.componentName, Update.oldValue, Update.newValue) +
               QLatin1Char('\n');
  }
  for (const AltawrUnmatchedElement &Unmatched : plan.unmatched) {
    details += tr("не сопоставлено: %1 (%2): %3")
                   .arg(Unmatched.id, Unmatched.kind, Unmatched.reason) +
               QLatin1Char('\n');
  }
  // W-O: restore the named graph windows of the canonical project member
  // (Data Display pages next to this schematic, traces bound to their
  // datasets by name) and populate the project tree dock.
  QStringList restoredPages;
  if(projectPresent && !project.graphs.isEmpty()) {
    QString restoreError;
    if(!altawrRestoreProjectPages(Sch->getDocName(), project,
                                  &restoredPages, &restoreError)) {
      statusBar()->showMessage(tr("Ready."));
      QMessageBox::warning(this, title, restoreError);
      return;
    }
    altawrShowProjectTree(project);
    for (const QString &page : restoredPages) {
      details += tr("restored graph window page: %1.dpl")
                     .arg(page) +
                QLatin1Char('\n');
      slotChangePage(Sch->getDocName(), page + QStringLiteral(".dpl"));
    }
  }
  // information box with the optional "Show Details..." report attached
  auto reportBox = [&](const QString& text) {
    QMessageBox box(QMessageBox::Information, title, text, QMessageBox::Ok, this);
    box.setDetailedText(details.trimmed());
    box.exec();
  };

  if(plan.updates.isEmpty()) {
    statusBar()->showMessage(tr("Ready."));
    reportBox(tr("Ни одно значение компонента не отличается от "
                 "канонического JSON (не сопоставлено элементов: %1).")
                  .arg(plan.unmatched.size()));
    return;
  }

  // confirmation before touching the schematic
  const QMessageBox::StandardButton answer = QMessageBox::question(this, title,
      tr("Будут обновлены элементы: %1, не сопоставлено: %2.\n"
         "Применить исправленные значения к схеме?")
          .arg(plan.updates.size())
          .arg(plan.unmatched.size()),
      QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
  if(answer != QMessageBox::Yes) {
    statusBar()->showMessage(tr("Importing aborted"), 2000);
    statusBar()->showMessage(tr("Ready."));
    return;
  }

  int applied = 0;
  for (const AltawrValueUpdate &Update : plan.updates) {
    Component *Comp = nullptr;
    for (Component *Candidate : *Sch->a_Components) {
      if (Candidate->Name == Update.componentName) {
        Comp = Candidate;
        break;
      }
    }
    if(!Comp)
      continue; // cannot happen: the plan matched this component
    Property *Prop = Comp->getProperty(Update.propertyName);
    if(Prop) {
      Prop->Value = Update.newValue;
      ++applied;
    }
  }
  if(applied > 0) {
    Sch->setChanged(true, true);
    Sch->viewport()->update(); // redraw the changed property texts
  }

  statusBar()->showMessage(tr("Ready."));
  statusBar()->showMessage(tr("Updated %1 of %2 planned value(s), %3 "
                              "element(s) not matched")
                               .arg(applied)
                               .arg(plan.updates.size())
                               .arg(plan.unmatched.size()),
                           5000);
  reportBox(tr("Применено %1 из %2 запланированных значений.\n"
               "Не сопоставлено элементов: %3; документ ещё не сохранён.")
                .arg(applied)
                .arg(plan.updates.size())
                .arg(plan.unmatched.size()));
}

// --------------------------------------------------------------
// File -> Import AltAWR canonical schematic...
// The readable import: an AltAWR canonical JSON document becomes a NEW
// schematic page. The layout travels through the canonical presentation
// when it covers the circuit (the AWR COM position export fills it in);
// otherwise the deterministic topological layout spreads the circuit from
// the ports. The built page is written next to the document (a distinct
// <name>.sch; re-import overwrites it) and opened in a new tab; a missing
// document name falls back to the file's base name in the heading.
void QucsApp::slotAltawrImportCanonicalSchematic()
{
#if ALTAWR_BRIDGE
  const QString title = tr("Импорт канонической схемы AltAWR...");

  QString fileName = QFileDialog::getOpenFileName(this, title,
      lastDirOpenSave.isEmpty() ? QString(QDir::homePath()) : lastDirOpenSave,
      tr("AltAWR canonical JSON (*.json);;All files (*)"));
  if(fileName.isEmpty())
    return;

  QFile file(fileName);
  if(!file.open(QIODevice::ReadOnly)) {
    QMessageBox::warning(this, title,
        tr("Cannot open %1: %2").arg(QDir::toNativeSeparators(fileName),
                                     file.errorString()));
    return;
  }
  const QString jsonText = QString::fromUtf8(file.readAll());

  // The canonical project member (W-O): parsed up front like the patched
  // import does — a malformed member aborts before anything is written.
  AltawrCanonicalProject project;
  bool projectPresent = false;
  QString projectParseError;
  if(!altawrParseCanonicalProject(jsonText, &project, &projectPresent,
                                  &projectParseError)) {
    QMessageBox::warning(this, title, projectParseError);
    return;
  }

  QString schText;
  AltawrLayoutReport report;
  QString error;
  if(!altawrBuildCanonicalSchematicText(jsonText, &schText, &report,
                                        &error)) {
    QMessageBox::warning(this, title, error);
    return;
  }

  // <name>.sch next to the document; a trailing ".altawr" is dropped
  // (Filt6resT2.mean.clean.altawr.json -> Filt6resT2.mean.clean.sch).
  const QFileInfo info(fileName);
  QString base = info.completeBaseName();
  if(base.endsWith(QStringLiteral(".altawr")))
    base.chop(QStringLiteral(".altawr").length());
  const QString schPath = info.absolutePath() + QDir::separator() + base +
                          QStringLiteral(".sch");

  // The sidecar association: the built page carries the canonical JSON
  // file name in one <AltawrCanonical> property line (the qucs Properties
  // block; restored by loadProperties on every open, kept by saveDocument)
  // — the Simulate engine route resolves it against the page directory
  // and evaluates the certified document in-process.
  QString pageText, sidecarError;
  if(!altawrInjectSidecarProperty(schText, info.fileName(), &pageText,
                                  &sidecarError)) {
    QMessageBox::warning(this, title, sidecarError);
    return;
  }

  QFile out(schPath);
  if(!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    QMessageBox::warning(this, title,
        tr("Cannot write %1: %2").arg(QDir::toNativeSeparators(schPath),
                                      out.errorString()));
    return;
  }
  const QByteArray data = pageText.toUtf8();
  if(out.write(data) != data.size()) {
    QMessageBox::warning(this, title,
        tr("Cannot write %1: %2").arg(QDir::toNativeSeparators(schPath),
                                      out.errorString()));
    return;
  }
  out.close(); // the page is read back below; the write must be complete

  // Open the built page in a new tab (the gotoPage open pattern).
  const int previous = DocumentTab->currentIndex();
  Schematic *d = new Schematic(this, schPath);
  const int index = DocumentTab->addTab(
      d, QPixmap(":/bitmaps/empty.xpm"), QFileInfo(schPath).fileName());
  DocumentTab->setCurrentIndex(index);
  if(!d->load()) {
    // load() already showed the error box; keep the tab closed (the tab
    // must go BEFORE the document object, not after it)
    DocumentTab->removeTab(index);
    delete d;
    DocumentTab->setCurrentIndex(previous);
    return;
  }
  d->setChanged(false, false);

  // The UX parity of the readable import: the fresh page is a canonical
  // AltAWR page (the certified evaluation stays on the AltAWR engine
  // route) and fits the window on open — the auto-fit is armed BEFORE the
  // tab realizes, so the first resize event refits against the real
  // viewport (load() already ran showAll() against the default tiny one);
  // the queued refit covers the no-resize corner case.
  d->setIsAltawrImported(true);
  d->setAltawrCanonical(info.fileName()); // the in-memory sidecar of the
                                          // property line the page carries
  // The project-tree rows restore this page on demand even after the tab
  // is closed (acceptance wave 2): remember the absolute path.
  if(!altawrCanonicalPagePaths.contains(schPath))
    altawrCanonicalPagePaths.append(schPath);
  // The kill-recovery offer: the imported page is the one an interrupted
  // canonical run writes its checkpoint next to — after a kill + restart
  // the re-import must offer the continuation (acceptance 13.1). Queued to
  // the event loop: the import finishes its restore first, the offer (and
  // its Continue flow) never re-enters the import mid-way.
  QPointer<Schematic> offerPage = d;
  QTimer::singleShot(0, this, [this, offerPage, schPath]() {
    if(offerPage == nullptr) return;
    altawrOfferCheckpointResume(schPath);
  });
  d->setAutoFitView(altawrImportAutoFitDefault());
  QPointer<Schematic> fitPage = d;
  QTimer::singleShot(0, this, [fitPage]() {
    if(fitPage && fitPage->getAutoFitView())
      fitPage->showAll();
  });

  // W-O wiring (the patched import's parity): the canonical project member
  // restores the named graph windows (one Data Display page per '#' name
  // prefix; graphs with empty axes/traces restore as their named empty
  // frames) and populates the project tree dock.
  QStringList restoredPages;
  if(projectPresent && !project.graphs.isEmpty()) {
    QString restoreError;
    if(!altawrRestoreProjectPages(schPath, project, &restoredPages,
                                  &restoreError)) {
      QMessageBox::warning(this, title, restoreError);
      return;
    }
  }

  // The import report (the details carry the placeholder/skip lists).
  const QString route = report.layoutFromCanonical
                            ? tr("каноническая раскладка")
                            : tr("авто-раскладка (детерминированная, от портов)");
  QString details;
  if(report.layoutFromCanonical)
    details += tr("раскладка: канонические координаты представления") +
               QLatin1Char('\n');
  else
    details += tr("раскладка: детерминированная топологическая "
                  "авто-раскладка (глубина BFS от портов = столбец)") +
               QLatin1Char('\n');
  details += tr("элементов: %1, портов: %2, земель: %3, сегментов проводов: %4")
                 .arg(report.componentsPlaced)
                 .arg(report.portsPlaced)
                 .arg(report.groundsPlaced)
                 .arg(report.wiresDrawn) +
             QLatin1Char('\n');
  for(const QString& id : report.placeholders)
    details += tr("секция SPfile только для отображения: %1 "
                  "(сертифицированный расчёт rccoax остаётся на "
                  "каноническом маршруте)").arg(id) +
               QLatin1Char('\n');
  for(const QString& line : report.skipped)
    details += line + QLatin1Char('\n');

  // The project tree dock and the restored graph windows go live BEFORE
  // the report box (the patched import's order): the dock mirrors the
  // canonical "project" member even when it carries no graphs. The Global
  // Equations section (import-editability) lists the canonical variables
  // and equations; double-clicking it opens the variables editor.
  if(projectPresent) {
    // setProject CLEARS the tree, so the Global Equations section goes in
    // AFTER it (the order here is load-bearing).
    altawrShowProjectTree(project);
    QList<QPair<QString, QString>> variables, equations;
    QString rowsError;
    if(altawrParseVariablesEquations(jsonText, &variables, &equations,
                                     &rowsError))
      altawrProjectDock->setGlobalEquations(variables, equations);
  }
  for(const QString& page : restoredPages) {
    details += tr("restored graph window page: %1.dpl").arg(page) +
               QLatin1Char('\n');
    slotChangePage(schPath, page + QStringLiteral(".dpl"));
  }

  // The import report is a JOURNAL PANEL, not a modal (the acceptance
  // 2.2 criterion: "report — a tab/panel, not a modal"): the summary goes
  // to the status line and every detail line lands in the AltAWR journal
  // tab (the never-modal surface, §17.3). The restored graph pages are
  // already on screen above the report — a modal box under them only
  // buried the result.
  altawrJournalMessage(tr("Import finished: %1 (route: %2)")
                           .arg(QDir::toNativeSeparators(schPath), route));
  const QStringList detailLines =
      details.trimmed().split(QLatin1Char('\n'), Qt::SkipEmptyParts);
  for (const QString& line : detailLines)
    altawrJournalMessage(line);
  statusBar()->showMessage(tr("Imported %1 element(s) from the canonical "
                              "document (%2)")
                               .arg(report.componentsPlaced)
                               .arg(route),
                           5000);
#else
  // no AltAWR support compiled in; the action itself is absent
#endif
}

// --------------------------------------------------------------
// The import-editability save path (the owner requirement: an imported
// project stays EDITABLE, and saving writes BOTH the AltAWR canonical JSON
// and -- through the worker -- a genuine .emp).
#if ALTAWR_BRIDGE

// The Ctrl+S hook: the just-saved page text regenerates the canonical
// sidecar; every other canonical member keeps its exact bytes. The .sch is
// never touched; every failure is a named journal line.
void QucsApp::altawrSyncSidecarAfterSave(Schematic* page)
{
  const QString schPath = page->getDocName();
  // A display page is never a sidecar carrier (defense in depth for the
  // save hook's .dpl guard): saving a .dpl journals nothing.
  if(schPath.endsWith(QStringLiteral(".dpl"), Qt::CaseInsensitive))
    return;
  QString sidecarPath, resolveError;
  if(!altawrResolveSidecarPath(schPath, page->getAltawrCanonical(),
                               &sidecarPath, &resolveError)) {
    altawrJournalMessage(tr("AltAWR save: %1").arg(resolveError));
    return;
  }
  QFile pageFile(schPath);
  if(!pageFile.open(QIODevice::ReadOnly)) {
    altawrJournalMessage(tr("AltAWR save: cannot reopen %1: %2")
                             .arg(schPath, pageFile.errorString()));
    return;
  }
  const QString pageText = QString::fromUtf8(pageFile.readAll());
  QFile sidecar(sidecarPath);
  if(!sidecar.open(QIODevice::ReadOnly)) {
    altawrJournalMessage(tr("AltAWR save: cannot open %1: %2")
                             .arg(sidecarPath, sidecar.errorString()));
    return;
  }
  const QString sidecarText = QString::fromUtf8(sidecar.readAll());

  QString newText, error;
  if(!altawrSyncCanonicalFromSchematicText(pageText, sidecarText, &newText,
                                           &error)) {
    altawrJournalMessage(tr("AltAWR save: the canonical document was not "
                            "updated: %1").arg(error));
    statusBar()->showMessage(tr("AltAWR: canonical not updated (see the "
                                "journal)"), 10000);
    return;
  }
  QFile out(sidecarPath);
  if(!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    altawrJournalMessage(tr("AltAWR save: cannot write %1: %2")
                             .arg(sidecarPath, out.errorString()));
    return;
  }
  const QByteArray data = newText.toUtf8();
  if(out.write(data) != data.size()) {
    altawrJournalMessage(tr("AltAWR save: cannot write %1: %2")
                             .arg(sidecarPath, out.errorString()));
    return;
  }
  const QString name = QFileInfo(sidecarPath).fileName();
  altawrJournalMessage(tr("AltAWR save: %1 updated (%2 bytes)")
                           .arg(name).arg(data.size()));
  statusBar()->showMessage(tr("AltAWR: %1 updated").arg(name), 10000);
}

// The canonical text of the current page: a sidecar page syncs (the same
// merge the Ctrl+S path runs), a native page saves and runs the certified
// bridge export on the saved file.
bool QucsApp::altawrCanonicalTextForPage(Schematic* page,
                                         QString* canonicalText,
                                         QString* sidecarPath, QString* error)
{
  if(!page->getAltawrCanonical().isEmpty()) {
    const QString schPath = page->getDocName();
    QString resolved, resolveError;
    if(!altawrResolveSidecarPath(schPath, page->getAltawrCanonical(),
                                 &resolved, &resolveError)) {
      *error = resolveError;
      return false;
    }
    QFile sidecar(resolved);
    if(!sidecar.open(QIODevice::ReadOnly)) {
      *error = tr("cannot open %1: %2").arg(resolved, sidecar.errorString());
      return false;
    }
    const QString sidecarText = QString::fromUtf8(sidecar.readAll());
    QFile pageFile(schPath);
    if(!pageFile.open(QIODevice::ReadOnly)) {
      *error = tr("cannot open %1: %2").arg(schPath, pageFile.errorString());
      return false;
    }
    *sidecarPath = resolved;
    return altawrSyncCanonicalFromSchematicText(
        QString::fromUtf8(pageFile.readAll()), sidecarText, canonicalText,
        error);
  }
  // A native page: the saved file through the certified bridge export.
  if(page->save() < 0) {
    *error = tr("the document cannot be saved");
    return false;
  }
  QTemporaryFile temp;
  temp.setAutoRemove(true);
  if(!temp.open()) {
    *error = tr("cannot create a temporary file: %1").arg(temp.errorString());
    return false;
  }
  const QString tempPath = temp.fileName();
  temp.close();
  const QString exportError =
      altawrBridgeExportCanonicalJson(page->getDocName(), tempPath);
  if(!exportError.isEmpty()) {
    *error = exportError;
    return false;
  }
  QFile exported(tempPath);
  if(!exported.open(QIODevice::ReadOnly)) {
    *error = tr("cannot read %1: %2").arg(tempPath, exported.errorString());
    return false;
  }
  *canonicalText = QString::fromUtf8(exported.readAll());
  *sidecarPath = QString();
  return true;
}

// Save as -> AltAWR project: the canonical JSON of the current page to a
// chosen path. The confirmation is the status line, never a modal.
void QucsApp::slotAltawrSaveCanonicalAs()
{
  QucsDoc *Doc = getDoc();
  Schematic *Sch = dynamic_cast<Schematic*>(Doc);
  if(!Sch) {
    // Named, never silent (the acceptance Save-as evidence must be able to
    // answer "what happened" from the journal for every early exit).
    altawrJournalMessage(tr("AltAWR save as: the current document is not a "
                            "schematic; nothing to save"));
    statusBar()->showMessage(tr("AltAWR: the project was not saved (see the "
                                "journal)"), 10000);
    return;
  }
  slotHideEdit();

  QString canonicalText, sidecarPath, error;
  if(!altawrCanonicalTextForPage(Sch, &canonicalText, &sidecarPath, &error)) {
    altawrJournalMessage(tr("AltAWR save as: %1").arg(error));
    statusBar()->showMessage(tr("AltAWR: the project was not saved (see the "
                                "journal)"), 10000);
    return;
  }
  const QFileInfo pageInfo(Sch->getDocName());
  const QString suggested =
      pageInfo.completeBaseName() + QStringLiteral(".altawr.json");
  // The non-native dialog: the Qt widget dialog is deterministic for
  // automation and identical across platforms (the native Windows save
  // dialog was the flaky detect surface of the acceptance Save-as stage).
  const QString chosen = QFileDialog::getSaveFileName(
      this, tr("Сохранить как проект AltAWR"),
      pageInfo.absolutePath() + QDir::separator() + suggested,
      tr("AltAWR canonical project (*.json)"), nullptr,
      QFileDialog::DontUseNativeDialog);
  if(chosen.isEmpty()) {
    altawrJournalMessage(tr("AltAWR save as: cancelled by the user; nothing "
                            "written"));
    return;
  }

  QFile out(chosen);
  if(!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    altawrJournalMessage(tr("AltAWR save as: cannot write %1: %2")
                             .arg(QDir::toNativeSeparators(chosen),
                                  out.errorString()));
    return;
  }
  const QByteArray data = canonicalText.toUtf8();
  if(out.write(data) != data.size()) {
    altawrJournalMessage(tr("AltAWR save as: cannot write %1: %2")
                             .arg(QDir::toNativeSeparators(chosen),
                                  out.errorString()));
    return;
  }
  altawrJournalMessage(tr("AltAWR: the project is saved to %1 (%2 bytes)")
                           .arg(QDir::toNativeSeparators(chosen))
                           .arg(data.size()));
  statusBar()->showMessage(tr("AltAWR: the project is saved to %1")
                               .arg(QDir::toNativeSeparators(chosen)),
                           10000);
}

// Save as -> AWR project (.emp): the canonical through the worker's
// EMP_EXPORT job. Named journal lines for the steps; ONE clear message
// when the worker is unreachable; nothing is written on failure.
void QucsApp::slotAltawrSaveEmpAs()
{
  QucsDoc *Doc = getDoc();
  Schematic *Sch = dynamic_cast<Schematic*>(Doc);
  if(!Sch) return;
  slotHideEdit();

  QString canonicalText, sidecarPath, error;
  if(!altawrCanonicalTextForPage(Sch, &canonicalText, &sidecarPath, &error)) {
    altawrJournalMessage(tr("AltAWR .emp: %1").arg(error));
    statusBar()->showMessage(tr("AltAWR: the .emp was not produced (see the "
                                "journal)"), 10000);
    return;
  }

  const QFileInfo pageInfo(Sch->getDocName());
  AltawrEmpDialog dialog(pageInfo.completeBaseName() +
                         QStringLiteral(".emp"), this);
  if(dialog.exec() != QDialog::Accepted) return;
  const QString endpoint = dialog.endpoint();
  const QString outputName = dialog.outputName().isEmpty()
                                 ? pageInfo.completeBaseName() +
                                       QStringLiteral(".emp")
                                 : dialog.outputName();
  if(endpoint.isEmpty()) {
    // The no-worker branch (acceptance 8.3, P2): one clear message, no
    // crash, nothing written.
    const QString message = tr("Экспорт .emp требует AWRDE-воркера. Задайте "
                               "адрес воркера (host:port) в диалоге — "
                               "воркер должен быть запущен с "
                               "--emp-export-cmd (см. "
                               "tools/emp_export/README-worker.md).");
    altawrJournalMessage(tr("AltAWR .emp: %1").arg(message));
    statusBar()->showMessage(message, 15000);
    return;
  }
  _settings::Get().setItem(QStringLiteral("altawrEmpWorkerEndpoint"),
                           endpoint);

  // The flight on a worker thread (a dead worker takes the connect/recv
  // timeout); the Cancel closes the interest window: the outcome of a
  // cancelled flight is discarded (the .emp is never written).
  auto cancelled = std::make_shared<std::atomic<bool>>(false);
  struct FlightResult {
    bool ok = false;
    QString fileName;
    QByteArray bytes;
    QString failure;
  };
  auto result = std::make_shared<FlightResult>();

  QProgressDialog* progress =
      new QProgressDialog(tr("Экспорт через AWRDE-воркер %1...")
                               .arg(endpoint),
                          tr("Отмена"), 0, 0, this);
  progress->setWindowTitle(tr("Сохранить как проект AWR (.emp)"));
  progress->setWindowModality(Qt::WindowModal);
  progress->setMinimumDuration(0);
  connect(progress, &QProgressDialog::canceled, this,
          [cancelled]() { cancelled->store(true); });

  altawrJournalMessage(tr("AltAWR .emp: the canonical (%1 bytes) goes to the "
                          "worker %2")
                           .arg(canonicalText.size()).arg(endpoint));
  QThread* thread = QThread::create([cancelled, result, endpoint,
                                     canonicalText, outputName]() {
    Q_UNUSED(outputName);
    try {
      altawr::remote::EmpExportClient client(
          altawr::remote::Endpoint::parse(endpoint.toStdString()));
      const altawr::remote::EmpExportOutcome outcome =
          client.run(canonicalText.toStdString(), outputName.toStdString());
      result->ok = outcome.status == altawr::remote::EmpExportStatus::ok;
      result->fileName = QString::fromStdString(outcome.file_name);
      result->bytes = QByteArray(outcome.emp_bytes.data(),
                                 static_cast<qsizetype>(
                                     outcome.emp_bytes.size()));
      result->failure = QString::fromStdString(outcome.error_message);
    } catch(const std::exception& e) {
      result->ok = false;
      result->failure = QString::fromUtf8(e.what());
    }
  });
  connect(thread, &QThread::finished, thread, &QObject::deleteLater);
  connect(thread, &QThread::finished, this,
          [this, cancelled, result, progress, outputName, pageInfo]() {
            progress->reset();
            progress->deleteLater();
            if(cancelled->load()) {
              altawrJournalMessage(tr("AltAWR .emp: canceled; nothing is "
                                      "written"));
              return;
            }
            if(!result->ok) {
              // ONE clear Russian message (the journal carries the same).
              altawrJournalMessage(tr("AltAWR .emp: %1").arg(result->failure));
              statusBar()->showMessage(
                  tr("Экспорт .emp не выполнен: %1").arg(result->failure),
                  15000);
              return;
            }
            const QString target =
                pageInfo.absolutePath() + QDir::separator() + outputName;
            QFile out(target);
            if(!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
              altawrJournalMessage(tr("AltAWR .emp: cannot write %1: %2")
                                       .arg(QDir::toNativeSeparators(target),
                                            out.errorString()));
              return;
            }
            if(out.write(result->bytes) != result->bytes.size()) {
              altawrJournalMessage(tr("AltAWR .emp: cannot write %1: %2")
                                       .arg(QDir::toNativeSeparators(target),
                                            out.errorString()));
              return;
            }
            altawrJournalMessage(
                tr("AltAWR .emp: the genuine .emp is saved to %1 (%2 bytes, "
                   "worker file %3)")
                    .arg(QDir::toNativeSeparators(target))
                    .arg(result->bytes.size()).arg(result->fileName));
            statusBar()->showMessage(
                tr("AltAWR: .emp сохранён: %1")
                    .arg(QDir::toNativeSeparators(target)), 15000);
          });
  thread->start();
  progress->exec();
}

// The variables editor Apply: the certified validation + re-resolution,
// the sidecar write, the page value refresh.
bool QucsApp::altawrApplyVariablesEditToPage(
    Schematic* page, const QList<AltawrVariableEdit>& vars,
    const QList<AltawrVariableEdit>& eqns, QString* newCanonicalText,
    QString* error)
{
  const QString schPath = page->getDocName();
  QString resolved, resolveError;
  if(!altawrResolveSidecarPath(schPath, page->getAltawrCanonical(),
                               &resolved, &resolveError)) {
    *error = resolveError;
    return false;
  }
  QFile sidecar(resolved);
  if(!sidecar.open(QIODevice::ReadOnly)) {
    *error = tr("cannot open %1: %2").arg(resolved, sidecar.errorString());
    return false;
  }
  const QString sidecarText = QString::fromUtf8(sidecar.readAll());

  QString newText, applyError;
  if(!altawrApplyVariablesEdit(sidecarText, vars, eqns, &newText,
                               &applyError)) {
    *error = applyError;
    return false;
  }
  QFile out(resolved);
  if(!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    *error = tr("cannot write %1: %2").arg(resolved, out.errorString());
    return false;
  }
  const QByteArray data = newText.toUtf8();
  if(out.write(data) != data.size()) {
    *error = tr("cannot write %1: %2").arg(resolved, out.errorString());
    return false;
  }
  *newCanonicalText = newText;
  altawrRefreshPageValues(page);
  altawrJournalMessage(tr("AltAWR variables: %1 updated (%2 bytes)")
                           .arg(QFileInfo(resolved).fileName())
                           .arg(data.size()));
  return true;
}

// The visible dependent values: the expression-driven property texts of the
// open page follow the canonical display entries (acceptance 10.11).
void QucsApp::altawrRefreshPageValues(Schematic* page)
{
  QString resolved, resolveError;
  if(!altawrResolveSidecarPath(page->getDocName(), page->getAltawrCanonical(),
                               &resolved, &resolveError))
    return;
  QFile sidecar(resolved);
  if(!sidecar.open(QIODevice::ReadOnly)) return;
  const QString jsonText = QString::fromUtf8(sidecar.readAll());

  // id -> (parameter -> display text) of the expression-driven parameters.
  QJsonParseError parseError;
  const QJsonDocument document =
      QJsonDocument::fromJson(jsonText.toUtf8(), &parseError);
  if(parseError.error != QJsonParseError::NoError || !document.isObject())
    return;
  std::map<QString, std::map<QString, QString>> driven; // id -> param -> text
  const QJsonArray elements = document.object()
                                  .value(QStringLiteral("circuit"))
                                  .toObject()
                                  .value(QStringLiteral("elements"))
                                  .toArray();
  for(const QJsonValue& v : elements) {
    const QJsonObject o = v.toObject();
    const QString id = o.value(QStringLiteral("id")).toString();
    std::map<QString, QString> displayOf; // parameter -> display text
    std::set<QString> drivenNames;
    for(const QJsonValue& pv : o.value(QStringLiteral("parameters")).toArray()) {
      const QJsonObject p = pv.toObject();
      const QJsonObject value = p.value(QStringLiteral("value")).toObject();
      const QString name = p.value(QStringLiteral("name")).toString();
      const QString type = value.value(QStringLiteral("type")).toString();
      if(type == QLatin1String("text")) {
        displayOf[name] = value.value(QStringLiteral("value")).toString();
        continue;
      }
      const double number = value.value(QStringLiteral("value")).toDouble();
      const QString unit = value.value(QStringLiteral("unit")).toString();
      displayOf[name] = QString::number(number, 'g', 15) +
                        (unit.isEmpty() || unit == QLatin1String("none")
                             ? QString()
                             : QLatin1Char(' ') + unit);
    }
    for(const QJsonValue& mv :
        o.value(QStringLiteral("parameter_metadata")).toArray()) {
      const QJsonObject m = mv.toObject();
      if(m.value(QStringLiteral("expression")).isUndefined()) continue;
      const QString name = m.value(QStringLiteral("name")).toString();
      const QJsonObject display =
          m.value(QStringLiteral("display")).toObject();
      const double number =
          display.value(QStringLiteral("value")).toDouble();
      const QString unit = display.value(QStringLiteral("unit")).toString();
      drivenNames.insert(name);
      // The property text must parse by the certified .sch reader on the next
      // save: the AWR display literal (OH, MM) is spelled in the canonical
      // unit grammar here (final acceptance 10-D2: every save after a
      // variables edit failed its page re-read on "OH").
      displayOf[name] = QString::number(number, 'g', 15) +
                        (unit.isEmpty() ? QString()
                                        : QLatin1Char(' ') +
                                              altawrCanonicalUnitSpelling(unit));
    }
    for(const QString& name : drivenNames) {
      const QString text = displayOf[name];
      if(!text.isEmpty()) driven[id][name] = text;
    }
  }
  if(driven.empty()) return;

  bool touched = false;
  for(Component *Comp : *page->a_Components) {
    const auto elementDriven = driven.find(Comp->Name);
    if(elementDriven == driven.end()) continue;
    for(const auto& entry : elementDriven->second) {
      Property* prop = Comp->getProperty(entry.first);
      if(prop == nullptr) continue;
      if(prop->Value != entry.second) {
        prop->Value = entry.second;
        touched = true;
      }
    }
  }
  if(touched) {
    page->setChanged(true, true);
    page->viewport()->update();
  }
}

// The global variables editor (the project tree's Global Equations node).
void QucsApp::slotAltawrEditVariables()
{
  QucsDoc *Doc = getDoc();
  Schematic *Sch = dynamic_cast<Schematic*>(Doc);
  if(!Sch) return;
  if(Sch->getAltawrCanonical().isEmpty()) {
    statusBar()->showMessage(tr("AltAWR: the page carries no canonical "
                                "document"), 10000);
    return;
  }
  QString resolved, resolveError;
  if(!altawrResolveSidecarPath(Sch->getDocName(), Sch->getAltawrCanonical(),
                               &resolved, &resolveError)) {
    altawrJournalMessage(resolveError);
    return;
  }
  QFile sidecar(resolved);
  if(!sidecar.open(QIODevice::ReadOnly)) {
    altawrJournalMessage(tr("cannot open %1: %2")
                             .arg(resolved, sidecar.errorString()));
    return;
  }
  const QString initial = QString::fromUtf8(sidecar.readAll());

  AltawrVariablesDialog* dialog = new AltawrVariablesDialog(this);
  dialog->setAttribute(Qt::WA_DeleteOnClose);
  dialog->loadFrom(initial, true);
  connect(dialog, &AltawrVariablesDialog::applyRequested, this,
          [this, Sch, dialog](const QList<AltawrVariableEdit>& vars,
                              const QList<AltawrVariableEdit>& eqns) {
            QString newText, error;
            if(!altawrApplyVariablesEditToPage(Sch, vars, eqns, &newText,
                                               &error)) {
              altawrJournalMessage(tr("AltAWR variables: %1").arg(error));
              dialog->showError(error);
              return;
            }
            dialog->loadFrom(newText, false);
          });
  connect(dialog, &AltawrVariablesDialog::revertRequested, this,
          [this, Sch, dialog, resolved]() {
            QFile out(resolved);
            if(!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
              dialog->showError(tr("cannot write %1: %2")
                                    .arg(resolved, out.errorString()));
              return;
            }
            const QByteArray data = dialog->snapshot().toUtf8();
            if(out.write(data) != data.size()) {
              dialog->showError(tr("cannot write %1: %2")
                                    .arg(resolved, out.errorString()));
              return;
            }
            altawrRefreshPageValues(Sch);
            altawrJournalMessage(tr("AltAWR variables: the snapshot is "
                                    "restored"));
            dialog->loadFrom(dialog->snapshot(), false);
          });
  dialog->show();
}
#endif // ALTAWR_BRIDGE

// --------------------------------------------------------------
// File -> Run AltAWR optimization / Continue AltAWR optimization
// One-click export -> in-process optimize -> import-back: saves the current
// document (the export reflects the current state), runs the pre-flight
// (one .SP grid + Opt-marked parameters), collects the goal/algorithm inputs
// in the code-built dialog, and runs the altawr e2e chain in a worker thread
// (the modal progress dialog offers the cooperative Stop button). The best
// point found so far is applied even to a stopped run; a stopped or
// budget-terminated run writes a checkpoint next to the schematic that
// "Continue AltAWR optimization..." resumes warm-started. A failure anywhere
// leaves the schematic untouched and reports a named error.
namespace {

// The unclosable modal progress dialog of an in-flight run: a status label
// plus the Stop button. Close/Escape route through QucsApp::eventFilter into
// the cooperative Stop request, so the dialog only ever closes when the
// worker thread has finished.
QDialog* altawrMakeProgressDialog(QucsApp* app, QLabel** labelOut,
                                  QPushButton** stopOut)
{
  QDialog* dialog = new QDialog(app);
  dialog->setObjectName(QStringLiteral("altawrRunProgressDialog"));
  dialog->setWindowTitle(QucsApp::tr("Выполняется оптимизация AltAWR"));
  dialog->setModal(true);
  dialog->setWindowFlag(Qt::WindowCloseButtonHint, false);
  QVBoxLayout* layout = new QVBoxLayout(dialog);
  QLabel* label =
      new QLabel(QucsApp::tr("Выполняется оптимизация AltAWR..."), dialog);
  label->setObjectName(QStringLiteral("altawrRunProgressLabel"));
  layout->addWidget(label);
  QPushButton* stop = new QPushButton(QucsApp::tr("Стоп"), dialog);
  stop->setObjectName(QStringLiteral("altawrRunStopButton"));
  layout->addWidget(stop);
  layout->addStretch(1);
  *labelOut = label;
  *stopOut = stop;
  return dialog;
}

// The outcome of altawrRunAsync.
enum class AltawrRunExit {
  Completed,   // the worker finished while the progress dialog was open;
               // onSettled has run before the call returns
  StopDraining // the Stop click closed the dialog; the worker is finishing
               // its current barrier in the background and onSettled runs
               // queued when it has (the caller returns to the event loop)
};

// Runs altawrRunOptimization in a worker thread. The modal progress dialog
// keeps the GUI responsive and offers the cooperative Stop button: clicking
// it asks the core to cancel between evaluations and CLOSES the dialog at
// once (the Stop <= 2 s contract of the canonical mode too — the core's
// only uncancellable granularity is the archipelago barrier, so the drain
// continues in the background while the GUI thread returns; the settle
// callback below delivers the report flow when the thread has finished).
// With live monitoring enabled (run-monitor extension) the non-modal live
// plot window opens before the run and receives the throttled snapshots of
// the monitoring feed through Qt queued connections; *liveOut carries it
// (null when monitoring is off — the zero-overhead default — and the
// caller then opens the plain results dialog at completion).
// onSettled(ok, error) runs exactly once on the GUI thread after the worker
// has finished and been joined (synchronously on the Completed path, queued
// on the StopDraining path); the altawrRunInFlight guard is cleared before
// it runs, so a settle handler may start another run.
AltawrRunExit altawrRunAsync(QucsApp* app, const AltawrRunoptRequest& request,
                             AltawrRunoptReport* report,
                             const std::function<void(bool, const QString&)>& onSettled,
                             QString* error,
                             AltawrMonitorDialog** liveOut = nullptr)
{
  const auto cancelled = std::make_shared<std::atomic_bool>(false);
  const auto ok = std::make_shared<bool>(false);
  const auto errorText = std::make_shared<QString>();
  QLabel* label = nullptr;
  QPushButton* stopButton = nullptr;
  QDialog* progress = altawrMakeProgressDialog(app, &label, &stopButton);
  app->altawrProgressDialog = progress;
  // The live monitor window of an enabled monitoring setup; kept alive
  // through the run (delete-on-close, parented to the app).
  AltawrMonitorDialog* live = nullptr;
  // Fixwave A (6-D7): the worker never holds the dialog pointer itself; it
  // holds this gate, whose pointer the dialog's destructor clears under the
  // gate's lock, so a publish can never run on a destroyed window.
  std::shared_ptr<AltawrMonitorDialog::SinkGate> liveGate;
  if(request.monitor.enabled &&
     altawrValidateMonitorSetup(request.monitor, error)) {
    live = new AltawrMonitorDialog(request.monitor, request.goals,
                                   request.gridStartHz, request.gridStopHz,
                                   app);
    liveGate = std::make_shared<AltawrMonitorDialog::SinkGate>();
    live->setSinkGate(liveGate);
    // The live project-graphs publisher (the live project-graphs slice,
    // qucs_s nb/varopt-run-dialog): every snapshot the live window draws
    // also refreshes the open display pages' live datasets (the current
    // best's S response under the pages' own trace variable names), so the
    // PROJECT graphs bound to those datasets move during the run. The
    // connection is queued-in-thread (both sides live on the GUI thread;
    // the dialog emits from applySnapshot on the GUI thread).
    if(!request.canonicalDocumentPath.isEmpty() ||
       !request.schematicPath.isEmpty()) {
      QObject::connect(
          live, &AltawrMonitorDialog::snapshotPublished, app,
          [app, schematicPath = request.schematicPath](
              const AltawrMonitorSnapshot& snapshot) {
            app->altawrLiveProjectPageUpdate(schematicPath, snapshot);
          });
    }
    live->show();
  }
  if(liveOut != nullptr) {
    *liveOut = live;
  }
  const std::shared_ptr<AltawrMonitorDialog::SinkGate> liveGateForThread =
      liveGate;
  QThread* thread = QThread::create(
      [cancelled, ok, errorText, request, report, liveGateForThread]() {
        AltawrMonitorSink sink;
        if(liveGateForThread != nullptr) {
          // Through the gate (never a raw dialog pointer from the worker):
          // publishThrough locks, checks the pointer, and queues.
          sink = [liveGateForThread](const AltawrMonitorSnapshot& snapshot) {
            AltawrMonitorDialog::publishThrough(liveGateForThread, snapshot);
          };
        }
        *ok = altawrRunOptimization(request, report, errorText.get(),
            [cancelled]() {
              return cancelled->load(std::memory_order_relaxed);
            },
            sink);
      });
  QObject::connect(stopButton, &QPushButton::clicked, progress,
                   [cancelled, label, progress, app]() {
                     cancelled->store(true, std::memory_order_relaxed);
                     label->setText(
                         QucsApp::tr("Остановка: прогон завершается после "
                                     "текущего барьера (окно закрыто; отчёт "
                                     "появится автоматически)..."));
                     // The Stop latency contract (acceptance 6-D3, <= 2 s
                     // in the canonical mode too): the window CLOSES at the
                     // click; the worker drains the current archipelago
                     // barrier (its one uncancellable granularity) in the
                     // background, the checkpoint stays written by the
                     // core's kill-safe refresh, and onSettled — the report
                     // flow — runs queued when the thread has finished. The
                     // altawrRunInFlight guard keeps a second run from
                     // starting while the drain completes.
                     app->altawrProgressDialog = nullptr;
                     progress->accept();
                   });
  // The settle path: run once, on the GUI thread, after the worker thread
  // has FINISHED and been joined — either right after exec() (the run
  // completed while the dialog was open) or queued from the drain path.
  const auto settle = [app, thread, progress, ok, errorText, onSettled,
                       liveGuard = QPointer<AltawrMonitorDialog>(live)]() {
    thread->wait();
    // The worker is joined: the live window may be closed again from here
    // on (the 6-D7 contract). showFinalResults sets the same flag for a
    // successful run; a failed run closes the window right after this.
    if(liveGuard != nullptr) liveGuard->setWorkerFinished();
    app->altawrProgressDialog = nullptr;
    delete thread;
    delete progress;
    const bool runOk = *ok;
    const QString runError = *errorText;
    app->altawrRunInFlight = false;
    app->altawrUpdateContinueAction();
    if(onSettled) onSettled(runOk, runError);
  };
  QObject::connect(thread, &QThread::finished, progress,
                   [progress]() { progress->done(QDialog::Accepted); },
                   Qt::QueuedConnection);
  app->altawrRunInFlight = true;
  thread->start();
  progress->exec(); // returns: the worker's queued done() OR the Stop accept
  if(thread->isRunning()) {
    // The Stop path: the worker is still draining its current barrier.
    // Hand the settle over to the (queued) thread-finished signal and let
    // the GUI thread return to the event loop NOW.
    QObject::connect(thread, &QThread::finished, app, settle,
                     Qt::QueuedConnection);
    // An app quit during the drain: request the cooperative cancel and
    // wait for the barrier (a destroyed-but-running QThread would abort
    // the process at exit).
    QObject::connect(qApp, &QCoreApplication::aboutToQuit, app,
                     [cancelled, thread]() {
                       cancelled->store(true, std::memory_order_relaxed);
                       if(thread->isRunning()) thread->wait();
                     });
    return AltawrRunExit::StopDraining;
  }
  settle();
  return AltawrRunExit::Completed;
}

// Applies the import-back plan to the live components (no second
// confirmation; the run was requested explicitly). Returns the applied
// count.
int altawrApplyPlan(Schematic* Sch, const AltawrRunoptReport& report)
{
  int applied = 0;
  for (const AltawrRunoptChange &Change : report.changes) {
    Component *Comp = nullptr;
    for (Component *Candidate : *Sch->a_Components) {
      if (Candidate->Name == Change.componentName) {
        Comp = Candidate;
        break;
      }
    }
    if(!Comp)
      continue; // cannot happen: the plan matched this component
    Property *Prop = Comp->getProperty(Change.propertyName);
    if(Prop) {
      Prop->Value = Change.newValue;
      ++applied;
    }
  }
  if(applied > 0) {
    Sch->setChanged(true, true);
    Sch->viewport()->update(); // redraw the changed property texts
  }
  return applied;
}

// The shared tail of Run and Continue: the truth gate of the finished run
// (a "library_error" termination or a best point worse than the start is a
// failure — reported with the critical styling and NEVER applied to the
// schematic), the checkpoint lifecycle of the finished run
// (stopped/budget-terminated writes or refreshes the checkpoint, any other
// termination completes and clears one), the applied plan (a failure
// applies nothing), and the report dialog. Returns false (with the dialog
// shown) when the checkpoint could not be written — the caller stops.
bool altawrFinishRun(QucsApp* app, Schematic* Sch, const QString& title,
                     const QString& schPath,
                     const AltawrRunoptPreflight& preflight,
                     const AltawrRunoptRequest& request,
                     const AltawrRunoptReport& report,
                     AltawrMonitorDialog* live = nullptr)
{
  const bool stopped = report.termination == QLatin1String("cancelled");
  const bool budget = report.termination == QLatin1String("budget_exhausted");
  // The variable-driven document mode (the A1 fix): the driven parameter
  // values of the patched document do not map onto the schematic's
  // component properties 1:1 and the checkpoint surface is the element
  // mode's (a Continue run re-runs the pre-flight against the schematic) —
  // the mode applies nothing to the schematic and writes no checkpoint;
  // the best point's canonical form was published next to the schematic
  // (altawr-run/<base>.patched.altawr.json) and the results live in the
  // results view / live window.
  const bool canonicalMode = !request.canonicalDocumentPath.isEmpty();
  // The truth gate (W-J2): the report's termination and costs decide the
  // outcome, not merely the absence of a cancellation. Two outcomes are
  // failures and are never dressed up as success nor applied to the
  // schematic:
  //  - "library_error": the optimizer library itself failed (the adapter
  //    maps every unrecognized NLopt result code, e.g. the Luksan NLOPT_FAILURE
  //    of the unscaled-SI-domain defect, onto it);
  //  - a best point WORSE than the evaluated start (bestCost > initialCost):
  //    the run never improved the nominals, so "cost X -> Y" with Y > X and
  //    an applied corner point would mask the failure (exactly what the W-J2
  //    reopen check showed the user).
  // The comparison mirrors the core's own e2e gates (altawr#107:
  // summary.best_cost <= summary.initial_cost,
  // summary.termination != "library_error").
  const bool libraryError =
      report.termination == QLatin1String("library_error");
  const bool worseThanStart = report.bestCost > report.initialCost;
  const bool failed = libraryError || worseThanStart;
  QString checkpointNote;
  if(canonicalMode) {
    // The kill-safe checkpoint surface (acceptance 13-D1/7-D2, core PR
    // #129): the core wrote the optstate checkpoint next to the schematic
    // for EVERY orderly termination of this run (stop, budget, completion,
    // failure — E2eConfig::optstate_out is wired for every GUI run now), so
    // a stopped/budget canonical run HAS a checkpoint and a completed or
    // failed one clears it, exactly the element-mode lifecycle.
    if(stopped || budget) {
      checkpointNote = QucsApp::tr(
          "Контрольная точка сохранена рядом со схемой.\n"
          "Продолжение: Файл -> Продолжить оптимизацию AltAWR...\n");
    } else {
      QFile::remove(altawrCheckpointPath(schPath)); // completed/failed: clear
    }
  } else if(stopped || budget) {
    QString checkpointError;
    if(!altawrWriteRunCheckpoint(schPath, request, preflight, report,
                                 report.priorEvaluations, &checkpointError)) {
      QMessageBox::warning(app, title, checkpointError);
      return false;
    }
    checkpointNote = QucsApp::tr(
        "Контрольная точка сохранена рядом со схемой.\n"
        "Продолжение: Файл -> Продолжить оптимизацию AltAWR...\n");
  } else {
    QFile::remove(altawrCheckpointPath(schPath)); // completed: clear one
  }
  app->altawrUpdateContinueAction();

  // A failed run changes nothing: the import-back plan is dropped, the
  // schematic stays exactly as it was before the run. The variable-driven
  // document mode has no import-back plan at all (see canonicalMode above).
  const int applied = (failed || canonicalMode)
      ? 0 : altawrApplyPlan(Sch, report);

  // The named journal line of EVERY terminal outcome (acceptance wave 2,
  // stage 6: a finished/stopped/failed run must name itself in the AltAWR
  // journal — the bare status line alone was the defect). The same
  // "AltAWR ..." journal style the save/import routes use; the modal
  // report box below stays the rich surface.
  if(failed) {
    app->altawrJournalMessage(
        QucsApp::tr("AltAWR run FAILED after %1 evaluation(s) "
                    "(termination: %2%3): cost %4 -> %5; nothing was "
                    "applied to the schematic")
            .arg(report.evaluations)
            .arg(report.termination,
                 report.terminationDetail.isEmpty()
                     ? QString()
                     : QStringLiteral(": ") + report.terminationDetail)
            .arg(QString::number(report.initialCost, 'g', 10),
                 QString::number(report.bestCost, 'g', 10)));
  } else if(stopped) {
    app->altawrJournalMessage(
        QucsApp::tr("AltAWR run stopped at %1 evaluation(s): cost %2 -> %3 "
                    "(%4 of %5 planned value(s) applied)")
            .arg(report.evaluations)
            .arg(QString::number(report.initialCost, 'g', 10),
                 QString::number(report.bestCost, 'g', 10))
            .arg(applied)
            .arg(report.changes.size()));
  } else {
    app->altawrJournalMessage(
        QucsApp::tr("AltAWR run finished: %1 evaluation(s), termination "
                    "%2, cost %3 -> %4 (%5 of %6 planned value(s) applied)")
            .arg(report.evaluations)
            .arg(report.termination)
            .arg(QString::number(report.initialCost, 'g', 10),
                 QString::number(report.bestCost, 'g', 10))
            .arg(applied)
            .arg(report.changes.size()));
  }

  QString details;
  details += QucsApp::tr("Движок: %1").arg(report.engine) + QLatin1Char('\n');
  details += QucsApp::tr("Алгоритм: %1").arg(report.algorithm) + QLatin1Char('\n');
  details += QucsApp::tr("Завершение: %1").arg(report.termination) + QLatin1Char('\n');
  if(!report.terminationDetail.isEmpty())
    details += QucsApp::tr("Детали завершения: %1").arg(report.terminationDetail) +
               QLatin1Char('\n');
  details += QucsApp::tr("Стоимость (начальная -> лучшая): %1 -> %2")
                 .arg(QString::number(report.initialCost, 'g', 10),
                      QString::number(report.bestCost, 'g', 10)) +
             QLatin1Char('\n');
  details += QucsApp::tr("Оценок: %1").arg(report.evaluations) + QLatin1Char('\n');
  if(report.priorEvaluations > 0)
    details += QucsApp::tr("Оценок накоплено (прошлые + этот прогон): %1 + %2 = %3")
                   .arg(report.priorEvaluations)
                   .arg(report.evaluations)
                   .arg(report.priorEvaluations + report.evaluations) +
               QLatin1Char('\n');
  int goalCostIndex = 0;
  for (const AltawrRunoptGoalCost &GoalCost : report.goalCosts) {
    ++goalCostIndex;
    details += QucsApp::tr("Цель %1 (%2, %3 при %4, вес %5): стоимость %6")
                   .arg(QString::number(goalCostIndex),
                        GoalCost.measurement, GoalCost.rule,
                        QString::number(GoalCost.target, 'g', 10),
                        QString::number(GoalCost.weight, 'g', 10),
                        QString::number(GoalCost.cost, 'g', 10)) +
               QLatin1Char('\n');
  }
  if(report.changes.isEmpty())
    details += QucsApp::tr("Ни одно значение компонента не изменилось.") + QLatin1Char('\n');
  else if(failed)
    details += QucsApp::tr("План обратного импорта (НЕ применён):") + QLatin1Char('\n');
  for (const AltawrRunoptChange &Change : report.changes) {
    details += QucsApp::tr("%1 (%2): %3 -> %4")
                   .arg(Change.componentName, Change.propertyName,
                        Change.oldValue, Change.newValue) +
               QLatin1Char('\n');
  }
  for (const AltawrUnmatchedElement &Unmatched : report.unmatched) {
    details += QucsApp::tr("not matched: %1 (%2): %3")
                   .arg(Unmatched.id, Unmatched.kind, Unmatched.reason) +
               QLatin1Char('\n');
  }

  QString headline;
  if(failed) {
    // The failure headline names the termination code and says plainly that
    // nothing reached the schematic. The critical icon is the standard error
    // styling of the codebase.
    QString reason;
    if(libraryError)
      reason = QucsApp::tr(
          "библиотека оптимизатора сообщила об ошибке "
          "(завершение: library_error).");
    else
      reason = QucsApp::tr(
          "найденная лучшая точка (стоимость %1) хуже стартовой "
          "(стоимость %2).")
          .arg(QString::number(report.bestCost, 'g', 10),
               QString::number(report.initialCost, 'g', 10));
    if(!report.terminationDetail.isEmpty())
      reason += QLatin1Char('\n') +
          QucsApp::tr("Детали завершения: %1").arg(report.terminationDetail);
    headline = QucsApp::tr(
        "Оптимизация ЗАВЕРШИЛАСЬ НЕУДАЧНО после %1 оценок: %2"
        "\nК схеме ничего не применено; документ не изменён."
        "\n%3")
        .arg(report.evaluations)
        .arg(reason)
        .arg(checkpointNote);
  } else if(stopped) {
    headline = QucsApp::tr(
        "Оптимизация остановлена на %1 оценках; применена лучшая найденная "
        "точка (стоимость %2 -> %3)."
        "\nПрименено %4 из %5 запланированных значений."
        "\n%6"
        "Документ ещё не сохранён.")
        .arg(report.evaluations)
        .arg(QString::number(report.initialCost, 'g', 10))
        .arg(QString::number(report.bestCost, 'g', 10))
        .arg(applied)
        .arg(report.changes.size())
        .arg(checkpointNote);
  } else {
    headline = QucsApp::tr(
        "Оптимизация завершена: %1 оценок, стоимость %2 -> %3."
        "\nПрименено %4 из %5 запланированных значений."
        "\n%6"
        "Документ ещё не сохранён.")
        .arg(report.evaluations)
        .arg(QString::number(report.initialCost, 'g', 10))
        .arg(QString::number(report.bestCost, 'g', 10))
        .arg(applied)
        .arg(report.changes.size())
        .arg(checkpointNote);
  }
  const QMessageBox::Icon boxIcon =
      failed ? QMessageBox::Critical : QMessageBox::Information;
  QMessageBox box(boxIcon, title, headline, QMessageBox::Ok, app);
  box.setDetailedText(details.trimmed());
  box.exec();

  // Keep the results available for this project ("Show last AltAWR
  // optimization results") and open the before/after curves view. With a
  // live monitor window (run-monitor extension) the window itself receives
  // the final results view instead — it stays the open results window.
  altawrStoreRunResults(app->altawrResultsStoreKey(), report);
  if(live != nullptr) {
    live->showFinalResults(report);
  } else {
    altawrShowResultDialog(app, report);
  }
  return true;
}

// The certified e2e default budget; a continued run WITHOUT a stored chain
// total (a pre-wave-3 setup file, no optsetup at all) falls back to it —
// the documented legacy Continue semantics (the checkpoint keeps the
// consumed evaluations and the report shows the accumulation).
constexpr quint64 AltawrRunBudgetEvals = 200;

} // namespace

// The shared run/continue launcher: builds the settle callback (the finish
// flow of the completed or drained run — the journal, the truth gate, the
// checkpoint lifecycle, the report), then hands the request to
// altawrRunAsync. The drain path (StopDraining) journals the background
// finish and returns to the event loop; the completed path has already run
// the settle before returning.
static void altawrLaunchRun(QucsApp* app, const QString& title,
                            const QString& schPath,
                            const AltawrRunoptPreflight& preflight,
                            const AltawrRunoptRequest& request)
{
  // The report the settle lambda reads: shared_ptr (the drain path reads it
  // after altawrRunAsync returned).
  auto report = std::make_shared<AltawrRunoptReport>();
  auto liveSlot = std::make_shared<AltawrMonitorDialog*>(nullptr);
  auto settle = [app, title, schPath, preflight, request, report, liveSlot](
                    bool ok, const QString& runError) {
    if(!ok) {
      // The named journal line (acceptance wave 2, stage 6: every failed or
      // interrupted run names itself in the AltAWR journal — an unlabeled
      // status alone is a defect).
      app->altawrJournalMessage(QucsApp::tr(
          "AltAWR run failed before any evaluation report: %1").arg(runError));
      if(*liveSlot != nullptr) (*liveSlot)->close();
      QMessageBox::warning(app, title, runError);
      return;
    }
    // The page the run applies to: resolved AT SETTLE time (the user may
    // have switched tabs or closed the page while a Stop-drain ran). A
    // missing page skips the import-back apply (the report still shows;
    // the journal names it).
    Schematic *Sch = dynamic_cast<Schematic*>(app->getDoc());
    if(Sch == nullptr || Sch->getDocName() != schPath) {
      int tabIndex = -1;
      if(app->findDoc(schPath, &tabIndex) != nullptr && tabIndex >= 0) {
        // The page is open but not current: bring it forward so the
        // apply/report land on the run's own document.
        app->DocumentTab->setCurrentIndex(tabIndex);
        Sch = dynamic_cast<Schematic*>(app->getDoc());
      } else {
        Sch = nullptr;
      }
    }
    if(Sch == nullptr) {
      app->altawrJournalMessage(QucsApp::tr(
          "AltAWR run finished but its page %1 is closed; nothing applied "
          "(the report follows)").arg(QDir::toNativeSeparators(schPath)));
    }
    altawrFinishRun(app, Sch, title, schPath, preflight, request, *report,
                    *liveSlot);
  };
  QString runError;
  // The accumulation display of a continued run (the report's "оценок
  // накоплено" line): the request's carry, readable already during the
  // run and preserved through it (the execute leaves this member alone).
  report->priorEvaluations = request.priorEvaluations;
  app->statusBar()->showMessage(QucsApp::tr("Running AltAWR optimization..."));
  const AltawrRunExit exitKind =
      altawrRunAsync(app, request, report.get(),
                     [settle](bool ok, const QString& error) {
                       settle(ok, error);
                     },
                     &runError, liveSlot.get());
  app->statusBar()->showMessage(QucsApp::tr("Ready."));
  if(exitKind == AltawrRunExit::StopDraining) {
    // The window is closed, the GUI is live; the worker drains its current
    // barrier and the report appears queued.
    app->altawrJournalMessage(QucsApp::tr(
        "AltAWR stop accepted; the run is finishing in the background (the "
        "checkpoint stays written by the kill-safe refresh; the report "
        "appears when the drain completes)"));
    app->statusBar()->showMessage(
        QucsApp::tr("AltAWR: остановка принята, прогон завершается"), 10000);
  }
}

void QucsApp::slotAltawrRunOptimization()
{
#if ALTAWR_BRIDGE
  if(altawrRunInFlight) {
    altawrJournalMessage(tr("AltAWR run: a run is already executing or "
                            "finishing (Stop drain); wait for its report"));
    statusBar()->showMessage(tr("AltAWR: прогон ещё выполняется"), 10000);
    return;
  }
  const QString title = tr("Запуск оптимизации AltAWR");
  QString schPath;
  QString schText;
  AltawrRunoptPreflight preflight;
  if(!altawrPrepareRunSchematic(title, &schPath, &schText, &preflight))
    return;

  // The live project-graphs publisher's ownership set: a fresh run owns
  // only the dataset files it creates itself (the final-result protection).
  altawrLiveOwnedDatasets.clear();

  AltawrRunDialog dialog(preflight, schPath, nullptr, this);
  if(dialog.exec() != QDialog::Accepted) {
    statusBar()->showMessage(tr("Ready."));
    return;
  }

  AltawrRunoptRequest request;
  request.schematicPath = schPath;
  request.schematicText = schText;
  dialog.fillRequest(&request);
  altawrLaunchRun(this, title, schPath, preflight, request);
#endif
}

// File -> Continue AltAWR optimization...: loads the checkpoint next to the
// current schematic, verifies it against the run's variable identity and
// bounds (a stale checkpoint fails fast with a named error and no run),
// and opens the Run DIALOG prefilled from the checkpoint — the grid, the
// goals, the recorded algorithm, the best point as the start values and the
// REMAINING budget (the chain total of the stored setup minus the consumed
// evaluations, acceptance 7-D2). The user can switch the algorithm before
// continuing (the certified composability surface: the warm start and the
// provenance chain stay, only the kernel changes); Run accepts and the
// flow is identical to the normal run. Completing the continue removes the
// checkpoint, stopping it refreshes it.
void QucsApp::slotAltawrContinueOptimization()
{
#if ALTAWR_BRIDGE
  if(altawrRunInFlight) {
    altawrJournalMessage(tr("AltAWR continue: a run is already executing or "
                            "finishing (Stop drain); wait for its report"));
    statusBar()->showMessage(tr("AltAWR: прогон ещё выполняется"), 10000);
    return;
  }
  const QString title = tr("Продолжение оптимизации AltAWR");
  QString schPath;
  QString schText;
  AltawrRunoptPreflight preflight;
  if(!altawrPrepareRunSchematic(title, &schPath, &schText, &preflight))
    return;

  altawr::tools::OptCheckpoint checkpoint;
  QString error;
  if(!altawrLoadRunCheckpoint(schPath, &checkpoint, &error)) {
    QMessageBox::warning(this, title,
        tr("Рядом с %1 нет пригодной контрольной точки оптимизации "
           "AltAWR:\n%2")
            .arg(QDir::toNativeSeparators(schPath), error));
    return;
  }
  // The checkpoint pairs with the pre-flight BY IDENTITY (fixwave C,
  // acceptance 13-D2): the checkpoint at rest is in the canonical identity
  // order, the pre-flight in document order. The mapping gives every
  // pre-flight variable its own checkpoint entry.
  QList<qsizetype> checkpointIndexOfPreflight;
  if(!altawrCheckpointMatchesPreflight(checkpoint, preflight, &error,
                                       &checkpointIndexOfPreflight)) {
    QMessageBox::warning(this, title, error);
    return;
  }

  // The remaining budget (acceptance 7-D2, the 80-evaluation slice fix):
  // the chain total comes from the stored setup file's
  // budget_total_evaluations (falling back to its max_evals — a pre-wave-3
  // or fresh-file spelling), the remaining = total - consumed, floored at
  // 1. No setup file: the certified legacy default budget.
  quint64 budgetTotal = AltawrRunBudgetEvals;
  AltawrRunoptRequest request;
  request.schematicPath = schPath;
  request.schematicText = schText;
  if(!altawrRequestFromCheckpoint(checkpoint, AltawrRunBudgetEvals, &request,
                                  &error)) {
    QMessageBox::warning(this, title, error);
    return;
  }
  {
    AltawrRunSettings storedSetup;
    if(altawrHasOptSetup(schPath) &&
       altawrLoadOptSetup(schPath, &storedSetup, nullptr)) {
      budgetTotal = storedSetup.budgetTotalEvaluations > 0
                        ? storedSetup.budgetTotalEvaluations
                        : qMax<quint64>(storedSetup.maxEvals,
                                        checkpoint.evaluations_consumed);
    }
  }
  const quint64 consumed = checkpoint.evaluations_consumed;
  const quint64 remaining =
      budgetTotal > consumed ? budgetTotal - consumed : 1;

  // The continue dialog: the checkpoint state prefills EVERY run-scoped
  // field (grid, goals, algorithm, budget = remaining, start values = the
  // best point), the engine-scope extras (parallel/monitoring/solver) come
  // from the stored setup. Accepting applies the user's changes — most
  // importantly the ALGORITHM SWITCH (7.3: стоп -> смена -> продолжение с
  // той же точки); the warm start, the chain and the .SP binding stay
  // checkpoint-authoritative below. Every variable takes the checkpoint
  // value recorded for ITS identity (fixwave C, acceptance 7-D3: a positional
  // take showed L1 the value of C1 and vice versa on a schematic whose
  // document order differs from the checkpoint's canonical order).
  for(int index = 0; index < preflight.variables.size(); ++index) {
    const qsizetype checkpointIndex = checkpointIndexOfPreflight.at(index);
    if(checkpointIndex < 0 ||
       checkpointIndex >= static_cast<qsizetype>(checkpoint.best_values.size()))
      break;
    AltawrRunoptVariable variable = preflight.variables.at(index);
    const double best =
        checkpoint.best_values.at(static_cast<std::size_t>(checkpointIndex));
    variable.valueSiValid = true;
    variable.valueSi = best;
    variable.valueText = QString::number(best, 'g', 10);
    preflight.variables.replace(index, variable);
  }
  AltawrRunDialog dialog(preflight, schPath, nullptr, this);
  AltawrRunSettings continueSettings;
  continueSettings.gridStartHz = request.gridStartHz;
  continueSettings.gridStopHz = request.gridStopHz;
  continueSettings.gridPoints = request.gridPoints;
  continueSettings.goals = request.goals;
  continueSettings.algorithm = request.algorithm;
  continueSettings.spAnalysis = request.spAnalysis;
  continueSettings.maxEvals = remaining;
  continueSettings.budgetTotalEvaluations = budgetTotal;
  // The engine-scope extras of the interrupted run's stored setup (the
  // parallel/monitoring/solver preferences travel with the project).
  {
    AltawrRunSettings storedSetup;
    if(altawrHasOptSetup(schPath) &&
       altawrLoadOptSetup(schPath, &storedSetup, nullptr)) {
      continueSettings.workers = storedSetup.workers;
      continueSettings.freqThreads = storedSetup.freqThreads;
      continueSettings.remoteEnabled = storedSetup.remoteEnabled;
      continueSettings.remoteEndpoints = storedSetup.remoteEndpoints;
      continueSettings.multistartK = storedSetup.multistartK;
      continueSettings.multistartLocalAlgorithm =
          storedSetup.multistartLocalAlgorithm;
      continueSettings.multistartSeed = storedSetup.multistartSeed;
      continueSettings.archIslands = storedSetup.archIslands;
      continueSettings.archGensPerBarrier = storedSetup.archGensPerBarrier;
      continueSettings.archLocalAlgorithm = storedSetup.archLocalAlgorithm;
      continueSettings.archPopSizes = storedSetup.archPopSizes;
      continueSettings.archSeed = storedSetup.archSeed;
      continueSettings.pagmoSeed = storedSetup.pagmoSeed;
      continueSettings.pagmoPopulation = storedSetup.pagmoPopulation;
      continueSettings.mbhInnerAlgorithm = storedSetup.mbhInnerAlgorithm;
      continueSettings.mbhInnerGenerations =
          storedSetup.mbhInnerGenerations;
      continueSettings.mbhStop = storedSetup.mbhStop;
      continueSettings.mbhPerturb = storedSetup.mbhPerturb;
      continueSettings.solverBackend = storedSetup.solverBackend;
      continueSettings.monitor = storedSetup.monitor;
    }
  }
  dialog.applySettings(continueSettings);
  dialog.setBudgetTotalCarry(budgetTotal);
  if(dialog.exec() != QDialog::Accepted) {
    statusBar()->showMessage(tr("Ready."));
    return;
  }

  // The user's edits (the algorithm switch, the budget, the parallel/
  // monitoring setup) ride on top of the checkpoint-authoritative base:
  // the grid, the goals, the warm start, the provenance chain and the .SP
  // binding stay exactly as the checkpoint recorded them.
  AltawrRunoptRequest edited;
  edited.schematicPath = schPath;
  edited.schematicText = schText;
  dialog.fillRequest(&edited);
  // The variable-driven document binding rides on the dialog's request (the
  // pre-flight's canonical document path): the checkpoint request alone has
  // no such path, so a continued CANONICAL run went through the
  // element-marking route and failed its certified pre-flight ("certified
  // profile requires a .SP S-parameter analysis") while the fresh run of the
  // same page worked (final acceptance 7-D4).
  request.canonicalDocumentPath = edited.canonicalDocumentPath;
  request.algorithm = edited.algorithm;
  request.maxEvals = edited.maxEvals;
  request.workers = edited.workers;
  request.freqThreads = edited.freqThreads;
  request.remoteEnabled = edited.remoteEnabled;
  request.remoteEndpoints = edited.remoteEndpoints;
  request.multistartK = edited.multistartK;
  request.multistartLocalAlgorithm = edited.multistartLocalAlgorithm;
  request.multistartSeed = edited.multistartSeed;
  request.archIslands = edited.archIslands;
  request.archGensPerBarrier = edited.archGensPerBarrier;
  request.archLocalAlgorithm = edited.archLocalAlgorithm;
  request.archPopSizes = edited.archPopSizes;
  request.archSeed = edited.archSeed;
  request.pagmoSeed = edited.pagmoSeed;
  request.pagmoPopulation = edited.pagmoPopulation;
  request.mbhInnerAlgorithm = edited.mbhInnerAlgorithm;
  request.mbhInnerGenerations = edited.mbhInnerGenerations;
  request.mbhStop = edited.mbhStop;
  request.mbhPerturb = edited.mbhPerturb;
  request.solverBackend = edited.solverBackend;
  request.monitor = edited.monitor;
  request.infeasiblePenalty = edited.infeasiblePenalty;
  request.priorEvaluations = consumed;
  altawrLaunchRun(this, title, schPath, preflight, request);
#endif
}

// The shared head of Run and Continue: raises the current schematic, saves
// it, reads it back and runs the pre-flight. Returns false (the caller
// returns) when the current document is not a saved schematic or the
// pre-flight fails; *schPath/*schText/*preflight carry the state on success.
bool QucsApp::altawrPrepareRunSchematic(const QString& title, QString* schPath,
                                        QString* schText,
                                        AltawrRunoptPreflight* preflight)
{
#if ALTAWR_BRIDGE
  QucsDoc *Doc = getDoc();
  if(!Doc)
    return false;
  Schematic *Sch = dynamic_cast<Schematic*>(Doc);
  if(!Sch) {
    QMessageBox::warning(this, title,
        tr("Текущий документ — не схема."));
    return false;
  }

  statusBar()->showMessage(tr("Saving file..."));
  DocumentTab->blockSignals(true);   // no user interaction during that time
  slotHideEdit(); // disable text edit of component property
  bool saved = saveFile();          // prompts with Save As if the document is new
  DocumentTab->blockSignals(false);

  if(!saved || Doc->getDocName().isEmpty()) {
    statusBar()->showMessage(tr("Saving aborted"), 2000);
    statusBar()->showMessage(tr("Ready."));
    return false;
  }
  statusBar()->showMessage(tr("Ready."));

  *schPath = Doc->getDocName();
  QFile schFile(*schPath);
  if(!schFile.open(QIODevice::ReadOnly)) {
    QMessageBox::warning(this, title,
        tr("Cannot open %1: %2").arg(QDir::toNativeSeparators(*schPath),
                                     schFile.errorString()));
    return false;
  }
  *schText = QString::fromUtf8(schFile.readAll());

  // The stored .SP binding preference (multi-.SP extension), resolved with
  // the exact prefill precedence the Run dialog applies: the project setup
  // file first, then the application's last accepted state (QSettings),
  // then the default first analysis. The application-scope fallback is
  // page-scoped like the dialog prefill (the grid-scope fix): a stored
  // state applies only for the same page bytes. A stored name that no
  // longer matches the schematic falls back to the first — marked in the
  // preflight notice.
  QString preferredSp;
  {
    AltawrRunSettings projectSetup;
    QString setupError;
    if(altawrHasOptSetup(*schPath) &&
       altawrLoadOptSetup(*schPath, &projectSetup, &setupError)) {
      preferredSp = projectSetup.spAnalysis;
    } else {
      QSettings defaultSettings(QStringLiteral("qucs"), QStringLiteral("qucs_s"));
      AltawrRunSettings stored;
      if(altawrLoadRunSettings(defaultSettings, &stored, nullptr) &&
         altawrRunSettingsMatchesPage(stored, *schPath)) {
        preferredSp = stored.spAnalysis;
      }
    }
  }

  QString error;
  if(!altawrPreflightRunopt(*schText, QFileInfo(*schPath).fileName(),
                            preflight, &error, preferredSp)) {
    // The variable-driven document mode (the A1 fix, qucs_s
    // nb/varopt-run-dialog): the schematic's element-marking pre-flight
    // failed, so the AltAWR canonical JSON document route drives the run —
    // the variable-driven optimization surface of the core (PR #112).
    // This is the real-project path: an AWR transcription page carries no
    // element Opt marks (its variables live in the canonical document),
    // and an AWR list-sweep .SP fails the certified linear profile on top.
    // THE SIDECAR IS THE PROJECT: an imported page carries its canonical
    // document reference (<AltawrCanonical=...>), so the document route
    // starts from it WITHOUT the manual file pick and without the
    // pre-flight question (acceptance 5.1 "variables are prefilled from
    // the project; no manual input is required"). The question + pick stay
    // only for pages with no sidecar (a native page), where the document
    // to run genuinely requires the user's choice.
    const auto *SchDoc = dynamic_cast<const Schematic*>(Doc);
    const QString sidecarName =
        SchDoc ? SchDoc->getAltawrCanonical() : QString();
    if(!sidecarName.isEmpty()) {
      const QString documentPath =
          QFileInfo(*schPath).absolutePath() + QLatin1Char('/') +
          sidecarName;
      QString documentError;
      if(!QFileInfo::exists(documentPath)) {
        QMessageBox::warning(
            this, title,
            tr("Файл сайдкара AltAWR не существует: %1")
                .arg(QDir::toNativeSeparators(documentPath)));
        statusBar()->showMessage(tr("Ready."));
        return false;
      }
      if(!altawrPreflightCanonicalRunopt(documentPath, preflight,
                                         &documentError)) {
        QMessageBox::warning(this, title, documentError);
        statusBar()->showMessage(tr("Ready."));
        return false;
      }
      statusBar()->showMessage(tr("Ready."));
      return true;
    }
    const QMessageBox::StandardButton answer = QMessageBox::question(
        this, title,
        tr("Предполёт схемы не прошёл:\n%1\n\n"
           "Запустить вместо неё канонический JSON-документ AltAWR с "
           "переменными? (его optimize-переменные становятся осями "
           "оптимизации; переменные стартуют из mean(min,max).)")
            .arg(error),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if(answer != QMessageBox::Yes) {
      statusBar()->showMessage(tr("Ready."));
      return false;
    }
    const QString documentPath = QFileDialog::getOpenFileName(
        this, tr("Run a variable-driven AltAWR canonical JSON document"),
        lastDirOpenSave.isEmpty() ? QString(QDir::homePath())
                                  : lastDirOpenSave,
        tr("AltAWR canonical JSON (*.json);;All files (*)"));
    if(documentPath.isEmpty()) {
      statusBar()->showMessage(tr("Ready."));
      return false;
    }
    QString documentError;
    if(!altawrPreflightCanonicalRunopt(documentPath, preflight,
                                       &documentError)) {
      QMessageBox::warning(this, title, documentError);
      statusBar()->showMessage(tr("Ready."));
      return false;
    }
    statusBar()->showMessage(tr("Ready."));
    return true;
  }
  return true;
#else
  Q_UNUSED(title);
  Q_UNUSED(schPath);
  Q_UNUSED(schText);
  Q_UNUSED(preflight);
  return false;
#endif
}

// The store key of the "AltAWR optimization results" in-memory store: the
// open project's name, or the schematic path when no project is open. Must
// be stable between the run and the later "Show last..." lookups.
QString QucsApp::altawrResultsStoreKey()
{
  if(!ProjName.isEmpty())
    return QStringLiteral("project:") + ProjName;
  QucsDoc *Doc = getDoc();
  return Doc ? Doc->getDocName() : QString();
}

// File -> Show last AltAWR optimization results: reopens the before/after
// S-parameter curves view of the last run in the current project (in-memory,
// current session).
void QucsApp::slotAltawrShowResults()
{
  if(altawrShowStoredResultDialog(this, altawrResultsStoreKey()))
    return;
  QMessageBox::information(this, tr("Результаты оптимизации AltAWR"),
      tr("No AltAWR optimization has run for the current project in this "
         "session. Run \"File -> Run AltAWR optimization...\" first."));
}
#endif

// Enables File -> Continue AltAWR optimization... exactly when the current
// document is a schematic with a valid checkpoint next to it. Called on
// every tab/view change and after every run (the checkpoint is created or
// cleared there).
void QucsApp::altawrUpdateContinueAction()
{
#if ALTAWR_BRIDGE
  if(!fileAltawrContinue)
    return;
  QWidget *w = DocumentTab->currentWidget();
  QucsDoc *Doc = getDoc();
  // schematics only: text documents (and empty tabs) never qualify
  if(!w || !Doc || isTextDocument(w) || Doc->getDocName().isEmpty()) {
    fileAltawrContinue->setEnabled(false);
    if(fileAltawrSessionExport) {
      fileAltawrSessionExport->setEnabled(false);
    }
    return;
  }
  // The Save as -> AltAWR session... variant consumes the same stopped-run
  // checkpoint as Continue, so it follows the same availability.
  const bool hasCheckpoint = altawrHasValidCheckpoint(Doc->getDocName());
  fileAltawrContinue->setEnabled(hasCheckpoint);
  if(fileAltawrSessionExport) {
    fileAltawrSessionExport->setEnabled(hasCheckpoint);
  }
#else
  // no AltAWR support compiled in; the action itself is absent
#endif
}

// --------------------------------------------------------------
// The kill-recovery checkpoint offer (acceptance 13.1): a freshly loaded
// schematic with a valid checkpoint next to it (the kill-safe mid-run
// refresh of a killed run, or an orderly Stop) asks ONCE per path per
// session whether to continue from it. Yes opens the Continue flow (the
// dialog-based resume, warm start + algorithm switch); No journals the
// decline. Named journal lines both ways — the offer is always visible in
// the evidence, never a silent modal.
void QucsApp::altawrOfferCheckpointResume(const QString& schPath)
{
#if ALTAWR_BRIDGE
  if(schPath.isEmpty() ||
     !schPath.endsWith(QStringLiteral(".sch"), Qt::CaseInsensitive))
    return;
  if(altawrCheckpointOfferedPaths.contains(schPath))
    return;
  if(!altawrHasValidCheckpoint(schPath))
    return;
  altawr::tools::OptCheckpoint checkpoint;
  QString error;
  if(!altawrLoadRunCheckpoint(schPath, &checkpoint, &error))
    return;
  altawrCheckpointOfferedPaths.append(schPath);
  altawrJournalMessage(tr("AltAWR: a checkpoint was found next to %1 "
                          "(algorithm %2, %3 accumulated evaluation(s), "
                          "best cost %4)")
                           .arg(QFileInfo(schPath).fileName(),
                                QString::fromStdString(checkpoint.algorithm))
                           .arg(static_cast<qulonglong>(
                                    checkpoint.evaluations_consumed))
                           .arg(QString::number(checkpoint.best_cost,
                                                'g', 10)));
  const QMessageBox::StandardButton answer = QMessageBox::question(
      this, tr("Продолжение оптимизации AltAWR"),
      tr("Рядом с %1 найдена контрольная точка оптимизации AltAWR:\n"
         "алгоритм %2, накоплено %3 оценок, лучшая стоимость %4.\n\n"
         "Продолжить оптимизацию с этой точки?")
          .arg(QDir::toNativeSeparators(schPath),
               QString::fromStdString(checkpoint.algorithm))
          .arg(static_cast<qulonglong>(checkpoint.evaluations_consumed))
          .arg(QString::number(checkpoint.best_cost, 'g', 10)),
      QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
  if(answer == QMessageBox::Yes) {
    // The offer names ONE schematic; the Continue flow acts on the CURRENT
    // document. After a canonical import the current tab is the last restored
    // page (a graph), so the flow ran its pre-flight against that page
    // instead of the schematic the checkpoint belongs to (final acceptance
    // 7-D5: "the schematic has no .SP S-parameter analysis" on a .dpl).
    int tabIndex = -1;
    if(findDoc(schPath, &tabIndex) != nullptr && tabIndex >= 0)
      DocumentTab->setCurrentIndex(tabIndex);
    slotAltawrContinueOptimization();
  } else {
    altawrJournalMessage(tr("AltAWR: the checkpoint offer for %1 was "
                            "declined; continue via Файл -> Продолжить "
                            "оптимизацию AltAWR...")
                             .arg(QFileInfo(schPath).fileName()));
  }
#endif
}

// --------------------------------------------------------------
// File -> Save as -> AltAWR session...
// The "Export session for AWR" as a Save As VARIANT (not a standalone
// export action): bundles the stopped-run checkpoint next to the saved
// schematic, the original .emp patched to the checkpoint best values
// through the certified patcher, and the session manifest. The original
// .emp is user-provided — AWR provenance is not tracked in the schematic
// project (the documented G5 boundary; provenance tracking stays
// core-side). All the bundle logic lives in the pure qucs-altawr-export
// layer, exercised headless by altawr_export_test.
void QucsApp::slotAltawrExportAwrSession()
{
#if ALTAWR_BRIDGE
  const QString title = tr("Сохранить как -> Сеанс AltAWR");
  QWidget *w = DocumentTab->currentWidget();
  QucsDoc *Doc = getDoc();
  if(!w || !Doc || isTextDocument(w) || Doc->getDocName().isEmpty()) {
    QMessageBox::warning(this, title,
                         tr("Export needs a saved schematic document."));
    return;
  }
  const QString schPath = Doc->getDocName();
  if(!altawrHasValidCheckpoint(schPath)) {
    QMessageBox::warning(
        this, title,
        tr("No AltAWR optimization checkpoint exists next to %1.\n"
           "Run \"File -> Run AltAWR optimization...\" and stop it (or let "
           "it finish without applying) — the export bundles the "
           "stopped-run state for AWR.")
            .arg(QDir::toNativeSeparators(schPath)));
    return;
  }

  // The original .emp (user-provided; a .emp next to the schematic is
  // offered as the default — the common AWR-import layout).
  QString defaultEmp;
  const QStringList empFiles = QDir(QFileInfo(schPath).absolutePath())
                                   .entryList(QStringList{QStringLiteral("*.emp")},
                                              QDir::Files, QDir::Name);
  if(empFiles.size() == 1) {
    defaultEmp = QFileInfo(schPath).absolutePath() + QLatin1Char('/') +
                 empFiles.first();
  }
  const QString sourceEmp = QFileDialog::getOpenFileName(
      this, tr("Выберите исходный .emp сеанса AWR"),
      defaultEmp.isEmpty() ? QucsSettings.QucsWorkDir.absolutePath()
                           : defaultEmp,
      tr("Файлы проектов AWR") + QStringLiteral(" (*.emp);;") +
          tr("Любой файл") + QStringLiteral(" (*)"));
  if(sourceEmp.isEmpty()) {
    statusBar()->showMessage(tr("Ready."));
    return;
  }

  // The bundle target: the manifest names the bundle (<base>.altawr-session
  // .json); the checkpoint copy and the patched .emp derive from <base>.
  const QString defaultManifest =
      QFileInfo(schPath).absolutePath() + QLatin1Char('/') +
      QFileInfo(schPath).completeBaseName() +
      QStringLiteral(".altawr-session.json");
  const QString manifestPath = QFileDialog::getSaveFileName(
      this, tr("Сохранить пакет сеанса AltAWR"),
      defaultManifest,
      tr("Манифесты сеансов AltAWR") + QStringLiteral(" (*.altawr-session.json)"));
  if(manifestPath.isEmpty()) {
    statusBar()->showMessage(tr("Ready."));
    return;
  }

  // The current schematic text (the staleness re-check runs against the
  // saved state; unsaved edits would mismatch the checkpoint).
  QFile file(schPath);
  if(!file.open(QIODevice::ReadOnly)) {
    QMessageBox::warning(this, title,
                         tr("Cannot re-read the saved schematic: %1")
                             .arg(schPath));
    return;
  }
  const QString schText = QString::fromUtf8(file.readAll());
  file.close();

  AltawrAwrSessionExportRequest request;
  request.schematicPath = schPath;
  request.schematicText = schText;
  request.sourceEmpPath = sourceEmp;
  request.manifestPath = manifestPath;
  AltawrAwrSessionExportResult result;
  QString error;
  if(!altawrExportAwrSession(request, &result, &error)) {
    QMessageBox::warning(this, title, error);
    return;
  }
  QString message = tr("AltAWR session exported for AWR:\n");
  message += QDir::toNativeSeparators(result.checkpointPath) + QLatin1Char('\n');
  message += QDir::toNativeSeparators(result.patchedEmpPath) + QLatin1Char('\n');
  message += QDir::toNativeSeparators(result.manifestPath);
  if(!result.patchLines.isEmpty()) {
    message += QLatin1Char('\n') + result.patchLines.join(QLatin1Char('\n'));
  }
  QMessageBox::information(this, title, message);
#endif
}

// The in-flight AltAWR optimization progress dialog is unclosable: Close and
// Escape route into the cooperative Stop request instead (the dialog stays
// open until the worker has wound down and the best point is applied).
bool QucsApp::eventFilter(QObject *watched, QEvent *event)
{
#if ALTAWR_BRIDGE
  if(altawrProgressDialog != nullptr && watched == altawrProgressDialog) {
    if(event->type() == QEvent::Close) {
      return true; // the run decides when the dialog closes
    }
    if(event->type() == QEvent::KeyPress) {
      auto *keyEvent = static_cast<QKeyEvent*>(event);
      if(keyEvent->key() == Qt::Key_Escape) {
        return true; // no reject path; Stop is the explicit button
      }
    }
  }
#else
  Q_UNUSED(watched);
  Q_UNUSED(event);
#endif
  return QMainWindow::eventFilter(watched, event);
}


// --------------------------------------------------------------
bool QucsApp::saveAs()
{
  QWidget *w = DocumentTab->currentWidget();
  QucsDoc *Doc = getDoc();

  int n = -1;
  QString s, Filter, selfilter;
  QStringList Filters;
  QFileInfo Info;
  while(true) {
    QString file_ext;
    s = Doc->getDocName();
    Info.setFile(s);
    if(s.isEmpty()) {   // which is default directory ?
      if(ProjName.isEmpty()) {
        if(lastDirOpenSave.isEmpty())  s = QDir::homePath();
        else  s = lastDirOpenSave;
      }
      else s = QucsSettings.QucsWorkDir.path();
    } else {
      file_ext = QString("*.") + Info.suffix();
    }

    // list of known file extensions
    QString ext = "vhdl;vhd;v;va;sch;dpl;m;oct;net;qnet;ckt;cir;sp;txt;sym";
    QStringList extlist = ext.split (';');

    if(isTextDocument (w)) {
      Filters << tr("VHDL Sources")+" (*.vhdl *.vhd);;"
              << tr("Verilog Sources")+" (*.v);;"
              << tr("Verilog-A Sources")+" (*.va);;"
              << tr("Octave Scripts")+" (*.m *.oct);;"
              << tr("Qucs Netlist")+" (*.net *.qnet);;"
              << tr("SPICE Netlist")+" (*.ckt *.cir *.sp);;"
              << tr("Plain Text")+" (*.txt);;"
              << tr("Any File")+" (*)";
      Filter = Filters.join("");
      bool found = false;
      for (const auto &ss: Filters) {
        if (ss.contains(file_ext)) {
          found = true;
          selfilter = ss;
          selfilter.chop(2);
          break;
        }
      }
      if (!found) {
        selfilter = Filters.first();
      }
    } else {
      Schematic *sch = (Schematic *) Doc;
      if (sch->getIsSymbolOnly()) {
        Filter = tr("Subcircuit symbol") + "(*.sym)";
        selfilter = tr("Subcircuit symbol") + "(*.sym)";
      } else {
        Filter = QucsFileFilter;
        selfilter = tr("Schematic") + " (*.sch)";
      }
    }

    s = QFileDialog::getSaveFileName(this, tr("Enter a Document Name"),
                                     s, Filter, &selfilter);
    if(s.isEmpty())  return false;
    Info.setFile(s);               // try to guess the best extension ...
    ext = Info.suffix();

    if(ext.isEmpty() || !extlist.contains(ext))
    {
      // if no extension was specified or is unknown
      if (!isTextDocument (w))
      {
        // if it's a symbol, we add .sym
        Schematic *sch = dynamic_cast<Schematic*>(Doc);
        if (sch != nullptr && sch->getIsSymbolOnly()) {
          s += ".sym";
        } else {
          // otherwise assume it is a schematic
          s += ".sch";
        }
      }
    }

    Info.setFile(s);
    if(QFile::exists(s)) {
      n = QMessageBox::warning(this, tr("Warning"),
      tr("The file '")+Info.fileName()+tr("' already exists!\n")+
      tr("Saving will overwrite the old one! Continue?"),
        QMessageBox::Yes|QMessageBox::No|QMessageBox::Cancel,QMessageBox::Cancel);
      if(n == QMessageBox::Cancel) return false;    // cancel
      if(n == QMessageBox::No) continue;
    }

    // search, if document is open
    QucsDoc * d = findDoc (s);
    if(d) {
      QMessageBox::information(this, tr("Info"),
      tr("Cannot overwrite an open document"));
      return false;
    }

    break;
  }
  Doc->setName(s);
  DocumentTab->setTabText(DocumentTab->indexOf(w), misc::properFileName(s));
  lastDirOpenSave = Info.absolutePath();  // remember last directory and file

  n = Doc->save();   // SAVE
  if(n < 0)  return false;

  // It's assumed that *.sym files contain *only* a symbol
  // definition. We don't want these files to be subject
  // of any activities or "optimizations" which may change
  // the symbol.
  if (!Doc->getDocName().endsWith(".sym")) {
    updatePortNumber(Doc, n);
  }

  slotUpdateTreeview();
  updateRecentFilesList(s);
  return true;
}

// --------------------------------------------------------------
void QucsApp::slotFileSaveAs()
{
  statusBar()->showMessage(tr("Saving file under new filename..."));
  DocumentTab->blockSignals(true);   // no user interaction during the time
  slotHideEdit(); // disable text edit of component property

  if(!saveAs()) {
    DocumentTab->blockSignals(false);
    statusBar()->showMessage(tr("Saving aborted"), 3000);
    statusBar()->showMessage(tr("Ready."));
    return;
  }

  DocumentTab->blockSignals(false);
  statusBar()->showMessage(tr("Ready."));

  // refresh the schematic file path
  slotRefreshSchPath();

  if(!ProjName.isEmpty())
    slotUpdateTreeview();
}


// --------------------------------------------------------------
void QucsApp::slotFileSaveAll()
{
  statusBar()->showMessage(tr("Saving all files..."));
  slotHideEdit(); // disable text edit of component property
  DocumentTab->blockSignals(true);   // no user interaction during the time

  int No=0;
  QucsDoc *Doc;  // search, if page is already loaded
  while((Doc=getDoc(No++)) != nullptr) {
    if(Doc->getDocName().isEmpty())  // make document the current ?
      DocumentTab->setCurrentIndex(No-1);
    if (saveFile(Doc)) { // Hack! TODO: Maybe it's better to let slotFileChanged()
      setDocumentTabChanged(No-1, false); // know about Tab number?
    }
  }

  DocumentTab->blockSignals(false);
  // Call update() to update subcircuit symbols in current Schematic document.
  // TextDoc has no viewport, it needs no update.
  QString tabType = DocumentTab->currentWidget()->metaObject()->className();

  if (tabType == "Schematic") {
    ((Q3ScrollView*)DocumentTab->currentWidget())->viewport()->update();
  }
  statusBar()->showMessage(tr("Ready."));

  // refresh the schematic file path
  slotRefreshSchPath();
  slotUpdateTreeview();
}

// --------------------------------------------------------------
// Close the currently active file tab
void QucsApp::slotFileClose()
{
    // Using file index -1 closes the currently active file window
    closeFile(-1);
}

// --------------------------------------------------------------
// Close the file tab specified by its index
void QucsApp::slotFileClose(int index)
{
    // Call closeFile with a specific tab index
    closeFile(index);
    // Reset Tunerdialog
    if (TuningMode) tunerDia->slotResetTunerDialog();
}

// --------------------------------------------------------------
// Common function to close a file tab specified by its index
// checking for changes in the file before doing so. If called
// index == -1, the active document will be closed
void QucsApp::closeFile(int index)
{
    statusBar()->showMessage(tr("Closing file..."));

    slotHideEdit(); // disable text edit of component property

    QucsDoc *Doc = getDoc(index);
    if(Doc->getDocChanged()) {
      switch(QMessageBox::warning(this,tr("Closing Qucs document"),
        tr("The document contains unsaved changes!\n")+
        tr("Do you want to save the changes before closing?"),
        QMessageBox::Save|QMessageBox::Discard|QMessageBox::Cancel)) {
        case QMessageBox::Save : slotFileSave();
                 break;
        case QMessageBox::Cancel : return;
        default: break;
      }
    }

    DocumentTab->removeTab(index);
    delete Doc;

    if(DocumentTab->count() < 1) { // if no document left, create an untitled
      Schematic *d = new Schematic(this, "");
      addDocumentTab(d);
      DocumentTab->setCurrentIndex(0);
    }

    statusBar()->showMessage(tr("Ready."));
}


bool QucsApp::closeAllFiles(int exceptTab)
{
  if (DocumentTab->count() == 0) {
    return true;  // no documents to close
  }

  // Use closeTabsRange to close all tabs (from 0 to last tab)
  bool result = closeTabsRange(0, DocumentTab->count() - 1, exceptTab);

  if (result) {
    switchEditMode(true);   // set schematic edit mode
  }
  return result;
}


/**
 * @brief close Tabs in a specified range, optionally skipping a specified one
 * @param startTab first tab to be closed
 * @param stoptTab last tab to be closed
 * @param exceptTab tab to leave open, none if not specified
 */
bool QucsApp::closeTabsRange(int startTab, int stopTab, int exceptTab)
{
  if (stopTab < startTab)
    return false;
  // document to keep open, if any
  QucsDoc *docToKeep = nullptr;
  if (exceptTab >= 0) {
    docToKeep = getDoc(exceptTab);
  }

  SaveDialog *sd = new SaveDialog(this);
  sd->setApp(this);
  Q_ASSERT(startTab >= 0);
  Q_ASSERT(stopTab < DocumentTab->count());

  for(int i=startTab; i <= stopTab; ++i) {
    QucsDoc *doc = getDoc(i);
    if ((doc->getDocChanged()) && (doc != docToKeep))
      sd->addUnsavedDoc(doc);
  }
  int Result = SaveDialog::DontSave;
  if(!sd->isEmpty())
    Result = sd->exec();
  delete sd;
  if(Result == SaveDialog::AbortClosing)
    return false;
  // remove documents
  QucsDoc *doc = nullptr;
  QucsDoc *stopDoc = getDoc(stopTab);
  int i = 0;
  do {
    doc = getDoc(startTab+i);
    if (doc == docToKeep) {
      i++; // skip to next doc
    } else {
      delete doc;
    }
  } while (doc != stopDoc);

  return true;
}
/**
 * @brief close all documents to the left of the specified one
 * @param index reference tab
 */
bool QucsApp::closeAllLeft(int index)
{
  return closeTabsRange(0, index-1);
}

/**
 * @brief close all documents to the right of the specified one
 * @param index reference tab
 */
bool QucsApp::closeAllRight(int index)
{
  return closeTabsRange(index+1, DocumentTab->count()-1);
}


void QucsApp::slotFileExamples() {
  statusBar()->showMessage(tr("Open example…"));

  auto exampleFile =
      QFileDialog::getOpenFileName(this, tr("Select example schematic"),
                                   QucsSettings.ExamplesDir, QucsFileFilter);

  if (exampleFile.isEmpty()) {
      statusBar()->showMessage(tr("Open example canceled"), 2000);
      return;
  }

  gotoPage(exampleFile);
  statusBar()->showMessage(tr("Ready."));
}

void QucsApp::slotHelpTutorial()
{
  // pass the QUrl representation of a local file
  QUrl url = QUrl::fromLocalFile(QDir::cleanPath(QucsSettings.DocDir + "/tutorial/" + QObject::sender()->objectName()));
  QDesktopServices::openUrl(url);
}

void QucsApp::slotHelpTechnical()
{
  // pass the QUrl representation of a local file
  QUrl url = QUrl::fromLocalFile(QDir::cleanPath(QucsSettings.DocDir + "/technical/" + QObject::sender()->objectName()));
  QDesktopServices::openUrl(url);
}

void QucsApp::slotHelpReport()
{
  // pass the QUrl representation of a local file
  QUrl url = QUrl::fromLocalFile(QDir::cleanPath(QucsSettings.DocDir + "/report/" + QObject::sender()->objectName()));
  QDesktopServices::openUrl(url);
}



// --------------------------------------------------------------
// Is called when another document is selected via the TabBar.
void QucsApp::slotChangeView()
{
  QWidget *w = DocumentTab->currentWidget();
  editText->setHidden (true); // disable text edit of component property
  QucsDoc * Doc;
  if(w==nullptr)return;
  // for text documents
  if (isTextDocument (w)) {
    TextDoc *d = (TextDoc*)w;
    Doc = (QucsDoc*)d;
    // update menu entries, etc. if necessary
    magAll->setDisabled(true);
    magSel->setDisabled(true);
    viewFitToWindow->setDisabled(true);
    if(cursorLeft->isEnabled())
      switchSchematicDoc (false);
  }
  // for schematic documents
  else {
    Schematic *d = (Schematic*)w;
    Doc = (QucsDoc*)d;
    magAll->setDisabled(false);
    magSel->setDisabled(false);
    viewFitToWindow->setDisabled(false);
    // already in schematic?
    if(cursorLeft->isEnabled()) {
      // which mode: schematic or symbol editor ?
      if((CompChoose->count() > 1) == d->getSymbolMode())
        changeSchematicSymbolMode (d);
    }
    else {
      switchSchematicDoc(true);
      changeSchematicSymbolMode(d);
    }

    showGrid->setChecked(d->getGridOn());
    // the auto-fit toggle mirrors the current page's fit-to-window policy
    viewFitToWindow->setChecked(d->getAutoFitView());
  }

  Doc->becomeCurrent(true);

#if ALTAWR_BRIDGE
  // the checkpoint next to the (newly current) schematic decides whether
  // File -> Continue AltAWR optimization... is available
  altawrUpdateContinueAction();
#endif

//  TODO proper window title
//  QFileInfo Info (Doc-> getDocName());
//
//  if (!ProjName.isEmpty()) {
//    QDir parentDir = QucsSettings.QucsWorkDir;
//    parentDir.cdUp();
//    setWindowTitle(tr("Project: ") + ProjName + " (" + parentDir.absolutePath() + ") "
//                   + windowTitle);
//  } else {
//    setWindowTitle(Info.fileName() + " (" + Info.filePath() +") - " + windowTitle);
//  }

  HierarchyHistory.clear();
  popH->setEnabled(false);
}

// --------------------------------------------------------------
void QucsApp::slotFileSettings ()
{
  editText->setHidden (true); // disable text edit of component property

  QWidget * w = DocumentTab->currentWidget ();
  if (isTextDocument (w)) {
    QucsDoc * Doc = (QucsDoc *) ((TextDoc *) w);
    QString ext = Doc->fileSuffix ();
    // Octave properties
    if (ext == "m" || ext == "oct") {
    }
    // Verilog-A properties
    else if (ext == "va") {
      VASettingsDialog * d = new VASettingsDialog ((TextDoc *) w);
      d->exec ();
    }
    // VHDL and Verilog-HDL properties
    else {
      DigiSettingsDialog * d = new DigiSettingsDialog ((TextDoc *) w);
      d->exec ();
    }
  }
  // schematic properties
  else {
    SettingsDialog * d = new SettingsDialog ((Schematic *) w);
    d->exec ();

    // TODO: It would be better to emit a signal to notify all subscribers
    // that the diagram settings have changed.
    showGrid->setChecked(static_cast<Schematic*>(w)->getGridOn());
  }
}

// --------------------------------------------------------------
void QucsApp::slotApplSettings()
{
  slotHideEdit(); // disable text edit of component property

  QucsSettingsDialog *d = new QucsSettingsDialog(this);
  d->exec();
}

// --------------------------------------------------------------
void QucsApp::slotRefreshSchPath()
{
  //this->updateSchNameHash();
  //this->updateSpiceNameHash();

  statusBar()->showMessage(tr("The schematic search path has been refreshed."), 2000);
}

// --------------------------------------------------------------
void QucsApp::updatePortNumber(QucsDoc *currDoc, int No)
{
  if(No<0) return;

  QString pathName = currDoc->getDocName();
  QString ext = currDoc->fileSuffix ();
  QFileInfo Info (pathName);
  QString Model, File, Name = Info.fileName();

  if (ext == "sch") {
    Model = "Sub";
  }
  else if (ext == "vhdl" || ext == "vhd") {
    Model = "VHDL";
  }
  else if (ext == "v") {
    Model = "Verilog";
  }

  // update all occurencies of subcircuit in all open documents
  No = 0;
  QWidget *w;

  const auto needToRecreate = [&Model, &Name, &pathName](const Component* c) {
    if (c->Model != Model) return false;
    auto file = c->Props.front()->Value;
    return file == pathName || file == Name;
  };

  while((w=DocumentTab->widget(No++)) != nullptr) {
    if(isTextDocument (w))  continue;

    Schematic* Doc = dynamic_cast<Schematic*>(w);
    assert(Doc != nullptr);

    // Possibly there are components which need to be recreated by calling
    // Schematic::recreateComponent on them. But there is a pitfall: invocation
    // of Schematic::recreateComponent removes the component from the list
    // of components, thus invalidating iterators to it. Because of that,
    // recreateComponent cannot be invoked while iterating over the list
    // of components. To circumvent this, pointers to relevant components are
    // copied to a separate container.
    // This is a nasty abstraction leak which has to be fixed somehow.
    std::vector<Component*> to_recreate;
    std::ranges::copy_if((*Doc->a_Components), std::back_inserter(to_recreate), needToRecreate);
    std::ranges::for_each(to_recreate, [Doc](Component* c) { Doc->recreateComponent(c); });
  }
}

// --------------------------------------------------------------
int QucsApp::addDocumentTab(QFrame* widget, const QString& title)
{
  int index = DocumentTab->addTab(widget, title.isEmpty() ? tr("untitled") : title);
#if __APPLE__
  widget->setFrameStyle(QFrame::NoFrame);
  QTabBar* tabBar = DocumentTab->tabBar();
  QLabel* modifiedLabel = new QLabel(" ", tabBar);
  modifiedLabel->setFixedWidth(10);
  tabBar->setTabButton(index, QTabBar::RightSide, modifiedLabel);
#endif
  return index;
}

// --------------------------------------------------------------
void QucsApp::setDocumentTabChanged(int index, bool changed)
{
#ifdef __APPLE__
  ((QLabel *)DocumentTab->tabBar()->tabButton(index, QTabBar::RightSide))->setText(changed ? "\u26AB" : " ");
#else
    if (changed) {
        DocumentTab->setTabIcon(index,QIcon(":bitmaps/svg/filesave.svg"));
    } else {
        DocumentTab->setTabIcon(index,QIcon());
    }
#endif
}

// --------------------------------------------------------------
// printCurrentDocument: call printerwriter to print document
void QucsApp::printCurrentDocument(bool fitToPage)
{
  statusBar()->showMessage(tr("Printing..."));
  slotHideEdit(); // disable text edit of component property

  PrinterWriter *writer = new PrinterWriter();
  writer->setFitToPage(fitToPage);
  writer->print(DocumentTab->currentWidget());
  delete writer;

  statusBar()->showMessage(tr("Ready."));
  return;
}

// --------------------------------------------------------------
void QucsApp::slotFilePrint()
{
  printCurrentDocument(false);
}

// --------------------------------------------------------------
// Fit printed content to page size.
void QucsApp::slotFilePrintFit()
{
  printCurrentDocument(true);
}

// --------------------------------------------------------------------
// Exits the application.
void QucsApp::slotFileQuit()
{
  statusBar()->showMessage(tr("Exiting application..."));
  slotHideEdit(); // disable text edit of component property

  saveSettings();
  if(closeAllFiles()) {
    emit signalKillEmAll();   // kill all subprocesses
    qApp->quit();
  }

  statusBar()->showMessage(tr("Ready."));
}

//-----------------------------------------------------------------
// To get all close events.
void QucsApp::closeEvent(QCloseEvent* Event)
{
   saveSettings();
   if(closeAllFiles()) {
      emit signalKillEmAll();   // kill all subprocesses
      Event->accept();
      qApp->quit();
   }
   else
      Event->ignore();
}

//-----------------------------------------------------------------
// Saves settings
void QucsApp::saveSettings()
{
  saveApplSettings();
}

// --------------------------------------------------------------------
// Is called when the toolbar button is pressed to go into a subcircuit.
void QucsApp::slotIntoHierarchy()
{
  slotHideEdit(); // disable text edit of component property

  Schematic *Doc = (Schematic*)DocumentTab->currentWidget();
  Component *pc = Doc->searchSelSubcircuit();
  if(pc == nullptr) { return; }

  QString s = pc->getSubcircuitFile();
  if(!gotoPage(s)) { return; }

  HierarchyHistory.push(Doc->getDocName()); //remember for the way back
  popH->setEnabled(true);
}

// --------------------------------------------------------------------
// Is called when the toolbar button is pressed to leave a subcircuit.
void QucsApp::slotPopHierarchy()
{
  slotHideEdit(); // disable text edit of component property

  if(HierarchyHistory.size() == 0) return;

  QString Doc = HierarchyHistory.pop();

  if(!gotoPage(Doc)) {
    HierarchyHistory.push(Doc);
    return;
  }

  if(HierarchyHistory.size() == 0) {
    popH->setEnabled(false);
  }
}

// --------------------------------------------------------------
void QucsApp::slotShowAll()
{
  slotHideEdit(); // disable text edit of component property
  getDoc()->showAll();
}

// --------------------------------------------------------------
void QucsApp::slotZoomToSelection()
{
    slotHideEdit(); // disable text edit of component property
    getDoc()->zoomToSelection();
}

// -----------------------------------------------------------
// Sets the scale factor to 1.
void QucsApp::slotShowOne()
{
  slotHideEdit(); // disable text edit of component property
  getDoc()->showNoZoom();
}

// -----------------------------------------------------------
void QucsApp::slotZoomOut()
{
  slotHideEdit(); // disable text edit of component property
  getDoc()->zoomBy(0.5f);
}

/*!
 * \brief QucsApp::slotTune
 *  is called when the tune toolbar button is pressed.
 */
void QucsApp::slotTune(bool checked)
{
    if (checked)
    {
        QWidget *w = DocumentTab->currentWidget(); // remember from which Tab the tuner was started
        if (isTextDocument(w))
        {
            //Probably digital Simulation
            QMessageBox::warning(this, "Not implemented",
                                 "Currently tuning is not supported for this document type", QMessageBox::Ok);
            tune->blockSignals(true);
            tune->setChecked(false);
            tune->blockSignals(false);
            return;
        }

        Schematic* d(dynamic_cast<Schematic*>(w));
        assert(d);

        bool found = false;
        bool digi_found = false;
        bool exit = false;
        for (Component* pc : d->a_DocComps) {
            if (pc->isSimulation) {
                found = true;
            }
            if (pc->Type == isDigitalComponent) {
                digi_found = true;
                exit = true;
            }
        }
        if (!found) {
            QMessageBox::warning(this,tr("Error"),tr("No simulations found. Tuning not possible."
                                                     " Please add at least one simulation."));
            exit = true;
        }
        if (digi_found) {
            QMessageBox::warning(this,tr("Error"),tr("Tuning not possible for digital simulation. "
                                                     "Only analog simulation supported."));
        }
        if (d->a_Diagrams->empty() && !d->getSimOpenDpl()) {
            QMessageBox::warning(this,tr("Error"),tr("Tuning has no effect without diagrams. "
                                                     "Add at least one diagram on schematic."));
            exit = true;
        }

        if (exit) {
            tune->blockSignals(true);
            tune->setChecked(false);
            tune->blockSignals(false);
            return;
        }


        // instance of tuner
        TuningMode = true;
        tunerDia = new TunerDialog(w, this);//The object can be instantiated here since when checked == false the memory will be freed
        // inform the Tuner Dialog when a component is deleted
        connect(d, SIGNAL(signalComponentDeleted(Component *)),
                tunerDia, SLOT(slotComponentDeleted(Component *)));

        slotHideEdit(); // disable text edit of component property
        simulateToolbar->setEnabled(false); // disable workToolbar to preserve TuneMouseAction

        MousePressAction = &MouseActions::MPressTune;
        MouseReleaseAction = nullptr; //While Tune is active release is not needed. This puts Press Action back to normal select

        tunerDia->show();
    }
    else
    {
        this->simulateToolbar->setEnabled(true);

        // MouseActions are reset in closing of tunerDialog class
        tunerDia->close();//According to QWidget documentation (http://doc.qt.io/qt-4.8/qwidget.html#close),
                          //the object is removed since it has the Qt::WA_DeleteOnClose flag
        TuningMode = false;
    }
}


QWidget *QucsApp::getSchematicWidget(QucsDoc *Doc)
{
    QWidget *w = nullptr;
    QFileInfo Info(QucsSettings.QucsWorkDir.filePath(Doc->getDataDisplay()));
    int z = 0;
    QFileInfo sch_inf(Doc->getDocName());
    QString sch_name = sch_inf.absolutePath() + QDir::separator() + Doc->getDataDisplay();
    QucsDoc *d = findDoc(sch_name, &z);  // check if schematic is already open in a Tab

    if (d)
    {
        // schematic already loaded
        // this should be the simulation schematic of this data display
        w = DocumentTab->widget(z);
    }
    else
    {
        // schematic not yet loaded
        int i = 0;
        int No = DocumentTab->currentIndex(); // remember current Tab
        if(Info.suffix() == "sch" || Info.suffix() == "dpl" ||
           Info.suffix() == "sym") {
          d = new Schematic(this, Info.absoluteFilePath());
          i = DocumentTab->addTab((Schematic *)d, QPixmap(":/bitmaps/empty.xpm"), Info.fileName());
        } else {
          d = new TextDoc(this, Info.absoluteFilePath());
          i = DocumentTab->addTab((TextDoc *)d, QPixmap(":/bitmaps/empty.xpm"), Info.fileName());
        }
        DocumentTab->setCurrentIndex(i); // temporarily switch to the newly created Tab

        if(d->load()) {
          // document loaded successfully
          w = DocumentTab->widget(i);
        } else {
          // failed loading document
          // load() above has already shown a QMessageBox about not being able to load the file
          delete d;
          DocumentTab->setCurrentIndex(No);
        }
        DocumentTab->setCurrentIndex(No);
    }
    return w;
}

/*!
 * \brief QucsApp::slotSimulate
 *  is called when the simulate toolbar button is pressed.
*/
void QucsApp::slotSimulate(QWidget *w)
{

  if (w == nullptr)
      w = DocumentTab->currentWidget();

  //Check is schematic digital
  bool isDigital = false;
  if (!isTextDocument(w)) {
      Schematic* schematicPtr = (Schematic*)w;
      isDigital = schematicPtr->isDigitalCircuit();

      if (isDigital && schematicPtr->getShowBias() == 0) {
          QMessageBox::warning(this,tr("Simulate schematic"),
                                    tr("DC bias simulation mode is not supported "
                                       "for digital schematic!"));
          return;
      }
  }

  // The AltAWR engine route (the GUI simulator of the imported pages): a
  // page with a working sidecar (<AltawrCanonical>, restored on open)
  // evaluates its canonical document in-process — zero dialogs, the named
  // journal + status line instead.
  Schematic* altawrPage = dynamic_cast<Schematic*>(w);
#if ALTAWR_BRIDGE
  if (altawrPage != nullptr && !altawrPage->getAltawrCanonical().isEmpty()) {
      altawrEngineSimulate(altawrPage);
      return;
  }
#endif

  // The AltAWR import guard (the UX parity): the readable-import pages
  // carry models qucsator/SPICE do not define (the rccoax SPfile
  // placeholders, the negative-length COAX) — their certified evaluation
  // runs on the AltAWR engine through the canonical document. Keep the
  // page out of the netlisters with one named dialog instead of the SPICE
  // netlist error. LAST RESORT: only a page whose sidecar reference is
  // absent reaches this dialog (the route above owns the working sidecar).
  if (altawrPage != nullptr && altawrPage->getIsAltawrImported()) {
      QString message = tr(
          "Сертифицированное вычисление этой страницы выполняется движком "
          "AltAWR через canonical-документ.\n\n"
          "Модели импортированной страницы (RCCOAX/COAXI2) для qucsator/SPICE "
          "не определены — обычная симуляция здесь не запускается.");
      if (fileAltawrRun != nullptr) // the Run action only exists in ALTAWR builds
          message += QLatin1Char('\n') + tr(
              "Используйте AltAWR-движок: меню Файл → «Run AltAWR "
              "optimization...».");
      QMessageBox::information(this, tr("AltAWR canonical import"), message);
      return;
  }

  if (QucsSettings.DefaultSimulator!=spicecompat::simQucsator && !isDigital) {
      slotSimulateWithSpice();
      return;
  }

  slotHideEdit(); // disable text edit of component property

  QucsDoc *Doc;

  if(isTextDocument (w)) {
    Doc = (QucsDoc*)((TextDoc*)w);
    if(Doc->getSimTime().isEmpty() && ((TextDoc*)Doc)->simulation) {
      DigiSettingsDialog *d = new DigiSettingsDialog((TextDoc*)Doc);
      if(d->exec() == QDialog::Rejected)
        return;
    }
  }
  else
    Doc = (QucsDoc*)((Schematic*)w);

  if(Doc->getDocName().isEmpty()) // if document 'untitled' ...
    if(!saveAs()) return;    // ... save schematic before

  // Perhaps the document was modified from another program ?
  QFileInfo Info(Doc->getDocName());
  QString ext = Info.suffix();
  if(Doc->getLastSaved().isValid()) {
    if(Doc->getLastSaved() < Info.lastModified()) {
      int No = QMessageBox::warning(this, tr("Warning"),
               tr("The document was modified by another program !") + '\n' +
               tr("Do you want to reload or keep this version ?"),
               QMessageBox::Yes|QMessageBox::No);
      if(No == QMessageBox::Yes)
        Doc->load();
    }
  }

  slotResetWarnings();

  if(Info.suffix() == "m" || Info.suffix() == "oct") {
    // It is an Octave script.
    if(Doc->getDocChanged())
      Doc->save();
    slotViewOctaveDock(true);
    octave->runOctaveScript(Doc->getDocName());
    return;
  }

  if (ext == "dpl") {
      // simulation started from Data Display: open referenced schematic
      w = getSchematicWidget(Doc);
  }

  SimMessage *sim = new SimMessage(w, this);
  sim->setDocWidget(w);
  // disconnect is automatically performed, if one of the involved objects
  // is destroyed !
  connect(sim, SIGNAL(SimulationEnded(int, SimMessage*)), this,
    SLOT(slotAfterSimulation(int, SimMessage*)));
  connect(sim, SIGNAL(displayDataPage(QString&, QString&)),
    this, SLOT(slotChangePage(QString&, QString&)));

  if (TuningMode == true) {
      connect(sim, SIGNAL(progressBarChanged(int)), tunerDia, SLOT(slotUpdateProgressBar(int)));
  } else { //It doesn't make sense to connect the slot outside the tuning mode
      sim->show();
  }

  if(!sim->startProcess()) {
      if (TuningMode == true) sim->show();//The message window is hidden when the tuning mode is active, but in case of error such window pops up
      return;
  }

  // to kill it before qucs ends
  connect(this, SIGNAL(signalKillEmAll()), sim, SLOT(slotClose()));
}

// ------------------------------------------------------------------------
// Is called after the simulation process terminates.
void QucsApp::slotAfterSimulation(int Status, SimMessage *sim)
{

  if(Status != 0) { // errors ocurred ?
      if (TuningMode) {
          sim->show();
          tunerDia->SimulationEnded();
      }
      return;
  }

  if(sim->ErrText->document()->lineCount() > 1)   // were there warnings ?
    slotShowWarnings();

  int i=0;
  QWidget *w;  // search, if page is still open
  while((w=DocumentTab->widget(i++)) != nullptr)
    if(w == sim->DocWidget)
      break;

  if(sim->showBias == 0) {  // paint dc bias into schematic ?
    sim->slotClose();   // close and delete simulation window
    if(w) {  // schematic still open ?
      SweepDialog *Dia = new SweepDialog((Schematic*)sim->DocWidget);

      // silence warning about unused variable.
      Q_UNUSED(Dia)
    }
  }
  else {
    if(sim->SimRunScript) {
      // run script
      octave->startOctave();
      octave->runOctaveScript(sim->Script);
    }
    if(sim->SimOpenDpl) {
      // switch to data display
      if(sim->DataDisplay.right(2) == ".m" ||
        sim->DataDisplay.right(4) == ".oct") {  // Is it an Octave script?
        octave->startOctave();
        octave->runOctaveScript(sim->DataDisplay);
      }
      else
        slotChangePage(sim->DocName, sim->DataDisplay);
      //sim->slotClose();   // close and delete simulation window
    }
    else {
        if(w) {
            if(!isTextDocument (sim->DocWidget)) {
                int idx = Category::getModulesNr (QObject::tr("diagrams"));
                CompChoose->setCurrentIndex(idx);   // switch to diagrams
                slotSetCompView (idx);
                // load recent simulation data (if document is still open)
                ((Schematic*)sim->DocWidget)->reloadGraphs();
            }
        }
    }
  }

  if(!isTextDocument (sim->DocWidget)) {
    //((Schematic*)sim->DocWidget)->viewport()->update();
    ((Schematic*)DocumentTab->currentWidget())->viewport()->update();
  }

  // Kill the simulation process, otherwise we have 200+++ sims in the background
  if(TuningMode) {
    sim->slotClose();
    tunerDia->SimulationEnded();
  }

  // Run the CMD blocks (system commands) present on the schematic
  if (!isTextDocument(sim->DocWidget)) {
    runPostSimCommands((Schematic*)sim->DocWidget);
  }

}

// ------------------------------------------------------------------------
void QucsApp::slotDCbias()
{
  getDoc()->setShowBias(0);
  slotSimulate();
}

// ------------------------------------------------------------------------
// Changes to the corresponding data display page or vice versa.
void QucsApp::slotChangePage(const QString& DocName, const QString& DataDisplay)
{
  if(DataDisplay.isEmpty())  return;

  QFileInfo Info(DocName);
  QString Name = Info.path() + QDir::separator() + DataDisplay;

  QWidget  *w = DocumentTab->currentWidget();

  int z = 0;  // search, if page is already loaded
  QucsDoc * d = findDoc (Name, &z);

  if(d)
    DocumentTab->setCurrentIndex(z);
  else {   // no open page found ?
    QString ext = QucsDoc::fileSuffix (DataDisplay);

    int i = 0;
    if (ext != "vhd" && ext != "vhdl" && ext != "v" && ext != "va" &&
      ext != "oct" && ext != "m") {
      d = new Schematic(this, Name);
      i = addDocumentTab((Schematic *)d, DataDisplay);
    }
    else {
      d = new TextDoc(this, Name);
      i = addDocumentTab((TextDoc *)d, DataDisplay);
    }
    DocumentTab->setCurrentIndex(i);

    QFile file(Name);
    if(file.open(QIODevice::ReadOnly)) {      // try to load document
      file.close();
      if(!d->load()) {
        delete d;
        return;
      }
    }
    else {
      if(file.open(QIODevice::ReadWrite)) {  // if document doesn't exist, create
        d->setDataDisplay(Info.fileName());
        slotUpdateTreeview();
      }
      else {
        QMessageBox::critical(this, tr("Error"), tr("Cannot create ")+Name);
        return;
      }
      file.close();
    }

    d->becomeCurrent(true);
    // The kill-recovery offer (acceptance 13.1): a freshly loaded schematic
    // with a valid checkpoint next to it offers the Continue flow once per
    // path per session.
    altawrOfferCheckpointResume(Name);
  }


  if(DocumentTab->currentWidget() == w)      // if page not ...
    if(!isTextDocument (w))
      ((Schematic*)w)->reloadGraphs();  // ... changes, reload here !

  TabView->setCurrentIndex(2);   // switch to "Component"-Tab
  if (Name.right(4) == ".dpl") {
    int i = Category::getModulesNr (QObject::tr("diagrams"));
    CompChoose->setCurrentIndex(i);   // switch to diagrams
    slotSetCompView (i);
  }
}

// -------------------------------------------------------------------
// Changes to the data display of current page.
void QucsApp::slotToPage()
{
  QucsDoc *d = getDoc();
  if(d->getDataDisplay().isEmpty()) {
    QMessageBox::critical(this, tr("Error"), tr("No page set !"));
    return;
  }

  if(d->getDocName().right(2) == ".m" ||
     d->getDocName().right(4) == ".oct")
    slotViewOctaveDock(true);
  else
    slotChangePage(d->getDocName(), d->getDataDisplay());
}

// -------------------------------------------------------------------
// Called when file name in Project View is double-clicked
//   or open is selected in the context menu
void QucsApp::slotOpenContent(const QModelIndex &idx)
{
  editText->setHidden(true); // disable text edit of component property

  // Get the selection model
  QItemSelectionModel *selectionModel = Content->selectionModel();

  // Handle multiple selections if CTRL is pressed or from context menu
  // OR if Shift is pressed during double click
  if ((QApplication::keyboardModifiers() & (Qt::ControlModifier | Qt::ShiftModifier)) ||
      (sender() == ActionCMenuOpen && selectionModel->hasSelection())) {

    QModelIndexList selected = selectionModel->selectedIndexes();
    QSet<QString> openedFiles; // To avoid opening duplicates

     // We only want column 0 items (file names)
    for (const QModelIndex &index : selected) {
      if (index.column() == 0 && index.parent().isValid()) {
        QString filename = index.sibling(index.row(), 0).data().toString();
        QString note = index.sibling(index.row(), 1).data().toString();
        QFileInfo Info(QucsSettings.QucsWorkDir.filePath(filename));

        // Only open each file once
        if (!openedFiles.contains(Info.absoluteFilePath())) {
          openFileFromProjectView(Info, note);
          openedFiles.insert(Info.absoluteFilePath());
        }
      }
    }
    return;
  }

  if (!idx.isValid() || !idx.parent().isValid()) {
    return;
  }

  QString filename = idx.sibling(idx.row(), 0).data().toString();
  QString note = idx.sibling(idx.row(), 1).data().toString();
  QFileInfo Info(QucsSettings.QucsWorkDir.filePath(filename));
  openFileFromProjectView(Info, note);
}

/**
 * Opens a file from the project view based on its file type
 * @param Info - QFileInfo object containing file information
 * @param note - Optional note from the project view (used for subcircuits)
 */
void QucsApp::openFileFromProjectView(const QFileInfo &Info, const QString &note)
{
  QString extName = Info.suffix().toLower();
  QString absolutePath = Info.absoluteFilePath();

   // Handle Qucs document types
  if (extName == "sch" || extName == "dpl" || extName == "vhdl" ||
      extName == "vhd" || extName == "v" || extName == "va" ||
      extName == "m" || extName == "oct" || extName == "net" || extName == "sym") {

    gotoPage(absolutePath);
    updateRecentFilesList(absolutePath);
    slotUpdateRecentFiles();

    // Special handling for subcircuits
    if (note.isEmpty() && extName == "sch") {
      return;
    }

    // Set selection mode if not in subcircuit
    select->blockSignals(true);
    select->setChecked(true);
    select->blockSignals(false);

    activeAction = select;
    MouseMoveAction = nullptr;
    MousePressAction = &MouseActions::MPressSelect;
    MouseReleaseAction = &MouseActions::MReleaseSelect;
    MouseDoubleClickAction = &MouseActions::MDoubleClickSelect;
    return;
  }

  // Handle data files
  if (extName == "dat") {
    editFile(absolutePath);
    return;
  }

  // Handle S-parameter files
  if (extName == "s1p" || extName == "s2p" || extName == "s3p" || extName == "s4p") {
    QStringList args;
    args << absolutePath;
    launchTool(QUCS_NAME "spar-viewer", "s-parameter viewer", args);
    return;
  }

  // Try to find a user-defined program for the file extension
  QStringList com;
  QStringList::const_iterator it = QucsSettings.FileTypes.constBegin();
  while (it != QucsSettings.FileTypes.constEnd()) {
    if (extName == (*it).section('/', 0, 0)) {
      QString progName = (*it).section('/', 1, 1);
      com = progName.split(" ");
      com << absolutePath;

      QProcess *Program = new QProcess();
      QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
      env.insert("PATH", env.value("PATH"));
      Program->setProcessEnvironment(env);
      QString cmd = com.at(0);
      QStringList com_args = com;
      com_args.removeAt(0);
      Program->start(cmd, com_args);

      if (Program->state() != QProcess::Running &&
          Program->state() != QProcess::Starting) {
        QMessageBox::critical(this, tr("Error"),
                              tr("Cannot start \"%1\"!").arg(absolutePath));
        delete Program;
      }
      return;
    }
    it++;
  }

         // Fallback to system default handler
  QUrl fileUrl = QUrl::fromLocalFile(absolutePath);
  if (!QDesktopServices::openUrl(fileUrl)) {
    // If system handler fails, try opening as text file
    editFile(absolutePath);
  }
}



// ---------------------------------------------------------
// Is called when the mouse is clicked within the Content QListView.
void QucsApp::slotSelectSubcircuit(const QModelIndex &idx)
{
  editText->setHidden(true); // disable text edit of component property

  if(!idx.isValid()) {   // mouse button pressed not over an item ?
    Content->clearSelection();  // deselect component in ListView
    return;
  }

  bool isVHDL = false;
  bool isVerilog = false;
  QModelIndex parentIdx = idx.parent();
  if(!parentIdx.isValid()) { return; }

  QString category = parentIdx.data().toString();

  if(category == tr("Schematics")) {
    if(idx.sibling(idx.row(), 1).data().toString().isEmpty())
      return;   // return, if not a subcircuit
  }
  else if(category == tr("VHDL"))
    isVHDL = true;
  else if(category == tr("Verilog"))
    isVerilog = true;
  else
    return;

  QString filename = idx.sibling(idx.row(), 0).data().toString();
  QString note = idx.sibling(idx.row(), 1).data().toString();
  int idx_pag = DocumentTab->currentIndex();
  QString tab_titl = "";
  if (idx_pag>=0) tab_titl = DocumentTab->tabText(idx_pag);
  if (filename == tab_titl ) return; // Forbid to paste subcircuit into itself.

  // delete previously selected elements
  if(view->selElem != nullptr)  delete view->selElem;
  view->selElem = nullptr;

  // toggle last toolbar button off
  if(activeAction) {
    activeAction->blockSignals(true); // do not call toggle slot
    activeAction->setChecked(false);       // set last toolbar button off
    activeAction->blockSignals(false);
  }
  activeAction = nullptr;

  Component *Comp;
  if(isVHDL)
    Comp = new VHDL_File();
  else if(isVerilog)
    Comp = new Verilog_File();
  else
    Comp = new Subcircuit();
  Comp->Props.first()->Value = idx.sibling(idx.row(), 0).data().toString();
  Comp->recreate();
  view->selElem = Comp;

  MouseMoveAction = &MouseActions::MMoveElement;
  MousePressAction = &MouseActions::MPressElement;
  MouseReleaseAction = nullptr;
  MouseDoubleClickAction = nullptr;
}

// ---------------------------------------------------------
// Is called when the mouse is clicked within the Content QListView.
void QucsApp::slotSelectLibComponent(QTreeWidgetItem *item)
{
    // get the current document
    Schematic *Doc = (Schematic*)DocumentTab->currentWidget();

    // if the current document is a schematic activate the paste
    if(!isTextDocument(Doc))
    {
        // if there's not a higher level item, this is a top level item,
        // not a component item so return
        if(item->parent() == nullptr) return;
        if(item->text(1).isEmpty()) return;   // return, if not a subcircuit

        // copy the subcircuit schematic to the clipboard
        QClipboard *cb = QApplication::clipboard();
        QString model = item->text(1);
        QString name = item->text(0);
        QString list = item->text(2);
        QString lib = item->text(3);
        cb->setText(item->text(1));
        qDebug()<<name<<lib;

        QString content;
        CompDescr->clear();

        CompDescr->setText("Name: " + name);
        CompDescr->append("Library: " + lib);
        CompDescr->append("----------------------------");
        if(!getSection("Description", list, content)) {
            QMessageBox::critical(this, tr("Error"), tr("Library is corrupt."));
            return;
        }
        CompDescr->append(content);
        CompDescr->moveCursor(QTextCursor::Start);

        if(getSection("Model", list, content)) {
            Symbol->ModelString = content;
        }

        if(getSection("Spice", list, content)) {
            Symbol->SpiceString = content;
        }

        if(getSection("VHDLModel", list, content)) {
            Symbol->VHDLModelString = content;
        }

        if(getSection("VerilogModel", list, content)) {
            Symbol->VerilogModelString = content;
        }

        if(!getSection("Symbol", list, content)) {
            QMessageBox::critical(this, tr("Error"), tr("Library is corrupt."));
            return;
        }
        Symbol->setSymbol(content,lib,name);

        // activate the paste command
        slotEditPaste (true);
    }

}


// ---------------------------------------------------------
// This function is called if the document type changes, i.e.
// from schematic to text document or vice versa.
void QucsApp::switchSchematicDoc (bool SchematicMode)
{
  // switch our scroll key actions on/off according to SchematicMode
  cursorLeft->setEnabled(SchematicMode);
  cursorRight->setEnabled(SchematicMode);
  cursorUp->setEnabled(SchematicMode);
  cursorDown->setEnabled(SchematicMode);

  // text document
  if (!SchematicMode) {
    if (activeAction) {
      activeAction->blockSignals (true); // do not call toggle slot
      activeAction->setChecked(false);       // set last toolbar button off
      activeAction->blockSignals (false);
    }
    activeAction = select;
    select->blockSignals (true);
    select->setChecked(true);
    select->blockSignals (false);
  }
  // schematic document
  else {
    MouseMoveAction = nullptr;
    MousePressAction = &MouseActions::MPressSelect;
    MouseReleaseAction = &MouseActions::MReleaseSelect;
    MouseDoubleClickAction = &MouseActions::MDoubleClickSelect;
  }

  selectMarker->setEnabled (SchematicMode);
  alignTop->setEnabled (SchematicMode);
  alignBottom->setEnabled (SchematicMode);
  alignLeft->setEnabled (SchematicMode);
  alignRight->setEnabled (SchematicMode);
  centerHor->setEnabled (SchematicMode);
  centerVert->setEnabled (SchematicMode);
  distrHor->setEnabled (SchematicMode);
  distrVert->setEnabled (SchematicMode);
  onGrid->setEnabled (SchematicMode);
  moveText->setEnabled (SchematicMode);
  filePrintFit->setEnabled (SchematicMode);
  editRotate->setEnabled (SchematicMode);
  editMirror->setEnabled (SchematicMode);
  editMirrorY->setEnabled (SchematicMode);
  intoH->setEnabled (SchematicMode);
  popH->setEnabled (SchematicMode);
  dcbias->setEnabled (SchematicMode);
  insWire->setEnabled (SchematicMode);
  insLabel->setEnabled (SchematicMode);
  insPort->setEnabled (SchematicMode);
  insGround->setEnabled (SchematicMode);
  insEquation->setEnabled (SchematicMode);
  setMarker->setEnabled (SchematicMode);
  setDiagramLimits->setEnabled (SchematicMode);

  exportAsImage->setEnabled (SchematicMode); // only export schematic, no text

  editFind->setEnabled (!SchematicMode);
  insEntity->setEnabled (!SchematicMode);

  buildModule->setEnabled(!SchematicMode); // only build if VA document
}

// ---------------------------------------------------------
void QucsApp::switchEditMode(bool SchematicMode)
{
  fillComboBox(SchematicMode);
  slotSetCompView(0);

  intoH->setEnabled(SchematicMode);
  popH->setEnabled(SchematicMode);
  editActivate->setEnabled(SchematicMode);
  changeProps->setEnabled(SchematicMode);
  insEquation->setEnabled(SchematicMode);
  insGround->setEnabled(SchematicMode);
  insWire->setEnabled(SchematicMode);
  insLabel->setEnabled(SchematicMode);
  setMarker->setEnabled(SchematicMode);
  setDiagramLimits->setEnabled(SchematicMode);
  selectMarker->setEnabled(SchematicMode);
  simulate->setEnabled(SchematicMode);
  // no search in "symbol painting mode" as only paintings should be used
  CompSearch->setEnabled(SchematicMode);
  CompSearchClear->setEnabled(SchematicMode);
}

// ---------------------------------------------------------
void QucsApp::changeSchematicSymbolMode(Schematic *Doc)
{
  if(Doc->getSymbolMode()) {
    // go into select modus to avoid placing a forbidden element
    select->setChecked(true);

    switchEditMode(false);
  }
  else
    switchEditMode(true);
}

// ---------------------------------------------------------
bool QucsApp::isTextDocument(QWidget *w) {
  return w->inherits("QPlainTextEdit");
}

// ---------------------------------------------------------
// Is called if the "symEdit" action is activated, i.e. if the user
// switches between the two painting mode: Schematic and (subcircuit)
// symbol.
void QucsApp::slotSymbolEdit()
{
  QWidget *w = DocumentTab->currentWidget();

  // in a text document (e.g. VHDL)
  if (isTextDocument (w)) {
    TextDoc *TDoc = (TextDoc*)w;
    if (!TDoc->getDocName().endsWith(".va")) {
        QMessageBox::warning(this,tr("Error"),
                tr("Symbol editing supported only for schematics and Verilog-A documents!"));
        return;
    } else {
      QMessageBox::warning(this,tr("Warning"),
                tr("Attaching symbols to Verilog-A sources is deprecated and not recommended "
                   "for new designs. Use SPICE generic device instead. See the documentation "
                   "for more details."));
    }
    // set 'DataDisplay' document of text file to symbol file
    QFileInfo Info(TDoc->getDocName());
    QString sym = Info.completeBaseName()+".sym";
    TDoc->setDataDisplay(sym);

    // symbol file already loaded?
    int paint_mode = 0;
    if (!findDoc (QucsSettings.QucsWorkDir.filePath(sym)))
      paint_mode = 1;

    // change current page to appropriate symbol file
    slotChangePage(TDoc->getDocName(),TDoc->getDataDisplay());

    // set 'DataDisplay' document of symbol file to original text file
    Schematic *SDoc = (Schematic*)DocumentTab->currentWidget();
    SDoc->setDataDisplay(Info.fileName());

    // change into symbol mode
    if (paint_mode) // but only switch coordinates if newly loaded
      SDoc->switchPaintMode();
    SDoc->setSymbolMode(true);
    changeSchematicSymbolMode(SDoc);
    SDoc->becomeCurrent(true);
    SDoc->viewport()->update();
  }
  // in a normal schematic, symbol file
  else {
    Schematic *SDoc = (Schematic*)w;
    if (!SDoc->getIsSymbolOnly()) {
      slotHideEdit(); // disable text edit of component property
      SDoc->switchPaintMode();   // twist the view coordinates
      changeSchematicSymbolMode(SDoc);
      SDoc->becomeCurrent(true);
      SDoc->viewport()->update();
    }
  }
}

// -----------------------------------------------------------
void QucsApp::slotPowerMatching()
{
  QWidget *w = DocumentTab->currentWidget(); // remember from which Tab the tuner was started
  if (isTextDocument(w)) return;
  if(!view->focusElement) return;
  if(view->focusElement->Type != isMarker) return;
  Marker *pm = (Marker*)view->focusElement;

//  double Z0 = 50.0;
  QString Var = pm->pGraph->Var;
  double Imag = pm->powImag();
  if(Var == "Sopt")  // noise matching ?
    Imag *= -1.0;

  MatchDialog *Dia = new MatchDialog(this);
//  Dia->Ref1Edit->setText(QString::number(Z0));
  Dia->setS11LineEdits(pm->powReal(), Imag);
  Dia->setFrequency(pm->powFreq());
  Dia->setTwoPortMatch(false); // will also cause the corresponding impedance LineEdit to be updated

  Schematic *sch = dynamic_cast<Schematic*>(w);
  if (sch->getSimOpenDpl() || sch->getDocName().endsWith(".dpl")) {
      slotToPage();
  }
  if(Dia->exec() != QDialog::Accepted)
    return;
}

// -----------------------------------------------------------
void QucsApp::slot2PortMatching()
{
  QWidget *w = DocumentTab->currentWidget(); // remember from which Tab the tuner was started
  if (isTextDocument(w)) return;
  if(!view->focusElement) return;
  if(view->focusElement->Type != isMarker) return;
  Marker *pm = (Marker*)view->focusElement;

  QString DataSet;
  Schematic *Doc = (Schematic*)DocumentTab->currentWidget();
  int z = pm->pGraph->Var.indexOf(':');
  if(z <= 0)  DataSet = Doc->getDataSet();
  else  DataSet = pm->pGraph->Var.mid(z+1);
  double Freq = pm->powFreq();

  QFileInfo Info(Doc->getDocName());
  DataSet = Info.path()+QDir::separator()+DataSet;

  Diagram *Diag = new Diagram();

  // FIXME: use normal Diagrams.
  Graph *pg = new Graph(Diag, "S[1,1]");
  Diag->Graphs.append(pg);
  if(!pg->loadDatFile(DataSet)) {
    QMessageBox::critical(0, tr("Error"), tr("Could not load S[1,1]."));
    return;
  }

  pg = new Graph(Diag, "S[1,2]");
  Diag->Graphs.append(pg);
  if(!pg->loadDatFile(DataSet)) {
    QMessageBox::critical(0, tr("Error"), tr("Could not load S[1,2]."));
    return;
  }

  pg = new Graph(Diag, "S[2,1]");
  Diag->Graphs.append(pg);
  if(!pg->loadDatFile(DataSet)) {
    QMessageBox::critical(0, tr("Error"), tr("Could not load S[2,1]."));
    return;
  }

  pg = new Graph(Diag, "S[2,2]");
  Diag->Graphs.append(pg);
  if(!pg->loadDatFile(DataSet)) {
    QMessageBox::critical(0, tr("Error"), tr("Could not load S[2,2]."));
    return;
  }

  DataX const *Data = Diag->Graphs.first()->axis(0);
  if(Data->Var != "frequency") {
    QMessageBox::critical(0, tr("Error"), tr("Wrong dependency!"));
    return;
  }

  double *Value = Data->Points;
  // search for values for chosen frequency
  for(z=0; z<Data->count; z++)
    if(*(Value++) == Freq) break;

  // get S-parameters
  double S11real = *(Diag->Graphs.at(0)->cPointsY + 2*z);
  double S11imag = *(Diag->Graphs.at(0)->cPointsY + 2*z + 1);
  double S12real = *(Diag->Graphs.at(1)->cPointsY + 2*z);
  double S12imag = *(Diag->Graphs.at(1)->cPointsY + 2*z + 1);
  double S21real = *(Diag->Graphs.at(2)->cPointsY + 2*z);
  double S21imag = *(Diag->Graphs.at(2)->cPointsY + 2*z + 1);
  double S22real = *(Diag->Graphs.at(3)->cPointsY + 2*z);
  double S22imag = *(Diag->Graphs.at(3)->cPointsY + 2*z + 1);
  delete Diag;

  MatchDialog *Dia = new MatchDialog(this);
  Dia->setTwoPortMatch(true);
  Dia->setFrequency(Freq);
  Dia->setS11LineEdits(S11real, S11imag);
  Dia->setS12LineEdits(S12real, S12imag);
  Dia->setS21LineEdits(S21real, S21imag);
  Dia->setS22LineEdits(S22real, S22imag);

  Schematic *sch = dynamic_cast<Schematic*>(w);
  if (sch->getSimOpenDpl() || sch->getDocName().endsWith(".dpl")) {
      slotToPage();
  }
  if(Dia->exec() != QDialog::Accepted)
    return;
}

// -----------------------------------------------------------
// Is called if the "edit" action is clicked on right mouse button menu.
void QucsApp::slotEditElement()
{
  if(view->focusMEvent)
    view->editElement((Schematic*)DocumentTab->currentWidget(), view->focusMEvent);
}

// -----------------------------------------------------------
// Hides the edit for component property. Called e.g. if QLineEdit
// looses the focus.
void QucsApp::slotHideEdit()
{
  editText->setParent(this, Qt::WindowFlags());
  editText->setHidden(true);
}

// -----------------------------------------------------------
// set document tab icon to smallsave_xpm or empty_xpm
void QucsApp::slotFileChanged(bool changed)
{
  setDocumentTabChanged(DocumentTab->currentIndex(), changed);
}

// -----------------------------------------------------------
// Update project view by call refresh function
// looses the focus.
void QucsApp::slotUpdateTreeview()
{
  Content->refresh();
}
/*
// -----------------------------------------------------------
// Searches the qucs path list for all schematic files and creates
// a hash for lookup later
void QucsApp::updateSchNameHash(void)
{
    // update the list of paths to search in qucsPathList, this
    // removes nonexisting entries
    updatePathList();

    // now go through the paths creating a map to all the schematic files
    // found in the directories. Note that we go through the list of paths from
    // first index to last index. Since keys are unique it means schematic files
    // in directories at the end of the list take precedence over those at the
    // start of the list, we should warn about shadowing of schematic files in
    // this way in the future
    QStringList nameFilter;
    nameFilter << "*.sch";

    // clear out any existing hash table entries
    schNameHash.clear();

    for (const QString& qucspath : qucsPathList) {
        QDir thispath(qucspath);
        // get all the schematic files in the directory
        QFileInfoList schfilesList = thispath.entryInfoList( nameFilter, QDir::Files );
        // put each one in the hash table with the unique key the base name of
        // the file, note this will overwrite the value if the key already exists
        for (const QFileInfo& schfile : schfilesList) {
            schNameHash[schfile.completeBaseName()] = schfile.absoluteFilePath();
        }
    }

    // finally check the home/working directory
    QDir thispath(QucsSettings.QucsWorkDir);
    QFileInfoList schfilesList = thispath.entryInfoList( nameFilter, QDir::Files );
    // put each one in the hash table with the unique key the base name of
    // the file, note this will overwrite the value if the key already exists
    for (const QFileInfo& schfile : schfilesList) {
        schNameHash[schfile.completeBaseName()] = schfile.absoluteFilePath();
    }
}
*/
/*
// -----------------------------------------------------------
// Searches the qucs path list for all spice files and creates
// a hash for lookup later
void QucsApp::updateSpiceNameHash()
{
    // update the list of paths to search in qucsPathList, this
    // removes nonexisting entries
    updatePathList();

    // now go through the paths creating a map to all the spice files
    // found in the directories. Note that we go through the list of paths from
    // first index to last index. Since keys are unique it means spice files
    // in directories at the end of the list take precedence over those at the
    // start of the list, we should warn about shadowing of spice files in
    // this way in the future

    // clear out any existing hash table entries
    spiceNameHash.clear();

    for (const QString& qucspath : qucsPathList) {
        QDir thispath(qucspath);
        // get all the schematic files in the directory
        QFileInfoList spicefilesList = thispath.entryInfoList( QucsSettings.spiceExtensions, QDir::Files );
        // put each one in the hash table with the unique key the base name of
        // the file, note this will overwrite the value if the key already exists
        for (const QFileInfo& spicefile : spicefilesList) {
            schNameHash[spicefile.completeBaseName()] = spicefile.absoluteFilePath();
        }
    }

    // finally check the home/working directory
    QDir thispath(QucsSettings.QucsWorkDir);
    QFileInfoList spicefilesList = thispath.entryInfoList( QucsSettings.spiceExtensions, QDir::Files );
    // put each one in the hash table with the unique key the base name of
    // the file, note this will overwrite the value if the key already exists
    for (const QFileInfo& spicefile : spicefilesList) {
        spiceNameHash[spicefile.completeBaseName()] = spicefile.absoluteFilePath();
    }
}
*/
// -----------------------------------------------------------
// update the list of paths, pruning non-existing paths
void QucsApp::updatePathList()
{
    // check each path actually exists, if not remove it
    QMutableListIterator<QString> i(qucsPathList);
    while (i.hasNext()) {
        i.next();
        QDir thispath(i.value());
        if (!thispath.exists())
        {
            // the path does not exist, remove it from the list
            i.remove();
        }
    }
}

// replace the old path list with a new one
void QucsApp::updatePathList(QStringList newPathList)
{
    // clear out the old path list
    qucsPathList.clear();

    // copy the new path into the path list
    for (const QString& path : newPathList)
    {
        qucsPathList.append(path);
    }
    // do the normal path update operations
    updatePathList();
}


void QucsApp::updateRecentFilesList(QString s)
{
  QSettings* settings = new QSettings("qucs","qucs_s");
  QucsSettings.RecentDocs.removeAll(s);
  QucsSettings.RecentDocs.prepend(s);
  if (QucsSettings.RecentDocs.size() > MaxRecentFiles) {
    QucsSettings.RecentDocs.removeLast();
  }
  settings->setValue("RecentDocs",QucsSettings.RecentDocs.join("*"));
  delete settings;
  slotUpdateRecentFiles();
}

void QucsApp::updateRecentProjectsList()
{
  QSettings* settings = new QSettings("qucs","qucs_s");
  settings->setValue("RecentProjects",QucsSettings.RecentProjects.join("*"));
  delete settings;
  slotUpdateRecentProjects();
}

void QucsApp::updateRecentProjectsList(QString pathToProj)
{
  QSettings* settings = new QSettings("qucs","qucs_s");
  QucsSettings.RecentProjects.removeAll(pathToProj);
  QucsSettings.RecentProjects.prepend(pathToProj);
  if (QucsSettings.RecentProjects.size() > MaxRecentFiles) {
    QucsSettings.RecentProjects.removeLast();
  }
  settings->setValue("RecentProjects",QucsSettings.RecentProjects.join("*"));
  delete settings;
  slotUpdateRecentProjects();
}

void QucsApp::slotSaveDiagramToGraphicsFile()
{
  slotSaveSchematicToGraphicsFile(true);
}

void QucsApp::slotSaveSchematicToGraphicsFile(bool diagram)
{
  ImageWriter *writer = new ImageWriter(lastExportFilename);
  writer->setDiagram(diagram);
  if (!writer->print(DocumentTab->currentWidget())) {
    lastExportFilename = writer->getLastSavedFile();
    statusBar()->showMessage(QObject::tr("Successfully exported"), 2000);
  }
  delete writer;
}


void QucsApp::slotSimSettings()
{
    SimSettingsDialog *SetDlg = new SimSettingsDialog(this);
    SetDlg->exec();
    delete SetDlg;
    fillSimulatorsComboBox();
}

void QucsApp::slotSimulateWithSpice()
{
    if (!isTextDocument(DocumentTab->currentWidget()))
    {
        Schematic* schematic(dynamic_cast<Schematic*>(DocumentTab->currentWidget()));
        if (TuningMode)
        {
            QFileInfo Info(schematic->getDocName());
            QString ext = Info.suffix();
            if (ext == "dpl")
            {
                QucsDoc *doc(dynamic_cast<QucsDoc*>(schematic));
                Q_ASSERT(doc != nullptr);
                schematic = dynamic_cast<Schematic*>(getSchematicWidget(doc));
                if (schematic == nullptr)
                {
                    return;
                }
            }
        }

        if (schematic->getDocName().isEmpty())
        {
            auto biasState = schematic->getShowBias();
            QMessageBox::warning(
                    this,
                    tr("Simulate schematic"),
                    tr("Schematic not saved! Simulation of unsaved schematic "
                      "not possible. Save schematic first!"));
            slotFileSaveAs();
            schematic->setShowBias(biasState);
        }
        ExternSimDialog *SimDlg = new ExternSimDialog(schematic, false);
        connect(SimDlg, SIGNAL(simulated(ExternSimDialog*)), this, SLOT(slotAfterSpiceSimulation(ExternSimDialog*)));
        connect(SimDlg, SIGNAL(warnings()), this, SLOT(slotShowWarnings()));
        connect(SimDlg, SIGNAL(success()), this, SLOT(slotResetWarnings()));

        if (TuningMode || schematic->getShowBias() == 0)
        {
            SimDlg->slotStart();
        }
        else
        {
            SimDlg->exec();
        }
        /*disconnect(SimDlg, SIGNAL(simulated()), this, SLOT(slotAfterSpiceSimulation()));
        disconnect(SimDlg, SIGNAL(warnings()), this, SLOT(slotShowWarnings()));
        disconnect(SimDlg, SIGNAL(success()), this, SLOT(slotResetWarnings()));*/
        /*if (SimDlg->wasSimulated && schematic->getSimOpenDpl())
            if (schematic->getShowBias() < 1) slotChangePage(schematic->getDocName(), schematic->getDataDisplay());
        delete SimDlg;*/
    }
    else
    {
        QMessageBox::warning(
                this,
                tr("Simulate schematic"),
                tr("Simulation of text document is not possible!"));
    }
}

void QucsApp::slotSaveNetlist()
{
    if (QucsSettings.DefaultSimulator == spicecompat::simQucsator)
    {
        QMessageBox::information(
                this,
                tr("Save netlist"),
                tr("This action is supported only for SPICE simulators!"));
        return;
    }

    if (!isTextDocument(DocumentTab->currentWidget()))
    {
        Schematic* schematic(dynamic_cast<Schematic*>(DocumentTab->currentWidget()));
        Q_ASSERT(schematic != nullptr);

        ExternSimDialog simDlg(schematic, a_netlist2Console, true);
        simDlg.slotSaveNetlist();
    }
}

void QucsApp::slotCdlSettings()
{
    std::unique_ptr<CdlSettingsDialog> dlg(new CdlSettingsDialog(this));
    dlg->exec();
}

void QucsApp::slotSaveCdlNetlist()
{
    if (!isTextDocument(DocumentTab->currentWidget()))
    {
        Schematic* schematic = dynamic_cast<Schematic*>(DocumentTab->currentWidget());
        Q_ASSERT(schematic != nullptr);

        if (a_netlist2Console)
        {
            QString netlistString;
            {
                QTextStream netlistStream(&netlistString);
                CdlNetlistWriter cdlWriter(netlistStream, schematic, QucsSettings.ResolveSpicePrefix);
                if (!cdlWriter.write())
                {
                    QMessageBox::critical(
                            this,
                            tr("Save CDL netlist"),
                            tr("Save CDL netlist failed!"),
                            QMessageBox::Ok);
                }
                printf("\nCDL netlist:\n%s\n", netlistString.toUtf8().constData());
                Content->refresh();
            }
        }
        else
        {
            QFileInfo inf(schematic->getDocName());
            QString filename = QFileDialog::getSaveFileName(
                    this,
                    tr("Save CDL netlist"),
                    inf.path() + QDir::separator() + "netlist.cdl",
                    "CDL netlist (*.cdl)");

            if (filename.isEmpty())
            {
                return;
            }

            QFile netlistFile(filename);
            if (netlistFile.open(QIODevice::WriteOnly))
            {
                QTextStream netlistStream(&netlistFile);
                CdlNetlistWriter cdlWriter(netlistStream, schematic, QucsSettings.ResolveSpicePrefix);
                if (!cdlWriter.write())
                {
                    QMessageBox::critical(
                            this,
                            tr("Save CDL netlist"),
                            tr("Save CDL netlist failed!"),
                            QMessageBox::Ok);
                }
                netlistFile.close();
                Content->refresh();
            }
        }
    }
}

void QucsApp::slotAfterSpiceSimulation(ExternSimDialog *SimDlg)
{
    Schematic *sch = (Schematic*)DocumentTab->currentWidget();
    disconnect(SimDlg,SIGNAL(simulated(ExternSimDialog *)),
               this,SLOT(slotAfterSpiceSimulation(ExternSimDialog *)));
    disconnect(SimDlg,SIGNAL(warnings()),this,SLOT(slotShowWarnings()));
    disconnect(SimDlg,SIGNAL(success()),this,SLOT(slotResetWarnings()));
    if (TuningMode && SimDlg->hasError()) {
        SimDlg->show();
        return;
    }
    if (SimDlg->wasSimulated()) {
        if(sch->getSimOpenDpl()) {
            if (sch->getShowBias() < 1) {
                if (!TuningMode) {
                    slotChangePage(sch->getDocName(),sch->getDataDisplay());
                } else if (!sch->getDocName().endsWith(".dpl")) {
                    slotChangePage(sch->getDocName(),sch->getDataDisplay());
                }
            }
        } else {
            if (sch->getShowBias() < 1  && !TuningMode) {
                int idx = Category::getModulesNr (QObject::tr("diagrams"));
                CompChoose->setCurrentIndex(idx);   // switch to diagrams
                slotSetCompView (idx);
            }
        }
    }

    sch->reloadGraphs();
    sch->viewport()->update();
    if(sch->getSimRunScript()) {
      // run script
      octave->startOctave();
      octave->runOctaveScript(sch->getScript());
    }
    if (TuningMode) {
        tunerDia->SimulationEnded();
    }
    if (sch->getShowBias()>0 || QucsMain->TuningMode) SimDlg->close();

    // Run post-simulation system commands
    runPostSimCommands(sch);
}

void QucsApp::slotBuildVAModule()
{
    if (!isTextDocument(DocumentTab->currentWidget())) {
        Schematic *Sch = (Schematic*)DocumentTab->currentWidget();

        QFileInfo inf(Sch->getDocName());
        QString filename = QFileDialog::getSaveFileName(this,tr("Save Verilog-A module"),
                                                        inf.path()+QDir::separator()+"testmodule.va",
                                                        "Verilog-A (*.va)");
        if (filename.isEmpty()) return;

        QFile f(filename);
        if (f.open(QIODevice::WriteOnly)) {
            QTextStream stream(&f);
            VerilogAwriter *writer = new VerilogAwriter;
            if (!writer->createVA_module(stream,Sch)) {
                QMessageBox::critical(this,tr("Build Verilog-A module"),
                                      tr("This schematic is not a subcircuit!\n"
                                         "Use subcircuit to crete Verilog-A module!"),
                                          QMessageBox::Ok);
            }
            delete writer;
            f.close();
            Content->refresh();
        }
    }

}

void QucsApp::slotShowModel()
{
    DisplayDialog *dlg = new DisplayDialog(this,Symbol->ModelString,
                                           Symbol->SpiceString);
    dlg->exec();
    delete dlg;
}

void QucsApp::slotSearchLibComponent(const QString &comp)
{
    if (comp.isEmpty()) {
        QTreeWidgetItemIterator top_itm(libTreeWidget);
        while (*top_itm) {
            (*top_itm)->setExpanded(false);
            (*top_itm)->setHidden(false);
            for (int i = 0; i < (*top_itm)->childCount(); i++ ) {
                auto itm = (*top_itm)->child(i);
                itm->setHidden(false);
            }
            top_itm++;
        }
        return;
    }

    QTreeWidgetItemIterator top_itm(libTreeWidget);
    while (*top_itm) {
        bool found = false;
        int cnt = (*top_itm)->childCount();
        if (cnt < 1) {
            top_itm++;
            continue;
        }
        for (int i = 0; i < cnt; i++ ) {
            auto itm = (*top_itm)->child(i);
            QString name =itm->text(0);
            if (name.contains(comp,Qt::CaseInsensitive)) {
                itm->setHidden(false);
                found=true;
            } else {
                itm->setHidden(true);
            }
        }
        if (found) {
            (*top_itm)->setExpanded(true);
            (*top_itm)->setHidden(false);
        } else {
            (*top_itm)->setExpanded(false);
            (*top_itm)->setHidden(true);
        }
        top_itm++;
    }
}

void QucsApp::slotSearchLibClear()
{
    LibCompSearch->clear();
    slotSearchLibComponent("");
}

// Close all documents except the current one
void QucsApp::slotFileCloseOthers()
{
  closeAllFiles(DocumentTab->currentIndex());
}

// Close all documents to the left of the current one
void QucsApp::slotFileCloseAllLeft()
{
  closeAllLeft(DocumentTab->currentIndex());
}

// Close all documents to the right of the current one
void QucsApp::slotFileCloseAllRight()
{
  closeAllRight(DocumentTab->currentIndex());
}

// Close all documents
void QucsApp::slotFileCloseAll()
{
  // close all tabs
  closeAllFiles();
  // create empty schematic
  slotFileNew();
}

void QucsApp::runPostSimCommands(Schematic* sch)
{
  if (!sch) {
    return;
  }
  for (Component* c : sch->a_DocComps) {
    // Process "system command" components (CMD) only
    if (c->Model != "CMD") {
      continue;
    }

    // Discard if the component is disabled
    if (c->isActive != COMP_IS_ACTIVE) {
      continue;
    }

    if (c->Props.isEmpty()) {
      continue;
    }
    // Command line content
    QString cmd     = c->Props.at(0)->Value.trimmed();
    // Open a terminal to run the commands
    QString console = c->Props.count() > 1 ? c->Props.at(1)->Value.trimmed() : "no";
    // Keep the terminal open after execution
    QString hold    = c->Props.count() > 2 ? c->Props.at(2)->Value.trimmed() : "no";
    if (cmd.isEmpty()) {
      continue;
    }

    // Expand ~ to the user's home directory
    if (cmd.startsWith("~/") || cmd == "~")
      cmd.replace(0, 1, QDir::homePath());

    // Join multi-line commands into a single shell statement, skipping comments and blank lines
    QStringList lines = cmd.split('\n', Qt::SkipEmptyParts);
    QStringList filteredLines;
    for (const QString& line : qAsConst(lines)) {
      QString trimmed = line.trimmed();
      if (trimmed.isEmpty() || trimmed.startsWith('#'))
        continue;
    filteredLines.append(line);
    }
    QString shellCmd = filteredLines.join(" && ");

    if (console == "yes") {
      #if defined(Q_OS_WIN)
        // Expand %USERPROFILE% for ~ on Windows
        QString winCmd = shellCmd;
        winCmd.replace("~", "%USERPROFILE%");

        if (console == "yes") {
          // /K keeps the window open after execution regardless of the "hold" flag,
          // since on Windows there is no clean way to conditionally close cmd.exe.
          QProcess::startDetached("cmd.exe", {"/K", winCmd});
        } else {
          QProcess::startDetached("cmd.exe", {"/C", winCmd});
        }
      #elif defined(Q_OS_MACOS)
            // macOS: use osascript to open Terminal.app and run the command
            QString script = QString("tell application \"Terminal\" to do script \"%1\"").arg(shellCmd);
            QProcess::startDetached("osascript", {"-e", script});
      #else
      // Linux: try common terminal emulators in order of preference
      QStringList terms = {"konsole", "gnome-terminal", "xfce4-terminal", "lxterminal", "xterm"};
      bool launched = false;
      for (const QString& term : terms) {
        QString exe = QStandardPaths::findExecutable(term);
        if (exe.isEmpty()) {
          continue;
        }
        // Launch with a clean environment. Otherwise conflicts between the Qt version of Qucs-S and the terminal emulator arise
        QProcess process;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.remove("LD_LIBRARY_PATH");
        env.remove("LD_PRELOAD");
        process.setProcessEnvironment(env);
        process.setProgram(exe);
        process.setArguments(term == "gnome-terminal"
                                 ? QStringList{"--", "/bin/bash", "-c", hold == "yes" ? shellCmd + "; exec bash" : shellCmd}
                                 : QStringList{"-e", "/bin/bash", "-c", hold == "yes" ? shellCmd + "; exec bash" : shellCmd});
        launched = process.startDetached();
        if (launched) {
          break;
        }
      }
      if (!launched) {
        QMessageBox::warning(nullptr, tr("System Command"),
                             tr("Could not find a terminal emulator. Tried: xterm, konsole, gnome-terminal.\n"
                                "Install one or run without console mode."));
      }
#endif
    } else {
#ifdef Q_OS_WIN
      QProcess::startDetached("cmd.exe", {"/C", shellCmd});
#else
      QProcess::startDetached("/bin/bash", {"-c", shellCmd});
#endif
    }
  }
}

QVariant QucsFileSystemModel::data( const QModelIndex& index, int role ) const
{
    if (role == Qt::DecorationRole) { // it's an icon
        QString dName = fileName(index);
        if (dName.endsWith("_prj")) { // it's a Qucs project
            // for some reason SVG does not always work on Windows, so use PNG
            return QIcon(":bitmaps/hicolor/128x128/apps/qucs.png");
        }
    }
    // return default system icon
    return QFileSystemModel::data(index, role);
}

// function below is adapted from https://stackoverflow.com/questions/10789284/qfilesystemmodel-sorting-dirsfirst
bool QucsSortFilterProxyModel::lessThan(const QModelIndex &left, const QModelIndex &right) const
{
    // if sorting by file names column
    if (sortColumn() == 0) {
        QucsFileSystemModel *model = qobject_cast<QucsFileSystemModel*>(sourceModel());
        // get the current sort order (do we need this ?)
        bool asc = sortOrder() == Qt::AscendingOrder;

        QFileInfo leftFileInfo = model->fileInfo(left);
        QFileInfo rightFileInfo = model->fileInfo(right);
        QString leftFileName = model->fileName(left);
        QString rightFileName = model->fileName(right);

        // If DotAndDot move in the beginning
        if (sourceModel()->data(left).toString() == "..")
            return asc;
        if (sourceModel()->data(right).toString() == "..")
            return !asc;

        // move dirs upper
        if (!leftFileInfo.isDir() && rightFileInfo.isDir()) {
            return !asc;
        }
        if (leftFileInfo.isDir() && !rightFileInfo.isDir()) {
            return asc;
        }
        // move dirs ending in '_prj' upper
        if (leftFileInfo.isDir() && rightFileInfo.isDir()) {
            if (!leftFileName.endsWith("_prj") && rightFileName.endsWith("_prj")) {
                return !asc;
            }
            if (leftFileName.endsWith("_prj") && !rightFileName.endsWith("_prj")) {
                return asc;
            }
        }
    }

    return QSortFilterProxyModel::lessThan(left, right);
}

ContextMenuTabWidget::ContextMenuTabWidget(QucsApp *parent) : QTabWidget(parent)
{
  App = parent;
  setContextMenuPolicy(Qt::CustomContextMenu);
  connect(this, SIGNAL(customContextMenuRequested(const QPoint&)), this, SLOT(showContextMenu(const QPoint&)));
}

void ContextMenuTabWidget::showContextMenu(const QPoint& point)
{
  if (point.isNull()) {
    qDebug() << "ContextMenuTabWidget::showContextMenu() : point is null!";
    return;
  }

  contextTabIndex = tabBar()->tabAt(point);
  qDebug() << "contextTabIndex =" << contextTabIndex;
  if (contextTabIndex >= 0) { // clicked over a tab
    QMenu menu(this);

#define APPEND_MENU(action, slot, text)         \
    {                                           \
          QAction *action = new QAction(tr(text), &menu);    \
          connect(action, SIGNAL(triggered()), SLOT(slot())); \
          menu.addAction(action); \
    }

    APPEND_MENU(ActionCxMenuClose, slotCxMenuClose, "Close")
    APPEND_MENU(ActionCxMenuCloseOthers, slotCxMenuCloseOthers, "Close all but this")
    APPEND_MENU(ActionCxMenuCloseOthers, slotCxMenuCloseLeft, "Close all to the left")
    APPEND_MENU(ActionCxMenuCloseOthers, slotCxMenuCloseRight, "Close all to the right")
    APPEND_MENU(ActionCxMenuCloseAll, slotCxMenuCloseAll, "Close all")
    menu.addSeparator();
    APPEND_MENU(ActionCxMenuCopyPath, slotCxMenuCopyPath, "Copy full path")
    APPEND_MENU(ActionCxMenuOpenFolder, slotCxMenuOpenFolder, "Open containing folder")
#undef APPEND_MENU

    menu.exec(tabBar()->mapToGlobal(point));
  }
}

void ContextMenuTabWidget::slotCxMenuClose()
{
  // close tab where the context menu was opened
  App->slotFileClose(contextTabIndex);
}

void ContextMenuTabWidget::slotCxMenuCloseOthers()
{
  // close all tabs, except the one where the context menu was opened
  App->closeAllFiles(contextTabIndex);
}

void ContextMenuTabWidget::slotCxMenuCloseLeft()
{
  // close all tabs to the left of the current one
  App->closeAllLeft(contextTabIndex);
}

void ContextMenuTabWidget::slotCxMenuCloseRight()
{
  // close all tabs to the right of the current one
  App->closeAllRight(contextTabIndex);
}

void ContextMenuTabWidget::slotCxMenuCloseAll()
{
  App->slotFileCloseAll();
}

void ContextMenuTabWidget::slotCxMenuCopyPath()
{
  // get the document where the context menu was opened
  QucsDoc *d = App->getDoc(contextTabIndex);
  // copy the document full path to the clipboard
  QClipboard *cb = QApplication::clipboard();
  cb->setText(d->getDocName());
}

void ContextMenuTabWidget::slotCxMenuOpenFolder()
{
  // get the document where the context menu was opened
  QucsDoc *d = App->getDoc(contextTabIndex);
  QString dName = d->getDocName();
  // a not-yet-saved document does not have a DocName
  if (!dName.isEmpty()) {
    QFileInfo Info(dName);
    QDesktopServices::openUrl(QUrl::fromLocalFile(Info.canonicalPath()));
  }
}

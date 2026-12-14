/***************************************************************************
                          altawr_runopt_stubs.cpp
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

// Link stubs of the altawr_runopt_test: the results-view smoke compiles the
// qucs-altawr-resultview widget together with the native diagram classes
// (qucs/diagrams, element, marker, mnemo) and misc.cpp into the headless
// test binary; those translation units reference the global QucsSettings,
// QucsVersion and qucsPathList, which normally live in main.cpp / qucs.cpp
// (not part of this test), plus one Schematic painting hook the diagram
// paint scheme touches.
#include "main.h"
#include "misc.h"
#include "schematic.h"

#include <QStringList>

tQucsSettings QucsSettings;
QStringList qucsPathList;
VersionTriplet QucsVersion;

// Diagram::paintScheme (the schematic bounding-box hook, unused here)
// forwards to this Schematic method; the test never instantiates a
// Schematic, so an empty body satisfies the linker.
void Schematic::PostPaintEvent(PE pe, int, int, int, int, int, int, bool)
{
  static_cast<void>(pe);
}

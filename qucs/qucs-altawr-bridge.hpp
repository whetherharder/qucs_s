/***************************************************************************
                             qucs-altawr-bridge.hpp
                              ---------------------
    begin                : Sat Dec 13 2026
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

// Optional bridge between the qucs-s GUI and the altawr core. The whole
// feature is gated at configure time by the ALTAWR_CORE_DIR cache variable;
// without it ALTAWR_BRIDGE is 0 and this file compiles to a stub that only
// reports that the feature was not built in.

#ifndef QUCS_ALTAWR_BRIDGE_HPP
#define QUCS_ALTAWR_BRIDGE_HPP

#include <QString>

// Imports the Qucs-S schematic at schPath with the altawr core importer and
// writes the canonical JSON of the imported schematic to jsonOutPath. This
// function is GUI-free. Returns an empty string on success or the error
// message on failure.
QString altawrBridgeExportCanonicalJson(const QString& schPath,
                                        const QString& jsonOutPath);

#endif // QUCS_ALTAWR_BRIDGE_HPP

/***************************************************************************
                           qucs-altawr-layout.hpp
                              ---------------------
    begin                : Fri Dec 19 2026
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

// Pure QtCore logic of the readable AltAWR import: a canonical JSON document
// (the AltAWR schema — circuit elements, connection ports, optional
// presentation layout) becomes a Qucs-S schematic text the GUI can open as
// a new page. GUI-free on purpose: altawr_layout_test exercises the whole
// build headless; only the thin QAction wiring in QucsApp touches widgets.
//
// Layout sources, in order:
//   1. canonical passthrough — the presentation carries "components" covering
//      every circuit element (the AWR COM position export fills this in):
//      components are placed at their canonical coordinates with rotation,
//      wires are drawn as the canonical segments, grounds as the canonical
//      GND entries (plus an auto ground at every pin that sits on a
//      reference node without one);
//   2. deterministic auto-layout fallback — the layout members are absent
//      or incomplete (the AWR netlist transcription before the COM export):
//      breadth-first search over the connection graph from the external
//      port nodes assigns every element a column (depth = x), the main
//      chain runs left-to-right, reference-node shunts hang vertically
//      below with ground symbols, connections are routed orthogonally in
//      the inter-column gaps (candidate routes are validated against the
//      placed bounding boxes, so wires do not cross element bodies).
//
// Element models (the import direction of the certified bridge mapping):
//   capacitor -> C, inductor -> L, resistor -> R, coaxi2 -> COAX (the
//   inverse of the certified COAX -> COAXI2 mapping: er = K, D/d synthesized
//   so Z is reproduced exactly, rho derived from the mapped loss A — the
//   netlist-spelled coaxi2 carries no geometry; when the element carries
//   explicit D/d parameters they are used instead), rccoax -> SPfile
//   placeholder (the frozen-section convention of the qucsator
//   transcription; qucs-s has no coupled-rod model, the file name is the
//   element id + ".s<N>p" and is NOT created), external ports -> Pac.
// Unknown kinds fail fast with a named error; the schematic text is
// written only when the whole document maps.

#ifndef QUCS_ALTAWR_LAYOUT_HPP
#define QUCS_ALTAWR_LAYOUT_HPP

#include <QString>
#include <QStringList>

// What the build did (the import report box shows the highlights).
struct AltawrLayoutReport
{
  bool layoutFromCanonical = false; // passthrough used (else auto-layout)
  bool spAnalysisWritten = false;   // the canonical linear grid became a .SP
  int componentsPlaced = 0;         // circuit elements placed
  int portsPlaced = 0;              // Pac ports placed
  int groundsPlaced = 0;            // ground symbols placed
  int wiresDrawn = 0;               // wire segments drawn
  QStringList placeholders;         // SPfile section ids (display-only)
  QStringList skipped;              // named layout entries left out
};

// Builds the Qucs-S schematic text for one canonical JSON document.
// Returns false with a user-facing *error on any parse/mapping problem;
// *schText and *report are written only on success.
bool altawrBuildCanonicalSchematicText(const QString& jsonText,
                                       QString* schText,
                                       AltawrLayoutReport* report,
                                       QString* error);

// The zoom policy of a freshly imported canonical page: the page fits the
// window on open and follows the window size (the Schematic auto-fit flag
// is set by the import slot; a manual wheel zoom suspends it until the
// View -> Fit to window toggle re-enables it). The named constant keeps
// the policy pinned by the headless altawr_layout_test.
constexpr bool altawrImportAutoFitDefault() { return true; }

#endif // QUCS_ALTAWR_LAYOUT_HPP

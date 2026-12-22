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
// Element models (the import direction of the certified bridge mapping,
// import-editability slice):
//   capacitor -> C, inductor -> L, resistor -> R, coaxi2 -> COAXI2 (the
//   editable certified symbol: Z/L/K/A/F verbatim with unit display), rccoax
//   -> RCCOAX (the editable certified symbol: every canonical parameter
//   verbatim, 2N pins in the certified geometry table; the lossy SPfile
//   placeholder convention is gone), external ports -> Pac. In the
//   passthrough path a canonical layout entry recorded under the legacy
//   conventions (COAX synthesis / SPfile stub) is regenerated from the
//   canonical element; its position, rotation and text offset stay.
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

// The wire-format property surface of the RCCOAX symbol (fixwave D3): the
// one definition shared by the page renderer and the Qucs-S component.
//   N, L, D1, D2, [D3 .. DN], S1, [S2 .. S(N-1)], X, Y, EH, EW, ErC, ErF,
//   Rho, TC, TandC, TandF, Acc, Shape, SaveToFile, FileName
// - the historical 19-name surface (D1, D2, S1) for conductors <= 2 and for
//   extended == false: byte for byte what every page written before the
//   N-dependent surface carries (also for N >= 3 - such an element carries
//   nothing beyond the first pair; the engine completes it from the RLGC
//   library and the certified page reader keeps accepting it);
// - the 2N + 15 names for conductors >= 3 and extended == true: every
//   conductor diameter D1 .. DN and every rod spacing S1 .. S(N-1).
// The altawr core .sch importer reads the surface positionally in this
// order, so the list is a wire-format contract.
QStringList altawrRccoaxPropertyNames(int conductors, bool extended);

// The canonical .sch spelling of a unit taken from a DISPLAY entry of the
// canonical metadata. The certified .sch reader parses exactly the canonical
// unit grammar (SI prefix + canonical unit name: Ohm, mm, pF, MHz ...); the AWR
// display literals (OH, MM, ...) are not part of it. The page renderer spells
// canonical units by construction; a property text copied from a display entry
// - the variables editor refreshes the expression-driven page properties from
// them - must pass through here, or the next save fails its certified page
// re-read (final acceptance 10-D2: "expected unit 'Ohm', got 'OH'"). An empty
// unit and an unknown spelling come back unchanged.
QString altawrCanonicalUnitSpelling(const QString& unit);

#endif // QUCS_ALTAWR_LAYOUT_HPP

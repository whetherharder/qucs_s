/***************************************************************************
                           qucs-altawr-export.hpp
                              ---------------------
    begin                : Tue Dec 16 2026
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

// Pure QtCore "Export session for AWR" — the Save As variant (File ->
// Save as -> AltAWR session...): writes the G5-defined bundle (the
// documented minimal path of results/g5-awr-ring-20261216/ACCEPTANCE.md
// section 5) for the AWR COM window:
//
//   <base>.altawr.optstate.json   the stopped-run checkpoint next to the
//                                 schematic, copied byte-identically (the
//                                 certified checkpoint IS the goals
//                                 manifest: canonical measurement
//                                 spellings + the best point);
//   <base>.opt.emp                the original .emp patched to the
//                                 checkpoint best values through the
//                                 certified emp patcher (length-preserving
//                                 KParameter splice, unit profile,
//                                 1-ulp no-op rule, parse-back bounds
//                                 validation, chained verification);
//   <base>.altawr-session.json    the session manifest: the member file
//                                 names + sha256 digests, the goal table,
//                                 the patch steps and the run provenance —
//                                 what the AWR window consumes to check it
//                                 sees the same circuit and the same goals.
//
// Fork-side vs core-side (documented boundary, ACCEPTANCE.md section 5):
// the GUI does not know which .emp a schematic was imported from — the
// import chain starts at the canonical JSON/.sch and AWR provenance is not
// tracked in the project; the export therefore takes the original .emp
// path from the user (a .emp next to the schematic is offered as the
// default). The (element, parameter) -> .emp record binding is recovered
// fork-side from the .emp itself: KParameter "ID" records name the element
// and the following KParameter records carry its parameters (the importer's
// own layout); the patch request still goes through the certified patcher
// whose (name, old nominal text) selector must match exactly one record.

#ifndef QUCS_ALTAWR_EXPORT_HPP
#define QUCS_ALTAWR_EXPORT_HPP

#include <QString>
#include <QStringList>

struct AltawrAwrSessionExportRequest {
  // The saved .sch of the session (its checkpoint
  // <sch>.altawr.optstate.json is the export source).
  QString schematicPath;
  // The current text of the same schematic: the pre-flight re-check (the
  // Opt-marked variable set and SI bounds must still match the checkpoint,
  // exactly like "Continue AltAWR optimization...") and the model of each
  // variable, which picks the certified .emp unit profile.
  QString schematicText;
  // The original AWR .emp of the session (user-provided; see the
  // provenance boundary above).
  QString sourceEmpPath;
  // The manifest output path (<base>.altawr-session.json); the other two
  // bundle members derive from <base>. Must be a new file; existing bundle
  // members are never overwritten.
  QString manifestPath;
};

struct AltawrAwrSessionExportResult {
  QString manifestPath;
  QString checkpointPath;
  QString patchedEmpPath;
  // One human-readable line per applied patch step ("L1.L: '5' -> '1' nH").
  QStringList patchLines;
};

// Writes the AWR session bundle. Returns false with a named error on: a
// missing or stale checkpoint, a schematic whose Opt markings no longer
// match it, a missing/unreadable/malformed .emp, an element or parameter
// the .emp does not carry, an ambiguous patch selector, a non-bare-numeric
// record nominal, a value that would not round-trip into its bounds, or any
// I/O problem. Atomic per member (write + rename); a failed export never
// leaves a partial bundle.
bool altawrExportAwrSession(const AltawrAwrSessionExportRequest& request,
                            AltawrAwrSessionExportResult* result,
                            QString* error);

#endif // QUCS_ALTAWR_EXPORT_HPP

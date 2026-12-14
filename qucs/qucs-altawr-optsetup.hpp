/***************************************************************************
                           qucs-altawr-optsetup.hpp
                              ---------------------
    begin                : Sun Dec 14 2026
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

// Pure QtCore persistence of a schematic project's AltAWR optimization
// setup — the goals, the frequency grid and the algorithm of the "Run
// AltAWR optimization" dialog, saved next to the schematic as
// <schematic>.altawr.optsetup.json so the setup survives close/reopen and
// travels with the project (the user requirement behind this slice: the
// dialog's goals must be saved with the project, not only application-wide
// through QSettings).
//
// The two persistence layers split by role:
//   - THIS setup file ("what to optimize"): the project's optimization
//     configuration. The Run dialog prefills from it with the explicit
//     precedence  project setup file > QSettings last-state > .SP/Opt
//     defaults  and rewrites it on every accepted run.
//   - the stop checkpoint <schematic>.altawr.optstate.json ("where a
//     stopped run stands"): run-state resume only. It never prefills the
//     dialog; the "Continue AltAWR optimization..." action uses it. Both
//     files may coexist: the dialog prefills from the setup file, the
//     Continue action from the checkpoint — unchanged behavior on both
//     sides.
//
// Serialization mirrors the altawr opt_checkpoint idiom: byte-stable text
// (serialize(parse(serialize(x))) == serialize(x); a fixed member order,
// shortest round-trip decimal doubles, nothing locale- or time-dependent),
// a strict self-contained parser (named rejections with byte offsets,
// duplicate keys and trailing content rejected) and an atomic store (write
// + rename in the target directory). The goal measurement spellings are
// the certified AWR forms; the parse goes through the same
// goalKindFromSpelling rules the orchestration uses, so every spelling the
// core certifies parses, and the measurement spelling is the single source
// of truth for the goal's family, dB flag and ports.

#ifndef QUCS_ALTAWR_OPTSETUP_HPP
#define QUCS_ALTAWR_OPTSETUP_HPP

#include "qucs-altawr-runopt.hpp"
#include "qucs-altawr-runsettings.hpp"

#include <QString>

// Format marker of the setup file. Bump the version on any breaking change.
inline constexpr const char* kAltawrOptSetupSchema = "altawr-goals";
inline constexpr int kAltawrOptSetupFormatVersion = 1;

// The setup file of a schematic, written next to it:
// <schematic>.altawr.optsetup.json.
QString altawrOptSetupPath(const QString& schematicPath);

// True when a setup file exists next to the schematic (a corrupt one
// counts: the caller loads it for the named warning).
bool altawrHasOptSetup(const QString& schematicPath);

// Serializes the setup to JSON text. Fails (false, *error naming the row)
// when the state does not validate: a degenerate grid, no goal rows, a
// per-row violation or a non-finite number.
bool altawrSerializeOptSetup(const AltawrRunSettings& state,
                             std::string* text, QString* error);

// Parses setup JSON text strictly. Every syntax problem names its byte
// offset; every semantic problem names the field or the one-based goal row.
// The measurement spelling is authoritative: the goal's family, dB flag and
// ports come from the spelling (goalKindFromSpelling); the recorded
// row_port/column_port/db members must agree (except the dead column port
// of the VSWR families, which the spelling defines as 1). The unwrapped
// angle spelling normalizes onto the dialog's angle family, exactly like a
// continued checkpoint run maps it.
bool altawrParseOptSetup(const std::string& text, AltawrRunSettings* out,
                         QString* error);

// Loads and parses the setup file next to the schematic. Returns false
// with a named error when the file is missing or malformed (the caller
// falls back or warns — the dialog must not silently overwrite a corrupt
// file; a rewrite requires the explicit Run/Accept).
bool altawrLoadOptSetup(const QString& schematicPath, AltawrRunSettings* out,
                        QString* error);

// Validates, serializes and atomically stores the setup next to the
// schematic (write + rename in the target directory; a crash never leaves
// a truncated file at the final path). Fails fast with a named error on
// any I/O problem or invalid state.
bool altawrStoreOptSetup(const QString& schematicPath,
                         const AltawrRunSettings& state, QString* error);

#endif // QUCS_ALTAWR_OPTSETUP_HPP

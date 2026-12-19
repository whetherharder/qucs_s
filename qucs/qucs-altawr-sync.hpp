/***************************************************************************
                           qucs-altawr-sync.hpp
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

// GUI-free QtCore plumbing of the import-editability save path (the owner
// requirement: an imported project stays EDITABLE, and saving writes BOTH
// the AltAWR canonical JSON and -- through the worker -- a genuine .emp).
//
//   1. the save sync (altawrSyncCanonicalFromSchematicText): the edited
//      page text (positions, rotations, parameter values, added/deleted
//      C/L/R elements and wires, moved/edited text blocks) is re-parsed by
//      the certified core importer and MERGED into the canonical sidecar:
//      the circuit and the component/wire layout come from the page, every
//      other member (variables/equations/project/analysis/frequency grid)
//      stays byte-deterministically (the canonical writer is a fixed-order
//      serializer, so an untouched member keeps its exact bytes). Element
//      parameter_metadata carries over when the value is unchanged (the
//      page spelling carries ~15 significant digits; the comparison is
//      relative 1e-12, so the full-precision canonical value survives the
//      display round-trip untouched); a changed value updates the metadata
//      display entry proportionally and keeps the expression provenance.
//      The AWR text blocks (presentation.annotations) follow the page:
//      a moved/edited block updates its annotation, a new text block
//      becomes a new annotation (id "text:<n>"), a deleted enabled block
//      leaves the canonical (disabled blocks always stay -- they are the
//      alternative saved states of DECISIONS.md #4).
//   2. the global variables edit (altawrApplyVariablesEdit): the new
//      variables/equations lists are validated through the certified
//      evaluator (buildExpressionScope; a broken expression fails with the
//      evaluator's named error and the canonical is NOT touched), then the
//      dependent element parameters (metadata.expression) re-resolve --
//      display value = eval(expression), SI value = display * the stored
//      si-per-display ratio (the e2e_core spelling), so the next engine
//      Simulate reflects the edit.
//
// Both functions return the FULL canonical text (the core writer's
// deterministic bytes); the callers write it to the sidecar file. Headless
// (altawr_sync_test exercises both).

#ifndef QUCS_ALTAWR_SYNC_HPP
#define QUCS_ALTAWR_SYNC_HPP

#include <QList>
#include <QString>

// One edited global variable/equation entry (the variables editor row):
// the verbatim name and the new value text (a quantity like "57.12 mm" for
// a real variable, a plain integer, or the expression text with braces for
// an equation).
struct AltawrVariableEdit
{
  QString name;
  QString text;
};

// Regenerates the canonical JSON text from the edited page text and the
// current sidecar text (see above). Returns false with a user-facing
// *error when the page or the sidecar cannot be parsed by the certified
// importers (the caller leaves the sidecar untouched then).
bool altawrSyncCanonicalFromSchematicText(const QString& schText,
                                          const QString& sidecarText,
                                          QString* outJson, QString* error);

// Applies an edited variables/equations set to the canonical text: the
// entries replace the members by name (an unknown name fails with a named
// error), the evaluator validates the resulting scope, the dependent
// element parameters re-resolve. Returns the new canonical text.
bool altawrApplyVariablesEdit(const QString& sidecarText,
                              const QList<AltawrVariableEdit>& variables,
                              const QList<AltawrVariableEdit>& equations,
                              QString* outJson, QString* error);

// The dependent re-resolution only (no variable edit): re-resolves every
// expression-driven element parameter of the canonical text against its
// own variables/equations scope. Used after the variables editor reverts.
bool altawrReresolveDrivenParameters(const QString& sidecarText,
                                     QString* outJson, QString* error);

// The project tree's Global Equations rows: the canonical variables
// ("name", "value text") and equations ("name", "expression text"), the
// display spelling of the variables editor.
bool altawrParseVariablesEquations(
    const QString& jsonText, QList<QPair<QString, QString>>* variables,
    QList<QPair<QString, QString>>* equations, QString* error);

// The parse of one page <Text> painting line (x, y, decoded text) used by
// the annotation merge; exposed for the headless test.
struct AltawrPageText { int x = 0, y = 0; QString text; };
bool altawrPageTextsFromSchematicText(const QString& schText,
                                      QList<AltawrPageText>* texts,
                                      QString* error);

#endif // QUCS_ALTAWR_SYNC_HPP

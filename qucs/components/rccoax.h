/***************************************************************************
                              rccoax.h
                             ---------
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

// The editable certified RCCOAX symbol (the import-editability slice): the
// AWR "Multiple Coupled Lines in a Rectangular Shield (Dynamic Model)
// (EM Quasi-Static)" element mapped one-to-one onto the altawr core
// ElementKind::rccoax. N conductors in a rectangular shield -> 2N pins
// (AWR pin semantics: 1..N the conductor left ends, N+1..2N the right
// ends); the symbol lays the pins out left/right alternating down the box
// (40 px row spacing) -- the same table the canonical presentation export
// and the altawr core .sch importer use, so an imported page keeps its
// wire-to-pin connections across save/reopen. The certified evaluation
// runs on the AltAWR engine (the RLGC library route); qucsator/SPICE have
// no RCCOAX model.

#ifndef RCCOAX_H
#define RCCOAX_H

#include "component.h"

class RCCOAX : public Component {
public:
  RCCOAX();
  ~RCCOAX();
  Component* newOne();
  static Element* info(QString&, char* &, bool getNewOne = false);
  // The property surface follows N (fixwave D3): Component::load assigns
  // the saved tokens by position, so the list must already have the shape
  // of the line being loaded (the historical 19 names, or 2N + 15 names
  // for N >= 3).
  bool load(const QString& line) override;
  // After the property dialog: the surface follows the edited N; after a
  // load the list already has the shape of the line and this is a no-op.
  void recreate() override;

protected:
  void createSymbol();

private:
  // Rebuilds Props for the given surface: a property that stays keeps its
  // value and display flag, a new one starts from its default; a property
  // that leaves the surface is deleted (Props is its only owner).
  void setSurface(int conductors, bool extended);
};

#endif

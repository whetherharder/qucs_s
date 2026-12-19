/***************************************************************************
                              coaxi2.h
                             ----------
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

// The editable certified COAXI2 symbol (the import-editability slice): the
// AWR "Physical Length Spec, Grounded Shield (Closed Form)" element mapped
// one-to-one onto the altawr core ElementKind::coaxi2 -- the canonical
// import emits this component with the canonical parameters verbatim (no
// cross-section synthesis, which remains the legacy COAX route of the
// certified mapping). The certified evaluation of an imported page runs on
// the AltAWR engine through its canonical sidecar; qucsator/SPICE have no
// COAXI2 model.

#ifndef COAXI2_H
#define COAXI2_H

#include "component.h"

class COAXI2 : public Component {
public:
  COAXI2();
  ~COAXI2();
  Component* newOne();
  static Element* info(QString&, char* &, bool getNewOne = false);
};

#endif

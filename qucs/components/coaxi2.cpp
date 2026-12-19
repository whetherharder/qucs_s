/***************************************************************************
                              coaxi2.cpp
                             -----------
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

// See coaxi2.h. The property profile (Z, L, K, A, F) is the certified AWR
// netlist registry order; the altawr core .sch importer (qucs_s_importer)
// reads exactly this profile positionally, so the declaration order here is
// a wire-format contract, not a cosmetic choice. Values carry units
// (Ohm/mm/MHz spellings) exactly like the canonical parameter_metadata
// display entries they mirror.

#include "coaxi2.h"
#include "node.h"
#include "extsimkernels/spicecompat.h"


COAXI2::COAXI2()
{
  Description = QObject::tr("AWR COAXI2 coaxial line (electrical spec)");
  Simulator = spicecompat::simAll;

  // the straight-through symbol: the AWR-like look is secondary (the
  // import-editability bar is correct ports and readable parameter text).
  Lines.append(new qucs::Line(-30,  0,-16,  0,QPen(Qt::darkBlue,2)));
  Lines.append(new qucs::Line( 16,  0, 30,  0,QPen(Qt::darkBlue,2)));
  Lines.append(new qucs::Line(-16, -9, 16, -9,QPen(Qt::darkBlue,2)));
  Lines.append(new qucs::Line(-16,  9, 16,  9,QPen(Qt::darkBlue,2)));

  Ports.append(new Port(-30, 0));
  Ports.append(new Port( 30, 0));

  x1 = -30; y1 =-12;
  x2 =  30; y2 = 12;

  tx = x1+4;
  ty = y2+4;
  Model = "COAXI2";
  Name  = "XL";

  Props.append(new Property("Z", "50 Ohm", true,
		QObject::tr("characteristic impedance")));
  Props.append(new Property("L", "100 mm", true,
		QObject::tr("mechanical length of the line")));
  Props.append(new Property("K", "1", false,
		QObject::tr("relative permittivity of dielectric")));
  Props.append(new Property("A", "0.001", false,
		QObject::tr("conductor loss in dB/m at the spec frequency")));
  Props.append(new Property("F", "100 MHz", false,
		QObject::tr("loss specification frequency")));
}

COAXI2::~COAXI2()
{
}

Component* COAXI2::newOne()
{
  return new COAXI2();
}

Element* COAXI2::info(QString& Name, char* &BitmapFile, bool getNewOne)
{
  Name = QObject::tr("COAXI2 Line");
  BitmapFile = (char *) "coaxial";

  if(getNewOne)  return new COAXI2();
  return 0;
}

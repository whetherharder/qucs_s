/***************************************************************************
                              rccoax.cpp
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

// See rccoax.h. The property profile (N, L, D1, D2, S1, X, Y, EH, EW, ErC,
// ErF, Rho, TC, TandC, TandF, Acc, Shape, SaveToFile, FileName) is the
// certified canonical parameter set; the altawr core .sch importer
// (qucs_s_importer) reads exactly this profile positionally, so the
// declaration order here is a wire-format contract.

#include "rccoax.h"
#include "node.h"
#include "extsimkernels/spicecompat.h"
#include "main.h"

#include <QFontMetrics>


RCCOAX::RCCOAX()
{
  Description = QObject::tr("AWR RCCOAX multiple coupled lines in a "
                            "rectangular shield");
  Simulator = spicecompat::simAll;

  Props.append(new Property("N", "2", true,
		QObject::tr("number of conductors (1..50)")));
  Props.append(new Property("L", "10 mm", true,
		QObject::tr("section length")));
  Props.append(new Property("D1", "48 mm", false,
		QObject::tr("outer conductor diameter of a rod")));
  Props.append(new Property("D2", "12 mm", false,
		QObject::tr("inner conductor diameter of a rod")));
  Props.append(new Property("S1", "46 mm", false,
		QObject::tr("rod center-to-center spacing")));
  Props.append(new Property("X", "74 mm", false,
		QObject::tr("first rod x offset in the shield")));
  Props.append(new Property("Y", "74 mm", false,
		QObject::tr("first rod y offset in the shield")));
  Props.append(new Property("EH", "148 mm", false,
		QObject::tr("shield height")));
  Props.append(new Property("EW", "148 mm", false,
		QObject::tr("shield width")));
  Props.append(new Property("ErC", "1", false,
		QObject::tr("relative permittivity of the rods")));
  Props.append(new Property("ErF", "1", false,
		QObject::tr("relative permittivity of the environment")));
  Props.append(new Property("Rho", "1.26", false,
		QObject::tr("conductor resistivity (rel. copper)")));
  Props.append(new Property("TC", "0", false,
		QObject::tr("temperature coefficient")));
  Props.append(new Property("TandC", "0", false,
		QObject::tr("loss tangent of the rods")));
  Props.append(new Property("TandF", "0", false,
		QObject::tr("loss tangent of the environment")));
  Props.append(new Property("Acc", "1", false,
		QObject::tr("accuracy flag")));
  Props.append(new Property("Shape", "0", false,
		QObject::tr("rod shape (0 = round, 1 = rectangular)")));
  Props.append(new Property("SaveToFile", "0", false,
		QObject::tr("save the RLGC tables to FileName")));
  Props.append(new Property("FileName", "RCCOAX.TXT", false,
		QObject::tr("RLGC table file name")));

  Model = "RCCOAX";
  Name  = "TL";

  createSymbol();
}

RCCOAX::~RCCOAX()
{
}

Component* RCCOAX::newOne()
{
  return new RCCOAX();
}

Element* RCCOAX::info(QString& Name, char* &BitmapFile, bool getNewOne)
{
  Name = QObject::tr("RCCOAX Coupled Lines");
  BitmapFile = (char *) "sparamfile";

  if(getNewOne)  return new RCCOAX();
  return 0;
}

// The pin-count follows the N property (2N pins), like SParamFile follows
// Ports: recreate() rebuilds the symbol after the properties dialog.
void RCCOAX::recreate()
{
  createSymbol();
}

void RCCOAX::createSymbol()
{
  // Remove everything a previous createSymbol call drew (recreate path).
  Ports.clear();
  Lines.clear();
  Arcs.clear();
  Rects.clear();
  Ellipses.clear();
  Texts.clear();

  QFont Font(QucsSettings.font);
  Font.setPointSize(10);
  QFontMetrics smallmetrics(Font, 0);
  int fHeight = smallmetrics.lineSpacing();

  bool ok = false;
  int conductors = getProperty("N")->Value.toInt(&ok);
  if (!ok || conductors < 1) conductors = 1;
  else if (conductors > 50) conductors = 50;
  getProperty("N")->Value = QString::number(conductors);
  const int pinCount = conductors * 2;

  // The certified geometry table (the canonical presentation export and
  // the altawr core .sch importer carry the same one): h = 20*((2N-1)/2)+15,
  // the pins alternate left/right down the box, 40 px row spacing, the
  // first pin at y = 15 - h.
  const int h = 20 * ((pinCount - 1) / 2) + 15;
  Lines.append(new qucs::Line(-15, -h, 15, -h, QPen(Qt::darkBlue,2)));
  Lines.append(new qucs::Line( 15, -h, 15,  h, QPen(Qt::darkBlue,2)));
  Lines.append(new qucs::Line(-15,  h, 15,  h, QPen(Qt::darkBlue,2)));
  Lines.append(new qucs::Line(-15, -h,-15,  h, QPen(Qt::darkBlue,2)));
  QString stmp = QObject::tr("N=%1").arg(conductors);
  int w = smallmetrics.boundingRect(stmp).width();
  Texts.append(new Text(-w/2, -fHeight/2, stmp));

  int y = 15 - h;
  for (int i = 0; i < pinCount; ++i) {
    if (i % 2 == 0) {
      Lines.append(new qucs::Line(-30, y, -15, y, QPen(Qt::darkBlue,2)));
      Ports.append(new Port(-30, y));
      stmp = QString::number(i + 1);
      w = smallmetrics.boundingRect(stmp).width();
      Texts.append(new Text(-25 - w, y - fHeight - 2, stmp));
    } else {
      Lines.append(new qucs::Line(15, y, 30, y, QPen(Qt::darkBlue,2)));
      Ports.append(new Port(30, y));
      stmp = QString::number(i + 1);
      Texts.append(new Text(25, y - fHeight - 2, stmp));
      y += 40;
    }
  }

  x1 = -30; y1 = -h-2;
  x2 =  30; y2 =  h+2;
  // compute component name text position - normal size font
  QFontMetrics metrics(QucsSettings.font, 0);
  tx = x1+4;
  ty = y1 - 2*metrics.lineSpacing() - 4;
}

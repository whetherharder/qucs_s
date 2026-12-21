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

// See rccoax.h. The property surface (N, L, D1, D2, [D3 .. DN], S1,
// [S2 .. S(N-1)], X, Y, EH, EW, ErC, ErF, Rho, TC, TandC, TandF, Acc,
// Shape, SaveToFile, FileName) is the certified canonical parameter set;
// the altawr core .sch importer (qucs_s_importer) reads exactly this
// surface positionally, so the declaration order is a wire-format
// contract. The surface follows N (fixwave D3): the historical 19 names
// (D1, D2, S1) for N <= 2 and for every element that carries nothing
// beyond the first pair, the 2N + 15 names otherwise. The one definition
// of the names (altawrRccoaxPropertyNames) is shared with the page
// renderer.

#include "rccoax.h"
#include "node.h"
#include "extsimkernels/spicecompat.h"
#include "main.h"
#include "qucs-altawr-layout.hpp"

#include <QFontMetrics>
#include <QHash>


RCCOAX::RCCOAX()
{
  Description = QObject::tr("AWR RCCOAX multiple coupled lines in a "
                            "rectangular shield");
  Simulator = spicecompat::simAll;

  setSurface(2, false);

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

namespace {

// The default and the description of one name of the RCCOAX surface. The
// names of the historical 19-name surface keep their original spelling.
QString surfaceDefault(const QString& name)
{
  static const QHash<QString, QString> defaults{
      {QStringLiteral("N"), QStringLiteral("2")},
      {QStringLiteral("L"), QStringLiteral("10 mm")},
      {QStringLiteral("X"), QStringLiteral("74 mm")},
      {QStringLiteral("Y"), QStringLiteral("74 mm")},
      {QStringLiteral("EH"), QStringLiteral("148 mm")},
      {QStringLiteral("EW"), QStringLiteral("148 mm")},
      {QStringLiteral("ErC"), QStringLiteral("1")},
      {QStringLiteral("ErF"), QStringLiteral("1")},
      {QStringLiteral("Rho"), QStringLiteral("1.26")},
      {QStringLiteral("TC"), QStringLiteral("0")},
      {QStringLiteral("TandC"), QStringLiteral("0")},
      {QStringLiteral("TandF"), QStringLiteral("0")},
      {QStringLiteral("Acc"), QStringLiteral("1")},
      {QStringLiteral("Shape"), QStringLiteral("0")},
      {QStringLiteral("SaveToFile"), QStringLiteral("0")},
      {QStringLiteral("FileName"), QStringLiteral("RCCOAX.TXT")}};
  // the conductor diameters and the rod spacings
  if(name.startsWith(QLatin1Char('D')))
    return name == QLatin1String("D1") ? QStringLiteral("48 mm")
                                       : QStringLiteral("12 mm");
  if(name.startsWith(QLatin1Char('S'))) return QStringLiteral("46 mm");
  return defaults.value(name, QStringLiteral("0"));
}

QString surfaceDescription(const QString& name)
{
  if(name == QLatin1String("N"))
    return QObject::tr("number of conductors (1..50)");
  if(name == QLatin1String("L")) return QObject::tr("section length");
  if(name == QLatin1String("D1"))
    return QObject::tr("outer conductor diameter of a rod");
  if(name == QLatin1String("D2"))
    return QObject::tr("inner conductor diameter of a rod");
  if(name.startsWith(QLatin1Char('D')))
    return QObject::tr("conductor diameter of rod %1").arg(name.mid(1));
  if(name == QLatin1String("S1"))
    return QObject::tr("rod center-to-center spacing");
  if(name.startsWith(QLatin1Char('S')))
    return QObject::tr("center-to-center spacing of rods %1 and %2")
        .arg(name.mid(1))
        .arg(name.mid(1).toInt() + 1);
  if(name == QLatin1String("X"))
    return QObject::tr("first rod x offset in the shield");
  if(name == QLatin1String("Y"))
    return QObject::tr("first rod y offset in the shield");
  if(name == QLatin1String("EH")) return QObject::tr("shield height");
  if(name == QLatin1String("EW")) return QObject::tr("shield width");
  if(name == QLatin1String("ErC"))
    return QObject::tr("relative permittivity of the rods");
  if(name == QLatin1String("ErF"))
    return QObject::tr("relative permittivity of the environment");
  if(name == QLatin1String("Rho"))
    return QObject::tr("conductor resistivity (rel. copper)");
  if(name == QLatin1String("TC"))
    return QObject::tr("temperature coefficient");
  if(name == QLatin1String("TandC"))
    return QObject::tr("loss tangent of the rods");
  if(name == QLatin1String("TandF"))
    return QObject::tr("loss tangent of the environment");
  if(name == QLatin1String("Acc")) return QObject::tr("accuracy flag");
  if(name == QLatin1String("Shape"))
    return QObject::tr("rod shape (0 = round, 1 = rectangular)");
  if(name == QLatin1String("SaveToFile"))
    return QObject::tr("save the RLGC tables to FileName");
  return QObject::tr("RLGC table file name");
}

} // namespace

void RCCOAX::setSurface(int conductors, bool extended)
{
  const int n = qBound(1, conductors, 50);
  const QStringList names = altawrRccoaxPropertyNames(n, extended);
  QList<Property*> rebuilt;
  for(const QString& name : names) {
    Property* kept = nullptr;
    for(Property* property : Props)
      if(property->Name == name) {
        kept = property;
        break;
      }
    if(kept == nullptr)
      kept = new Property(name, surfaceDefault(name), false,
                          surfaceDescription(name));
    kept->Description = surfaceDescription(name);
    rebuilt.append(kept);
  }
  for(Property* property : Props)
    if(!rebuilt.contains(property)) delete property;
  Props = rebuilt;
  getProperty("N")->Value = QString::number(n);
}

// The property surface follows N (fixwave D3): Component::load assigns the
// saved tokens by position, so the list must already have the shape of the
// line being loaded. A line of 2N + 15 tokens with N >= 3 spells the
// N-dependent conductor surface; any other line is the historical 19-name
// surface (nothing is invented at load: such an element carries nothing
// beyond the first pair and the engine completes it from the RLGC library).
bool RCCOAX::load(const QString& line)
{
  bool ok = false;
  const int saved = line.section('"', 1, 1).trimmed().toInt(&ok);
  const int tokens = line.count('"') / 2;
  setSurface(ok ? saved : 2, ok && saved >= 3 && tokens == 2 * saved + 15);
  return Component::load(line);
}

// The pin-count follows the N property (2N pins), like SParamFile follows
// Ports: recreate() rebuilds the symbol after the properties dialog, and the
// conductor surface follows the edited N - a list that already spells the
// N-dependent surface (it carries D3) is rebuilt for the new N (the
// conductor parameters that exist keep their values, the new ones start from
// their defaults); the historical 19-name list stays as it is. After a load
// the list already has the shape of the line: the rebuild keeps every value.
void RCCOAX::recreate()
{
  bool ok = false;
  const int edited = getProperty("N")->Value.toInt(&ok);
  const bool extended = getProperty("D3") != nullptr;
  setSurface(ok ? edited : 2, extended);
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

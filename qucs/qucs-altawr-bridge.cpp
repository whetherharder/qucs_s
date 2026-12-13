/***************************************************************************
                             qucs-altawr-bridge.cpp
                              ---------------------
    begin                : Sat Dec 13 2026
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

#include "qucs-altawr-bridge.hpp"

#if ALTAWR_BRIDGE
#include <QFile>

// The altawr repository headers are reached via its src/ include directory,
// e.g. <core/qucs_s_importer.hpp> for src/core/qucs_s_importer.hpp.
#include <core/qucs_s_importer.hpp>

QString altawrBridgeExportCanonicalJson(const QString& schPath,
                                        const QString& jsonOutPath)
{
  try {
    const altawr::core::Schematic schematic =
        altawr::core::loadQucsSSchematic(schPath.toStdString());
    const std::string json = altawr::core::canonical(schematic);

    QFile out(jsonOutPath);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
      return QObject::tr("Cannot open %1 for writing: %2")
          .arg(jsonOutPath, out.errorString());
    }
    const QByteArray data(json.data(), static_cast<qsizetype>(json.size()));
    if (out.write(data) != static_cast<qint64>(data.size())) {
      return QObject::tr("Cannot write %1: %2")
          .arg(jsonOutPath, out.errorString());
    }
    return QString();
  } catch (const altawr::core::Error& e) {
    return QString::fromUtf8(e.what());
  } catch (const std::exception& e) {
    return QString::fromUtf8(e.what());
  }
}
#else
QString altawrBridgeExportCanonicalJson(const QString&,
                                        const QString&)
{
  return QObject::tr("AltAWR support was not compiled in; configure with "
                     "-DALTAWR_CORE_DIR=<path to the altawr repository> "
                     "to enable the canonical JSON export.");
}
#endif

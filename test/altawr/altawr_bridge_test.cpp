/***************************************************************************
                          altawr_bridge_test.cpp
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

// Runs the GUI-free AltAWR bridge export on the committed sample schematic
// and checks the canonical JSON output.

#include "qucs-altawr-bridge.hpp"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>

#include <cstdio>

int main(int argc, char *argv[])
{
  QCoreApplication app(argc, argv);
  if(argc < 2) {
    std::fprintf(stderr, "usage: altawr_bridge_test <sample.sch>\n");
    return 2;
  }
  const QString schPath = QString::fromLocal8Bit(argv[1]);

  QTemporaryDir dir;
  if(!dir.isValid()) {
    std::fprintf(stderr, "FAIL: cannot create temporary directory\n");
    return 2;
  }
  const QString jsonPath = dir.filePath("lpf_lumped_ideal.altawr.json");

  const QString error = altawrBridgeExportCanonicalJson(schPath, jsonPath);
  if(!error.isEmpty()) {
    std::fprintf(stderr, "FAIL: export returned error: %s\n",
                 error.toUtf8().constData());
    return 1;
  }

  QFile jsonFile(jsonPath);
  if(!jsonFile.open(QIODevice::ReadOnly)) {
    std::fprintf(stderr, "FAIL: output file missing: %s\n",
                 jsonPath.toUtf8().constData());
    return 1;
  }
  const QByteArray json = jsonFile.readAll();
  if(json.isEmpty()) {
    std::fprintf(stderr, "FAIL: JSON output is empty\n");
    return 1;
  }
  if(!json.contains("\"elements\"") || !json.contains("\"ports\"")) {
    std::fprintf(stderr, "FAIL: JSON output misses required keys "
                         "\"elements\"/\"ports\": %s\n", json.constData());
    return 1;
  }

  std::printf("altawr_bridge_test: OK — %lld bytes of canonical JSON with "
              "\"elements\" and \"ports\" at %s\n",
              static_cast<long long>(json.size()),
              jsonPath.toUtf8().constData());
  return 0;
}

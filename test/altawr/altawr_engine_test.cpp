/***************************************************************************
                          altawr_engine_test.cpp
                              ---------------------
    begin                : Sat Dec 19 2026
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

// GUI-free verification of the AltAWR engine as the GUI simulator (the
// sidecar-backed Simulate route of the imported pages), on the real
// Filt6resT2.awrlayout fixture (the acceptance import: 22 rccoax + 13
// coaxi2 + capacitors/ports, the 241-point 520-568 MHz grid, the 9 AWR
// graph windows with the VSWR1/dB21 trace bindings):
//   - the sidecar association: the <AltawrCanonical> property line round
//     trip (inject into a built page text / parse back / resolve against
//     the page directory) with the named fail-fasts;
//   - the engine dataset targets: the "<dataset>.dat" names the W-O
//     restored graph windows bind, collected from the canonical project;
//   - the certified single evaluation: the fixture document at nominal
//     variables over its embedded frequency grid through
//     evaluateCanonicalS, with the provenance line and the sub-5-second
//     wall budget of the acceptance bar;
//   - the qucs dataset text: the four raw S[i,j] variables plus the
//     page-bound trace expressions (dB21, VSWR1), one value per grid
//     point;
//   - the error paths: a missing sidecar names the file, a corrupt
//     sidecar names the input — named messages, never silent.

#include "qucs-altawr-engine.hpp"
#include "qucs-altawr-project.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QStringList>
#include <QTemporaryDir>

#include <cstdio>

#include <cmath>
#include <complex>

namespace {

int failures = 0;
int checks = 0;

void check(bool condition, const std::string& what)
{
  ++checks;
  if(!condition) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}

void checkContains(const QString& haystack, const QString& needle,
                   const std::string& what)
{
  ++checks;
  if(!haystack.contains(needle)) {
    ++failures;
    std::printf("FAIL: %s (missing '%s')\n", what.c_str(),
                needle.toUtf8().constData());
  }
}

std::string slurp(const QString& path)
{
  QFile file(path);
  if(!file.open(QIODevice::ReadOnly)) return std::string();
  const QByteArray all = file.readAll();
  return std::string(all.constData(), static_cast<std::size_t>(all.size()));
}

bool spew(const QString& path, const QString& text)
{
  QFile file(path);
  if(!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
  const QByteArray data = text.toUtf8();
  return file.write(data) == static_cast<qint64>(data.size());
}

// The count of the value lines of one <dep> block (the grid samples).
int depValueLines(const QString& datasetText, const QString& variable)
{
  const QString opener =
      QStringLiteral("<dep %1 frequency>").arg(variable);
  const int from = datasetText.indexOf(opener);
  if(from < 0) return -1;
  const int to = datasetText.indexOf(QStringLiteral("</dep>"), from);
  if(to < 0) return -1;
  const QString block = datasetText.mid(from + opener.length(),
                                        to - from - opener.length());
  int count = 0;
  const QStringList lines = block.split(QLatin1Char('\n'));
  for(const QString& line : lines)
    if(!line.trimmed().isEmpty())
      ++count;
  return count;
}

// A minimal built page text (the Properties block the import layout
// emits).
QString minimalPageText()
{
  return QStringLiteral(
             "<Qucs Schematic 26.1.1>\n"
             "<Properties>\n"
             "  <View=0,0,800,600,1,0,0>\n"
             "  <Grid=10,10,0>\n"
             "  <DataSet=page.dat>\n"
             "  <DataDisplay=page.dpl>\n"
             "  <OpenDisplay=1>\n"
             "  <showFrame=0>\n"
             "</Properties>\n"
             "<Components>\n</Components>\n");
}

} // namespace

int main(int argc, char** argv)
{
  QCoreApplication app(argc, argv);
  if(argc < 2) {
    std::printf("usage: altawr_engine_test <filt6resT2.awrlayout json>\n");
    return 2;
  }
  const QString fixturePath = QString::fromLocal8Bit(argv[1]);
  const QString fixtureText = QString::fromUtf8(slurp(fixturePath));
  if(fixtureText.isEmpty()) {
    std::printf("FAIL: cannot read the fixture %s\n",
                fixturePath.toUtf8().constData());
    return 2;
  }

  QString error;
  bool ok = false;

  // ---- 1) the sidecar property: key, line, inject / parse round trip.
  check(altawrSidecarPropertyKey() == QStringLiteral("AltawrCanonical"),
        "sidecar: the property key is AltawrCanonical");
  check(altawrSidecarPropertyLine(QString()).isEmpty(),
        "sidecar: an empty name yields no property line");
  checkContains(
      altawrSidecarPropertyLine(QStringLiteral("filt6.altawr.json")),
      QStringLiteral("  <AltawrCanonical=filt6.altawr.json>\n"),
      "sidecar: the property line carries the bare json file name");

  QString pageText, injected;
  ok = altawrInjectSidecarProperty(
      minimalPageText(), QStringLiteral("filt6.altawr.json"), &injected,
      &error);
  check(ok, "sidecar: the injection into a built page succeeds");
  checkContains(injected,
                QStringLiteral("  <AltawrCanonical=filt6.altawr.json>\n"
                               "</Properties>\n"),
                "sidecar: the line lands right before </Properties>");
  QString restored;
  bool present = false;
  ok = altawrSidecarFromSchematicText(injected, &restored, &present,
                                      &error);
  check(ok && present &&
            restored == QStringLiteral("filt6.altawr.json"),
        "sidecar: the parse restores the stored file name");
  ok = altawrSidecarFromSchematicText(minimalPageText(), &restored,
                                      &present, &error);
  check(ok && !present && restored.isEmpty(),
        "sidecar: a native page carries no sidecar reference");
  ok = altawrInjectSidecarProperty(
      QStringLiteral("<Qucs Schematic 26.1.1>\n"), // no Properties block
      QStringLiteral("x.json"), &injected, &error);
  check(!ok && error.contains(QStringLiteral("<Properties>")),
        "sidecar: injecting without a Properties block fails naming it");

  // ---- 2) the sidecar resolution against the page directory.
  QTemporaryDir dir;
  check(dir.isValid(), "sidecar: the temporary directory is valid");
  const QString pagePath =
      dir.filePath(QStringLiteral("filt6.awrlayout.sch"));
  const QString sidecarName = QStringLiteral("filt6.awrlayout.altawr.json");
  check(spew(dir.filePath(sidecarName), fixtureText),
        "sidecar: the fixture sidecar copy is written");
  QString resolved, resolveError;
  ok = altawrResolveSidecarPath(pagePath, sidecarName, &resolved,
                                &resolveError);
  check(ok && resolved == dir.filePath(sidecarName),
        "sidecar: a bare name resolves next to the page");
  ok = altawrResolveSidecarPath(pagePath, dir.filePath(sidecarName),
                                &resolved, &resolveError);
  check(ok && resolved == dir.filePath(sidecarName),
        "sidecar: an absolute path passes through");
  ok = altawrResolveSidecarPath(pagePath, QStringLiteral("absent.json"),
                                &resolved, &resolveError);
  check(!ok && resolveError.contains(QStringLiteral("absent.json")),
        "sidecar: a missing sidecar fails naming the file");
  ok = altawrResolveSidecarPath(pagePath, QString(), &resolved,
                                &resolveError);
  check(!ok && resolveError.contains(QStringLiteral("AltawrCanonical")),
        "sidecar: an empty reference fails naming the property");

  // ---- 3) the engine dataset targets of the canonical project.
  AltawrCanonicalProject project;
  bool projectPresent = false;
  ok = altawrParseCanonicalProject(fixtureText, &project, &projectPresent,
                                   &error);
  check(ok && projectPresent, "targets: the fixture project member parses");
  check(project.graphs.size() == 9,
        "targets: the fixture carries the 9 AWR graph windows");
  const QMap<QString, QStringList> targets =
      altawrEngineDatasetTargets(project);
  check(targets.contains(QStringLiteral("Filt554Res6sqT_CL")) &&
            targets.contains(QStringLiteral("Filt554Res6sqT_CL_AWR_nominal")),
        "targets: the trace-bound datasets are collected");
  check(targets.value(QStringLiteral("Filt554Res6sqT_CL")) ==
            (QStringList{QStringLiteral("VSWR1"), QStringLiteral("dB21")}),
        "targets: the CL dataset binds VSWR1 + dB21");
  check(targets.value(QStringLiteral("Filt554Res6sqT_CL_AWR_nominal")) ==
            (QStringList{QStringLiteral("VSWR1"), QStringLiteral("dB21")}),
        "targets: the AWR-nominal dataset binds VSWR1 + dB21");
  check(altawrEngineDatasetTargets(AltawrCanonicalProject()).isEmpty(),
        "targets: an empty project binds nothing");

  // ---- 4) the certified single evaluation (nominal variables, the
  // embedded 241-point grid) + the provenance line.
  AltawrRunoptSCurves curves;
  QString provenance, evalError;
  QElapsedTimer clock;
  clock.start();
  ok = altawrEngineEvaluate(dir.filePath(sidecarName), &curves,
                            &provenance, &evalError);
  const qint64 elapsedMs = clock.elapsed();
  check(ok, "engine: the fixture evaluates (the RCCOAX library resolves "
            "like the Run dialog)");
  if(!ok) {
    std::printf("  engine error: %s\n", evalError.toUtf8().constData());
  } else {
    check(curves.points.size() == 241,
          "engine: the embedded grid wins (241 points)");
    checkContains(provenance, QStringLiteral("AltAWR engine: "),
                  "engine: the provenance line names the engine");
    checkContains(provenance, QStringLiteral("solver "),
                  "engine: the provenance line names the solver");
    checkContains(provenance, QStringLiteral("241 points"),
                  "engine: the provenance line names the point count");
    check(elapsedMs < 5000,
          "engine: the certified single evaluation stays under the 5 s "
          "acceptance budget");
    check(std::abs(curves.points.first().frequencyHz - 520.0e6) < 1.0,
          "engine: the grid starts at 520 MHz");
    check(std::abs(curves.points.last().frequencyHz - 568.0e6) < 1.0,
          "engine: the grid stops at 568 MHz");

    // ---- 5) the qucs dataset text of the restored graph bindings.
    QString datasetText, datasetError;
    ok = altawrEngineDatasetText(
        curves, targets.value(QStringLiteral("Filt554Res6sqT_CL")),
        &datasetText, &datasetError);
    check(ok, "dataset: the CL dataset text builds");
    checkContains(datasetText, QStringLiteral("<Qucs Dataset 0.0.18>"),
                  "dataset: the qucs dataset header");
    checkContains(datasetText, QStringLiteral("<indep frequency 241>"),
                  "dataset: the frequency axis carries the 241 points");
    for(const QString& variable :
        QStringList{QStringLiteral("S[1,1]"), QStringLiteral("S[2,1]"),
                    QStringLiteral("S[1,2]"), QStringLiteral("S[2,2]"),
                    QStringLiteral("dB21"), QStringLiteral("VSWR1")}) {
      checkContains(
          datasetText, QStringLiteral("<dep %1 frequency>").arg(variable),
          "dataset: the " + variable.toStdString() + " variable is present");
      check(depValueLines(datasetText, variable) == 241,
            "dataset: the " + variable.toStdString() +
                " variable carries all 241 grid values");
    }
    // The dB21 value of the first sample matches 20*log10(|S21|) (parse
    // the column's first value line back; the writer spells 17-digit
    // scientific notation).
    const int from =
        datasetText.indexOf(QStringLiteral("<dep dB21 frequency>"));
    check(from >= 0, "dataset: the dB21 column is located");
    if(from >= 0) {
      const int valueFrom = datasetText.indexOf(QLatin1Char('\n'), from) + 1;
      const int valueTo = datasetText.indexOf(QLatin1Char('\n'), valueFrom);
      const double writtenDb =
          datasetText.mid(valueFrom, valueTo - valueFrom)
              .trimmed()
              .toDouble();
      const std::complex<double>& s21 = curves.points.first().s[1];
      const double expectedDb = 20.0 * std::log10(std::abs(s21));
      ++checks;
      if(std::abs(writtenDb - expectedDb) > 1e-9) {
        ++failures;
        std::printf("FAIL: dataset: the dB21 column matches "
                    "20*log10(|S[2,1]|) (got %.17g, expected %.17g)\n",
                    writtenDb, expectedDb);
      }
    }
    ok = altawrEngineDatasetText(AltawrRunoptSCurves(), {}, &datasetText,
                                 &datasetError);
    check(!ok && datasetError.contains(QStringLiteral("empty")),
          "dataset: empty curves fail fast naming it");
  }

  // ---- 6) the error paths (named messages, never silent).
  QString missingError;
  ok = altawrEngineEvaluate(dir.filePath(QStringLiteral("absent.json")),
                            &curves, &provenance, &missingError);
  check(!ok, "engine: a missing sidecar fails");
  checkContains(missingError, QStringLiteral("absent.json"),
                "engine: the missing sidecar names the file");
  checkContains(missingError,
                QStringLiteral("cannot evaluate canonical JSON"),
                "engine: the missing sidecar carries the named fail-fast");
  const QString corruptPath = dir.filePath(QStringLiteral("corrupt.json"));
  check(spew(corruptPath, QStringLiteral("{ this is not json")),
        "engine: the corrupt sidecar copy is written");
  QString corruptEvalError;
  ok = altawrEngineEvaluate(corruptPath, &curves, &provenance,
                            &corruptEvalError);
  check(!ok, "engine: a corrupt sidecar fails");
  checkContains(corruptEvalError, QStringLiteral("corrupt.json"),
                "engine: the corrupt sidecar names the file");

  std::printf("altawr_engine_test: %d checks, %d failures\n", checks,
              failures);
  return failures == 0 ? 0 : 1;
}

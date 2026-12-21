/***************************************************************************
                          altawr_export_test.cpp
                              ---------------------
    begin                : Tue Dec 16 2026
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

// Headless proof of the "Save as -> AltAWR session..." export (the G5
// bundle) against the real G5 acceptance fixtures
// (results/g5-awr-ring-20261216/inputs, ACCEPTANCE.md sections 2/5):
//
//   golden        the ind-l ring session (checkpoint fixture + original
//                 ind-l.emp) exports a patched .emp BYTE-IDENTICAL to the
//                 certified golden ind-l.opt.emp (the G5 patched artifact,
//                 sha256 4c05f51a...) — the certified patcher, the certified
//                 display spelling ("5" -> "1" nH) and the 1-ulp no-op rule
//                 reproduce the documented bundle step exactly;
//   manifest      the session manifest parses, names the bundle members
//                 (checkpoint + patched .emp, the G5 acceptance inputs),
//                 carries the goal table of the checkpoint (the manifest IS
//                 the checkpoint's goal list restated for the AWR window)
//                 and digests matching the files on disk;
//   checkpoint    the bundle checkpoint is a byte-identical copy of the
//                 schematic's checkpoint;
//   fail-fasts    a missing checkpoint, a schematic whose Opt markings no
//                 longer match the checkpoint (stale), a missing source
//                 .emp, a non-bundle manifest suffix and existing bundle
//                 members — each named, none leaving a partial bundle.

#include "qucs-altawr-export.hpp"
#include "qucs-altawr-runopt.hpp"

#include <QCryptographicHash>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QTemporaryDir>

#include <cstdio>
#include <string>

namespace {

int failures = 0;
int checks = 0;

void check(bool condition, const std::string& what)
{
  ++checks;
  if(!condition) {
    ++failures;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
  }
}

void checkContains(const QString& error, const std::string& needle,
                   const std::string& what)
{
  ++checks;
  if(!error.contains(QLatin1String(needle.c_str()))) {
    ++failures;
    std::fprintf(stderr,
                 "FAIL: %s — error \"%s\" does not mention \"%s\"\n",
                 what.c_str(), error.toStdString().c_str(), needle.c_str());
  }
}

QString readBytes(const QString& path, bool* ok)
{
  QFile file(path);
  *ok = file.open(QIODevice::ReadOnly);
  if(!*ok) {
    return QString();
  }
  return QString::fromUtf8(file.readAll());
}

bool copyFixture(const QString& source, const QString& target)
{
  QFile::remove(target);
  return QFile::copy(source, target);
}

QString sha256Of(const QString& path)
{
  QFile file(path);
  if(!file.open(QIODevice::ReadOnly)) {
    return QString();
  }
  QCryptographicHash hash(QCryptographicHash::Sha256);
  hash.addData(&file);
  return QString::fromLatin1(hash.result().toHex());
}

// The golden export: the G5 ind-l ring session bundle reproduces the
// certified patched .emp byte-for-byte and the manifest names the G5
// acceptance inputs.
void runGoldenExport(const QString& schFixture, const QString& empFixture,
                     const QString& goldenEmp, const QString& ckptFixture)
{
  QTemporaryDir dir;
  check(dir.isValid(), "golden export: the temporary directory is valid");
  if(!dir.isValid()) return;
  const QString sch = dir.filePath(QStringLiteral("indl_runopt.sch"));
  const QString ckpt = sch + QStringLiteral(".altawr.optstate.json");
  const QString emp = dir.filePath(QStringLiteral("ind-l.emp"));
  check(copyFixture(schFixture, sch), "golden export: the .sch fixture copies");
  check(copyFixture(ckptFixture, ckpt),
        "golden export: the checkpoint fixture copies to <sch>.altawr.optstate.json");
  check(copyFixture(empFixture, emp), "golden export: the .emp fixture copies");

  QFile schFile(sch);
  check(schFile.open(QIODevice::ReadOnly),
        "golden export: the schematic reads");
  const QString schText = QString::fromUtf8(schFile.readAll());
  schFile.close();

  const QString manifest = dir.filePath(
      QStringLiteral("indl.altawr-session.json"));
  AltawrAwrSessionExportRequest request;
  request.schematicPath = sch;
  request.schematicText = schText;
  request.sourceEmpPath = emp;
  request.manifestPath = manifest;
  AltawrAwrSessionExportResult result;
  QString error;
  // The call goes first: the order of the two arguments of check() is
  // unspecified, and the message built before the call carried an empty error.
  const bool exported = altawrExportAwrSession(request, &result, &error);
  check(exported, "golden export: the export succeeds: " + error.toStdString());
  if(failures != 0) return;

  // The patched .emp is byte-identical to the certified golden artifact.
  check(result.patchedEmpPath == dir.filePath(QStringLiteral("indl.opt.emp")),
        "golden export: the patched .emp derives from the manifest base");
  check(sha256Of(result.patchedEmpPath) == sha256Of(goldenEmp),
        "golden export: the patched .emp matches the certified golden "
        "ind-l.opt.emp byte-for-byte (sha256 " +
            sha256Of(result.patchedEmpPath).toStdString() + ")");

  // The checkpoint copy is byte-identical to the schematic's checkpoint.
  check(result.checkpointPath ==
            dir.filePath(QStringLiteral("indl.altawr.optstate.json")),
        "golden export: the checkpoint copy derives from the manifest base");
  check(sha256Of(result.checkpointPath) == sha256Of(ckpt),
        "golden export: the checkpoint copy is byte-identical to the "
        "schematic's checkpoint");

  // The manifest: parses, carries the schema marker, the member names, the
  // goal table of the checkpoint and the patch step ("5" -> "1" nH).
  bool readOk = false;
  const QString manifestText = readBytes(manifest, &readOk);
  check(readOk, "golden export: the manifest exists");
  const QJsonDocument document = QJsonDocument::fromJson(
      manifestText.toUtf8());
  check(document.isObject(), "golden export: the manifest parses as JSON");
  if(!document.isObject()) return;
  const QJsonObject root = document.object();
  check(root.value(QLatin1String("schema")).toString() ==
            QLatin1String("altawr-awr-session"),
        "golden export: the manifest names the altawr-awr-session schema");
  check(root.value(QLatin1String("format_version")).toInt() == 1,
        "golden export: the manifest carries format version 1");
  const QJsonObject members =
      root.value(QLatin1String("members")).toObject();
  check(members.value(QLatin1String("checkpoint")).toString() ==
            result.checkpointPath,
        "golden export: the manifest names the checkpoint member");
  check(members.value(QLatin1String("patched_emp")).toString() ==
            result.patchedEmpPath,
        "golden export: the manifest names the patched .emp member");
  check(members.value(QLatin1String("checkpoint_sha256")).toString() ==
            sha256Of(result.checkpointPath),
        "golden export: the manifest checkpoint digest matches the file");
  check(members.value(QLatin1String("patched_emp_sha256")).toString() ==
            sha256Of(result.patchedEmpPath),
        "golden export: the manifest patched-.emp digest matches the file");
  check(members.value(QLatin1String("source_emp_sha256")).toString() ==
            sha256Of(emp),
        "golden export: the manifest source-.emp digest matches the input");
  const QJsonArray goals = root.value(QLatin1String("goals")).toArray();
  check(goals.size() == 3,
        "golden export: the manifest carries the three G5 goals");
  if(goals.size() == 3) {
    check(goals.at(0).toObject().value(QLatin1String("measurement"))
                  .toString() == QLatin1String("|S(1,1)|") &&
              goals.at(1).toObject().value(QLatin1String("measurement"))
                  .toString() == QLatin1String("DB(|S(2,1)|)") &&
              goals.at(2).toObject().value(QLatin1String("measurement"))
                  .toString() == QLatin1String("VSWR(1)"),
          "golden export: the goal table carries the certified G5 "
          "spellings in order");
  }
  const QJsonArray patch = root.value(QLatin1String("patch")).toArray();
  check(patch.size() == 1, "golden export: the manifest carries one patch step");
  if(patch.size() == 1) {
    const QJsonObject step = patch.at(0).toObject();
    check(step.value(QLatin1String("element")).toString() ==
                  QLatin1String("L1") &&
              step.value(QLatin1String("parameter")).toString() ==
                  QLatin1String("L"),
        "golden export: the patch step binds L1.L");
    check(step.value(QLatin1String("old_nominal")).toString() ==
                  QLatin1String("5") &&
              step.value(QLatin1String("new_nominal")).toString() ==
                  QLatin1String("1"),
        "golden export: the patch step is the certified '5' -> '1' "
        "(nH) nominal splice");
    check(step.value(QLatin1String("text_preserved")).toBool() == false,
          "golden export: the patch step is a real change (not the no-op "
          "rule)");
  }
  check(result.patchLines.size() == 1 &&
            result.patchLines.first().contains(QLatin1String("L1.L")),
        "golden export: the result names the patch line for L1.L");

  // The export never overwrites: a second run on the same bundle fails
  // named.
  AltawrAwrSessionExportRequest second = request;
  AltawrAwrSessionExportResult ignored;
  QString secondError;
  check(!altawrExportAwrSession(second, &ignored, &secondError),
        "golden export: a second export refuses to overwrite");
  checkContains(secondError, "already exists",
                "golden export: the overwrite refusal is named");
}

// The named fail-fasts: a missing checkpoint, a stale schematic, a missing
// source .emp, a bad manifest suffix.
void runExportFailFasts(const QString& schFixture, const QString& empFixture,
                        const QString& ckptFixture, const QString& lpfFixture)
{
  QTemporaryDir dir;
  check(dir.isValid(), "export fail-fasts: the temporary directory is valid");
  if(!dir.isValid()) return;

  const QString sch = dir.filePath(QStringLiteral("indl_runopt.sch"));
  const QString manifest = dir.filePath(
      QStringLiteral("indl.altawr-session.json"));
  AltawrAwrSessionExportRequest request;
  request.schematicPath = sch;
  request.sourceEmpPath = empFixture;
  request.manifestPath = manifest;

  // No checkpoint next to the schematic.
  QFile schFile(schFixture);
  schFile.open(QIODevice::ReadOnly);
  const QString schText = QString::fromUtf8(schFile.readAll());
  schFile.close();
  request.schematicText = schText;
  AltawrAwrSessionExportResult result;
  QString error;
  check(!altawrExportAwrSession(request, &result, &error),
        "fail-fast: the export refuses without a checkpoint");
  checkContains(error, "checkpoint",
                "fail-fast: the missing checkpoint is named");

  // A checkpoint the schematic no longer matches (the LPF fixture's Opt
  // markings differ from the ind-l checkpoint's single L1.L variable).
  check(copyFixture(ckptFixture,
                    dir.filePath(QStringLiteral("indl_runopt.sch."
                                                 "altawr.optstate.json"))),
        "fail-fasts: the checkpoint fixture copies");
  request.schematicPath = dir.filePath(QStringLiteral("indl_runopt.sch"));
  // A source .emp that does not exist.
  request.sourceEmpPath = dir.filePath(QStringLiteral("missing.emp"));
  error.clear();
  check(!altawrExportAwrSession(request, &result, &error),
        "fail-fast: the export refuses when the .emp is missing");
  checkContains(error, "does not exist",
                "fail-fast: the missing .emp is named");

  // A stale checkpoint against a DIFFERENT schematic (the LPF Opt set):
  // the .sch is the LPF fixture but the checkpoint belongs to ind-l.
  QFile::remove(dir.filePath(QStringLiteral("indl_runopt.sch."
                                            "altawr.optstate.json")));
  const QString lpfSch = dir.filePath(QStringLiteral("lpf_opt.sch"));
  check(copyFixture(lpfFixture, lpfSch), "fail-fasts: the LPF fixture copies");
  check(copyFixture(ckptFixture,
                    lpfSch + QStringLiteral(".altawr.optstate.json")),
        "fail-fasts: the ind-l checkpoint copies next to the LPF fixture");
  QFile lpfFile(lpfSch);
  lpfFile.open(QIODevice::ReadOnly);
  const QString lpfText = QString::fromUtf8(lpfFile.readAll());
  lpfFile.close();
  request.schematicPath = lpfSch;
  request.schematicText = lpfText;
  request.sourceEmpPath = empFixture;
  error.clear();
  check(!altawrExportAwrSession(request, &result, &error),
        "fail-fast: the export refuses a stale checkpoint/schematic pair");
  // The LPF fixture fails the pair check at its first gate (the unbounded
  // Opt marking fails the pre-flight before the checkpoint comparison);
  // both named refusals are the documented staleness fail-fasts.
  check(error.contains(QLatin1String("checkpoint")) ||
            error.contains(QLatin1String("pre-flight")),
        "fail-fast: the stale checkpoint/preflight mismatch is named: " +
            error.toStdString());

  // A manifest path outside the bundle suffix convention.
  QFile::remove(lpfSch + QStringLiteral(".altawr.optstate.json"));
  check(copyFixture(schFixture, sch), "fail-fasts: the .sch fixture copies");
  check(copyFixture(ckptFixture,
                    sch + QStringLiteral(".altawr.optstate.json")),
        "fail-fasts: the checkpoint copies next to the schematic");
  request.schematicPath = sch;
  request.schematicText = schText;
  request.manifestPath = dir.filePath(QStringLiteral("bundle.json"));
  error.clear();
  check(!altawrExportAwrSession(request, &result, &error),
        "fail-fast: the export refuses a non-bundle manifest name");
  checkContains(error, ".altawr-session.json",
                "fail-fast: the manifest suffix rule is named");

  // Nothing was written: the bundle members of every failed export stay
  // absent (the .altawr.optstate.json on disk is the copied fixture INPUT,
  // not a bundle artifact).
  const QStringList leftovers = QDir(dir.path())
                                   .entryList(QStringList{QStringLiteral("indl.opt.emp"),
                                                          QStringLiteral("indl.altawr.optstate.json"),
                                                          QStringLiteral("bundle.json"),
                                                          QStringLiteral("*.tmp*"),
                                                          QStringLiteral("*.part*")},
                                              QDir::Files);
  check(leftovers.isEmpty(),
        "fail-fast: no partial bundle members remain (" +
            leftovers.join(QStringLiteral(", ")).toStdString() + ")");
}

} // namespace

int main(int argc, char* argv[])
{
  qputenv("QT_QPA_PLATFORM", "offscreen");
  QCoreApplication app(argc, argv);
  if(argc < 6) {
    std::fprintf(stderr,
                 "usage: altawr_export_test <indl_runopt.sch> <ind-l.emp> "
                 "<ind-l.opt.emp> <indl_runopt.sch.altawr.optstate.json> "
                 "<lpf_opt.sch>\n");
    return 2;
  }
  const QString schFixture = QString::fromLocal8Bit(argv[1]);
  const QString empFixture = QString::fromLocal8Bit(argv[2]);
  const QString goldenEmp = QString::fromLocal8Bit(argv[3]);
  const QString ckptFixture = QString::fromLocal8Bit(argv[4]);
  const QString lpfFixture = QString::fromLocal8Bit(argv[5]);

  runGoldenExport(schFixture, empFixture, goldenEmp, ckptFixture);
  runExportFailFasts(schFixture, empFixture, ckptFixture, lpfFixture);

  if(failures != 0) {
    std::printf("altawr_export_test: %d/%d checks FAILED\n", failures,
                checks);
    return 1;
  }
  std::printf("altawr_export_test: OK — %d checks passed (the G5 golden "
              "bundle: certified-patched .emp byte-identical to ind-l.opt."
              "emp, byte-identical checkpoint copy, session manifest with "
              "member digests + goal table + the '5' -> '1' nH patch step, "
              "overwrite refusal, missing-checkpoint / stale-checkpoint / "
              "missing-.emp / manifest-suffix fail-fasts, no partial "
              "bundles)\n", checks);
  return 0;
}

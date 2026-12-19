/***************************************************************************
                           qucs-altawr-engine.cpp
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

// The GUI-free half of the AltAWR engine Simulate route (see the header).

#include "qucs-altawr-engine.hpp"

#include "qucs-altawr-monitor.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>

#include <tools/e2e_core.hpp>

#include <cstring>
#include <filesystem>
#include <optional>

namespace {

// The solver token of a provenance options string ("solver=<token>;..."):
// the value of the solver= key up to its first ';' (the backend token
// itself may carry ";backend_version=..."). nullopt when the options carry
// no solver= key (an engine without the MNA backend surface).
std::optional<QString> solverTokenOf(const std::string& options)
{
  const QString normalized = QString::fromStdString(options);
  const int key = normalized.indexOf(QStringLiteral("solver="));
  if(key < 0)
    return std::nullopt;
  const int start = key + static_cast<int>(qstrlen("solver="));
  const int end = normalized.indexOf(QLatin1Char(';'), start);
  const QString token = normalized.mid(start, end < 0 ? -1 : end - start);
  if(token.isEmpty())
    return std::nullopt;
  return token;
}

} // namespace

QString altawrSidecarPropertyKey()
{
  return QStringLiteral("AltawrCanonical");
}

QString altawrSidecarPropertyLine(const QString& jsonFileName)
{
  if(jsonFileName.isEmpty())
    return QString();
  return QStringLiteral("  <%1=%2>\n").arg(altawrSidecarPropertyKey(),
                                           jsonFileName);
}

bool altawrInjectSidecarProperty(const QString& schText,
                                 const QString& jsonFileName, QString* out,
                                 QString* error)
{
  const QString closer = QStringLiteral("</Properties>");
  const int at = schText.lastIndexOf(closer);
  if(at < 0) {
    *error = QObject::tr("cannot attach the AltAWR sidecar: the built page "
                         "carries no <Properties> block");
    return false;
  }
  *out = schText.left(at) + altawrSidecarPropertyLine(jsonFileName) +
         schText.mid(at);
  return true;
}

bool altawrSidecarFromSchematicText(const QString& schText,
                                    QString* jsonFileName, bool* present,
                                    QString* error)
{
  *jsonFileName = QString();
  *present = false;
  Q_UNUSED(error);

  // The FIRST <AltawrCanonical=...> line wins (one page, one sidecar);
  // a page without the line is simply not sidecar-backed.
  const QString prefix = QStringLiteral("<%1=").arg(altawrSidecarPropertyKey());
  const QStringList lines = schText.split(QLatin1Char('\n'));
  for(const QString& line : lines) {
    const QString trimmed = line.trimmed();
    if(!trimmed.startsWith(prefix))
      continue;
    if(!trimmed.endsWith(QLatin1Char('>')))
      continue; // a malformed line is not the sidecar; loadProperties owns
                // the strict format errors of the Properties block
    const int from = prefix.length();
    *jsonFileName = trimmed.mid(from, trimmed.length() - from - 1);
    *present = true;
    return true;
  }
  return true;
}

bool altawrResolveSidecarPath(const QString& schPath,
                              const QString& storedValue,
                              QString* resolvedPath, QString* error)
{
  if(storedValue.isEmpty()) {
    *error = QObject::tr("the page carries no AltAWR sidecar reference "
                         "(no %1 property)")
                 .arg(altawrSidecarPropertyKey());
    return false;
  }
  QString path = storedValue;
  if(!QFileInfo(storedValue).isAbsolute()) {
    const QFileInfo page(schPath);
    path = page.absolutePath() + QDir::separator() + storedValue;
  }
  if(!QFileInfo::exists(path)) {
    *error = QObject::tr("the AltAWR sidecar file does not exist: %1")
                 .arg(path);
    return false;
  }
  *resolvedPath = QDir(path).absolutePath();
  return true;
}

QMap<QString, QStringList> altawrEngineDatasetTargets(
    const AltawrCanonicalProject& project)
{
  QMap<QString, QStringList> targets;
  // The same normalized trace spelling the dataset writer emits (the
  // variables are written without spaces, e.g. "DB(|S(2,1)|)"); the
  // dataset NAME stays verbatim — AWR names carry spaces ("Filt101_6
  // Res2") and the "<dataset>.dat" files keep them.
  for(const AltawrNamedGraph& graph : project.graphs) {
    for(const AltawrGraphTrace& trace : graph.traces) {
      const QString dataset = trace.dataset.simplified();
      const QString expression =
          trace.expression.simplified().remove(QLatin1Char(' '));
      if(dataset.isEmpty() || expression.isEmpty())
        continue;
      if(!targets[dataset].contains(expression))
        targets[dataset].append(expression);
    }
  }
  return targets;
}

bool altawrEngineDatasetText(const AltawrRunoptSCurves& curves,
                             const QStringList& expressions, QString* text,
                             QString* error)
{
  // The four raw S[i,j] variables first (the qucs dataset convention:
  // every S-parameter dataset carries them), then the page-bound
  // expressions; duplicates collapse into one <dep> block.
  QStringList variables;
  variables << QStringLiteral("S[1,1]") << QStringLiteral("S[2,1]")
            << QStringLiteral("S[1,2]") << QStringLiteral("S[2,2]");
  for(const QString& expression : expressions)
    if(!variables.contains(expression))
      variables.append(expression);
  return altawrLivePageDatasetText(curves, variables, text, error);
}

bool altawrEngineEvaluate(const QString& sidecarPath,
                          AltawrRunoptSCurves* curves, QString* provenanceLine,
                          QString* error)
{
#ifdef ALTAWR_RCCOAX_LIBRARY_FILE
  // The certified RCCOAX RLGC library (the Run dialog's resolution order):
  // the installed copy next to the binary first, the baked build-tree path
  // second, then nothing (the core's environment-variable fallback and its
  // named fail-fast). Published through the environment, the only
  // resolution surface evaluateCanonicalS consumes.
  std::filesystem::path shippedLibrary(ALTAWR_RCCOAX_LIBRARY_FILE);
  const QString installedLibrary =
      QCoreApplication::applicationDirPath() +
      QStringLiteral("/../share/qucs-s/altawr/rccoax_rlgc_library.json");
  if(std::filesystem::exists(installedLibrary.toStdString()))
    shippedLibrary = installedLibrary.toStdString();
  if(std::filesystem::exists(shippedLibrary))
    qputenv("ALTAWR_RCCOAX_LIBRARY", shippedLibrary.string().c_str());
#endif

  // One certified evaluation at nominal variables over the document's
  // embedded grid (the fallback grid arguments stay zero exactly like the
  // core's own out-of-band consumer does).
  const std::filesystem::path canonical = sidecarPath.toStdString();
  QElapsedTimer clock;
  clock.start();
  altawr::engine::EvaluationResult result;
  try {
    result = altawr::tools::evaluateCanonicalS(canonical, 0.0, 0.0, 0);
  } catch(const std::exception& failure) {
    // evaluateCanonicalS already names the input ("cannot evaluate
    // canonical JSON '<path>': <cause>"); the message travels verbatim.
    *error = QString::fromUtf8(failure.what());
    return false;
  }

  if(!altawrMonitorSCurvesFromEvaluation(result, curves)) {
    *error = QObject::tr("the AltAWR engine result of %1 is not a two-port "
                         "response; no curves to plot")
                 .arg(sidecarPath);
    return false;
  }

  const double seconds =
      static_cast<double>(clock.elapsed()) / 1000.0;
  const std::optional<QString> solver =
      solverTokenOf(result.provenance.options);
  *provenanceLine = QStringLiteral("AltAWR engine: %1, ").arg(
      QString::fromStdString(result.provenance.engine));
  if(solver.has_value())
    *provenanceLine += QStringLiteral("solver %1, ").arg(*solver);
  *provenanceLine +=
      QStringLiteral("%1 points, %2 s")
          .arg(curves->points.size())
          .arg(seconds, 0, 'f', 2);
  return true;
}

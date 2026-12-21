/***************************************************************************
                           qucs-altawr-export.cpp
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

#include "qucs-altawr-export.hpp"

#include "qucs-altawr-atomic.hpp"

#include "qucs-altawr-runopt.hpp"

#include <emp_patcher/emp_patcher.hpp>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <charconv>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

// The certified emp patcher lives in altawr::emp; the spelling `emp` reads
// like the core sources (which sit inside namespace altawr).
namespace emp = altawr::emp;

namespace {

// The manifest's format marker (bump on any breaking change).
constexpr const char* kAwrSessionSchema = "altawr-awr-session";
constexpr int kAwrSessionFormatVersion = 1;

constexpr const char* kManifestSuffix = ".altawr-session.json";

class ExportError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// The byte-stable JSON spellings of the optsetup writer idiom (fixed member
// order, shortest round-trip doubles, explicit escapes).
std::string jsonNumber(double value)
{
  if(!std::isfinite(value)) {
    throw ExportError(
        "cannot serialize a non-finite number into the session manifest");
  }
  char buffer[128];
  const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value,
                                    std::chars_format::general);
  if(result.ec != std::errc{}) {
    throw ExportError("cannot serialize a session manifest number");
  }
  return std::string(buffer, result.ptr);
}

std::string jsonEscape(const std::string& input)
{
  static constexpr char hex[] = "0123456789abcdef";
  std::string output = "\"";
  for(const unsigned char character : input) {
    switch(character) {
    case '"': output += "\\\""; break;
    case '\\': output += "\\\\"; break;
    case '\b': output += "\\b"; break;
    case '\f': output += "\\f"; break;
    case '\n': output += "\\n"; break;
    case '\r': output += "\\r"; break;
    case '\t': output += "\\t"; break;
    default:
      if(character < 0x20U) {
        output += "\\u00";
        output.push_back(hex[(character >> 4U) & 0x0fU]);
        output.push_back(hex[character & 0x0fU]);
      } else {
        output.push_back(static_cast<char>(character));
      }
    }
  }
  output.push_back('"');
  return output;
}

// The core's displayText (shortest round-trip decimal, plain-decimal
// fallback when to_chars general picks scientific notation) — the certified
// spelling of a patched .emp nominal.
std::string displayText(double value)
{
  if(!std::isfinite(value)) {
    throw ExportError("display value must be finite");
  }
  char buffer[64];
  auto result = std::to_chars(buffer, buffer + sizeof(buffer), value,
                              std::chars_format::general);
  if(result.ec != std::errc{}) {
    throw ExportError("cannot format the display value");
  }
  std::string text(buffer, result.ptr);
  if(text.find('e') != std::string::npos ||
     text.find('E') != std::string::npos) {
    result = std::to_chars(buffer, buffer + sizeof(buffer), value,
                           std::chars_format::fixed,
                           std::numeric_limits<double>::max_digits10 - 1);
    if(result.ec != std::errc{}) {
      throw ExportError("cannot format the display value");
    }
    text = std::string(buffer, result.ptr);
    const auto lastSignificant = text.find_last_not_of('0');
    text = text.substr(0, lastSignificant == std::string::npos
                               ? 1
                               : (text[lastSignificant] == '.'
                                      ? lastSignificant
                                      : lastSignificant + 1));
  }
  return text;
}

// The core's endpoint snapping (roundoff-near bound values land exactly on
// the bound, the optimizer's own tolerance).
double snapToBounds(double value, double minimum, double maximum)
{
  const double tolerance =
      8.0 * std::numeric_limits<double>::epsilon() *
      std::max({1.0, std::abs(value), std::abs(minimum), std::abs(maximum)});
  if(std::abs(value - minimum) <= tolerance) return minimum;
  if(std::abs(value - maximum) <= tolerance) return maximum;
  return value;
}

// The core's 1-ulp no-op rule: an optimized value within one ulp of the
// imported nominal keeps the ORIGINAL nominal text.
bool keepsOriginalNominalText(double optimizedSi, double importedSi)
{
  if(!std::isfinite(optimizedSi) || !std::isfinite(importedSi)) {
    return false;
  }
  const double lower =
      std::nextafter(importedSi, -std::numeric_limits<double>::infinity());
  const double upper =
      std::nextafter(importedSi, std::numeric_limits<double>::infinity());
  return optimizedSi >= lower && optimizedSi <= upper;
}

// The certified display-unit profile of one variable, picked by the
// schematic model of its element (the certified Opt-marking table) — the
// same profile set as the e2e patch stage (CAP pF, RES Ohm, IND nH, MLIN
// mm). displayPerSi is the exact decimal reciprocal of siPerDisplay so the
// display spelling stays bit-stable (SI * displayPerSi -> display units).
struct EmpUnitProfile {
  const char* displayUnitName;
  emp::NominalUnits units;
  double siPerDisplay;
  double displayPerSi;
};

EmpUnitProfile profileForModel(const QString& model, const QString& parameter)
{
  if(model == QLatin1String("L")) {
    return {"nH", emp::NominalUnits::inductance_nh, 1.0e-9, 1.0e9};
  }
  if(model == QLatin1String("C")) {
    return {"pF", emp::NominalUnits::capacitance_pf, 1.0e-12, 1.0e12};
  }
  if(model == QLatin1String("R")) {
    return {"Ohm", emp::NominalUnits::resistance_ohm, 1.0, 1.0};
  }
  if(model == QLatin1String("MLIN")) {
    // MLIN spells both W and L in the LNG mm profile.
    Q_UNUSED(parameter)
    return {"mm", emp::NominalUnits::length_mm, 1.0e-3, 1.0e3};
  }
  throw ExportError("no certified .emp unit profile for model '" +
                    model.toStdString() + "'");
}

const AltawrRunoptVariable* findSchematicVariable(
    const AltawrRunoptPreflight& preflight, const std::string& element,
    const std::string& parameter)
{
  for(const AltawrRunoptVariable& candidate : preflight.variables) {
    if(candidate.componentName == QString::fromStdString(element) &&
       candidate.parameter == QString::fromStdString(parameter)) {
      return &candidate;
    }
  }
  return nullptr;
}

// The byte copy of a file through a temp file + rename (no partial files
// at the final path).
void copyFileAtomic(const QString& source, const QString& target,
                    const char* what)
{
  if(QFile::exists(target)) {
    throw ExportError(std::string(what) + " already exists; refusing to "
                      "overwrite: " + target.toStdString());
  }
  const QString temp = target + QStringLiteral(".tmp");
  QFile::remove(temp);
  if(!QFile::copy(source, temp)) {
    throw ExportError(std::string("cannot copy ") + what + " from " +
                      source.toStdString() + " to " + target.toStdString());
  }
  std::error_code publishError;
  if(!altawrRenameReplacing(altawrStdPath(temp), altawrStdPath(target),
                            publishError)) {
    QFile::remove(temp);
    throw ExportError(std::string("cannot publish ") + what + " at " +
                      target.toStdString());
  }
}

// Writes bytes through a temp file + rename.
void writeBytesAtomic(const QString& target, const QByteArray& bytes,
                      const char* what)
{
  if(QFile::exists(target)) {
    throw ExportError(std::string(what) + " already exists; refusing to "
                      "overwrite: " + target.toStdString());
  }
  const QString temp = target + QStringLiteral(".tmp");
  QFile file(temp);
  if(!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    throw ExportError(std::string("cannot write ") + what + " to " +
                      temp.toStdString());
  }
  if(file.write(bytes) != bytes.size()) {
    file.close();
    QFile::remove(temp);
    throw ExportError(std::string("cannot write ") + what + " to " +
                      temp.toStdString());
  }
  file.close();
  std::error_code publishError;
  if(!altawrRenameReplacing(altawrStdPath(temp), altawrStdPath(target),
                            publishError)) {
    QFile::remove(temp);
    throw ExportError(std::string("cannot publish ") + what + " at " +
                      target.toStdString());
  }
}

QString sha256Of(const QString& path)
{
  QFile file(path);
  if(!file.open(QIODevice::ReadOnly)) {
    throw ExportError("cannot hash " + path.toStdString());
  }
  QCryptographicHash hash(QCryptographicHash::Sha256);
  hash.addData(&file);
  return QString::fromLatin1(hash.result().toHex());
}

} // namespace

bool altawrExportAwrSession(const AltawrAwrSessionExportRequest& request,
                            AltawrAwrSessionExportResult* result,
                            QString* error)
{
  // The bundle layout derives from the manifest path: <base> ends in
  // ".altawr-session.json"; the members are <base>.altawr.optstate.json
  // and <base>.opt.emp next to it.
  const QFileInfo manifestInfo(request.manifestPath);
  const QString fileName = manifestInfo.fileName();
  QString base;
  if(fileName.endsWith(QLatin1String(kManifestSuffix))) {
    base = fileName.left(fileName.size() -
                         static_cast<int>(qstrlen(kManifestSuffix)));
  } else {
    *error = QStringLiteral("the manifest file name must end in "
                            "'%1' (got '%2')")
                 .arg(QLatin1String(kManifestSuffix), fileName);
    return false;
  }
  const QDir outputDir = manifestInfo.absoluteDir();
  const QString checkpointPath =
      outputDir.filePath(base + QStringLiteral(".altawr.optstate.json"));
  const QString patchedEmpPath =
      outputDir.filePath(base + QStringLiteral(".opt.emp"));

  std::vector<std::filesystem::path> staged;
  try {
    // 1) The stopped-run checkpoint: the goals manifest of the bundle.
    altawr::tools::OptCheckpoint checkpoint;
    if(!altawrLoadRunCheckpoint(request.schematicPath, &checkpoint, error)) {
      throw ExportError(
          "the AltAWR optimization checkpoint next to " +
          request.schematicPath.toStdString() +
          " is missing or invalid — run or stop an optimization first (the "
          "export bundles the stopped-run state): " + error->toStdString());
    }
    // 2) The current schematic must still match the checkpoint (the
    // Continue action's staleness gate) and carries each variable's model,
    // which picks the certified unit profile.
    AltawrRunoptPreflight preflight;
    if(!altawrPreflightRunopt(request.schematicText,
                              QFileInfo(request.schematicPath).fileName(),
                              &preflight, error)) {
      throw ExportError("the schematic no longer passes the AltAWR "
                        "pre-flight: " + error->toStdString());
    }
    if(!altawrCheckpointMatchesPreflight(checkpoint, preflight, error)) {
      throw ExportError("the checkpoint does not match the current "
                        "schematic: " + error->toStdString());
    }
    if(checkpoint.best_values.size() != checkpoint.variables.size()) {
      throw ExportError("the checkpoint carries " +
                        std::to_string(checkpoint.best_values.size()) +
                        " best values for " +
                        std::to_string(checkpoint.variables.size()) +
                        " variables");
    }

    // 3) Parse the original .emp once.
    const std::filesystem::path sourceEmp =
        std::filesystem::path(request.sourceEmpPath.toStdString());
    std::error_code fsError;
    if(!std::filesystem::exists(sourceEmp, fsError) || fsError) {
      throw ExportError("the original .emp does not exist: " +
                        sourceEmp.string());
    }
    const std::vector<emp::VariableRecord> records =
        emp::parseStreamTolerant(
            emp::gzipDecompress(emp::readFile(sourceEmp)));

    // 4) Bind every checkpoint variable onto its .emp record: the
    // KParameter "ID" records name the elements, the following KParameter
    // records carry their parameters (the importer's layout).
    const std::size_t variableCount = checkpoint.variables.size();
    std::vector<std::size_t> recordIndices(variableCount);
    std::vector<std::string> oldNominals(variableCount);
    std::vector<std::string> newNominals(variableCount);
    std::vector<bool> preservedFlags(variableCount);
    std::vector<EmpUnitProfile> profiles(variableCount);
    for(std::size_t index = 0; index < variableCount; ++index) {
      const auto& variable = checkpoint.variables.at(index);
      const AltawrRunoptVariable* const schematicVariable =
          findSchematicVariable(preflight, variable.element,
                                variable.parameter);
      if(schematicVariable == nullptr) {
        throw ExportError("the schematic pre-flight lost the variable " +
                          variable.element + "." + variable.parameter);
      }
      profiles.at(index) = profileForModel(schematicVariable->model,
                                           schematicVariable->parameter);

      // The element span: between the KParameter "ID" record whose nominal
      // names the element and the next "ID" record.
      std::string activeElement;
      bool spanMatches = false;
      std::size_t parameterCount = 0;
      std::size_t recordIndex = 0;
      for(std::size_t cursor = 0; cursor < records.size(); ++cursor) {
        const auto& record = records.at(cursor);
        if(record.kind != emp::RecordKind::KParameter) {
          continue;
        }
        if(record.name == "ID") {
          activeElement = record.nominal;
          spanMatches = activeElement == variable.element;
          continue;
        }
        if(!spanMatches) {
          continue;
        }
        if(record.name == variable.parameter) {
          ++parameterCount;
          recordIndex = cursor;
        }
      }
      if(parameterCount == 0) {
        throw ExportError("the .emp carries no '" + variable.parameter +
                          "' parameter record for element '" +
                          variable.element + "' (expected the KParameter "
                          "'ID' = '" + variable.element + "' record "
                          "followed by its parameter records)");
      }
      if(parameterCount > 1) {
        throw ExportError("the element span of '" + variable.element +
                          "' carries " + std::to_string(parameterCount) +
                          " '" + variable.parameter + "' records; the "
                          "binding is ambiguous");
      }
      const emp::VariableRecord& record = records.at(recordIndex);
      const std::string& oldNominal = record.nominal;
      // The patcher selects by (record name, old nominal TEXT); the pair
      // must be unique in the stream (the certified count-matching rule).
      std::size_t selectorMatches = 0;
      for(const auto& candidate : records) {
        if(candidate.kind == emp::RecordKind::KParameter &&
           candidate.name == variable.parameter &&
           candidate.nominal == oldNominal) {
          ++selectorMatches;
        }
      }
      if(selectorMatches != 1) {
        throw ExportError(
            "the patch selector (KParameter '" + variable.parameter +
            "', old nominal '" + oldNominal + "') matches " +
            std::to_string(selectorMatches) +
            " records in the .emp; the certified patcher cannot "
            "disambiguate duplicates (per-element record addressing stays "
            "core-side)");
      }
      // The old nominal must be a bare numeric (the certified display-unit
      // profile shape); its SI reading anchors the 1-ulp no-op rule.
      char* parseEnd = nullptr;
      const double oldDisplay = std::strtod(oldNominal.c_str(), &parseEnd);
      if(parseEnd == nullptr || *parseEnd != '\0' ||
         !std::isfinite(oldDisplay)) {
        throw ExportError("the '" + variable.parameter + "' record of "
                          "element '" + variable.element +
                          "' carries the non-bare-numeric nominal '" +
                          oldNominal + "'; only bare numeric nominals "
                          "carry a certified display-unit profile");
      }
      const double oldSi = oldDisplay * profiles.at(index).siPerDisplay;
      const double bestSi = checkpoint.best_values.at(index);
      const bool preserved = keepsOriginalNominalText(bestSi, oldSi);
      std::string newNominal = oldNominal;
      if(!preserved) {
        const double snapped =
            snapToBounds(bestSi, variable.minimum, variable.maximum);
        newNominal = displayText(snapped * profiles.at(index).displayPerSi);
        // Parse-back: the SI AWR reads from the spelled text must land in
        // the variable's bounds (the few-ulp edge window of the core).
        const double back =
            std::strtod(newNominal.c_str(), nullptr) *
            profiles.at(index).siPerDisplay;
        const auto relaxed = [](double bound, bool upward) {
          for(int step = 0; step < 8; ++step) {
            bound = std::nextafter(
                bound,
                upward ? std::numeric_limits<double>::infinity()
                       : -std::numeric_limits<double>::infinity());
          }
          return bound;
        };
        if(!(back >= relaxed(variable.minimum, false) &&
             back <= relaxed(variable.maximum, true))) {
          throw ExportError("the patched " +
                            std::string(profiles.at(index).displayUnitName) +
                            " text '" + newNominal + "' for '" +
                            variable.element + "." + variable.parameter +
                            "' does not round-trip into the checkpoint "
                            "bounds");
        }
      }
      recordIndices.at(index) = recordIndex;
      oldNominals.at(index) = oldNominal;
      newNominals.at(index) = newNominal;
      preservedFlags.at(index) = preserved;
    }

    // 5) The bundle members must be new files.
    const QString sourceCheckpoint =
        altawrCheckpointPath(request.schematicPath);
    for(const QString& path : {checkpointPath, patchedEmpPath}) {
      if(QFile::exists(path)) {
        throw ExportError("the bundle member already exists; refusing to "
                          "overwrite: " + path.toStdString());
      }
    }

    // 6) The chained patch: one intermediate per non-final step, then the
    // certified chained verification, then the intermediate cleanup (the
    // core patch-stage scheme).
    staged.reserve(variableCount);
    for(std::size_t index = 0; index + 1 < variableCount; ++index) {
      staged.push_back(std::filesystem::path(
          (patchedEmpPath + QStringLiteral(".part%1").arg(index + 1))
              .toStdString()));
    }
    staged.push_back(std::filesystem::path(patchedEmpPath.toStdString()));
    std::filesystem::path current = sourceEmp;
    for(std::size_t index = 0; index < variableCount; ++index) {
      const auto& variable = checkpoint.variables.at(index);
      emp::PatchRequest patchRequest;
      patchRequest.name = variable.parameter;
      patchRequest.newNominal = newNominals.at(index);
      patchRequest.expectedOldNominal = oldNominals.at(index);
      patchRequest.kind = emp::RecordKind::KParameter;
      patchRequest.anyKind = false;
      patchRequest.units = profiles.at(index).units;
      const std::filesystem::path next = staged.at(index);
      const emp::PatchReport report = emp::patchFile(current, next,
                                                     patchRequest);
      if(report.oldNominal != oldNominals.at(index) ||
         report.newNominal != newNominals.at(index)) {
        throw ExportError("the patch step of '" + variable.element + "." +
                          variable.parameter + "' did not land as "
                          "requested");
      }
      result->patchLines.append(
          QStringLiteral("%1.%2: '%3' -> '%4' %5%6")
              .arg(QString::fromStdString(variable.element),
                   QString::fromStdString(variable.parameter),
                   QString::fromStdString(oldNominals.at(index)),
                   QString::fromStdString(newNominals.at(index)),
                   QLatin1String(profiles.at(index).displayUnitName),
                   preservedFlags.at(index)
                       ? QStringLiteral(" (kept the original text)")
                       : QString()));
      current = next;
    }
    {
      // Chained verification (the core's scheme): exactly the requested
      // nominals changed, every other recognized record field identical.
      const auto originalRecords = emp::parseStreamTolerant(
          emp::gzipDecompress(emp::readFile(sourceEmp)));
      const auto patchedRecords = emp::parseStreamTolerant(
          emp::gzipDecompress(emp::readFile(staged.back())));
      if(originalRecords.size() != patchedRecords.size()) {
        throw ExportError("the chained patch changed the recognized record "
                          "count");
      }
      std::size_t expectedChanges = 0;
      for(std::size_t index = 0; index < variableCount; ++index) {
        if(oldNominals.at(index) != newNominals.at(index)) {
          ++expectedChanges;
        }
        const std::size_t recordIndex = recordIndices.at(index);
        if(recordIndex >= originalRecords.size() ||
           originalRecords.at(recordIndex).nominal != oldNominals.at(index) ||
           patchedRecords.at(recordIndex).nominal != newNominals.at(index)) {
          throw ExportError("the chained patch record does not carry the "
                            "requested nominal change");
        }
      }
      std::size_t changed = 0;
      for(std::size_t record = 0; record < originalRecords.size(); ++record) {
        const auto& before = originalRecords.at(record);
        const auto& after = patchedRecords.at(record);
        const bool same = before.kind == after.kind &&
            before.name == after.name && before.b == after.b &&
            before.pmiCount == after.pmiCount &&
            before.pmiBits == after.pmiBits &&
            before.valueFlags == after.valueFlags &&
            before.unit == after.unit && before.d0 == after.d0 &&
            before.d1 == after.d1 && before.valueTail == after.valueTail &&
            before.parameterObjectVersion == after.parameterObjectVersion &&
            before.parameterStreamerVersion ==
                after.parameterStreamerVersion &&
            before.hasSchemParamWrapper == after.hasSchemParamWrapper &&
            before.schemObjectVersion == after.schemObjectVersion &&
            before.schemStreamerVersion == after.schemStreamerVersion &&
            before.schemFlags == after.schemFlags &&
            before.schemBit == after.schemBit;
        if(!same) {
          throw ExportError("the chained patch changed a non-nominal field "
                            "in record " + std::to_string(record));
        }
        if(before.nominal != after.nominal) {
          bool requested = false;
          for(std::size_t index = 0; index < variableCount; ++index) {
            if(recordIndices.at(index) == record) {
              requested = true;
              break;
            }
          }
          if(!requested) {
            throw ExportError("the chained patch produced an unexpected "
                              "nominal change in record " +
                              std::to_string(record));
          }
          ++changed;
        }
      }
      if(changed != expectedChanges) {
        throw ExportError("the chained patch changed " +
                          std::to_string(changed) + " nominals; expected " +
                          std::to_string(expectedChanges));
      }
    }
    for(std::size_t index = 0; index + 1 < staged.size(); ++index) {
      std::filesystem::remove(staged.at(index), fsError);
    }
    staged.clear();

    // 7) Publish the bundle members: the patched .emp (the patch stage's
    // final step already wrote it), the byte-identical checkpoint copy,
    // then the manifest (each atomic; the failure path removes every
    // published member — no partial bundle).
    result->patchedEmpPath = patchedEmpPath;
    copyFileAtomic(sourceCheckpoint, checkpointPath, "the checkpoint copy");
    result->checkpointPath = checkpointPath;

    // 8) The manifest: members + digests, the run provenance, the goal
    // table, the patch steps (the G5 acceptance inputs list).
    std::ostringstream out;
    out << "{\n";
    out << "  \"schema\": " << jsonEscape(kAwrSessionSchema) << ",\n";
    out << "  \"format_version\": " << kAwrSessionFormatVersion << ",\n";
    out << "  \"altawr_version\": " << jsonEscape(checkpoint.altawr_version)
        << ",\n";
    out << "  \"members\": {\n";
    out << "    \"checkpoint\": "
        << jsonEscape(checkpointPath.toStdString()) << ",\n";
    out << "    \"checkpoint_sha256\": "
        << jsonEscape(sha256Of(checkpointPath).toStdString()) << ",\n";
    out << "    \"patched_emp\": "
        << jsonEscape(patchedEmpPath.toStdString()) << ",\n";
    out << "    \"patched_emp_sha256\": "
        << jsonEscape(sha256Of(patchedEmpPath).toStdString()) << ",\n";
    out << "    \"source_emp\": "
        << jsonEscape(request.sourceEmpPath.toStdString()) << ",\n";
    out << "    \"source_emp_sha256\": "
        << jsonEscape(sha256Of(request.sourceEmpPath).toStdString()) << "\n";
    out << "  },\n";
    out << "  \"run\": {\n";
    out << "    \"algorithm\": " << jsonEscape(checkpoint.algorithm) << ",\n";
    out << "    \"engine\": " << jsonEscape(checkpoint.engine) << ",\n";
    out << "    \"run_id\": " << jsonEscape(checkpoint.run_id) << ",\n";
    out << "    \"best_cost\": " << jsonNumber(checkpoint.best_cost) << ",\n";
    out << "    \"evaluations_consumed\": "
        << checkpoint.evaluations_consumed << ",\n";
    out << "    \"grid\": {\"start_hz\": " << jsonNumber(checkpoint.fstart_hz)
        << ", \"stop_hz\": " << jsonNumber(checkpoint.fstop_hz)
        << ", \"points\": " << checkpoint.points << "}\n";
    out << "  },\n";
    out << "  \"goals\": [";
    for(std::size_t index = 0; index < checkpoint.goals.size(); ++index) {
      const auto& goal = checkpoint.goals.at(index);
      out << (index == 0 ? "\n" : ",\n");
      out << "    {\"measurement\": " << jsonEscape(goal.measurement)
          << ", \"rule\": " << jsonEscape(goal.rule)
          << ", \"target\": " << jsonNumber(goal.target)
          << ", \"weight\": " << jsonNumber(goal.weight)
          << ", \"row_port\": " << goal.row_port
          << ", \"column_port\": " << goal.column_port
          << ", \"range_start_hz\": " << jsonNumber(goal.range_start_hz)
          << ", \"range_stop_hz\": " << jsonNumber(goal.range_stop_hz)
          << "}";
    }
    out << "\n  ],\n";
    out << "  \"patch\": [";
    for(std::size_t index = 0; index < variableCount; ++index) {
      const auto& variable = checkpoint.variables.at(index);
      out << (index == 0 ? "\n" : ",\n");
      out << "    {\"element\": " << jsonEscape(variable.element)
          << ", \"parameter\": " << jsonEscape(variable.parameter)
          << ", \"old_nominal\": " << jsonEscape(oldNominals.at(index))
          << ", \"new_nominal\": " << jsonEscape(newNominals.at(index))
          << ", \"unit\": "
          << jsonEscape(profiles.at(index).displayUnitName)
          << ", \"text_preserved\": "
          << (preservedFlags.at(index) ? "true" : "false") << "}";
    }
    out << "\n  ],\n";
    out << "  \"notes\": [\n";
    out << "    " << jsonEscape(
        "the checkpoint is the goals manifest (certified AWR measurement "
        "spellings + the best point); the patched .emp was produced by the "
        "certified emp patcher") << ",\n";
    out << "    " << jsonEscape(
        "the original .emp path is user-provided (AWR provenance is not "
        "tracked in the schematic project); AWR provenance tracking stays "
        "core-side") << "\n";
    out << "  ]\n";
    out << "}\n";
    writeBytesAtomic(request.manifestPath,
                     QByteArray::fromStdString(out.str()), "the manifest");
    result->manifestPath = request.manifestPath;
    return true;
  } catch(const std::exception& e) {
    // No partial bundle: roll back every member already published.
    std::error_code cleanup;
    for(const auto& path : staged) {
      std::filesystem::remove(path, cleanup);
    }
    QFile::remove(patchedEmpPath);
    QFile::remove(checkpointPath);
    QFile::remove(request.manifestPath);
    *error = QString::fromUtf8(e.what());
    return false;
  }
}

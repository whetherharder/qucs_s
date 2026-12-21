/***************************************************************************
                              qucs-altawr-atomic.hpp
                                 ---------------------
       begin                : Tue Dec 22 2026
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

// The last step of every atomic publish of the fork's project files: a
// temporary is written next to the target and renamed over it, so a crash
// leaves either the old file or the complete new one, never a truncated one.
// On Windows that rename fails with a sharing violation / access denied
// while another process holds the file open without FILE_SHARE_DELETE - the
// real-time scanner or the search indexer reading a file that was written a
// moment ago, for a few milliseconds. Without a retry that is a sporadic
// "cannot publish ..." on a healthy machine (seen in the native gate once:
// the optimization setup file right after the test had written it and the
// dialog had read it). The transient codes are retried for about half a
// second; every other error, and the last transient one after the budget,
// is returned unchanged.

#ifndef QUCS_ALTAWR_ATOMIC_HPP
#define QUCS_ALTAWR_ATOMIC_HPP

#include <QString>

#include <chrono>
#include <filesystem>
#include <system_error>
#include <thread>

// A QString path as std::filesystem::path without an encoding round trip
// (wide on Windows, UTF-8 elsewhere).
inline std::filesystem::path altawrStdPath(const QString& path)
{
#ifdef Q_OS_WIN
  return std::filesystem::path(path.toStdWString());
#else
  return std::filesystem::path(path.toStdString());
#endif
}

// Renames `from` over `to` (an existing `to` is replaced). Returns false and
// leaves the error in `error` when the rename did not succeed.
inline bool altawrRenameReplacing(const std::filesystem::path& from,
                                  const std::filesystem::path& to,
                                  std::error_code& error)
{
  constexpr int attempts = 8;
  for(int attempt = 1;; ++attempt) {
    error.clear();
    std::filesystem::rename(from, to, error);
    if(!error) {
      return true;
    }
#ifdef Q_OS_WIN
    const int code = error.value();
    const bool transient = code == 32    // ERROR_SHARING_VIOLATION
                        || code == 33    // ERROR_LOCK_VIOLATION
                        || code == 13;   // ERROR_ACCESS_DENIED
    if(transient && attempt < attempts) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20 * attempt));
      continue;
    }
#else
    (void)attempts;
    (void)attempt;
#endif
    return false;
  }
}

#endif

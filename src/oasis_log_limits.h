#pragma once

#include "logview.hpp"
#include <chrono>
#include <sys/stat.h>

namespace ktc::oasis_log {
// Limit each file to one MiB and retain a single previous generation.
inline constexpr qint64 fileBytes=1024*1024;
// Coalesce related UI events without keeping a worker or periodic timer awake.
inline constexpr auto batchDelay=std::chrono::milliseconds(250);
// Reject unreasonable inputs before running the privacy filter, in UTF-16 units.
inline constexpr int maxInputChars=4*log_view::excerptChars;
// Reserve enough room for several wrapped rows in a small window, in logical pixels.
inline constexpr int tableHeightPx=160;
// Account for cell padding on both sides of the fixed columns, in logical pixels.
inline constexpr int columnInsetPx=44;
// Protect the private directory and both log files from other local accounts.
inline constexpr mode_t directoryMode=S_IRWXU, fileMode=S_IRUSR|S_IWUSR;
// Reject unexpected file permission bits, including special execution bits.
inline constexpr mode_t permissionMask=S_IRWXU|S_IRWXG|S_IRWXO|S_ISUID|S_ISGID|S_ISVTX;
// All file operations use fixed names relative to the verified directory handle.
inline constexpr char directoryName[]="KeyTempControl", currentName[]="oasis.log", previousName[]="oasis.log.1";
}

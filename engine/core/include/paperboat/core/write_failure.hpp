// Why a file of the user's couldn't be written, in the catalogue's words: a save that fails says it (#574).
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>

#include "paperboat/core/said.hpp"

namespace paperboat::core {

/** What stops a write of `bytes` into `folder`: the system's answer to a small file made there (and removed), or no
 *  space left when that fits and `bytes` don't. None when neither says. Asked after a write failed: what wrote it (a
 *  stream, the results format's library) keeps no reason. Ask before removing the half file, which is what fills a disk. */
std::error_code why_not_written(const std::filesystem::path& folder, std::uintmax_t bytes);

/** Makes `folder` and those above it. A file where one of them should be is "not a directory" on every system: libc++
 *  (macOS) says "file exists" for the last one, libstdc++ "not a directory". */
std::error_code make_folders(const std::filesystem::path& folder);

/** "Couldn't save {name}": the folder is read-only, the disk is full, else the system's own words for `why`. */
Said cant_write(const std::string& name, std::error_code why);

}  // namespace paperboat::core

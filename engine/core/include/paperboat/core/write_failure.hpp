// Writing over a file of the user's: a read-only one is never replaced and one written over keeps its mode (#608), and
// a write that fails says why in the catalogue's words (#574).
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>

#include "paperboat/core/said.hpp"

namespace paperboat::core {

/** Whether `file` is there and may not be written over: it has no write bit at all (to the administrator too), or it
 *  isn't this user's to write. Asked before a save: renaming a new file onto it asks only the folder. */
bool read_only(const std::filesystem::path& file);

/** `made`, which is to take `file`'s place, gets `file`'s mode; with no file there it keeps a new file's. A disk
 *  without modes keeps none. */
void keep_mode(const std::filesystem::path& file, const std::filesystem::path& made);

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

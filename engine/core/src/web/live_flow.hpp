#pragma once

#include "page_server.hpp"

namespace paperboat::core::web {

// Both the ordinary Save and live batches take this lock through the rename.
extern std::mutex file_writer;
bool editing_live(const fs::path& file);
ix::HttpResponsePtr live_flow(const Ask& a);
ix::HttpResponsePtr write_file(const fs::path& file, const std::string& bytes,
                               const std::function<bool()>& unchanged = {});

}  // namespace paperboat::core::web

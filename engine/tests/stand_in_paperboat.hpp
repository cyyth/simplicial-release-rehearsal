// A stand-in `paperboat` (PAPERBOAT_BIN) that lists toolkits: what it lists is all the engine knows of the optional
// ones.
#pragma once

#include <nlohmann/json.hpp>
#include <toml++/toml.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>

namespace stand_in {

// `[[toolkits]]` tables as `paperboat toolkit list --json` prints them, after the base toolkit's row, as paperboat's
// (so a list of nothing else is still a list).
inline std::string toolkit_list(const std::string& tables) {
  auto list = nlohmann::json::array({{{"name", "base"},
                                      {"kind", "base"},
                                      {"needs", nlohmann::json::array()},
                                      {"commits", nlohmann::json::object()}}});
  const toml::table doc = toml::parse(tables);
  if (const auto* entries = doc["toolkits"].as_array())
    for (const auto& node : *entries) {
      std::ostringstream text;
      text << toml::json_formatter{*node.as_table()};
      nlohmann::json entry = nlohmann::json::parse(text.str());
      if (!entry.contains("commits")) entry["commits"] = nlohmann::json::object();
      list.push_back(std::move(entry));
    }
  return list.dump();
}

// `paperboat toolkit list --json` answered with `tables`; anything else goes to `then`, or is refused without one. A
// new program each call: the engine keeps a paperboat's answer for 5 s.
inline std::filesystem::path paperboat(const std::filesystem::path& dir, const std::string& tables,
                                       const std::filesystem::path& then = {}) {
  static int calls = 0;
  const auto at = dir / ("paperboat-" + std::to_string(++calls));
  std::filesystem::create_directories(at);
  std::ofstream(at / "list.json") << toolkit_list(tables);
  const auto bin = at / "paperboat";
  std::ofstream(bin) << "#!/bin/sh\n[ \"$*\" = 'toolkit list --json' ] && exec /bin/cat '"
                     << (at / "list.json").string() << "'\n"
                     << (then.empty() ? std::string("echo 'paperboat: not in this stand-in' >&2; exit 1\n")
                                      : "exec '" + then.string() + "' \"$@\"\n");
  std::filesystem::permissions(bin, std::filesystem::perms::owner_all);
  return bin;
}

// PAPERBOAT_BIN as `bin` while this lives, put back after: what the engine asks `paperboat` is the stand-in's, never
// the paperboat on the host's PATH (QA of 0.4.0, R2).
struct UsePaperboat {
  std::optional<std::string> was;
  explicit UsePaperboat(const std::filesystem::path& bin) {
    if (const char* v = std::getenv("PAPERBOAT_BIN")) was = v;
    ::setenv("PAPERBOAT_BIN", bin.c_str(), 1);
  }
  ~UsePaperboat() {
    if (was) ::setenv("PAPERBOAT_BIN", was->c_str(), 1);
    else ::unsetenv("PAPERBOAT_BIN");
  }
  UsePaperboat(const UsePaperboat&) = delete;
  UsePaperboat& operator=(const UsePaperboat&) = delete;
};

}  // namespace stand_in

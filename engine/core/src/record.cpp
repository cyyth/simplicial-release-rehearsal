#include "paperboat/core/record.hpp"
#include "paperboat/core/write_failure.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <map>
#include <string>
#include <system_error>

#ifndef PAPERBOAT_VERSION
#define PAPERBOAT_VERSION "0.0.0-dev"
#endif

namespace paperboat::core {
namespace {

std::string env(const char* name) {
  const char* value = std::getenv(name);
  return value ? value : "";
}

json request_part(const json& request, const char* key, const json& fallback) {
  const auto it = request.find(key);
  return it == request.end() ? fallback : *it;
}

// About how many bytes a value takes in memory, as the page's replay counts them (sizeOf in web/src/replay.ts).
std::size_t size_of(const json& v) {
  if (v.is_string()) return 16 + 2 * v.get_ref<const std::string&>().size();
  if (v.is_array()) {
    std::size_t n = 16;
    for (const auto& x : v) n += size_of(x);
    return n;
  }
  if (v.is_object()) {
    std::size_t n = 32;
    for (const auto& [k, x] : v.items()) n += 16 + size_of(x);
    return n;
  }
  return 8;
}

// `later`'s entities on top of `entities`, field by field by id: the frame both together make.
json merged(const json& entities, const json& later) {
  json out = entities;
  std::map<std::string, std::size_t> at;
  for (std::size_t i = 0; i < out.size(); ++i) at.emplace(out[i].value("id", std::string{}), i);
  for (const auto& p : later) {
    const std::string id = p.value("id", std::string{});
    if (const auto it = at.find(id); it != at.end()) {
      out[it->second].update(p);
    } else {
      at.emplace(id, out.size());
      out.push_back(p);
    }
  }
  return out;
}

}  // namespace

std::string now_iso8601() {
  const auto now = std::chrono::system_clock::now();
  const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
  std::tm utc{};
#if defined(_WIN32)
  gmtime_s(&utc, &seconds);
#else
  gmtime_r(&seconds, &utc);
#endif
  char text[32];
  std::strftime(text, sizeof text, "%Y-%m-%dT%H:%M:%SZ", &utc);
  return text;
}

std::optional<RecordMeta> record_meta_from_env() {
  const std::string dir = env("PAPERBOAT_RECORD");
  if (dir.empty()) return std::nullopt;
  RecordMeta meta;
  meta.dir = dir;
  meta.tool_version = env("PAPERBOAT_VERSION");
  meta.command = env("PAPERBOAT_COMMAND");
  meta.station_version = env("PAPERBOAT_STATION_VERSION");
  return meta;
}

RunRecord::RunRecord(RecordMeta meta, std::string engine, json request, json toolkits)
    : meta_(std::move(meta)), engine_(std::move(engine)), request_(std::move(request)), toolkits_(std::move(toolkits)) {
  path_ = meta_.dir / "record.json";
}

void RunRecord::begin(const json& request) { request_ = request; }

void RunRecord::add(const json& message) {
  if (finished_) return;
  const std::string type = message.value("type", "");
  if (type == "run.started") {
    started_ = true;
    run_id_ = message.value("run", "");
    started_at_ = now_iso8601();
    return;
  }
  if (!started_) return;  // nothing before the run belongs to it
  // The run clock, as the messages that carry one say it (signals, monitor states).
  if (const auto t = message.find("t"); t != message.end() && t->is_number())
    scene_time_ = std::max(scene_time_, t->get<double>());
  if (type == "signal") {
    signals_.push_back(message);
  } else if (type == "scene") {
    if (!have_scene_ && message.contains("entities")) {
      // The record keeps the scene by id, as a replay addresses entities (#284).
      scene_base_ = json::object();
      for (const auto& entity : message.at("entities"))
        if (entity.contains("id")) scene_base_[entity.at("id").get<std::string>()] = entity;
      have_scene_ = true;
    }
  } else if (type == "scene.patch") {
    // its own run clock (#289): a flow with no Scope sends no signal to say it
    if (message.contains("entities"))
      add_frame(message.contains("t") && message.at("t").is_number() ? message.at("t").get<double>() : scene_time_,
                message.at("entities"));
  } else if (type == "run.finished") {
    status_ = message.value("status", "");
    finished_at_ = now_iso8601();
    finished_ = true;
    write();
  }
}

void RunRecord::budget(std::size_t frames, std::size_t bytes) {
  max_frames_ = std::max<std::size_t>(3, frames);
  max_bytes_ = bytes;
}

void RunRecord::add_frame(double t, const json& entities) {
  if (!entities.is_array() || entities.empty()) return;
  const std::size_t n = scene_frames_.size();
  if (n > 0 && (scene_frames_.back().at("t").get<double>() == t || (n > 1 && open_ < thinned_))) {
    // the same time, or thinned and the last frame still open: it takes this patch too, at the later time
    json& last = scene_frames_.back();
    last["t"] = std::max(last.at("t").get<double>(), t);
    last["entities"] = merged(last.at("entities"), entities);
    ++open_;
  } else {
    scene_frames_.push_back({{"t", t}, {"entities", entities}});
    frame_sizes_.push_back(0);
    open_ = 1;
  }
  const std::size_t size = 24 + size_of(scene_frames_.back().at("entities"));
  scene_bytes_ += size - frame_sizes_.back();
  frame_sizes_.back() = size;
  while (scene_frames_.size() > max_frames_ || (scene_bytes_ > max_bytes_ && scene_frames_.size() > 2)) thin();
}

// Merge each pair of neighbouring frames into the later one, past the first; the last stays as it is.
void RunRecord::thin() {
  std::vector<json> out;
  out.reserve(scene_frames_.size() / 2 + 2);
  out.push_back(std::move(scene_frames_.front()));
  for (std::size_t i = 1; i < scene_frames_.size(); i += 2) {
    if (i + 1 < scene_frames_.size())
      out.push_back({{"t", scene_frames_[i + 1].at("t")},
                     {"entities", merged(scene_frames_[i].at("entities"), scene_frames_[i + 1].at("entities"))}});
    else out.push_back(std::move(scene_frames_[i]));
  }
  scene_frames_ = std::move(out);
  thinned_ *= 2;
  open_ = thinned_;
  frame_sizes_.clear();
  scene_bytes_ = 0;
  for (const auto& f : scene_frames_) {
    frame_sizes_.push_back(24 + size_of(f.at("entities")));
    scene_bytes_ += frame_sizes_.back();
  }
}

json RunRecord::document() const {
  json run = {{"id", run_id_}, {"status", status_}};
  if (!started_at_.empty()) run["started"] = started_at_;
  if (!finished_at_.empty()) run["finished"] = finished_at_;

  json station = {{"name", engine_}};
  if (!meta_.station_version.empty()) station["version"] = meta_.station_version;

  json tool_versions = {
      {"paperboat", meta_.tool_version.empty() ? std::string(PAPERBOAT_VERSION) : meta_.tool_version}};
  if (!meta_.station_version.empty()) tool_versions["station"] = meta_.station_version;

  json doc = {
      {"paperboat", 0},
      {"run", std::move(run)},
      {"station", std::move(station)},
      {"tool_versions", std::move(tool_versions)},
      {"flow", request_part(request_, "graph", json::object())},
      {"variables", request_part(request_, "variables", json::array())},
      {"settings", request_part(request_, "settings", json::object())},
      {"signals", signals_},
  };
  if (!meta_.command.empty()) doc["command"] = meta_.command;
  if (request_.contains("station")) doc["station_objects"] = request_.at("station");
  if (request_.contains("left_out"))
    doc["left_out"] = request_.at("left_out");  // a flow file's overrides that didn't fit (#253)
  if (toolkits_.is_array() && !toolkits_.empty()) doc["toolkits"] = toolkits_;
  if (have_scene_) {
    doc["scene"] = {{"base", scene_base_}, {"frames", scene_frames_}};
    if (thinned_ > 1) doc["scene"]["thinned"] = thinned_;
  }
  return doc;
}

void RunRecord::write() {
  std::error_code ec;
  std::filesystem::create_directories(meta_.dir, ec);
  if (ec) throw RecordError("cannot create record directory \"" + meta_.dir.string() + "\": " + ec.message());

  if (read_only(path_)) throw RecordError(words("simplicial.msg.file-read-only", {{"name", path_.string()}}));
  const std::filesystem::path tmp = path_.string() + ".tmp";
  std::filesystem::remove(tmp, ec);  // one a crash left, whatever its mode
  std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
  if (!out) throw RecordError("cannot write run record \"" + tmp.string() + "\"");
  keep_mode(path_, tmp);
  out << document().dump(2) << '\n';
  out.close();
  if (!out) throw RecordError("cannot write run record \"" + tmp.string() + "\"");

  // Atomic where the platform allows it; Windows will not replace, so drop the old one first.
  std::filesystem::rename(tmp, path_, ec);
  if (ec) {
    std::filesystem::remove(path_, ec);
    ec.clear();
    std::filesystem::rename(tmp, path_, ec);
    if (ec) throw RecordError("cannot replace run record \"" + path_.string() + "\": " + ec.message());
  }
}

}  // namespace paperboat::core

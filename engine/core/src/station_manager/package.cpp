// StationManager, packing a station into a .pbpkg and unpacking one.

#include "common.hpp"

namespace paperboat::core {

using namespace station_manager_detail;

namespace {

// The packer's own words when it gave a reason, else `what` and all it wrote.
std::string packer_failure(const std::string& what, const ProcessResult& r) {
  const json said = json::parse(r.stdout_text, nullptr, false);
  if (said.is_object() && said.contains("error") && said["error"].is_string()) return said["error"].get<std::string>();
  return what + output_of(r);
}

}  // namespace

PackResult StationManager::pack_station(const fs::path& path, const fs::path& out_path, bool /*fast*/,
                                        const PackProgress& progress, bool bundle_deps, const PackMessage& message) {
  PackResult res;
  const fs::path dir = resolve_station_dir(path);
  if (!fs::is_directory(dir)) {
    res.errors.push_back("directory not found: " + path.string());
    return res;
  }

  // Run fast check first
  auto check_res = check_station(dir, /*fast=*/true);
  if (!check_res.ok) {
    res.errors.push_back("cannot pack: station verification failed");
    for (const auto& err : check_res.errors) res.errors.push_back("  " + err);
    return res;
  }

  StationManifest manifest = load_manifest(dir);
  res.name = manifest.name.empty() ? dir.filename().string() : manifest.name;
  res.version = manifest.version.empty() ? "0.1.0" : manifest.version;

  fs::path package_out = out_path.empty() ? out_path : fs::absolute(out_path);  // the packer runs in the repo root
  if (package_out.empty()) {
    package_out = fs::current_path() / (res.name + "-" + res.version + ".pst");
  }

  const fs::path repo_root = toolkit::find_repo_root(dir);
  auto py_env = prepare_python_env(repo_root, dir);
  fs::path script = repo_root / "scripts" / "package_station.py";

  std::vector<std::string> pack_args = {
      py_env.python_bin.string(), script.string(), "pack", "--dir", dir.string(), "--out", package_out.string()};
  if (bundle_deps) pack_args.emplace_back("--bundle-deps");
  // A C++ station that runs natively (native_reason, as its start decides) has no module to build: packed without one,
  // with its reason in PACKAGE.json
  if (manifest.language == "cpp") res.native = native_reason(dir, manifest);
  if (!res.native.empty()) pack_args.push_back("--native=" + res.native);
  auto pack_proc = run_packer(pack_args, repo_root, py_env.env, progress, message);

  if (!pack_proc.ok()) {
    res.errors.push_back(packer_failure("packing script failed: ", pack_proc));
    return res;
  }

  try {
    auto j = json::parse(pack_proc.stdout_text);
    if (!j.value("ok", false)) {
      res.errors.push_back(j.value("error", "unknown packing error"));
      return res;
    }
    res.ok = true;
    res.package_path = package_out;
    res.name = j.value("name", res.name);
    res.version = j.value("version", res.version);
    res.file_count = j.value("file_count", 0);
    res.total_bytes = j.value("total_bytes", static_cast<uint64_t>(0));
    res.sha256 = j.value("sha256", std::string{});
    res.deps = j.value("deps", std::string{});
  } catch (const std::exception& e) {
    res.errors.push_back("failed to parse pack output: " + std::string(e.what()));
    return res;
  }

  return res;
}

UnpackResult StationManager::unpack_station(const fs::path& archive_in, const fs::path& dest_dir, bool verify,
                                            const PackProgress& progress) {
  UnpackResult res;
  const fs::path archive_path = fs::absolute(archive_in);  // the packer runs in the repo root
  if (!fs::is_regular_file(archive_path)) {
    res.errors.push_back("package archive not found: " + archive_path.string());
    return res;
  }

  const fs::path repo_root = toolkit::find_repo_root();
  auto py_env = prepare_python_env(repo_root);
  fs::path script = repo_root / "scripts" / "package_station.py";

  fs::path target_dir = dest_dir.empty() ? dest_dir : fs::absolute(dest_dir);
  if (target_dir.empty()) {
    std::string stem = archive_path.stem().string();
    target_dir = fs::current_path() / stem;
  }

  std::vector<std::string> args = {py_env.python_bin.string(), script.string(), "unpack",           "--pkg",
                                   archive_path.string(),      "--dir",         target_dir.string()};
  if (verify) args.push_back("--verify");

  auto unpack_proc = run_packer(args, repo_root, py_env.env, progress);
  if (!unpack_proc.ok()) {
    res.errors.push_back(packer_failure("unpack failed: ", unpack_proc));
    return res;
  }

  try {
    auto j = json::parse(unpack_proc.stdout_text);
    if (!j.value("ok", false)) {
      res.errors.push_back(j.value("error", "unknown unpack error"));
      return res;
    }
    res.ok = true;
    res.destination_dir = target_dir;
    res.name = j.value("name", "");
    res.version = j.value("version", "");
    res.file_count = j.value("file_count", 0);
  } catch (const std::exception& e) {
    res.errors.push_back("failed to parse unpack output: " + std::string(e.what()));
    return res;
  }

  if (verify) {
    // a station that runs an FMU is refused naming this package, which the export takes (articula#186)
    if (auto why = fmu_refusal(target_dir, fs::absolute(archive_in)); !why.empty()) {
      res.errors.push_back(std::move(why));
      res.ok = false;
      return res;
    }
    auto check_res = check_station(target_dir, /*fast=*/true);
    if (!check_res.ok) {
      res.errors.push_back("post-unpack verification failed:");
      for (const auto& err : check_res.errors) res.errors.push_back("  " + err);
      res.ok = false;
      return res;
    }
  }

  return res;
}

}  // namespace paperboat::core

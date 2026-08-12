#include "amr/map_artifact_store.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <set>
#include <system_error>
#include <utility>

namespace amr {

namespace {

namespace fs = std::filesystem;

std::string read_file(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    throw std::runtime_error("failed to open " + path.string());
  }
  std::string payload((std::istreambuf_iterator<char>(input)),
                      std::istreambuf_iterator<char>());
  if (!input.good() && !input.eof()) {
    throw std::runtime_error("failed to read " + path.string());
  }
  return payload;
}

void write_file(const fs::path& path, const std::string& payload) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) {
    throw std::runtime_error("failed to create " + path.string());
  }
  output.write(payload.data(), static_cast<std::streamsize>(payload.size()));
  output.flush();
  if (!output) {
    throw std::runtime_error("failed to write " + path.string());
  }
  output.close();
  if (!output) {
    throw std::runtime_error("failed to close " + path.string());
  }
}

std::map<std::string, std::string> artifact_files(
    const MapArtifactSet& artifacts) {
  return {{"gazebo-world.sdf", artifacts.gazebo_world_sdf},
          {"manifest.json", artifacts.manifest_json},
          {"rmf-nav-graph.yaml", artifacts.rmf_nav_graph_yaml},
          {"ui-map.json", artifacts.ui_map_json},
          {"vda5050-map.json", artifacts.vda5050_mapping_json}};
}

fs::path normalized_output_directory(const fs::path& configured) {
  auto normalized = configured.lexically_normal();
  while (normalized.filename().empty()) {
    const auto parent = normalized.parent_path();
    if (parent.empty() || parent == normalized) {
      break;
    }
    normalized = parent;
  }
  if (normalized.empty()) {
    throw std::invalid_argument("artifact output directory must not be empty");
  }
  return normalized;
}

fs::path create_temporary_directory(const fs::path& output_directory) {
  static std::atomic<std::uint64_t> sequence{0U};
  std::random_device random;
  const auto parent = output_directory.parent_path().empty()
                          ? fs::path(".")
                          : output_directory.parent_path();
  for (std::size_t attempt = 0U; attempt < 32U; ++attempt) {
    const auto clock = static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto entropy =
        (static_cast<std::uint64_t>(random()) << 32U) ^ random();
    const auto token = clock ^ entropy ^ sequence.fetch_add(1U);
    const auto temporary =
        parent / ("." + output_directory.filename().string() + ".tmp-" +
                  std::to_string(token));
    std::error_code error;
    if (fs::create_directory(temporary, error)) {
      return temporary;
    }
    if (error && error != std::errc::file_exists) {
      throw fs::filesystem_error("failed to create temporary artifact directory",
                                 temporary, error);
    }
  }
  throw std::runtime_error(
      "failed to allocate a unique temporary artifact directory");
}

bool safe_component(const std::string& value) {
  if (value.empty() || value == "." || value == "..") {
    return false;
  }
  for (const char character : value) {
    if (!((character >= 'a' && character <= 'z') ||
          (character >= 'A' && character <= 'Z') ||
          (character >= '0' && character <= '9') || character == '-' ||
          character == '_' || character == '.')) {
      return false;
    }
  }
  return true;
}

std::string compiler_token() {
  std::string token = kMapCompilerVersion;
  for (char& character : token) {
    if (!((character >= 'a' && character <= 'z') ||
          (character >= 'A' && character <= 'Z') ||
          (character >= '0' && character <= '9') || character == '-' ||
          character == '_' || character == '.')) {
      character = '_';
    }
  }
  return token;
}

void require_plain_directory(const fs::path& path,
                             const std::string& description) {
  const auto status = fs::symlink_status(path);
  if (status.type() == fs::file_type::symlink || !fs::is_directory(status)) {
    throw std::invalid_argument(description +
                                " must be an existing non-symlink directory: " +
                                path.string());
  }
}

}  // namespace

bool map_artifact_directory_matches(const fs::path& configured_directory,
                                    const MapArtifactSet& artifacts) {
  const auto output_directory =
      normalized_output_directory(configured_directory);
  const auto directory_status = fs::symlink_status(output_directory);
  if (directory_status.type() == fs::file_type::symlink ||
      !fs::is_directory(directory_status)) {
    return false;
  }
  const auto expected = artifact_files(artifacts);
  std::set<std::string> present;
  for (const auto& entry : fs::directory_iterator(output_directory)) {
    if (entry.symlink_status().type() != fs::file_type::regular) {
      return false;
    }
    const auto name = entry.path().filename().string();
    if (expected.count(name) == 0U || !present.insert(name).second) {
      return false;
    }
  }
  if (present.size() != expected.size()) {
    return false;
  }
  for (const auto& [name, payload] : expected) {
    const auto path = output_directory / name;
    if (fs::symlink_status(path).type() != fs::file_type::regular ||
        fs::file_size(path) != payload.size() ||
        read_file(path) != payload) {
      return false;
    }
  }
  return true;
}

void create_plain_child_directory(const fs::path& parent,
                                  const std::string& component,
                                  const std::string& description) {
  if (!safe_component(component)) {
    throw std::invalid_argument(description + " has an unsafe component");
  }
  const auto path = parent / component;
  std::error_code status_error;
  auto status = fs::symlink_status(path, status_error);
  if (status_error && status_error != std::errc::no_such_file_or_directory) {
    throw fs::filesystem_error("cannot inspect " + description, path,
                               status_error);
  }
  if (status.type() == fs::file_type::not_found) {
    std::error_code create_error;
    static_cast<void>(fs::create_directory(path, create_error));
    if (create_error && create_error != std::errc::file_exists) {
      throw fs::filesystem_error("cannot create " + description, path,
                                 create_error);
    }
    status = fs::symlink_status(path);
  }
  if (status.type() == fs::file_type::symlink || !fs::is_directory(status)) {
    throw MapArtifactConflict(description +
                              " is not a plain directory: " + path.string());
  }
}

bool canonical_uuid(const std::string& value) {
  if (value.size() != 36U || value[8] != '-' || value[13] != '-' ||
      value[18] != '-' || value[23] != '-') {
    return false;
  }
  for (std::size_t index = 0U; index < value.size(); ++index) {
    if (index == 8U || index == 13U || index == 18U || index == 23U) {
      continue;
    }
    const auto character = value[index];
    if (!((character >= '0' && character <= '9') ||
          (character >= 'a' && character <= 'f'))) {
      return false;
    }
  }
  return true;
}

bool canonical_sha256(const std::string& value) {
  return value.size() == 64U &&
         std::all_of(value.begin(), value.end(), [](const char character) {
           return (character >= '0' && character <= '9') ||
                  (character >= 'a' && character <= 'f');
         });
}

bool write_map_artifacts_atomically(const fs::path& configured_directory,
                                    const MapArtifactSet& artifacts) {
  const auto output_directory =
      normalized_output_directory(configured_directory);
  if (fs::exists(output_directory) ||
      fs::symlink_status(output_directory).type() == fs::file_type::symlink) {
    if (map_artifact_directory_matches(output_directory, artifacts)) {
      return true;
    }
    throw MapArtifactConflict(
        "artifact output directory already exists with different content: " +
        output_directory.string());
  }
  const auto parent = output_directory.parent_path().empty()
                          ? fs::path(".")
                          : output_directory.parent_path();
  fs::create_directories(parent);
  require_plain_directory(parent, "artifact output parent");
  const auto temporary = create_temporary_directory(output_directory);
  try {
    for (const auto& [name, payload] : artifact_files(artifacts)) {
      write_file(temporary / name, payload);
    }
    std::error_code rename_error;
    fs::rename(temporary, output_directory, rename_error);
    if (!rename_error) {
      return false;
    }
    if (map_artifact_directory_matches(output_directory, artifacts)) {
      std::error_code ignored;
      fs::remove_all(temporary, ignored);
      return true;
    }
    throw fs::filesystem_error("failed to publish artifact directory",
                               temporary, output_directory, rename_error);
  } catch (...) {
    std::error_code ignored;
    fs::remove_all(temporary, ignored);
    throw;
  }
}

MapArtifactUris map_artifact_uris(const fs::path& output_directory) {
  const auto absolute = fs::absolute(output_directory).lexically_normal();
  return {(absolute / "rmf-nav-graph.yaml").string(),
          (absolute / "vda5050-map.json").string(),
          (absolute / "ui-map.json").string(),
          (absolute / "gazebo-world.sdf").string(),
          (absolute / "manifest.json").string()};
}

MapArtifactStore::MapArtifactStore(fs::path absolute_root)
    : root_(std::move(absolute_root).lexically_normal()) {
  if (!root_.is_absolute()) {
    throw std::invalid_argument("map artifact root must be absolute");
  }
  require_plain_directory(root_, "map artifact root");
  if (fs::canonical(root_) != root_) {
    throw std::invalid_argument(
        "map artifact root must be canonical and contain no symlink traversal: " +
        root_.string());
  }
}

MapArtifactPublication MapArtifactStore::publish(
    const std::string& map_version_id, const std::string& source_sha256,
    const MapArtifactSet& artifacts) const {
  const auto output_directory =
      expected_directory(map_version_id, source_sha256);
  const auto version_directory = root_ / map_version_id;
  const auto compiler_directory = version_directory / compiler_token();
  create_plain_child_directory(root_, map_version_id,
                               "map version artifact directory");
  create_plain_child_directory(version_directory, compiler_token(),
                               "compiler artifact directory");
  const bool replay = write_map_artifacts_atomically(output_directory, artifacts);
  if (!map_artifact_directory_matches(output_directory, artifacts)) {
    throw std::runtime_error(
        "published map artifact directory failed exact verification");
  }
  return {output_directory, map_artifact_uris(output_directory),
          sha256_hex(artifacts.manifest_json), replay};
}

fs::path MapArtifactStore::expected_directory(
    const std::string& map_version_id,
    const std::string& source_sha256) const {
  if (!canonical_uuid(map_version_id) || !canonical_sha256(source_sha256)) {
    throw std::invalid_argument(
        "artifact identity requires canonical UUID and lowercase SHA-256");
  }
  return root_ / map_version_id / compiler_token() / source_sha256;
}

const fs::path& MapArtifactStore::root() const noexcept { return root_; }

}  // namespace amr

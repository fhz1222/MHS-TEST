#include "amr/map_compiler.hpp"
#include "amr/map_artifact_store.hpp"
#include "amr/runtime_map.hpp"

#ifdef AMR_SCHEDULER_HAS_LIBPQ
#include "amr/libpq_sql_executor.hpp"
#endif

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>

namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

struct CommandLine {
  std::string command;
  std::string input;
  std::map<std::string, std::string> options;
};

void usage(std::ostream& out) {
  out << "Usage:\n"
      << "  amr_map_compiler validate <map.json>\n"
      << "  amr_map_compiler compile <map.json> --output-dir <directory> "
         "[compile options]\n"
      << "  amr_map_compiler import <map.json> --output-dir <directory> "
         "[--created-by <name>] [compile options]\n"
      << "  amr_map_compiler publish --site <site-code> --version <version>\n"
      << "  amr_map_compiler runtime-validate <manifest.json> "
         "[--generation <positive-integer>]\n"
      << "  amr_map_compiler resolve-active --site <site-code>\n"
      << "  amr_map_compiler activate <manifest.json> --actor <name> "
         "[--reason <text>]\n"
      << "  amr_map_compiler rollback <manifest.json> --actor <name> "
         "[--reason <text>]\n"
      << "Compile options:\n"
      << "  --rmf-building-name <name>\n"
      << "  --rmf-level-name <name>\n"
      << "  --gazebo-world-name <name>\n"
      << "  --floor-elevation-y-scale <number>\n";
}

CommandLine parse_command_line(const int argc, char** argv) {
  if (argc < 2) {
    throw std::invalid_argument("missing command");
  }
  CommandLine parsed;
  parsed.command = argv[1];
  int index = 2;
  if (parsed.command != "publish" && parsed.command != "resolve-active") {
    if (index >= argc || std::string(argv[index]).rfind("--", 0) == 0) {
      throw std::invalid_argument("missing input map JSON path");
    }
    parsed.input = argv[index++];
  }
  while (index < argc) {
    const std::string key = argv[index++];
    if (key.rfind("--", 0) != 0 || index >= argc) {
      throw std::invalid_argument("options must use --name value pairs");
    }
    if (!parsed.options.emplace(key.substr(2), argv[index++]).second) {
      throw std::invalid_argument("duplicate option " + key);
    }
  }
  return parsed;
}

std::string required_option(const CommandLine& command,
                            const std::string& name) {
  const auto found = command.options.find(name);
  if (found == command.options.end() || found->second.empty()) {
    throw std::invalid_argument("missing --" + name);
  }
  return found->second;
}

std::string option_or(const CommandLine& command, const std::string& name,
                      const std::string& fallback = {}) {
  const auto found = command.options.find(name);
  return found == command.options.end() ? fallback : found->second;
}

double option_double_or(const CommandLine& command, const std::string& name,
                        const double fallback) {
  const auto found = command.options.find(name);
  if (found == command.options.end()) {
    return fallback;
  }
  std::size_t consumed = 0;
  const auto value = std::stod(found->second, &consumed);
  if (consumed != found->second.size()) {
    throw std::invalid_argument("--" + name + " must be a number");
  }
  return value;
}

std::uint64_t option_positive_integer_or(const CommandLine& command,
                                         const std::string& name,
                                         const std::uint64_t fallback) {
  const auto found = command.options.find(name);
  if (found == command.options.end()) {
    return fallback;
  }
  std::size_t consumed = 0;
  const auto value = std::stoull(found->second, &consumed);
  if (consumed != found->second.size() || value == 0U) {
    throw std::invalid_argument("--" + name +
                                " must be a positive integer");
  }
  return value;
}

void reject_unknown_options(const CommandLine& command,
                            const std::set<std::string>& allowed) {
  for (const auto& [name, value] : command.options) {
    static_cast<void>(value);
    if (allowed.count(name) == 0) {
      throw std::invalid_argument("unknown option --" + name);
    }
  }
}

std::string read_file(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    throw std::runtime_error("failed to open " + path.string());
  }
  std::ostringstream payload;
  payload << input.rdbuf();
  if (!input.good() && !input.eof()) {
    throw std::runtime_error("failed to read " + path.string());
  }
  return payload.str();
}

fs::path normalize_output_directory(const std::string& configured) {
  fs::path normalized = fs::path(configured).lexically_normal();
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

amr::MapCompileOptions compile_options(const CommandLine& command) {
  amr::MapCompileOptions options;
  options.rmf_building_name = option_or(command, "rmf-building-name");
  options.rmf_level_name = option_or(command, "rmf-level-name");
  options.gazebo_world_name = option_or(command, "gazebo-world-name");
  options.floor_elevation_y_scale =
      option_double_or(command, "floor-elevation-y-scale", 1.0);
  return options;
}

amr::MapParseResult load_map(const std::string& path) {
  return amr::parse_and_validate_unified_map_json(read_file(path));
}

int print_invalid_map(const amr::MapParseResult& parsed) {
  std::cout << amr::map_validation_result_json(parsed.validation) << "\n";
  return 2;
}

Json result_json(const amr::UnifiedMap& map, const fs::path& output_directory,
                 const bool idempotent) {
  return {{"idempotentReplay", idempotent},
          {"mapVersion", map.map_version.version},
          {"outputDirectory",
           fs::absolute(output_directory).lexically_normal().string()},
          {"siteCode", map.site.code},
          {"sourceSha256",
           amr::sha256_hex(amr::canonical_unified_map_json(map))},
          {"success", true}};
}

fs::path canonical_existing_path(const std::string& configured,
                                 const std::string& role) {
  std::error_code error;
  const auto resolved = fs::canonical(fs::path(configured), error);
  if (error || !fs::is_regular_file(resolved)) {
    throw std::runtime_error("runtime map " + role +
                             " is not a readable regular file: " +
                             configured);
  }
  return resolved;
}

void require_runtime_bundle_matches_metadata(
    const amr::RuntimeMapBundle& bundle,
    const amr::MapVersionMetadata& metadata) {
  if (bundle.site_code != metadata.site_code ||
      bundle.map_version != metadata.version ||
      bundle.source_sha256 != metadata.source_sha256 ||
      bundle.compiler_version != metadata.compiler_version ||
      bundle.manifest_sha256 != metadata.manifest_sha256) {
    throw std::runtime_error(
        "runtime manifest identity does not match PostgreSQL metadata");
  }
  const auto require_path = [](const fs::path& bundle_path,
                               const std::string& configured,
                               const std::string& role) {
    if (fs::canonical(bundle_path) !=
        canonical_existing_path(configured, role)) {
      throw std::runtime_error("runtime map " + role +
                               " path does not match PostgreSQL metadata");
    }
  };
  require_path(bundle.artifacts.manifest, metadata.artifacts.manifest,
               "manifest");
  require_path(bundle.artifacts.rmf_nav_graph, metadata.artifacts.rmf,
               "RMF artifact");
  require_path(bundle.artifacts.vda5050_mapping,
               metadata.artifacts.vda5050, "VDA5050 artifact");
  require_path(bundle.artifacts.ui_map, metadata.artifacts.ui, "UI artifact");
  require_path(bundle.artifacts.gazebo_world, metadata.artifacts.gazebo,
               "Gazebo artifact");
}

amr::MapBundleIdentity bundle_identity(
    const amr::MapVersionMetadata& metadata) {
  return {metadata.site_code,
          metadata.map_version_id,
          metadata.version,
          metadata.source_sha256,
          metadata.compiler_version,
          metadata.manifest_sha256,
          metadata.artifacts};
}

Json map_metadata_json(const amr::MapVersionMetadata& metadata) {
  return {{"compilerVersion", metadata.compiler_version},
          {"manifestPath", metadata.artifacts.manifest},
          {"manifestSha256", metadata.manifest_sha256},
          {"mapVersion", metadata.version},
          {"mapVersionId", metadata.map_version_id},
          {"siteCode", metadata.site_code},
          {"sourceSha256", metadata.source_sha256},
          {"status", metadata.status}};
}

Json runtime_state_json(const amr::MapRuntimeState& runtime) {
  Json output{{"active", map_metadata_json(runtime.active)},
              {"generation", runtime.generation}};
  output["previous"] = runtime.previous
                           ? map_metadata_json(*runtime.previous)
                           : Json(nullptr);
  return output;
}

std::shared_ptr<amr::SqlExecutor> postgres_executor() {
#ifdef AMR_SCHEDULER_HAS_LIBPQ
  return amr::make_libpq_sql_executor(
      amr::LibpqConnectionConfig::from_environment());
#else
  throw std::runtime_error(
      "this command requires a build with PostgreSQL/libpq support");
#endif
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const auto command = parse_command_line(argc, argv);
    const std::set<std::string> compile_option_names{
        "floor-elevation-y-scale", "gazebo-world-name", "output-dir",
        "rmf-building-name", "rmf-level-name"};
    if (command.command == "validate") {
      reject_unknown_options(command, {});
      const auto parsed = load_map(command.input);
      std::cout << amr::map_validation_result_json(parsed.validation) << "\n";
      return parsed.valid() ? 0 : 2;
    }
    if (command.command == "compile") {
      reject_unknown_options(command, compile_option_names);
      const auto parsed = load_map(command.input);
      if (!parsed.valid()) {
        return print_invalid_map(parsed);
      }
      const auto output_directory = normalize_output_directory(
          required_option(command, "output-dir"));
      const auto artifacts =
          amr::compile_unified_map(*parsed.map, compile_options(command));
      const bool replay =
          amr::write_map_artifacts_atomically(output_directory, artifacts);
      std::cout << result_json(*parsed.map, output_directory, replay).dump()
                << "\n";
      return 0;
    }
    if (command.command == "runtime-validate") {
      reject_unknown_options(command, {"generation"});
      auto bundle = amr::load_runtime_map_bundle(command.input);
      bundle.activation_generation = option_positive_integer_or(
          command, "generation", 1U);
      std::cout
          << Json({{"activationGeneration", bundle.activation_generation},
                   {"compilerVersion", bundle.compiler_version},
                   {"directedLanes", bundle.edges().size()},
                   {"locations", bundle.locations().size()},
                   {"manifestPath", bundle.artifacts.manifest.string()},
                   {"manifestSha256", bundle.manifest_sha256},
                   {"mapVersion", bundle.map_version},
                   {"siteCode", bundle.site_code},
                   {"sourceSha256", bundle.source_sha256},
                   {"success", true},
                   {"waypoints", bundle.nodes().size()}})
                 .dump()
          << "\n";
      return 0;
    }
    if (command.command == "import") {
      auto allowed = compile_option_names;
      allowed.insert("created-by");
      reject_unknown_options(command, allowed);
#ifdef AMR_SCHEDULER_HAS_LIBPQ
      const auto parsed = load_map(command.input);
      if (!parsed.valid()) {
        return print_invalid_map(parsed);
      }
      const auto output_directory = normalize_output_directory(
          required_option(command, "output-dir"));
      const auto source_sha = amr::sha256_hex(parsed.canonical_source_json);
      const auto artifacts =
          amr::compile_unified_map(*parsed.map, compile_options(command));
      if (fs::exists(output_directory) &&
          !amr::map_artifact_directory_matches(output_directory, artifacts)) {
        throw std::runtime_error(
            "artifact output directory already exists with different content: " +
            output_directory.string());
      }
      auto executor = amr::make_libpq_sql_executor(
          amr::LibpqConnectionConfig::from_environment());
      amr::PostgresMapRepository repository(executor);
      const auto imported = repository.import_draft(
          *parsed.map, parsed.canonical_source_json, source_sha,
          option_or(command, "created-by", "map-compiler-cli"));
      static_cast<void>(
          amr::write_map_artifacts_atomically(output_directory, artifacts));
      const auto validated = repository.mark_validated(
          parsed.map->site.code, parsed.map->map_version.version, source_sha,
          amr::map_artifact_uris(output_directory));
      auto output = result_json(*parsed.map, output_directory,
                                imported.idempotent_replay);
      output["mapVersionId"] = validated.map_version_id;
      output["status"] = validated.status;
      std::cout << output.dump() << "\n";
      return 0;
#else
      throw std::runtime_error(
          "map import requires a build with PostgreSQL/libpq support");
#endif
    }
    if (command.command == "publish") {
      reject_unknown_options(command, {"site", "version"});
#ifdef AMR_SCHEDULER_HAS_LIBPQ
      auto executor = postgres_executor();
      amr::PostgresMapRepository repository(executor);
      const auto site = required_option(command, "site");
      const auto version = required_option(command, "version");
      const auto metadata = repository.find_version(site, version);
      if (!metadata) {
        throw std::runtime_error("map version not found: " + site + "/" +
                                 version);
      }
      const auto bundle =
          amr::load_runtime_map_bundle(metadata->artifacts.manifest);
      require_runtime_bundle_matches_metadata(bundle, *metadata);
      const auto published = repository.publish(
          site, version);
      std::cout << Json({{"idempotentReplay", published.idempotent_replay},
                         {"mapVersionId", published.map_version_id},
                         {"status", published.status},
                         {"success", true}})
                       .dump()
                << "\n";
      return 0;
#else
      throw std::runtime_error(
          "map publish requires a build with PostgreSQL/libpq support");
#endif
    }
    if (command.command == "resolve-active") {
      reject_unknown_options(command, {"site"});
      amr::PostgresMapRepository repository(postgres_executor());
      const auto runtime =
          repository.find_active(required_option(command, "site"));
      if (!runtime) {
        throw std::runtime_error("site has no active runtime map");
      }
      std::cout << Json({{"runtime", runtime_state_json(*runtime)},
                         {"success", true}})
                       .dump()
                << "\n";
      return 0;
    }
    if (command.command == "activate" || command.command == "rollback") {
      reject_unknown_options(command, {"actor", "reason"});
      const auto bundle = amr::load_runtime_map_bundle(command.input);
      amr::PostgresMapRepository repository(postgres_executor());
      const auto metadata =
          repository.find_version(bundle.site_code, bundle.map_version);
      if (!metadata) {
        throw std::runtime_error("map version not found: " +
                                 bundle.site_code + "/" +
                                 bundle.map_version);
      }
      require_runtime_bundle_matches_metadata(bundle, *metadata);
      const auto identity = bundle_identity(*metadata);
      const auto actor = required_option(command, "actor");
      const auto reason = option_or(command, "reason");
      const auto changed = command.command == "activate"
                               ? repository.activate_maintenance_window(
                                     identity, actor, reason)
                               : repository.rollback_maintenance_window(
                                     identity, actor, reason);
      std::cout << Json({{"activationEventId", changed.activation_event_id},
                         {"idempotentReplay", changed.idempotent_replay},
                         {"operation", changed.operation},
                         {"runtime", runtime_state_json(changed.runtime)},
                         {"success", true}})
                       .dump()
                << "\n";
      return 0;
    }
    throw std::invalid_argument("unknown command " + command.command);
  } catch (const std::exception& error) {
    Json output{{"error", error.what()}, {"success", false}};
    std::cerr << output.dump() << "\n";
    usage(std::cerr);
    return 2;
  }
}

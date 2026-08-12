#pragma once

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "amr/http_server.hpp"
#include "amr/map_authoring_compile_workflow.hpp"
#include "amr/map_authoring_publish_workflow.hpp"
#include "amr/map_compiler.hpp"

namespace amr {

struct MapAuthoringOperations {
  std::function<MapImportResult(const UnifiedMap&, const std::string&,
                                const std::string&)>
      persist_draft;
  std::function<std::vector<MapAuthoringVersion>()> list_versions;
  std::function<std::optional<MapAuthoringVersion>(const std::string&)>
      find_version;
  std::function<MapAuthoringCompileReceipt(const std::string&,
                                           const std::string&)>
      compile_version;
  std::function<MapAuthoringCandidateReview(
      const std::string&, const std::string&, const std::string&)>
      review_candidate;
  std::function<MapAuthoringImpactReview(
      const std::string&, const std::string&, const std::string&)>
      review_impact;
  std::function<MapAuthoringPublishReceipt(
      const std::string&, const std::string&, const std::string&,
      const MapAuthoringPublishConfirmation&)>
      publish_version;
};

class MapAuthoringHttpService {
 public:
  MapAuthoringHttpService(std::string configured_site_code,
                          MapAuthoringOperations operations);

  HttpResponse handle_request(const HttpRequest& request) const;

 private:
  std::string configured_site_code_;
  MapAuthoringOperations operations_;
};

}  // namespace amr

#pragma once

#include <optional>
#include <string>

#include "amr/domain.hpp"

namespace amr {

std::string vda_order_topic(const RouteSegment& segment,
                            const std::string& topic_prefix = "vda5050/v3");

std::string build_vda5050_order_json(const RouteSegment& segment);

VdaState build_mock_completed_state(const RouteSegment& segment);

std::string build_vda5050_state_json(const VdaState& state);

std::optional<VdaState> parse_vda5050_state_json(
    const std::string& payload);

std::optional<ConnectionStatus> parse_vda5050_connection_json(
    const std::string& payload);

}  // namespace amr

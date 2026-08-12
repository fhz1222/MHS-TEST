#pragma once

#include <string>
#include <vector>

#include "amr/domain.hpp"

namespace amr {

TransportOrder make_demo_transport_order();

Vehicle make_demo_vehicle();

std::vector<TaskStep> build_task_steps(const TransportOrder& order);

RouteSegment build_demo_route_segment(const TransportOrder& order,
                                      const Vehicle& vehicle);

DispatchResult dispatch_dry_run(const TransportOrder& order,
                                const Vehicle& vehicle);

TransportOrder complete_order_from_state(TransportOrder order,
                                         const VdaState& state);

std::string transport_order_to_json(const TransportOrder& order);

std::string dispatch_result_to_json(const DispatchResult& result);

}  // namespace amr


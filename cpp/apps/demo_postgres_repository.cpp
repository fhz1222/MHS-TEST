#include <exception>
#include <iostream>

#include "amr/kernel.hpp"
#include "amr/libpq_sql_executor.hpp"
#include "amr/vda5050.hpp"

int main() {
  try {
    const auto config = amr::LibpqConnectionConfig::from_environment();
    auto repositories = amr::make_libpq_postgres_repositories(config);
    amr::KernelEngine kernel(
        repositories, amr::FileVdaOrderPublisher("postgres-demo-outbox"));

    const auto order = kernel.create_order(
        {"WMS-PG-DEMO-001", "WMS", "PICK-01", "DROP-01", 50});
    const auto outcome = kernel.dispatch_order(order.order_id);
    if (!outcome) {
      std::cerr << "postgres dispatch failed" << std::endl;
      return 1;
    }

    const auto state =
        amr::build_mock_completed_state(outcome->dispatch.route_segment);
    const auto completed = kernel.apply_vda_state(state);
    if (!completed) {
      std::cerr << "postgres state apply failed" << std::endl;
      return 1;
    }

    std::cout << "{"
              << "\"outcome\":" << amr::kernel_dispatch_outcome_to_json(*outcome)
              << ","
              << "\"completedOrder\":"
              << amr::transport_order_to_json(*completed)
              << "}" << std::endl;
  } catch (const std::exception& exc) {
    std::cerr << "postgres demo failed: " << exc.what() << std::endl;
    return 1;
  }

  return 0;
}

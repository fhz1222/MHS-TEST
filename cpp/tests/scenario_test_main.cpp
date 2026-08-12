#include <iostream>
#include <string>

int run_closed_loop_scenario();
int run_reassign_scenario();

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: amr_scenario_tests <closed-loop|reassign>\n";
    return 64;
  }
  const std::string scenario(argv[1]);
  if (scenario == "closed-loop") {
    return run_closed_loop_scenario();
  }
  if (scenario == "reassign") {
    return run_reassign_scenario();
  }
  std::cerr << "unknown scenario: " << scenario << '\n';
  return 64;
}

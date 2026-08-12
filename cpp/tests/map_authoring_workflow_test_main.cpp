#include <iostream>
#include <string>

int run_map_authoring_compile_workflow_tests();
int run_map_authoring_review_workflow_tests();
int run_map_authoring_publish_workflow_tests();

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: amr_map_authoring_workflow_tests "
                 "<compile|review|publish>\n";
    return 64;
  }
  const std::string suite(argv[1]);
  if (suite == "compile") return run_map_authoring_compile_workflow_tests();
  if (suite == "review") return run_map_authoring_review_workflow_tests();
  if (suite == "publish") return run_map_authoring_publish_workflow_tests();
  std::cerr << "unknown map authoring workflow suite: " << suite << '\n';
  return 64;
}

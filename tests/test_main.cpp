#include "TestFramework.h"

int g_test_failures = 0;
int g_test_checks = 0;

int main(int argc, char ** argv) {
  int failed_tests = 0;
  const std::string only = argc > 1 ? argv[1] : "";  // run the tests whose name has this in it (none given: all)

  for (auto & tc : testRegistry()) {
    if (!only.empty() && tc.name.find(only) == std::string::npos) continue;
    int before = g_test_failures;
    std::printf("--- %s ---\n", tc.name.c_str());
    tc.fn();
    bool ok = g_test_failures == before;
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", tc.name.c_str());
    if (!ok) failed_tests++;
  }

  std::printf("\n%d checks, %d/%zu tests failed\n", g_test_checks, failed_tests, testRegistry().size());
  return failed_tests == 0 ? 0 : 1;
}

#include "cpu_limits.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>

TEST_CASE("CPU worker limits respect Linux affinity and ancestor quotas") {
  namespace fs = std::filesystem;
  const auto root = fs::temp_directory_path()
      / ("fe_cpu_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  REQUIRE(fs::create_directories(root / "job/child"));
  auto limit = [&](int affinity, const char* group = "0::/job/child") {
    std::istringstream membership{group};
    return frame_extractor::detail::linuxCpuLimit(96, affinity, root, membership);
  };
  CHECK(limit(96) == 0);
  CHECK(limit(3) == 3);
  std::ofstream(root / "cpu.max") << "max 100000";
  std::ofstream(root / "job/child/cpu.max") << "max 100000";
  std::ofstream(root / "job/cpu.max") << "765000 100000";
  CHECK(limit(96) == 7);
  CHECK(limit(4) == 4);
  std::ofstream(root / "job/child/cpu.max") << "25000 100000";
  CHECK(limit(96) == 1);
  std::ofstream(root / "cpu.max") << "680000 100000";
  CHECK(limit(96, "0::/") == 6);
  CHECK(limit(0, "") == 6);
  std::ofstream(root / "cpu.max") << "50000 0";
  CHECK(limit(96, "0::/") == 0);
  REQUIRE(fs::create_directories(root / "cpu/group"));
  std::ofstream(root / "cpu/group/cpu.cfs_period_us") << "100000";
  std::ofstream(root / "cpu/group/cpu.cfs_quota_us") << "250000";
  CHECK(limit(96, "2:cpu,cpuacct:/group") == 2);
  std::ofstream(root / "cpu/group/cpu.cfs_quota_us") << "-1";
  CHECK(limit(96, "2:cpu,cpuacct:/group") == 0);
  fs::remove_all(root);
}

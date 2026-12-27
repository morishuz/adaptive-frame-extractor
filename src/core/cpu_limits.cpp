#include "frame_extractor/detail/cpu_limits.hpp"
#include "cpu_limits.hpp"

#include <opencv2/core.hpp>

#if defined(__linux__)
#include <sched.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <fstream>
#include <limits>
#include <string>

namespace frame_extractor::detail {
namespace {

namespace fs = std::filesystem;

// Containers may expose the group as the root, or expose the whole
// hierarchy. A parent quota still applies when the leaf says "max".
int quotaLimit(const fs::path& root, fs::path group, bool unified) {
  int limit = std::numeric_limits<int>::max();
  group = group.lexically_normal().relative_path();
  for (;;) {
    const auto directory = root / group;
    long long quota = 0;
    long long period = 0;
    if (unified) {
      std::ifstream(directory / "cpu.max") >> quota >> period;
    } else {
      std::ifstream(directory / "cpu.cfs_quota_us") >> quota;
      std::ifstream(directory / "cpu.cfs_period_us") >> period;
    }
    if (quota > 0 && period > 0) {
      // Use whole workers so a fractional quota doesn't force throttling.
      limit = static_cast<int>(std::clamp<long long>(quota / period, 1, limit));
    }
    if (group.empty()) {
      return limit;
    }
    group = group.parent_path();
  }
}

int detectLimit() {
#if defined(__linux__)
  cpu_set_t mask{};
  const int affinity = sched_getaffinity(0, sizeof(mask), &mask) == 0 ? CPU_COUNT(&mask) : 0;
  std::ifstream membership("/proc/self/cgroup");
  return linuxCpuLimit(static_cast<int>(sysconf(_SC_NPROCESSORS_ONLN)), affinity,
                       "/sys/fs/cgroup", membership);
#else
  return 0;
#endif
}

}  // namespace

int linuxCpuLimit(int host, int affinity, const fs::path& root, std::istream& membership) {
  const int unlimited = std::numeric_limits<int>::max();
  int limit = affinity > 0 ? affinity : unlimited;
  fs::path unified_group;
  std::string line;
  while (std::getline(membership, line)) {
    const auto first = line.find(':');
    if (first == std::string::npos) {
      continue;
    }
    const auto second = line.find(':', first + 1);
    if (second == std::string::npos || line.substr(second + 1, 1) != "/") {
      continue;
    }
    const auto controllers = line.substr(first + 1, second - first - 1);
    const auto group = line.substr(second + 1);
    if (controllers.empty()) {
      unified_group = group;
    } else if (("," + controllers + ",").find(",cpu,") != std::string::npos) {
      limit = std::min(limit, quotaLimit(root / "cpu", group, false));
      limit = std::min(limit, quotaLimit(root / controllers, group, false));
    }
  }
  limit = std::min(limit, quotaLimit(root, unified_group, true));
  return limit == unlimited || (host > 0 && limit >= host) ? 0 : limit;
}

int cpuThreadLimit() {
  static const int limit = detectLimit();
  return limit;
}

int limitedThreads(int requested) {
  const int limit = cpuThreadLimit();
  return limit ? std::min(requested, limit) : requested;
}

void configureCpuThreads() {
  const int limit = cpuThreadLimit();
  if (limit > 0) {
    cv::setNumThreads(std::min(limit, std::max(1, cv::getNumThreads())));
  }
}

}  // namespace frame_extractor::detail

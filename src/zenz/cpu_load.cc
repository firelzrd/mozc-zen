// Copyright 2026, Masahito Suzuki.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of the copyright holder nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "zenz/cpu_load.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else  // _WIN32
#include <sys/resource.h>
#include <unistd.h>

#include <cstdio>
#endif  // _WIN32

namespace mozc::zenz {
namespace {

double WallSeconds() {
  return std::chrono::duration<double>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

#ifdef _WIN32
double FileTimeSeconds(const FILETIME& t) {  // 100 ns units
  return static_cast<double>(
             (static_cast<unsigned long long>(t.dwHighDateTime) << 32) |
             t.dwLowDateTime) *
         1e-7;
}
#endif  // _WIN32

}  // namespace

std::optional<CpuTimes> ReadCpuTimes() {
  CpuTimes t;
  t.wall = WallSeconds();
#ifdef _WIN32
  FILETIME idle, kernel, user, creation, exit;
  if (!GetSystemTimes(&idle, &kernel, &user)) return std::nullopt;
  t.idle = FileTimeSeconds(idle);
  if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel,
                       &user)) {
    return std::nullopt;
  }
  t.own = FileTimeSeconds(kernel) + FileTimeSeconds(user);
#elif defined(__linux__)
  // "cpu  user nice system idle iowait ..." in clock ticks.
  std::FILE* f = std::fopen("/proc/stat", "r");
  if (f == nullptr) return std::nullopt;
  unsigned long long user = 0, nice = 0, system = 0, idle = 0, iowait = 0;
  const int n = std::fscanf(f, "cpu %llu %llu %llu %llu %llu", &user, &nice,
                            &system, &idle, &iowait);
  std::fclose(f);
  const long hz = sysconf(_SC_CLK_TCK);
  if (n != 5 || hz <= 0) return std::nullopt;
  t.idle = static_cast<double>(idle + iowait) / hz;
  rusage ru;
  if (getrusage(RUSAGE_SELF, &ru) != 0) return std::nullopt;
  t.own = ru.ru_utime.tv_sec + ru.ru_stime.tv_sec +
          (ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) * 1e-6;
#else
  return std::nullopt;
#endif
  return t;
}

int LogicalCpus() {
  return static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
}

double FreeCpus(const CpuTimes& before, const CpuTimes& after,
                int logical_cpus) {
  const double wall = after.wall - before.wall;
  if (wall <= 0) return logical_cpus;
  const double free =
      ((after.idle - before.idle) + (after.own - before.own)) / wall;
  return std::clamp(free, 0.0, static_cast<double>(logical_cpus));
}

int ThreadsForFreeCpus(double free_cpus, int logical_cpus, int max_threads) {
  if (max_threads <= 2 || logical_cpus <= 0) return std::max(max_threads, 1);
  const double share = std::clamp(free_cpus / logical_cpus, 0.0, 1.0);
  const int threads = static_cast<int>(std::lround(share * max_threads));
  return std::clamp(threads, 2, max_threads);
}

CpuThreads::CpuThreads(int max_threads)
    : max_threads_(std::max(max_threads, 1)),
      logical_cpus_(LogicalCpus()),
      threads_(max_threads_) {}

int CpuThreads::Next() {
  if (max_threads_ <= 2) return max_threads_;
  const std::optional<CpuTimes> now = ReadCpuTimes();
  if (!now.has_value()) return threads_;
  if (!last_.has_value()) {
    last_ = now;
    return threads_;
  }
  if (now->wall - last_->wall < kMinWindowSeconds) return threads_;
  threads_ = ThreadsForFreeCpus(FreeCpus(*last_, *now, logical_cpus_),
                                logical_cpus_, max_threads_);
  last_ = now;
  return threads_;
}

}  // namespace mozc::zenz

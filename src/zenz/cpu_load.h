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

#ifndef MOZC_ZENZ_CPU_LOAD_H_
#define MOZC_ZENZ_CPU_LOAD_H_

#include <optional>

namespace mozc::zenz {

// How many threads zenz decodes with on the CPU, from the CPUs the rest of
// the system leaves free.
//
// llama.cpp's CPU backend splits every operation of the graph (hundreds per
// token) among its threads and waits at a spinning barrier after each one,
// so a decode runs at the pace of its slowest thread: when other programs
// keep the CPUs busy and one of the threads is not running, the others spin
// until it is scheduled again, at every operation. With more threads than
// free CPUs, conversions become many times slower than the CPU time they
// lose explains; with the threads scaled to the free CPUs, they slow down
// only by about that share.

// CPU time counters, cumulative from any fixed point (seconds).
struct CpuTimes {
  double wall = 0;  // elapsed (monotonic)
  double idle = 0;  // idle time of all the CPUs together
  double own = 0;   // CPU time of this process
};

// The counters now (nullopt where they cannot be read).
std::optional<CpuTimes> ReadCpuTimes();

// Logical CPUs of the system (at least 1).
int LogicalCpus();

// The CPUs, in logical CPUs, that were idle or ran this process from
// `before` to `after`: those it could use (within [0, logical_cpus]).
double FreeCpus(const CpuTimes& before, const CpuTimes& after,
                int logical_cpus);

// The threads for `free_cpus` of `logical_cpus`: `max_threads` (the threads
// for the whole machine, one per physical core by default) scaled by the
// free share, rounded, but at least 2 (or max_threads, if less). With every
// CPU busy, 2 threads still beat 1: they get twice its share of the CPUs,
// and a barrier waits for one other thread only (7840HS, 16 or 24 busy
// processes: Space about 0.6 times the time of 1 thread; 4 threads are
// erratic).
int ThreadsForFreeCpus(double free_cpus, int logical_cpus, int max_threads);

// The thread count for the next decode, from the free CPUs measured over
// the time since the previous measurement (at least kMinWindowSeconds;
// meanwhile the count stays). Starts with max_threads. Not thread-safe.
class CpuThreads {
 public:
  static constexpr double kMinWindowSeconds = 0.1;

  explicit CpuThreads(int max_threads);

  int Next();

 private:
  const int max_threads_;
  const int logical_cpus_;
  int threads_;
  std::optional<CpuTimes> last_;
};

}  // namespace mozc::zenz

#endif  // MOZC_ZENZ_CPU_LOAD_H_

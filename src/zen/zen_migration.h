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

// Mozc Zen's version-to-version migrations of its profile, on every OS
// (run by the fcitx5 addon on Linux, by mozc_server on Windows).
//
// The profile's `last_version` file records the version (Mozc Zen's own,
// packaging/VERSION) that last ran. On each start, RunMigrations() reads it,
// runs the steps that apply, in order, and then records the running version
// (written beside it and renamed over it). The first step that fails stops
// the run and leaves `last_version` as it was, so the steps are tried again
// on the next start: every step must be idempotent.
//
// No `last_version` reads as "0", before every version: 1.0.0 (Linux) and
// 1.0.0 and 1.1.0 (Windows) recorded nothing. Windows cannot tell 1.0.0
// from 1.1.0, so a step for it needs a `before` after 1.1.0 (one before
// 1.1.0 would run after 1.1.0 too).
//
// To add a step: write an idempotent function that returns false on
// failure, and append {name, before, platforms, function} to the list in
// zen_migration.cc (steps run in the order listed). `before` is the first
// version that no longer needs it: the step runs when the recorded version
// is before it, and before the running one (never when the recorded version
// is the running one, e.g. a development build not yet numbered).
//
// Only one process may run the migrations of a profile at a time: the
// fcitx5 addon, or on Windows the server, which holds its process mutex.

#ifndef MOZC_ZEN_ZEN_MIGRATION_H_
#define MOZC_ZEN_ZEN_MIGRATION_H_

#include <functional>
#include <span>
#include <string>
#include <string_view>

namespace mozc {
namespace zen {

// Compares dotted versions numerically ("1.10.0" is after "1.9.0"): < 0, 0
// or > 0. Missing parts are 0 ("1.2" is "1.2.0", "" is "0"); a part is read
// up to its first non-digit ("0-rc1" is 0).
int CompareVersions(std::string_view a, std::string_view b);

// The platforms a step runs on (a set of bits).
enum Platforms : unsigned {
  kLinux = 1 << 0,
  kWindows = 1 << 1,
  kAllPlatforms = kLinux | kWindows,
};

#if defined(_WIN32)
inline constexpr Platforms kThisPlatform = kWindows;
#elif defined(__linux__)
inline constexpr Platforms kThisPlatform = kLinux;
#else
inline constexpr Platforms kThisPlatform = Platforms{0};
#endif

struct MigrationContext {
  std::string zen_dir;   // Mozc Zen's profile (UTF-8).
  std::string mozc_dir;  // Mozc's profile beside it (Linux), or empty.
};

struct MigrationStep {
  std::string name;
  std::string before;  // runs when the recorded version is before this one
  unsigned platforms;  // Platforms
  // Idempotent; false on failure.
  std::function<bool(const MigrationContext&)> run;
};

// The steps, in the order they run.
std::span<const MigrationStep> MigrationSteps();

// Whether `step` runs on `platform` when `last` is recorded and `version`
// runs.
bool Applies(const MigrationStep& step, Platforms platform,
             std::string_view last, std::string_view version);

// Runs the steps that apply, in order, then records `version`. Returns false
// if a step failed or the version could not be recorded (tried again next
// start).
bool RunMigrations(const MigrationContext& context, const std::string& version,
                   std::span<const MigrationStep> steps = MigrationSteps(),
                   Platforms platform = kThisPlatform);

// The version recorded in `zen_dir`/last_version; empty if none.
std::string LastVersion(const std::string& zen_dir);

}  // namespace zen
}  // namespace mozc

#endif  // MOZC_ZEN_ZEN_MIGRATION_H_

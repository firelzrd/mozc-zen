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

#ifndef MOZC_SESSION_LIVE_COMMIT_H_
#define MOZC_SESSION_LIVE_COMMIT_H_

#include <cstddef>
#include <vector>

#include "absl/strings/string_view.h"

namespace mozc::session {

// Live conversion keeps the composition's reading within what zenz takes
// (zenz::kMaxReadingWeight, counted by zenz::ReadingWeight): past
// kLiveCommitTrigger (leaving room for the next keystroke), the head is
// committed as shown, leaving at most kLiveCommitKeep.
inline constexpr int kLiveCommitMargin = 9;  // a keystroke: 3 characters
int LiveCommitTrigger();                    // kMaxReadingWeight - margin
int LiveCommitKeep();                       // half of kMaxReadingWeight

// Where to cut `query` (a reading) so that the rest weighs at most `keep`:
// `marks` are the cuts after punctuation (sentence ends first, then
// commas, each the earliest first, keeping the most), all leaving at most
// `keep`; `min_cut` is the first cut (in characters) that leaves at
// most `keep`, for a segment boundary at or after it when there is no mark.
struct LiveCommitPlan {
  std::vector<size_t> marks;
  size_t min_cut = 0;
};
LiveCommitPlan PlanLiveCommit(absl::string_view query, int keep);

// The weight of the reading after the first `cut` characters of `query`.
int WeightAfter(absl::string_view query, size_t cut);

}  // namespace mozc::session

#endif  // MOZC_SESSION_LIVE_COMMIT_H_

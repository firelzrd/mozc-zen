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

#include "session/live_commit.h"

#include <cstddef>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"
#include "base/strings/unicode.h"
#include "zenz/zenz_limits.h"

namespace mozc::session {
namespace {

bool IsSentenceEnd(absl::string_view c) {
  return c == "。" || c == "．" || c == "！" || c == "？" || c == "!" ||
         c == "?";
}

bool IsComma(absl::string_view c) { return c == "、" || c == "，" || c == ","; }

}  // namespace

int LiveCommitTrigger() { return zenz::kMaxReadingWeight - kLiveCommitMargin; }
int LiveCommitKeep() { return zenz::kMaxReadingWeight / 2; }

int WeightAfter(absl::string_view query, size_t cut) {
  std::string rest;
  size_t i = 0;
  for (const absl::string_view c : Utf8AsChars(query)) {
    if (i++ >= cut) rest.append(c);
  }
  return zenz::ReadingWeight(rest);
}

LiveCommitPlan PlanLiveCommit(absl::string_view query, int keep) {
  std::vector<absl::string_view> chars;
  for (const absl::string_view c : Utf8AsChars(query)) {
    chars.push_back(c);
  }
  // The weight of the rest after each cut, from the end.
  std::vector<int> after(chars.size() + 1, 0);
  for (size_t i = chars.size(); i-- > 0;) {
    after[i] = after[i + 1] + zenz::ReadingWeight(chars[i]);
  }
  LiveCommitPlan plan;
  plan.min_cut = chars.size();
  for (size_t cut = 0; cut <= chars.size(); ++cut) {
    if (after[cut] <= keep) {
      plan.min_cut = cut;
      break;
    }
  }
  std::vector<size_t> ends, commas;
  for (size_t i = 0; i + 1 < chars.size(); ++i) {  // not at the very end
    const size_t cut = i + 1;
    if (cut < plan.min_cut) continue;
    if (IsSentenceEnd(chars[i])) ends.push_back(cut);
    if (IsComma(chars[i])) commas.push_back(cut);
  }
  // The earliest cut keeps the most.
  plan.marks = ends;
  plan.marks.insert(plan.marks.end(), commas.begin(), commas.end());
  return plan;
}

}  // namespace mozc::session

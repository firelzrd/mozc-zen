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


#include "live/live_driver.h"

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

#include "live/live_editor.h"

namespace mozc {
namespace live {
namespace {

// Displays asked for before the latest that are kept for when they come.
constexpr size_t kMaxAsked = 4;

}  // namespace

void LiveDriver::Run(const bool repeating) {
  // Answering may lead to more requests (a candidate chosen asks for the
  // rest again).
  for (int round = 0; round < 8; ++round) {
    std::vector<Request> requests = editor_->TakeRequests();
    if (requests.empty()) return;
    for (Request& request : requests) {
      if (request.kind == Request::kCandidates) {
        editor_->OnCandidates(
            request.id, provider_->Candidates(request.left, request.reading,
                                              request.words_first));
        continue;
      }
      if (request.kind == Request::kBlock) {
        editor_->OnQuick(request.id,
                         provider_->Quick(request.left, request.reading));
      }
      if (repeating && !asked_.empty()) {
        waiting_ = std::move(request);  // asked for when the one asked comes
        continue;
      }
      waiting_.reset();
      Ask(std::move(request));
    }
  }
}

void LiveDriver::Ask(Request request) {
  if (std::optional<std::vector<Span>> spans =
          provider_->Display(request.left, request.reading, request.fixed)) {
    editor_->OnDisplay(request.id, *std::move(spans));
    return;
  }
  asked_.push_back(std::move(request));
  if (asked_.size() > kMaxAsked) asked_.erase(asked_.begin());
}

bool LiveDriver::OnBackgroundUpdate() {
  bool changed = false;
  // The newest asked for is asked again (it may be the one just decoded;
  // asking again starts nothing if it is being decoded); the older ones
  // only if ready.
  std::vector<Request> asked = std::move(asked_);
  asked_.clear();
  for (size_t i = 0; i < asked.size(); ++i) {
    const Request& request = asked[i];
    const bool newest = i + 1 == asked.size() && !waiting_.has_value();
    std::optional<std::vector<Span>> spans =
        newest ? provider_->Display(request.left, request.reading,
                                    request.fixed)
               : provider_->Peek(request.left, request.reading, request.fixed);
    if (spans.has_value()) {
      changed = editor_->OnDisplay(request.id, *std::move(spans)) || changed;
    } else if (newest || i + kMaxAsked >= asked.size()) {
      asked_.push_back(request);
    }
  }
  if (waiting_.has_value()) {
    Request request = *std::move(waiting_);
    waiting_.reset();
    const std::string before = editor_->Shown();
    Ask(std::move(request));
    changed = changed || editor_->Shown() != before;
  }
  const std::string before = editor_->Shown();
  Run(/*repeating=*/false);
  return changed || editor_->Shown() != before;
}

void LiveDriver::Reset() {
  asked_.clear();
  waiting_.reset();
  editor_->TakeRequests();
}

}  // namespace live
}  // namespace mozc

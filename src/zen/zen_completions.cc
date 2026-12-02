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

#include "zen/zen_completions.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "absl/container/flat_hash_map.h"
#include "absl/strings/ascii.h"
#include "absl/synchronization/mutex.h"
#include "base/util.h"
#include "config/config_handler.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "zen/zen_settings.h"
#include "zenz/zenz_supplemental_model.h"

namespace mozc {
namespace zen {
namespace {

// How soon a client asks again while a completion is on its way.
constexpr int kAskAgainMs = 100;
// Sessions remembered at most (they are dropped all at once past it).
constexpr size_t kMaxSessions = 256;

}  // namespace

struct ZenCompletions::Shared {
  struct State {
    uint64_t seq = 0;
    std::string reading;  // of the composition asked about
    std::string display;  // what it was shown as
    bool pending = false;
    std::optional<zenz::ZenzSupplementalModel::Completion> answer;
  };
  absl::Mutex mutex;
  absl::flat_hash_map<uint64_t, State> sessions ABSL_GUARDED_BY(mutex);
};

ZenCompletions::ZenCompletions(zenz::ZenzSupplementalModel* zenz)
    : zenz_(zenz), shared_(std::make_shared<Shared>()) {}

ZenCompletions::~ZenCompletions() = default;

void ZenCompletions::OnOutput(commands::Command* command, bool overlay) {
  if (zenz_ == nullptr) return;
  const uint64_t id = command->input().id();
  commands::Output* output = command->mutable_output();
  // The composition: its reading and how it is shown; none while
  // converting (the candidates are the choice) or typing romaji.
  std::string reading, display;
  const std::shared_ptr<const config::Config> config =
      config::ConfigHandler::GetSharedConfig();
  const config::Config::ZenConfig& zen = config->zen_config();
  // (asked only while the user uses zenz, read as it is now)
  bool composing = !overlay && output->has_preedit() && ZenzUsed(zen) &&
                   zen.completion();
  if (composing) {
    for (const commands::Preedit::Segment& segment :
         output->preedit().segment()) {
      if (segment.annotation() == commands::Preedit::Segment::HIGHLIGHT) {
        composing = false;
        break;
      }
      reading += segment.key();
      display += segment.value();
    }
    for (const char c : reading) {
      if (absl::ascii_isalpha(static_cast<unsigned char>(c))) {
        composing = false;
        break;
      }
    }
  }
  const bool refresh =
      command->input().type() == commands::Input::SEND_COMMAND &&
      command->input().command().type() ==
          commands::SessionCommand::REFRESH_SUGGESTION;
  absl::MutexLock lock(shared_->mutex);
  if (!composing || reading.empty()) {
    shared_->sessions.erase(id);
    return;
  }
  if (shared_->sessions.size() > kMaxSessions) {
    shared_->sessions.clear();
  }
  Shared::State& state = shared_->sessions[id];
  if (!refresh &&
      (state.reading != reading || state.display != display)) {
    // A new composition: ask about it (a newer question replaces an older
    // one not yet started).
    const uint64_t seq = ++state.seq;
    state.reading = reading;
    state.display = display;
    state.pending = true;
    state.answer.reset();
    zenz_->RequestCompletion(
        command->input().context().preceding_text(), reading, display,
        [shared = shared_, id,
         seq](zenz::ZenzSupplementalModel::Completion completion) {
          absl::MutexLock lock(shared->mutex);
          auto it = shared->sessions.find(id);
          if (it == shared->sessions.end() || it->second.seq != seq) return;
          it->second.pending = false;
          if (!completion.value.empty()) {
            it->second.answer = std::move(completion);
          }
        },
        CompletionThreshold(zen));
  }
  if (state.reading != reading || state.display != display) {
    return;  // asked about another composition
  }
  if (state.answer.has_value()) {
    commands::Preedit::Segment* segment =
        output->mutable_preedit()->add_segment();
    segment->set_annotation(commands::Preedit::Segment::COMPLETION);
    segment->set_value(state.answer->value);
    segment->set_value_length(Util::CharsLen(state.answer->value));
    segment->set_key("");
    output->mutable_zen_completion()->set_reading(state.answer->reading);
    output->mutable_zen_completion()->set_value(state.answer->value);
  } else if (state.pending &&
             (!output->has_refresh_after_ms() ||
              output->refresh_after_ms() > kAskAgainMs)) {
    output->set_refresh_after_ms(kAskAgainMs);
  }
}

}  // namespace zen
}  // namespace mozc

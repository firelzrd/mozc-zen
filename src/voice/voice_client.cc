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

#include "voice/voice_client.h"

#include <cstdint>
#include <optional>
#include <string>

#include "absl/log/log.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "base/const.h"
#include "base/process.h"
#include "ipc/ipc.h"
#include "protocol/voice.pb.h"

namespace mozc {
namespace voice {
namespace {

// A key press must not wait for long.
constexpr absl::Duration kTimeout = absl::Milliseconds(300);

// Starts the voice process, at most every few seconds (it may be loading,
// or unable to run at all).
void MaybeStartVoiceProcess() {
#ifdef _WIN32
  static absl::Time last = absl::InfinitePast();
  const absl::Time now = absl::Now();
  if (now - last < absl::Seconds(5)) return;
  last = now;
  if (!Process::SpawnMozcProcess(kMozcVoice, "")) {
    LOG(ERROR) << "cannot start " << kMozcVoice;
  }
#endif  // _WIN32
}

}  // namespace

bool VoiceClient::Call(const VoiceRequest& request, VoiceResponse* response) {
  IPCClient client("voice", "");
  if (!client.Connected()) {
    MaybeStartVoiceProcess();
    return false;
  }
  std::string data;
  return client.Call(request.SerializeAsString(), &data, kTimeout) &&
         response->ParseFromString(data);
}

void VoiceClient::Prepare() {
  IPCClient client("voice", "");
  if (!client.Connected()) {
    MaybeStartVoiceProcess();
  }
}

uint64_t VoiceClient::Start(int min_level_permille) {
  VoiceRequest request;
  request.set_type(VoiceRequest::START);
  if (min_level_permille > 0) {
    request.set_min_level_permille(min_level_permille);
  }
  VoiceResponse response;
  return Call(request, &response) ? response.recording() : 0;
}

void VoiceClient::Finish(uint64_t recording) {
  VoiceRequest request;
  request.set_type(VoiceRequest::FINISH);
  request.set_recording(recording);
  VoiceResponse response;
  Call(request, &response);
}

void VoiceClient::Cancel(uint64_t recording) {
  VoiceRequest request;
  request.set_type(VoiceRequest::CANCEL);
  request.set_recording(recording);
  VoiceResponse response;
  Call(request, &response);
}

std::optional<VoiceClient::State> VoiceClient::Poll(uint64_t recording) {
  VoiceRequest request;
  request.set_type(VoiceRequest::POLL);
  request.set_recording(recording);
  VoiceResponse response;
  if (!Call(request, &response) || response.recording() != recording) {
    return std::nullopt;
  }
  return State{.partial = response.partial(),
               .done = response.done(),
               .text = response.text()};
}

}  // namespace voice
}  // namespace mozc

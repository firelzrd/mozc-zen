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

#include "zen/zen_settings.h"

#include "protocol/config.pb.h"
#include "testing/gunit.h"

namespace mozc::zen {
namespace {

TEST(ZenSettingsTest, TheEngineFollowsTheMachineRequestsTheUser) {
  config::Config::ZenConfig zen;
  EXPECT_TRUE(ZenzEngineOn(zen));  // the defaults
  EXPECT_TRUE(ZenzUsed(zen));
  EXPECT_TRUE(VoiceEngineOn(zen));
  EXPECT_TRUE(VoiceUsed(zen));
  for (bool machine : {false, true}) {
    for (bool user : {false, true}) {
      zen.set_zenz_available(machine);
      zen.set_zenz(user);
      zen.set_voice_available(machine);
      zen.set_voice(user);
      // The engine whatever the user's switch is; requests only with both.
      EXPECT_EQ(ZenzEngineOn(zen), machine);
      EXPECT_EQ(ZenzUsed(zen), machine && user);
      EXPECT_EQ(VoiceEngineOn(zen), machine);
      EXPECT_EQ(VoiceUsed(zen), machine && user);
    }
  }
}

TEST(ZenSettingsTest, TheSettingsFormsAgree) {
  ZenSettings settings;  // nothing set: on
  EXPECT_TRUE(ZenzEngineOn(settings));
  EXPECT_TRUE(ZenzUsed(settings));
  EXPECT_TRUE(VoiceEngineOn(settings));
  EXPECT_TRUE(VoiceUsed(settings));
  settings["zenz"] = "0";
  settings["voice"] = "0";
  EXPECT_TRUE(ZenzEngineOn(settings));
  EXPECT_FALSE(ZenzUsed(settings));
  EXPECT_TRUE(VoiceEngineOn(settings));
  EXPECT_FALSE(VoiceUsed(settings));
  settings["zenz"] = "1";
  settings["voice"] = "1";
  settings["zenz_available"] = "0";
  settings["voice_available"] = "0";
  EXPECT_FALSE(ZenzEngineOn(settings));
  EXPECT_FALSE(ZenzUsed(settings));
  EXPECT_FALSE(VoiceEngineOn(settings));
  EXPECT_FALSE(VoiceUsed(settings));
}

TEST(ZenSettingsTest, CompletionThresholdIsThePercentage) {
  config::Config::ZenConfig zen;
  EXPECT_DOUBLE_EQ(CompletionThreshold(zen), 0.05);  // the default
  zen.set_completion_threshold_percent(30);
  EXPECT_DOUBLE_EQ(CompletionThreshold(zen), 0.30);
}

}  // namespace
}  // namespace mozc::zen

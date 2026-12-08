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

#include "zen/form/form_rules_config.h"

#include "protocol/config.pb.h"
#include "testing/gunit.h"
#include "zen/form/form_layer.h"

namespace mozc::zen::form {
namespace {

TEST(FormRulesConfigTest, GroupsAreNamedByTheirCharacters) {
  config::Config config;
  auto* digits = config.add_character_form_rules();
  digits->set_group("0");
  digits->set_preedit_character_form(config::Config::HALF_WIDTH);
  digits->set_conversion_character_form(config::Config::LAST_FORM);
  auto* kana = config.add_character_form_rules();
  kana->set_group("ア");
  kana->set_preedit_character_form(config::Config::FULL_WIDTH);
  kana->set_conversion_character_form(config::Config::HALF_WIDTH);
  auto* symbols = config.add_character_form_rules();
  symbols->set_group("#%&@$^_|`\\");
  symbols->set_preedit_character_form(config::Config::LAST_FORM);
  const FormRules rules = FormRulesFromConfig(config);
  EXPECT_EQ(rules.Get(FormGroup::kDigit).preedit, FormRule::kHalf);
  EXPECT_EQ(rules.Get(FormGroup::kDigit).conversion, FormRule::kLast);
  EXPECT_EQ(rules.Get(FormGroup::kKatakana).conversion, FormRule::kHalf);
  EXPECT_EQ(rules.Get(FormGroup::kSymbols).preedit, FormRule::kLast);
  // Not named: the default.
  EXPECT_EQ(rules.Get(FormGroup::kAlphabet).preedit, FormRule::kFull);
}

}  // namespace
}  // namespace mozc::zen::form

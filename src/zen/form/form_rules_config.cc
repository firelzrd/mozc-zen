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

#include <string>

#include "base/util.h"
#include "protocol/config.pb.h"
#include "zen/form/form_layer.h"

namespace mozc::zen::form {
namespace {

FormRule RuleOf(config::Config::CharacterForm form) {
  switch (form) {
    case config::Config::HALF_WIDTH:
      return FormRule::kHalf;
    case config::Config::LAST_FORM:
      return FormRule::kLast;
    default:
      return FormRule::kFull;
  }
}

}  // namespace

FormRules FormRulesFromConfig(const config::Config& config) {
  FormRules rules;
  for (const auto& rule : config.character_form_rules()) {
    if (rule.group().empty()) continue;
    // The first character names the group (each string is one group, and
    // the strings are of canonical characters).
    const FormGroup group = GroupOf(Util::Utf8ToUtf32(rule.group()).front());
    if (group == FormGroup::kNone) continue;
    rules.Set(group, {RuleOf(rule.preedit_character_form()),
                      RuleOf(rule.conversion_character_form())});
  }
  return rules;
}

}  // namespace mozc::zen::form

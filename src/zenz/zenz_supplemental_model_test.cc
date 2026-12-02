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

#include "zenz/zenz_supplemental_model.h"

#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "rewriter/rewriter_interface.h"
#include "testing/gunit.h"

namespace mozc::zenz {
namespace {

ConversionRequest RequestWith(const config::Config& config,
                              const commands::Request& request) {
  return ConversionRequestBuilder()
      .SetConfig(config)
      .SetRequest(request)
      .Build();
}

// Space computed ahead follows the user's setting in the session's config
// as it is, request by request: turning it off or on needs no restart.
TEST(ZenzSupplementalModelTest, SpeculationFollowsTheConfigLive) {
  config::Config config;
  const commands::Request request;
  EXPECT_TRUE(ZenzSupplementalModel::SpeculationRequested(
      RequestWith(config, request)));  // the default
  config.mutable_zen_config()->set_npu_speculate_space(false);
  EXPECT_FALSE(ZenzSupplementalModel::SpeculationRequested(
      RequestWith(config, request)));
  config.mutable_zen_config()->set_npu_speculate_space(true);
  EXPECT_TRUE(ZenzSupplementalModel::SpeculationRequested(
      RequestWith(config, request)));
}

// A session uses zenz only with the mark ApplyZenRequest sets from the
// user's switch.
TEST(ZenzSupplementalModelTest, RequestedByTheUsersSwitch) {
  const config::Config config;
  commands::Request request;
  EXPECT_FALSE(
      ZenzSupplementalModel::Requested(RequestWith(config, request)));
  request.mutable_decoder_experiment_params()
      ->set_disable_legacy_rewriter_in_all_conversion_mode(
          RewriterInterface::kDisableCollocation);
  EXPECT_TRUE(ZenzSupplementalModel::Requested(RequestWith(config, request)));
}

}  // namespace
}  // namespace mozc::zenz

// Copyright 2010-2021, Google Inc.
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
//     * Neither the name of Google Inc. nor the names of its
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

// Evaluation driver: full Mozc converter (engine with rewriters).
// stdin:  id \t left_context \t hiragana_key
// stdout: id \t top1 \t c1|c2|...   (c1 == top1; then unique whole-key
//         realtime candidates from prediction with the actual converter)
#include <algorithm>
#include <chrono>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/log/check.h"
#include "absl/strings/str_join.h"
#include "base/file/temp_dir.h"
#include "base/init_mozc.h"
#include "base/system_util.h"
#include "composer/composer.h"
#include "composer/table.h"
#include "config/config_handler.h"
#include "converter/candidate.h"
#include "converter/converter_interface.h"
#include "converter/segments.h"
#include "engine/engine.h"
#include "data_manager/data_manager.h"
#include "engine/modules.h"
#include "rewriter/rewriter_interface.h"
#include "zenz/zenz_supplemental_model.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"

ABSL_FLAG(std::string, data_file, "", "engine data file");
ABSL_FLAG(std::string, data_type, "oss", "engine data type");
ABSL_FLAG(int, k, 10, "max candidates");
ABSL_FLAG(bool, use_context, true, "reconstruct history from left context");
ABSL_FLAG(std::string, zenz_model, "", "zenz GGUF model; empty = Mozc only");
ABSL_FLAG(int, zenz_threads, 8, "threads for zenz");
ABSL_FLAG(bool, reverse, false,
          "print the reading of the third field (reverse conversion) instead");

namespace mozc {
namespace {

int Run(int argc, char** argv) {
  InitMozc(argv[0], &argc, &argv);
  auto temp_dir = TempDirectory::Default().CreateTempDirectory();
  CHECK_OK(temp_dir);
  SystemUtil::SetUserProfileDirectory(temp_dir->path());
  auto data_manager = DataManager::CreateFromFile(
      absl::GetFlag(FLAGS_data_file),
      DataManager::GetDataSetMagicNumber(absl::GetFlag(FLAGS_data_type)));
  CHECK_OK(data_manager);
  engine::ModulesPresetBuilder builder;
  const bool use_zenz = !absl::GetFlag(FLAGS_zenz_model).empty();
  if (use_zenz) {
    zenz::ZenzModel::Options mopt;
    mopt.n_threads = absl::GetFlag(FLAGS_zenz_threads);
    auto model = zenz::ZenzSupplementalModel::CreateFromFile(
        absl::GetFlag(FLAGS_zenz_model), mopt, {});
    CHECK(model) << "cannot load zenz model";
    builder.PresetSupplementalModel(std::move(model));
  }
  auto modules = builder.Build(*std::move(data_manager));
  CHECK_OK(modules);
  auto engine = Engine::CreateEngine(*std::move(modules));
  CHECK_OK(engine);
  std::shared_ptr<const ConverterInterface> conv = (*engine)->GetConverter();
  commands::Request request;
  if (use_zenz) {
    // The converter calls SupplementalModel::PostCorrect only on this path.
    request.mutable_decoder_experiment_params()
        ->set_disable_legacy_rewriter_in_all_conversion_mode(
            RewriterInterface::kDisableCollocation);
  }
  config::Config config = config::ConfigHandler::DefaultConfig();
  auto table = std::make_shared<composer::Table>();
  const int k = absl::GetFlag(FLAGS_k);
  double total_ms = 0;
  int n = 0;

  std::string line;
  while (std::getline(std::cin, line)) {
    std::vector<std::string> f;
    size_t p = 0;
    while (true) {
      size_t q = line.find('\t', p);
      f.push_back(line.substr(p, q == std::string::npos ? q : q - p));
      if (q == std::string::npos) break;
      p = q + 1;
    }
    if (f.size() < 3) continue;
    const std::string& id = f[0];
    const std::string& ctx = f[1];
    const std::string& key = f[2];
    if (absl::GetFlag(FLAGS_reverse)) {
      Segments segs;
      std::string reading;
      if (conv->StartReverseConversion(&segs, key)) {
        for (const Segment& seg : segs.conversion_segments()) {
          reading += seg.candidates_size() ? seg.candidate(0).value : seg.key();
        }
      }
      std::cout << id << "\t" << ctx << "\t" << reading << "\n";
      continue;
    }
    auto t0 = std::chrono::steady_clock::now();
    std::vector<std::string> out;
    auto add = [&](const std::string& v) {
      if ((int)out.size() < k && std::find(out.begin(), out.end(), v) == out.end())
        out.push_back(v);
    };
    composer::Composer composer(table, request, config);
    commands::Context context;
    if (absl::GetFlag(FLAGS_use_context)) context.set_preceding_text(ctx);
    composer.SetPreeditTextForTestOnly(key);
    {
      Segments segs;
      conv->ResetConversion(&segs);
      if (absl::GetFlag(FLAGS_use_context) && !ctx.empty())
        (void)conv->ReconstructHistory(&segs, ctx);
      const ConversionRequest req = ConversionRequestBuilder()
                                        .SetComposer(composer)
                                        .SetContext(context)
                                        .SetRequestView(request)
                                        .SetConfigView(config)
                                        .Build();
      if (conv->StartConversion(req, &segs)) {
        std::string v;
        for (const Segment& s : segs.conversion_segments())
          v += s.candidates_size() ? s.candidate(0).value : s.key();
        add(v);
      }
    }
    {
      Segments segs;
      conv->ResetConversion(&segs);
      if (absl::GetFlag(FLAGS_use_context) && !ctx.empty())
        (void)conv->ReconstructHistory(&segs, ctx);
      ConversionRequest::Options options;
      options.request_type = ConversionRequest::PREDICTION;
      options.use_actual_converter_for_realtime_conversion = true;
      options.max_conversion_candidates_size = 200;
      const ConversionRequest req = ConversionRequestBuilder()
                                        .SetComposer(composer)
                                        .SetContext(context)
                                        .SetRequestView(request)
                                        .SetConfigView(config)
                                        .SetOptions(std::move(options))
                                        .Build();
      if (conv->StartPrediction(req, &segs) && segs.conversion_segments_size()) {
        const Segment& s = segs.conversion_segment(0);
        for (size_t i = 0; i < s.candidates_size(); ++i)
          if (s.candidate(i).key == key) add(s.candidate(i).value);
      }
    }
    total_ms += std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - t0).count();
    ++n;
    std::cout << id << "\t" << (out.empty() ? "" : out[0]) << "\t"
              << absl::StrJoin(out, "|") << "\n";
  }
  std::cerr << "mozc avg " << (n ? total_ms / n : 0) << "ms/item n=" << n << "\n";
  return 0;
}

}  // namespace
}  // namespace mozc

int main(int argc, char** argv) { return mozc::Run(argc, argv); }

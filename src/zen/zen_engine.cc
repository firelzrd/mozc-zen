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

#include "zen/zen_engine.h"

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/str_cat.h"
#include "base/file_util.h"
#include "base/system_util.h"
#include "data_manager/oss/oss_data_manager.h"
#include "dictionary/dictionary_interface.h"
#include "engine/engine.h"
#include "engine/modules.h"
#include "protocol/commands.pb.h"
#include "rewriter/rewriter_interface.h"
#include "session/session_handler.h"
#include "zen/zen_completions.h"
#include "zen/zen_settings.h"
#include "zenz/zenz_supplemental_model.h"

namespace mozc {
namespace zen {
namespace {

// zenz neural conversion model, first found of:
//   $MOZC_ZENZ_MODEL,
//   <user profile>/zenz.gguf (a user's own model),
//   zenz-<variant>.gguf among the Mozc Zen data (FindZenDataFile),
// where <variant> is the "zenz_model" setting (default "small"; the package
// also ships "xsmall", lighter for slow CPUs). Empty if none exists.
std::string ZenzModelPath() {
  const char* env = std::getenv("MOZC_ZENZ_MODEL");
  if (env && *env) return env;
  const std::string own = FileUtil::JoinPath(
      SystemUtil::GetUserProfileDirectory(), "zenz.gguf");
  if (FileUtil::FileExists(own).ok()) return own;
  const auto settings = ReadZenSettings();
  const auto it = settings.find("zenz_model");
  const std::string name = absl::StrCat(
      "zenz-", it == settings.end() ? "small" : it->second, ".gguf");
  return FindZenDataFile(name);
}

// zenz threads: the "zenz_threads" setting or $MOZC_ZENZ_THREADS, default
// min(4, hardware threads - 1): one is left for the keys (background decodes
// run while the cut moves).
int ZenzThreads() {
  const auto settings = ReadZenSettings();
  if (const auto it = settings.find("zenz_threads"); it != settings.end()) {
    if (const int n = std::atoi(it->second.c_str()); n > 0) return n;
  }
  if (const char* t = std::getenv("MOZC_ZENZ_THREADS"); t && std::atoi(t) > 0) {
    return std::atoi(t);
  }
  const unsigned hw = std::thread::hardware_concurrency();
  return hw == 0 ? 4 : static_cast<int>(std::max(1u, std::min(4u, hw - 1)));
}

// The zenz model and the user dictionary of the engine, owned by its
// modules (the session handler is a process-wide singleton).
zenz::ZenzSupplementalModel* g_zenz = nullptr;
dictionary::UserDictionaryInterface* g_user_dictionary = nullptr;

}  // namespace

// Request flags for experimenting with the smartphone behaviour on the
// desktop, also from request_flags. Defaults: the smartphone behaviour except
// auto_partial_suggestion, which stays off unless enabled.
void ApplyZenRequest(commands::Request& request) {
  const auto settings = ReadZenSettings();
  const bool mixed_conversion =
      ZenSettingIsOn(settings, "mixed_conversion", true);
  const bool auto_partial_suggestion =
      ZenSettingIsOn(settings, "auto_partial_suggestion", false);
  const bool zero_query_suggestion =
      ZenSettingIsOn(settings, "zero_query_suggestion", true);
  const bool zenz = ZenSettingIsOn(settings, "zenz", true);
  const bool live_conversion =
      ZenSettingIsOn(settings, "live_conversion", true);
  int candidate_page_size = 9;
  if (const auto it = settings.find("candidate_page_size");
      it != settings.end()) {
    candidate_page_size = std::atoi(it->second.c_str());
  }
  const std::string path = FileUtil::JoinPath(
      SystemUtil::GetUserProfileDirectory(), "request_flags");
  request.set_mixed_conversion(mixed_conversion);
  request.set_auto_partial_suggestion(auto_partial_suggestion);
  request.set_zero_query_suggestion(zero_query_suggestion);
  request.set_enable_live_conversion(live_conversion);
  if (candidate_page_size > 0) {
    request.set_candidate_page_size(candidate_page_size);
  }
  // The converter consults the supplemental model (zenz) only on this path.
  if (zenz && !ZenzModelPath().empty()) {
    request.mutable_decoder_experiment_params()
        ->set_disable_legacy_rewriter_in_all_conversion_mode(
            RewriterInterface::kDisableCollocation);
  }
  LOG(INFO) << "request flags (" << path << "): mixed_conversion="
            << mixed_conversion
            << " auto_partial_suggestion=" << auto_partial_suggestion
            << " zero_query_suggestion=" << zero_query_suggestion
            << " candidate_page_size=" << candidate_page_size
            << " zenz=" << zenz << " live_conversion=" << live_conversion;
}

std::unique_ptr<SessionHandler> CreateZenSessionHandler(
    bool serve_completions) {
  engine::ModulesPresetBuilder builder;
  const std::string zenz_path = ZenzModelPath();
  if (!zenz_path.empty() &&
      ZenSettingIsOn(ReadZenSettings(), "zenz", /*default_value=*/true)) {
    zenz::ZenzModel::Options model_options;
    model_options.n_threads = ZenzThreads();
    // completion_threshold: probability from which a next-phrase completion
    // is offered (default 0.05).
    zenz::ZenzSupplementalModel::Options options;
    options.completion_threshold = ZenSettingNumber(
        ReadZenSettings(), "completion_threshold",
        options.completion_threshold);
    if (auto zenz = zenz::ZenzSupplementalModel::CreateFromFile(
            zenz_path, model_options, options)) {
      g_zenz = zenz.get();
      builder.PresetSupplementalModel(std::move(zenz));
    }
  }
  auto modules =
      builder.Build(std::make_unique<oss::OssDataManager>());
  DCHECK_OK(modules);
  if (modules.ok()) {
    g_user_dictionary = &(*modules)->GetUserDictionary();
    // Mozc Zen's words (newer words, misreadings) and the user's own list,
    // loaded with the user dictionary.
    std::vector<std::string> words;
    if (std::string packaged = FindZenDataFile("words.tsv");
        !packaged.empty()) {
      words.push_back(std::move(packaged));
    }
    words.push_back(FileUtil::JoinPath(
        SystemUtil::GetUserProfileDirectory(), "words.tsv"));
    g_user_dictionary->SetExtraWordFiles(std::move(words));
    g_user_dictionary->Reload();
    // zenz keeps the user's words (both belong to the modules).
    if (g_zenz) g_zenz->SetUserDictionary(g_user_dictionary);
    // Background decodes need the worker, which starts with a callback: a
    // frontend that is called back sets its own; clients of the server ask
    // again instead (Output.refresh_after_ms).
    if (g_zenz) g_zenz->SetUpdateCallback([] {});
  }
  auto engine = Engine::CreateEngine(std::move(modules.value()));
  DCHECK_OK(engine);
  auto handler = std::make_unique<SessionHandler>(std::move(engine.value()));
  // Mozc Zen's settings over every request a client sets, and the request
  // sessions start with.
  handler->SetRequestFilter(ApplyZenRequest);
  if (serve_completions && g_zenz != nullptr) {
    handler->SetOutputFilter(
        [completions = std::make_shared<ZenCompletions>(g_zenz)](
            commands::Command* command, bool overlay) {
          completions->OnOutput(command, overlay);
        });
  }
  commands::Command command;
  command.mutable_input()->set_type(commands::Input::SET_REQUEST);
  ApplyZenRequest(*command.mutable_input()->mutable_request());
  handler->EvalCommand(&command);
  return handler;
}

zenz::ZenzSupplementalModel* Zenz() { return g_zenz; }

dictionary::UserDictionaryInterface* UserDictionary() {
  return g_user_dictionary;
}

}  // namespace zen
}  // namespace mozc

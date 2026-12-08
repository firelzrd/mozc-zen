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
#include <fstream>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else  // _WIN32
#include <dirent.h>
#endif  // _WIN32

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "base/file_util.h"
#include "base/system_util.h"
#include "data_manager/oss/oss_data_manager.h"
#include "dictionary/dictionary_interface.h"
#include "engine/engine.h"
#include "engine/modules.h"
#include "protocol/commands.pb.h"
#include "rewriter/rewriter_interface.h"
#include "session/session_handler.h"
#include "zen/engine_settings.h"
#include "zen/learning/classifier.h"
#include "zen/learning/zen_learning.h"
#include "zen/zen_completions.h"
#include "zen/zen_history.h"
#include "zen/zen_settings.h"
#include "zen/zenz_switcher.h"
#include "zenz/learned_bias.h"
#include "zenz/zenz_supplemental_model.h"

namespace mozc {
namespace zen {
namespace {

// The number of physical CPU cores (hardware threads sharing a core count
// once); 0 if unknown.
int PhysicalCores() {
#ifdef _WIN32
  DWORD size = 0;
  GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &size);
  if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0) return 0;
  std::vector<char> buffer(size);
  auto* info =
      reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data());
  if (!GetLogicalProcessorInformationEx(RelationProcessorCore, info, &size)) {
    return 0;
  }
  // One record per physical core.
  int cores = 0;
  for (DWORD offset = 0; offset < size;) {
    const auto* record =
        reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(
            buffer.data() + offset);
    if (record->Size == 0) break;
    if (record->Relationship == RelationProcessorCore) ++cores;
    offset += record->Size;
  }
  return cores;
#else   // _WIN32
  // The online CPUs' (package, core) ids in sysfs.
  std::set<std::pair<int, int>> cores;
  DIR* sys = opendir("/sys/devices/system/cpu");
  if (sys == nullptr) return 0;
  while (const dirent* entry = readdir(sys)) {
    const absl::string_view name = entry->d_name;
    if (!absl::StartsWith(name, "cpu") || name.size() == 3 ||
        !std::all_of(name.begin() + 3, name.end(), absl::ascii_isdigit)) {
      continue;
    }
    const std::string dir =
        absl::StrCat("/sys/devices/system/cpu/", name, "/topology/");
    std::ifstream core(dir + "core_id");
    std::ifstream package(dir + "physical_package_id");
    int core_id = -1, package_id = -1;
    if (!(core >> core_id) || core_id < 0) continue;  // offline
    if (!(package >> package_id)) package_id = 0;
    cores.emplace(package_id, core_id);
  }
  closedir(sys);
  return static_cast<int>(cores.size());
#endif  // _WIN32
}

// The engine's zenz model (owned by its modules: the session handler is a
// process-wide singleton) and its user dictionary.
ZenzSwitcher* g_zenz = nullptr;
dictionary::UserDictionaryInterface* g_user_dictionary = nullptr;

// The default number of zenz threads (CPU inference): one per physical
// core (more threads than cores share their arithmetic units and make
// decoding slower and erratic).
int DefaultZenzThreads() {
  if (const int cores = PhysicalCores(); cores > 0) return cores;
  const unsigned hw = std::thread::hardware_concurrency();
  return hw == 0 ? 4 : static_cast<int>(hw);
}

// Builds the zenz model for its settings (on the reloader's thread: the
// input method goes on meanwhile with the model it has, or Mozc's results).
std::unique_ptr<zenz::ZenzSupplementalModel> BuildZenz(
    const ZenzEngineSettings& settings) {
  zenz::ZenzModel::Options model_options;
  model_options.n_threads =
      settings.threads > 0 ? settings.threads : DefaultZenzThreads();
  model_options.gpu = settings.gpu;
  model_options.gpu_device = settings.gpu_device;
  model_options.gpu_device_pci = settings.gpu_device_pci;
  model_options.npu = settings.npu;
  model_options.npu_root = settings.npu_root;
  LOG(INFO) << "zenz " << settings.model_path
            << ": CPU threads: " << model_options.n_threads
            << " (physical cores: " << PhysicalCores()
            << "), GPU acceleration: " << (model_options.gpu ? "on" : "off")
            << ", NPU acceleration: " << (model_options.npu ? "on" : "off");
  // completion_threshold: probability from which a next-phrase completion
  // is offered when the caller gives none (default 0.05; the frontends
  // give the user's).
  zenz::ZenzSupplementalModel::Options options;
  options.completion_threshold = ZenSettingNumber(
      ReadZenSettings(), "completion_threshold", options.completion_threshold);
  // Space's conversion can be computed ahead (on the NPU only); whether
  // it is, is each session's (its user's setting, read as it is now:
  // ZenzSupplementalModel::SpeculationRequested).
  options.speculate_space = model_options.npu;
  options.speculate_delay_ms = settings.speculate_delay_ms;
  const absl::Time start = absl::Now();
  auto zenz = zenz::ZenzSupplementalModel::CreateFromFile(
      settings.model_path, model_options, options);
  if (zenz != nullptr) {
    LOG(INFO) << "zenz: model loaded in the background in "
              << absl::ToInt64Milliseconds(absl::Now() - start) << " ms";
#ifdef __linux__
    // Never on the CPU without a word when the NPU was asked for (its
    // reason is logged above, by ZenzModel).
    if (model_options.npu && !model_options.gpu && !zenz->UsesNpu()) {
      LOG(WARNING) << "zenz: NPU acceleration is on but the NPU could not "
                      "be used: conversion runs on the CPU";
    }
#endif  // __linux__
  }
  return zenz;
}

// The engines follow the settings: called with them whenever the requests
// are filtered (a new config, a client's request), on the session
// handler's thread.
void UpdateEngines(const ZenSettings& settings) {
  // Loaded in the background while wanted (engine_use.h), closed when no
  // more; rebuilt only when what it is built with changed.
  if (g_zenz != nullptr) g_zenz->Want(ZenzEngineSettingsOf(settings));
  // (Speech recognition: in fcitx5 the addon's, on Windows the voice
  // process follows the settings itself and the TIP starts it; the server,
  // in its sandbox, starts no process.)
}

}  // namespace

// Request flags for experimenting with the smartphone behaviour on the
// desktop, also from request_flags. Defaults: the smartphone behaviour except
// auto_partial_suggestion, which stays off unless enabled.
void ApplyZenRequest(commands::Request& request) {
  ApplyZenRequest(ReadZenSettings(), request);
}

void ApplyZenRequest(const ZenSettings& settings, commands::Request& request) {
  const bool mixed_conversion =
      ZenSettingIsOn(settings, "mixed_conversion", true);
  const bool auto_partial_suggestion =
      ZenSettingIsOn(settings, "auto_partial_suggestion", false);
  const bool zero_query_suggestion =
      ZenSettingIsOn(settings, "zero_query_suggestion", true);
  // This user's switch: whether the sessions send requests to zenz (and
  // whether the engine is loaded at all: UpdateEngines).
  const bool zenz = ZenzUsed(settings);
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
  // Also the mark of a session using zenz (ZenzSupplementalModel::
  // Requested): cleared when the user's switch is off, as this filter is
  // applied again when the config changes.
  commands::DecoderExperimentParams& params =
      *request.mutable_decoder_experiment_params();
  if (zenz && !ZenzModelPath(settings).empty()) {
    params.set_disable_legacy_rewriter_in_all_conversion_mode(
        RewriterInterface::kDisableCollocation);
  } else {
    params.set_disable_legacy_rewriter_in_all_conversion_mode(
        params.disable_legacy_rewriter_in_all_conversion_mode() &
        ~RewriterInterface::kDisableCollocation);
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
  // zenz, switched to a new model when the settings it is built with change
  // (UpdateEngines); none until the first request below sets them.
  auto zenz = std::make_unique<ZenzSwitcher>(BuildZenz);
  g_zenz = zenz.get();
  builder.PresetSupplementalModel(std::move(zenz));
  auto modules =
      builder.Build(std::make_unique<oss::OssDataManager>());
  DCHECK_OK(modules);
  if (modules.ok()) {
    g_user_dictionary = &(*modules)->GetUserDictionary();
    // zenz keeps the user's words (all belong to the modules).
    g_zenz->SetDictionaries(g_user_dictionary, &(*modules)->GetDictionary());
    // What zenz learns from the user (zenz_learning.md): its file in the
    // profile; its tables go to the model in use and the ones to come.
    // What zenz wrote and the user corrected is forgotten from the
    // prediction-only part of Mozc's history (prediction_history.md §2.4).
    ZenLearning::Options learning_options = ZenLearning::DefaultOptions();
    learning_options.on_correction =
        [history = &(*modules)->GetUserHistoryStorage()](
            absl::string_view reading, absl::string_view original) {
          history->PurgePredictionOnly(reading, original);
        };
    // How much more probable zenz found its own output than a correction,
    // with the model in use, for how strongly the correction is pushed
    // (zenz_learning.md §5).
    learning_options.measure_gap =
        [switcher = g_zenz](const ZenLearning::GapQuery& query) {
          return switcher->MeasureGap(query);
        };
    learning_options.baseline =
        [switcher = g_zenz](const ConversionRequest& request,
                            absl::string_view left, absl::string_view reading) {
          return switcher->Baseline(request, left, reading);
        };
    g_zenz->SetLearning(std::make_unique<ZenLearning>(
        (*modules)->GetDictionary(), *g_user_dictionary,
        (*modules)->GetPosMatcher(),
        KanjiVariants((*modules)->GetSingleKanjiDictionary()),
        std::move(learning_options),
        [switcher = g_zenz](std::shared_ptr<const zenz::LearnedBias> bias) {
          switcher->SetLearnedBias(std::move(bias));
        }));
    // Background decodes need the worker, which starts with a callback: a
    // frontend that is called back sets its own; clients of the server ask
    // again instead (Output.refresh_after_ms).
    g_zenz->SetUpdateCallback([] {});
  }
  auto engine = Engine::CreateEngine(std::move(modules.value()));
  DCHECK_OK(engine);
  auto handler = std::make_unique<SessionHandler>(std::move(engine.value()));
  // Mozc Zen's settings over every request a client sets, and the request
  // sessions start with; the filter runs again whenever the config changes
  // (SessionHandler::UpdateSessions: the settings dialog's OK or Apply), so
  // the engines follow the settings from there.
  handler->SetRequestFilter([](commands::Request& request) {
    const ZenSettings settings = ReadZenSettings();
    ApplyZenRequest(settings, request);
    UpdateEngines(settings);
  });
  if (serve_completions) {
    handler->SetOutputFilter(
        [completions = std::make_shared<ZenCompletions>(g_zenz)](
            commands::Command* command, bool overlay) {
          completions->OnOutput(command, overlay);
        });
  }
  // (filtered: zenz starts loading in the background)
  commands::Command command;
  command.mutable_input()->set_type(commands::Input::SET_REQUEST);
  command.mutable_input()->mutable_request();
  handler->EvalCommand(&command);
  return handler;
}

namespace {
bool ClearMozcAndZenz(SessionHandler& handler) {
  bool ok = true;
  for (const commands::Input::CommandType type :
       {commands::Input::CLEAR_USER_HISTORY,
        commands::Input::CLEAR_USER_PREDICTION}) {
    commands::Command command;
    command.mutable_input()->set_type(type);
    ok &= handler.EvalCommand(&command);
  }
  return ok;
}
}  // namespace

bool ClearHistoryIfRequested(SessionHandler& handler) {
  const std::string profile = SystemUtil::GetUserProfileDirectory();
  const bool all = ApplyClearHistoryRequest(
      profile, [&handler] { return ClearMozcAndZenz(handler); });
  // Mozc's history only: zenz's learning is kept.
  const bool mozc = ApplyClearMozcHistoryRequest(profile, [&handler] {
    if (g_zenz != nullptr) g_zenz->SetKeepLearningOnClear(true);
    const bool ok = ClearMozcAndZenz(handler);
    if (g_zenz != nullptr) g_zenz->SetKeepLearningOnClear(false);
    return ok;
  });
  return all || mozc;
}

ZenzSwitcher* Zenz() { return g_zenz; }

dictionary::UserDictionaryInterface* UserDictionary() {
  return g_user_dictionary;
}

}  // namespace zen
}  // namespace mozc

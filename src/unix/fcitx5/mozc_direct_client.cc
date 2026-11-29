#include "unix/fcitx5/mozc_direct_client.h"

#include <Fcitx5/Utils/fcitx-utils/macros.h>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "base/file_util.h"
#include "base/system_util.h"
#include "config/config_handler.h"
#include "data_manager/oss/oss_data_manager.h"
#include "dictionary/dictionary_interface.h"
#include "engine/engine.h"
#include "engine/modules.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "rewriter/rewriter_interface.h"
#include "session/key_info_util.h"
#include "session/session_handler.h"
#include "unix/fcitx5/zen_settings.h"
#include "unix/fcitx5/mozc_client_interface.h"
#include "zenz/zenz_supplemental_model.h"

namespace fcitx {

namespace {

// zenz neural conversion model, first found of:
//   $MOZC_ZENZ_MODEL,
//   <user profile>/zenz.gguf (a user's own model),
//   <data dir>/mozc-zen/zenz-<variant>.gguf for $XDG_DATA_HOME (default
//   ~/.local/share), /usr/local/share and /usr/share,
// where <variant> is the "zenz_model" setting (default "small"; the package
// also ships "xsmall", lighter for slow CPUs). Empty if none exists.
std::string ZenzModelPath() {
  const char* env = std::getenv("MOZC_ZENZ_MODEL");
  if (env && *env) return env;
  const std::string own = mozc::FileUtil::JoinPath(
      mozc::SystemUtil::GetUserProfileDirectory(), "zenz.gguf");
  if (mozc::FileUtil::FileExists(own).ok()) return own;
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

// Request flags for experimenting with the smartphone behaviour on the
// desktop, also from request_flags. Defaults: the smartphone behaviour except
// auto_partial_suggestion, which stays off unless enabled.
void ApplyRequestFlags(mozc::commands::Request& request) {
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
  const std::string path = mozc::FileUtil::JoinPath(
      mozc::SystemUtil::GetUserProfileDirectory(), "request_flags");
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
            mozc::RewriterInterface::kDisableCollocation);
  }
  LOG(INFO) << "request flags (" << path << "): mixed_conversion="
            << mixed_conversion
            << " auto_partial_suggestion=" << auto_partial_suggestion
            << " zero_query_suggestion=" << zero_query_suggestion
            << " candidate_page_size=" << candidate_page_size
            << " zenz=" << zenz << " live_conversion=" << live_conversion;
}

// The zenz model of the session handler, owned by its modules (never freed:
// the session handler is a process-wide singleton).
mozc::zenz::ZenzSupplementalModel* g_zenz = nullptr;
// Its user dictionary, owned by the modules as well.
mozc::dictionary::UserDictionaryInterface* g_user_dictionary = nullptr;

std::unique_ptr<mozc::SessionHandler> CreateSessionHandler() {
  mozc::engine::ModulesPresetBuilder builder;
  const std::string zenz_path = ZenzModelPath();
  if (!zenz_path.empty() &&
      ZenSettingIsOn(ReadZenSettings(), "zenz", /*default_value=*/true)) {
    mozc::zenz::ZenzModel::Options model_options;
    model_options.n_threads = ZenzThreads();
    // completion_threshold: probability from which a next-phrase completion
    // is offered (default 0.05).
    mozc::zenz::ZenzSupplementalModel::Options options;
    options.completion_threshold = ZenSettingNumber(
        ReadZenSettings(), "completion_threshold",
        options.completion_threshold);
    if (auto zenz = mozc::zenz::ZenzSupplementalModel::CreateFromFile(
            zenz_path, model_options, options)) {
      g_zenz = zenz.get();
      builder.PresetSupplementalModel(std::move(zenz));
    }
  }
  auto modules =
      builder.Build(std::make_unique<mozc::oss::OssDataManager>());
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
    words.push_back(mozc::FileUtil::JoinPath(
        mozc::SystemUtil::GetUserProfileDirectory(), "words.tsv"));
    g_user_dictionary->SetExtraWordFiles(std::move(words));
    g_user_dictionary->Reload();
    // zenz keeps the user's words (both belong to the modules).
    if (g_zenz) g_zenz->SetUserDictionary(g_user_dictionary);
  }
  auto engine = mozc::Engine::CreateEngine(std::move(modules.value()));
  DCHECK_OK(engine);
  auto result =
      std::make_unique<mozc::SessionHandler>(std::move(engine.value()));
  return result;
}

mozc::SessionHandler* GetSessionHandler() {
  static std::unique_ptr<mozc::SessionHandler> g_session_handler =
      CreateSessionHandler();
  return g_session_handler.get();
}

}  // namespace

MozcDirectClient::MozcDirectClient() : id_(0) {
  // Initialize direct_mode_keys_
  direct_mode_keys_ = mozc::KeyInfoUtil::ExtractSortedDirectModeKeys(
      *mozc::config::ConfigHandler::GetSharedConfig());
  InitRequestForSvsJapanese(true);
}

MozcDirectClient::~MozcDirectClient() { DeleteSession(); }

void MozcDirectClient::InitRequestForSvsJapanese(bool use_svs) {
  request_ = std::make_unique<mozc::commands::Request>();

  mozc::commands::DecoderExperimentParams params;
  uint32_t variation_types = params.variation_character_types();
  if (use_svs) {
    variation_types |= mozc::commands::DecoderExperimentParams::SVS_JAPANESE;
  } else {
    variation_types &= ~mozc::commands::DecoderExperimentParams::SVS_JAPANESE;
  }
  request_->mutable_decoder_experiment_params()->set_variation_character_types(
      variation_types);
  ApplyRequestFlags(*request_);
}

bool MozcDirectClient::EnsureSession() {
  if (server_status_ == SERVER_OK) {
    return true;
  }
  if (!CreateSession()) {
    LOG(ERROR) << "CreateSession failed";
    return false;
  }

  // Call SET_REQUEST if request_ is not nullptr.
  if (request_) {
    mozc::commands::Input input;
    input.set_id(id_);
    input.set_type(mozc::commands::Input::SET_REQUEST);
    *input.mutable_request() = *request_;
    mozc::commands::Output output;
    Call(input, &output);
  }

  server_status_ = SERVER_OK;
  return true;
}

bool MozcDirectClient::SendKeyWithContext(
    const mozc::commands::KeyEvent& key, const mozc::commands::Context& context,
    mozc::commands::Output* output) {
  mozc::commands::Input input;
  input.set_type(mozc::commands::Input::SEND_KEY);
  *input.mutable_key() = key;
  // If the pointer of |context| is not the default_instance, update the data.
  if (&context != &mozc::commands::Context::default_instance()) {
    *input.mutable_context() = context;
  }
  return EnsureCallCommand(&input, output);
}

bool MozcDirectClient::SendCommandWithContext(
    const mozc::commands::SessionCommand& command,
    const mozc::commands::Context& context, mozc::commands::Output* output) {
  mozc::commands::Input input;
  input.set_type(mozc::commands::Input::SEND_COMMAND);
  *input.mutable_command() = command;
  // If the pointer of |context| is not the default_instance, update the data.
  if (&context != &mozc::commands::Context::default_instance()) {
    *input.mutable_context() = context;
  }
  return EnsureCallCommand(&input, output);
}

bool MozcDirectClient::EnsureCallCommand(mozc::commands::Input* input,
                                         mozc::commands::Output* output) {
  if (!EnsureSession()) {
    LOG(ERROR) << "EnsureSession failed";
    return false;
  }
  InitInput(input);
  output->set_id(0);

  if (!Call(*input, output)) {
    LOG(ERROR) << "Call command failed";
    return false;
  }
  return true;
}

void MozcDirectClient::set_client_capability(
    const mozc::commands::Capability& capability) {
  client_capability_ = capability;
}

bool MozcDirectClient::CreateSession() {
  id_ = 0;
  mozc::commands::Input input;
  input.set_type(mozc::commands::Input::CREATE_SESSION);

  *input.mutable_capability() = client_capability_;

  mozc::commands::Output output;
  if (!Call(input, &output)) {
    return false;
  }

  if (output.error_code() != mozc::commands::Output::SESSION_SUCCESS) {
    LOG(ERROR) << "Server returns an error";
    server_status_ = SERVER_INVALID_SESSION;
    return false;
  }

  id_ = output.id();
  return true;
}

bool MozcDirectClient::DeleteSession() {
  // No need to delete session
  if (id_ == 0) {
    return true;
  }

  mozc::commands::Input input;
  InitInput(&input);
  input.set_type(mozc::commands::Input::DELETE_SESSION);

  mozc::commands::Output output;
  if (!Call(input, &output)) {
    LOG(ERROR) << "DeleteSession failed";
    return false;
  }
  id_ = 0;
  return true;
}

bool MozcDirectClient::IsDirectModeCommand(
    const mozc::commands::KeyEvent& key) const {
  return mozc::KeyInfoUtil::ContainsKey(direct_mode_keys_, key);
}

bool MozcDirectClient::GetConfig(mozc::config::Config* config) {
  mozc::commands::Input input;
  InitInput(&input);
  input.set_type(mozc::commands::Input::GET_CONFIG);

  mozc::commands::Output output;
  if (!Call(input, &output)) {
    return false;
  }

  if (!output.has_config()) {
    return false;
  }

  config->Clear();
  *config = output.config();
  return true;
}

bool MozcDirectClient::SyncData() {
  return CallCommand(mozc::commands::Input::SYNC_DATA);
}

bool MozcDirectClient::CallCommand(mozc::commands::Input::CommandType type) {
  mozc::commands::Input input;
  InitInput(&input);
  input.set_type(type);
  mozc::commands::Output output;
  return Call(input, &output);
}

bool MozcDirectClient::Call(const mozc::commands::Input& input,
                            mozc::commands::Output* output) {
  mozc::commands::Command command;
  *command.mutable_input() = input;
  if (!GetSessionHandler()->EvalCommand(&command)) {
    return false;
  }
  *output = command.output();
  return true;
}

void MozcDirectClient::InitInput(mozc::commands::Input* input) const {
  input->set_id(id_);
  input->mutable_config()->set_use_cascading_window(false);
}

bool MozcDirectClient::TranslateProtoBufToMozcToolArg(
    const mozc::commands::Output& output, std::string* mode) {
  if (!output.has_launch_tool_mode() || mode == nullptr) {
    return false;
  }

  switch (output.launch_tool_mode()) {
    case mozc::commands::Output::CONFIG_DIALOG:
      mode->assign("config_dialog");
      break;
    case mozc::commands::Output::DICTIONARY_TOOL:
      mode->assign("dictionary_tool");
      break;
    case mozc::commands::Output::WORD_REGISTER_DIALOG:
      mode->assign("word_register_dialog");
      break;
    case mozc::commands::Output::NO_TOOL:
    default:
      // do nothing
      return false;
      break;
  }

  return true;
}

bool MozcDirectClient::LaunchToolWithProtoBuf(
    const mozc::commands::Output& output) {
  std::string mode;
  if (!TranslateProtoBufToMozcToolArg(output, &mode)) {
    return false;
  }

  // TODO(nona): extends output message to support extra argument.
  return LaunchTool(mode, "");
}

bool MozcDirectClient::LaunchTool(const std::string& mode,
                                  const std::string_view extra_arg) {
  FCITX_UNUSED(mode);
  FCITX_UNUSED(extra_arg);
  // We don't spawn a server thread as for now, so the tool is not helpful
  // anyway.
  return false;
}

void SetBackgroundUpdateCallback(std::function<void()> callback) {
  GetSessionHandler();  // creates the model
  if (g_zenz) g_zenz->SetUpdateCallback(std::move(callback));
}

void ReloadUserDictionary() {
  mozc::SessionHandler* handler = GetSessionHandler();
  if (g_user_dictionary) g_user_dictionary->Reload();
  // The config, when the settings dialog saved it.
  static std::optional<mozc::FileTimeStamp> config_time;
  const absl::StatusOr<mozc::FileTimeStamp> time =
      mozc::FileUtil::GetModificationTime(mozc::FileUtil::JoinPath(
          mozc::SystemUtil::GetUserProfileDirectory(), "config1.db"));
  if (!time.ok()) return;
  if (!config_time.has_value()) {  // as loaded at the start
    config_time = *time;
    return;
  }
  if (*config_time == *time) return;
  config_time = *time;
  mozc::config::ConfigHandler::Reload();
  mozc::commands::Command command;
  command.mutable_input()->set_type(mozc::commands::Input::SET_CONFIG);
  *command.mutable_input()->mutable_config() =
      mozc::config::ConfigHandler::GetCopiedConfig();
  handler->EvalCommand(&command);
  LOG(INFO) << "config reloaded";
}

void RequestCompletion(
    std::string left_context, std::string reading, std::string display,
    std::function<void(std::string reading, std::string value)> done) {
  if (!g_zenz) return;
  g_zenz->RequestCompletion(
      std::move(left_context), std::move(reading), std::move(display),
      [done = std::move(done)](
          mozc::zenz::ZenzSupplementalModel::Completion completion) {
        done(std::move(completion.reading), std::move(completion.value));
      });
}

std::unique_ptr<MozcClientInterface> createClient() {
  return std::make_unique<MozcDirectClient>();
}

}  // namespace fcitx

/*
 * Copyright (C) 2017~2017 by CSSlayer
 * wengxt@gmail.com
 *
 * This library is free software; you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; see the file COPYING. If not,
 * see <http://www.gnu.org/licenses/>.
 */

#include "unix/fcitx5/mozc_engine.h"

#include <fcitx-config/iniparser.h>
#include <fcitx-config/rawconfig.h>
#include <fcitx-utils/log.h>
#include <fcitx-utils/macros.h>
#include <fcitx-utils/stringutils.h>
#include <fcitx/action.h>
#include <fcitx/addoninstance.h>
#include <fcitx/event.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/inputmethodmanager.h>
#include <fcitx/instance.h>
#include <fcitx/statusarea.h>
#include <fcitx/userinterface.h>
#include <fcitx/userinterfacemanager.h>

#include <sys/inotify.h>
#include <time.h>
#include <unistd.h>

#include <cstddef>
#include <cstdlib>
#include <vector>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "base/init_mozc.h"
#include "base/process.h"
#include "config/config_handler.h"
#include "protocol/commands.pb.h"
#include "unix/fcitx5/addon_identity.h"
#include "zen/engine_reloader.h"
#include "zen/engine_settings.h"
#include "zen/zen_settings.h"
#include "unix/fcitx5/i18nwrapper.h"
#include "unix/fcitx5/mozc_client_interface.h"
#include "unix/fcitx5/mozc_client_pool.h"
#include "unix/fcitx5/mozc_response_parser.h"
#include "unix/fcitx5/mozc_state.h"

namespace fcitx {

namespace {

// EventType::GlobalConfigReloaded exists since fcitx5 5.1. With older fcitx5
// nothing is watched.
template <typename E>
std::unique_ptr<HandlerTableEntry<EventHandler>> WatchGlobalConfigReloaded(
    Instance* instance, std::function<void()> callback) {
  if constexpr (requires { E::GlobalConfigReloaded; }) {
    return instance->watchEvent(E::GlobalConfigReloaded,
                                EventWatcherPhase::Default,
                                [callback](Event&) { callback(); });
  } else {
    return nullptr;
  }
}

}  // namespace

// The icons are installed by packaging/stage.sh under names of their own
// (fcitx-mozc-zen-*), apart from those of the distribution's fcitx5-mozc.
const struct CompositionModeInfo {
  const char* name;
  const char* icon;
  const char* label;
  const char* description;
  mozc::commands::CompositionMode mode;
} kPropCompositionModes[] = {
    {
        MOZC_FCITX5_NAME "-mode-direct",
        "fcitx-mozc-zen-direct",
        "A",
        N_("Direct"),
        mozc::commands::DIRECT,
    },
    {
        MOZC_FCITX5_NAME "-mode-hiragana",
        "fcitx-mozc-zen-hiragana",
        "\xe3\x81\x82",  // Hiragana letter A in UTF-8.
        N_("Hiragana"),
        mozc::commands::HIRAGANA,
    },
    {
        MOZC_FCITX5_NAME "-mode-katakana_full",
        "fcitx-mozc-zen-katakana-full",
        "\xe3\x82\xa2",  // Katakana letter A.
        N_("Full Katakana"),
        mozc::commands::FULL_KATAKANA,
    },
    {

        MOZC_FCITX5_NAME "-mode-alpha_half",
        "fcitx-mozc-zen-alpha-half",
        "A",
        N_("Half ASCII"),
        mozc::commands::HALF_ASCII,
    },
    {

        MOZC_FCITX5_NAME "-mode-alpha_full",
        "fcitx-mozc-zen-alpha-full",
        "\xef\xbc\xa1",  // Full width ASCII letter A.
        N_("Full ASCII"),
        mozc::commands::FULL_ASCII,
    },
    {
        MOZC_FCITX5_NAME "-mode-katakana_half",
        "fcitx-mozc-zen-katakana-half",
        "\xef\xbd\xb1",  // Half width Katakana letter A.
        N_("Half Katakana"),
        mozc::commands::HALF_KATAKANA,
    },
};
const size_t kNumCompositionModes = FCITX_ARRAY_SIZE(kPropCompositionModes);

std::string MozcModeAction::shortText(InputContext* /*ic*/) const {
  return _("Composition Mode");
}

std::string MozcModeAction::longText(InputContext* ic) const {
  auto* mozc_state = engine_->mozcState(ic);
  return _(kPropCompositionModes[mozc_state->GetCompositionMode()].description);
}

std::string MozcModeAction::icon(InputContext* ic) const {
  auto* mozc_state = engine_->mozcState(ic);
  return kPropCompositionModes[mozc_state->GetCompositionMode()].icon;
}

MozcModeSubAction::MozcModeSubAction(MozcEngine* engine,
                                     mozc::commands::CompositionMode mode)
    : engine_(engine), mode_(mode) {
  setShortText(_(kPropCompositionModes[mode].description));
  setLongText(_(kPropCompositionModes[mode].description));
  setIcon(kPropCompositionModes[mode].icon);
  setCheckable(true);
}

bool MozcModeSubAction::isChecked(InputContext* ic) const {
  auto* mozc_state = engine_->mozcState(ic);
  return mozc_state->GetCompositionMode() == mode_;
}

void MozcModeSubAction::activate(InputContext* ic) {
  auto* mozc_state = engine_->mozcState(ic);
  mozc_state->SendCompositionMode(mode_);
}

// This array must correspond with the CompositionMode enum in the
// mozc/session/command.proto file.
static_assert(mozc::commands::NUM_OF_COMPOSITIONS == kNumCompositionModes,
              "number of modes must match");

Instance* Init(Instance* instance) {
  int argc = 1;
  char argv0[] = "fcitx_mozc";
  char* _argv[] = {argv0};
  char** argv = _argv;
  mozc::InitMozc(argv[0], &argc, &argv);
  return instance;
}

namespace {

// Speech recognition built for its settings, the model loaded (on the
// reloader's thread). Silero VAD: the recording is cut in pauses (see
// voice_input.cc); voice_min_level: the loudest 20 ms RMS below which a
// recording is silence (the user's, set again at each start).
std::unique_ptr<mozc::voice::VoiceInput> BuildVoice(
    const mozc::zen::VoiceEngineSettings& settings) {
  mozc::voice::VoiceInput::Options options;
  options.model_dir = settings.model_dir;
  options.vad_model = settings.vad_model;
  options.num_threads = settings.threads;
  options.min_peak_rms = static_cast<float>(mozc::zen::ZenSettingNumber(
      mozc::zen::ReadZenSettings(), "voice_min_level", options.min_peak_rms));
  std::unique_ptr<mozc::voice::VoiceInput> voice =
      mozc::voice::VoiceInput::Create(options);
  if (voice != nullptr) voice->WaitUntilLoaded();
  return voice;
}

}  // namespace

MozcEngine::MozcEngine(Instance* instance)
    : instance_(Init(instance)),
      parser_(std::make_unique<MozcResponseParser>(this)),
      client_(createClient()),
      factory_([this](InputContext& ic) { return new MozcState(&ic, this); }),
      modeAction_(this) {
  pool_ = std::make_unique<MozcClientPool>(GetSharedStatePolicy());
  for (auto command :
       {mozc::commands::DIRECT, mozc::commands::HIRAGANA,
        mozc::commands::FULL_KATAKANA, mozc::commands::FULL_ASCII,
        mozc::commands::HALF_ASCII, mozc::commands::HALF_KATAKANA}) {
    modeActions_.push_back(std::make_unique<MozcModeSubAction>(this, command));
  }

  instance_->inputContextManager().registerProperty(MOZC_FCITX5_NAME "State",
                                                    &factory_);
  // Two menus in the status area, as in fcitx5-mozc 2.26: the composition
  // modes (its icon is the current mode's) and the tools.
  instance_->userInterfaceManager().registerAction(
      MOZC_FCITX5_NAME "-mode", &modeAction_);
  for (auto& modeAction : modeActions_) {
    instance_->userInterfaceManager().registerAction(
        kPropCompositionModes[modeAction->mode()].name, modeAction.get());
    modeMenu_.addAction(modeAction.get());
  }
  modeAction_.setMenu(&modeMenu_);

  instance_->userInterfaceManager().registerAction(
      MOZC_FCITX5_NAME "-tool", &toolAction_);
  toolAction_.setShortText(_("Tool"));
  toolAction_.setLongText(_("Tool"));
  toolAction_.setIcon("fcitx-mozc-zen-tool");

  instance_->userInterfaceManager().registerAction(
      MOZC_FCITX5_NAME "-tool-config", &configToolAction_);
  configToolAction_.setShortText(_("Configuration Tool"));
  configToolAction_.setIcon("fcitx-mozc-zen-properties");
  configToolAction_.connect<SimpleAction::Activated>([](InputContext*) {
    mozc::Process::SpawnMozcProcess("mozc_tool", "--mode=config_dialog");
  });

  instance_->userInterfaceManager().registerAction(
      MOZC_FCITX5_NAME "-tool-dict", &dictionaryToolAction_);
  dictionaryToolAction_.setShortText(_("Dictionary Tool"));
  dictionaryToolAction_.setIcon("fcitx-mozc-zen-dictionary");
  dictionaryToolAction_.connect<SimpleAction::Activated>([](InputContext*) {
    mozc::Process::SpawnMozcProcess("mozc_tool", "--mode=dictionary_tool");
  });

  instance_->userInterfaceManager().registerAction(
      MOZC_FCITX5_NAME "-tool-add", &addWordAction_);
  addWordAction_.setShortText(_("Add Word"));
  addWordAction_.connect<SimpleAction::Activated>([](InputContext*) {
    mozc::Process::SpawnMozcProcess("mozc_tool", "--mode=word_register_dialog");
  });

  instance_->userInterfaceManager().registerAction(
      MOZC_FCITX5_NAME "-tool-about", &aboutAction_);
  aboutAction_.setShortText(_("About Mozc Zen"));
  aboutAction_.setIcon("fcitx-mozc-zen");
  aboutAction_.connect<SimpleAction::Activated>([](InputContext*) {
    mozc::Process::SpawnMozcProcess("mozc_tool", "--mode=about_dialog");
  });

  toolMenu_.addAction(&configToolAction_);
  toolMenu_.addAction(&dictionaryToolAction_);
  toolMenu_.addAction(&addWordAction_);
  toolMenu_.addAction(&aboutAction_);

  toolAction_.setMenu(&toolMenu_);

  globalConfigReloadHandle_ = WatchGlobalConfigReloaded<EventType>(
      instance_, [this]() { ResetClientPool(); });

  reloadConfig();

  // A background model (zenz) finished: redraw the composing context.
  dispatcher_ = std::make_shared<EventDispatcher>();
  dispatcher_->attach(&instance_->eventLoop());
  alive_ = std::make_shared<bool>(true);
  SetBackgroundUpdateCallback([this, dispatcher = dispatcher_,
                               alive = alive_]() {
    dispatcher->schedule([this, alive]() {
      if (!*alive) return;
      InputContext* ic = instance_->mostRecentInputContext();
      if (ic && ic->hasFocus() &&
          instance_->inputMethod(ic) == MOZC_FCITX5_NAME) {
        mozcState(ic)->RefreshSuggestion();
      }
    });
  });
  // Speech recognition: loaded and warmed up in the background while it
  // is wanted (the user's switch, voice: zen/engine_use.h), closed when it
  // is turned off; rebuilt when its settings change (UpdateVoice). Its own
  // reloader: neural conversion's switch never touches it.
  voiceReloader_ = std::make_unique<mozc::zen::EngineReloader<
      mozc::zen::VoiceEngineSettings, mozc::voice::VoiceInput>>(
      BuildVoice, [this](std::shared_ptr<mozc::voice::VoiceInput> voice) {
        RunOnEventLoop([this, voice = std::move(voice)]() mutable {
          pendingVoice_ = std::move(voice);
          SwapVoiceWhenIdle();
        });
      });
  UpdateVoice();
  WatchConfigFile();
}

MozcEngine::~MozcEngine() {
  configWatch_.reset();
  if (configWatchFd_ >= 0) close(configWatchFd_);
  // Waits for a voice engine being built; then no more is installed.
  voiceReloader_.reset();
  voiceSwapTimer_.reset();
  pendingVoice_.reset();
  voice_.reset();  // stops its threads, which post to the event loop
  if (alive_) *alive_ = false;
  SetBackgroundUpdateCallback(nullptr);
  if (dispatcher_) dispatcher_->detach();
}

mozc::config::Config::ZenConfig MozcEngine::zenConfig() const {
  return mozc::config::ConfigHandler::GetSharedConfig()->zen_config();
}

void MozcEngine::UpdateVoice() {
  voiceReloader_->Want(
      mozc::zen::VoiceEngineSettingsOf(mozc::zen::ReadZenSettings()));
}

void MozcEngine::SwapVoiceWhenIdle() {
  if (!pendingVoice_.has_value()) return;
  if (voice_ != nullptr && !voice_->idle()) {
    // Recording or recognizing: nothing is cut short.
    voiceSwapTimer_ = instance_->eventLoop().addTimeEvent(
        CLOCK_MONOTONIC, now(CLOCK_MONOTONIC) + 200 * 1000, 0,
        [this](EventSourceTime*, uint64_t) {
          SwapVoiceWhenIdle();
          return true;
        });
    return;
  }
  std::shared_ptr<mozc::voice::VoiceInput> old = std::move(voice_);
  voice_ = std::move(*pendingVoice_);
  pendingVoice_.reset();
  FCITX_INFO() << "speech recognition: "
               << (voice_ ? "new engine in use" : "off");
  voiceReloader_->Retire(std::move(old));
}

void MozcEngine::WatchConfigFile() {
  // The config's time as it is now: a change from here on is a save.
  ReloadConfigFile();
  configWatchFd_ = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  if (configWatchFd_ < 0) {
    FCITX_WARN() << "no inotify: settings apply at the next focus";
    return;
  }
  // The config is replaced (written aside and renamed) or written.
  const std::string dir = mozc::SystemUtil::GetUserProfileDirectory();
  if (inotify_add_watch(configWatchFd_, dir.c_str(),
                        IN_MOVED_TO | IN_CLOSE_WRITE) < 0) {
    FCITX_WARN() << "cannot watch " << dir;
    close(configWatchFd_);
    configWatchFd_ = -1;
    return;
  }
  configWatch_ = instance_->eventLoop().addIOEvent(
      configWatchFd_, IOEventFlag::In,
      [this](EventSourceIO*, int fd, IOEventFlags) {
        alignas(inotify_event) char buffer[4096];
        bool config = false;
        ssize_t size;
        while ((size = read(fd, buffer, sizeof(buffer))) > 0) {
          for (ssize_t i = 0; i < size;) {
            const auto* event = reinterpret_cast<const inotify_event*>(
                buffer + i);
            if (event->len > 0 &&
                std::string_view(event->name) == "config1.db") {
              config = true;
            }
            i += sizeof(inotify_event) + event->len;
          }
        }
        if (config) OnConfigFileChanged();
        return true;
      });
}

void MozcEngine::OnConfigFileChanged() {
  // The engine reads the file again if it changed (a stat), and zenz
  // follows the new config (zen_engine.h); then speech recognition.
  ReloadConfigFile();
  UpdateVoice();
}

bool MozcEngine::voiceUsed() const {
  return voice_ != nullptr && mozc::zen::VoiceUsed(zenConfig());
}

bool MozcEngine::completionEnabled() const {
  const mozc::config::Config::ZenConfig zen = zenConfig();
  return mozc::zen::ZenzUsed(zen) && zen.completion();
}

KeySym MozcEngine::ZenKey(const std::string& name) {
  return name.empty() ? FcitxKey_None : Key(name).sym();
}

void MozcEngine::RunOnEventLoop(std::function<void()> task) {
  dispatcher_->schedule([alive = alive_, task = std::move(task)]() {
    if (*alive) task();
  });
}

void MozcEngine::setConfig(const RawConfig& config) {
  config_.load(config, true);
  safeSaveAsIni(config_, "conf/" MOZC_FCITX5_NAME ".conf");
  ResetClientPool();
}

void MozcEngine::reloadConfig() {
  readAsIni(config_, "conf/" MOZC_FCITX5_NAME ".conf");
  ResetClientPool();
}

void MozcEngine::activate(const fcitx::InputMethodEntry& /*entry*/,
                          fcitx::InputContextEvent& event) {
  if (client_) {
    client_->EnsureConnection();
  }
  auto* ic = event.inputContext();
  auto* mozc_state = mozcState(ic);
  mozc_state->FocusIn();
  ic->statusArea().addAction(StatusGroup::InputMethod, &modeAction_);
  ic->statusArea().addAction(StatusGroup::InputMethod, &toolAction_);
}
void MozcEngine::deactivate(const fcitx::InputMethodEntry& /*entry*/,
                            fcitx::InputContextEvent& event) {
  auto* ic = event.inputContext();
  deactivating_ = true;
  auto* mozc_state = mozcState(ic);
  mozc_state->FocusOut(event);
  deactivating_ = false;
}
void MozcEngine::keyEvent(const InputMethodEntry& entry, KeyEvent& event) {
  auto* mozc_state = mozcState(event.inputContext());

  const auto& group = instance_->inputMethodManager().currentGroup();
  std::string layout = group.layoutFor(entry.uniqueName());
  if (layout.empty()) {
    layout = group.defaultLayout();
  }

  const bool isJP = (layout == "jp" || layout.starts_with("jp-"));

  if (mozc_state->ProcessKeyEvent(event.rawKey().sym(), event.rawKey().code(),
                                  event.rawKey().states(), isJP,
                                  event.isRelease())) {
    event.filterAndAccept();
  }
}

void MozcEngine::reset(const InputMethodEntry& /*entry*/,
                       InputContextEvent& event) {
  auto* mozc_state = mozcState(event.inputContext());
  mozc_state->Reset();
}

void MozcEngine::save() {
  if (client_ == nullptr) {
    return;
  }
  client_->SyncData();
}

std::string MozcEngine::subMode(const fcitx::InputMethodEntry& /*entry*/,
                                fcitx::InputContext& ic) {
  auto* mozc_state = mozcState(&ic);
  return _(kPropCompositionModes[mozc_state->GetCompositionMode()].description);
}

std::string MozcEngine::subModeIconImpl(
    const fcitx::InputMethodEntry& /*unused*/, fcitx::InputContext& ic) {
  auto* mozc_state = mozcState(&ic);
  return kPropCompositionModes[mozc_state->GetCompositionMode()].icon;
}

MozcState* MozcEngine::mozcState(InputContext* ic) {
  return ic->propertyFor(&factory_);
}

void MozcEngine::compositionModeUpdated(InputContext* ic) {
  modeAction_.update(ic);
  for (const auto& modeAction : modeActions_) {
    modeAction->update(ic);
  }
  ic->updateUserInterface(UserInterfaceComponent::StatusArea);
}

AddonInstance* MozcEngine::clipboardAddon() { return clipboard(); }

void MozcEngine::ResetClientPool() {
  if (pool_->policy() != GetSharedStatePolicy()) {
    instance_->inputContextManager().foreach ([this](InputContext* ic) {
      if (auto* state = this->mozcState(ic)) {
        state->ReleaseClient();
      }
      return true;
    });
    pool_->setPolicy(GetSharedStatePolicy());
  }
}

PropertyPropagatePolicy MozcEngine::GetSharedStatePolicy() {
  switch (*config_.sharedStatePolicy) {
    case SharedStatePolicy::All:
      return PropertyPropagatePolicy::All;
    case SharedStatePolicy::Program:
      return PropertyPropagatePolicy::Program;
    case SharedStatePolicy::No:
      return PropertyPropagatePolicy::No;
    case SharedStatePolicy::FollowGlobalConfig:
    default:
      return instance_->globalConfig().shareInputState();
  }
}

}  // namespace fcitx

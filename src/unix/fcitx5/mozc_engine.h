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
#ifndef _FCITX_UNIX_FCITX5_MOZC_ENGINE_H_
#define _FCITX_UNIX_FCITX5_MOZC_ENGINE_H_

#include <fcitx-config/configuration.h>
#include <fcitx-config/enum.h>
#include <fcitx-config/option.h>
#include <fcitx-config/rawconfig.h>
#include <fcitx-utils/eventdispatcher.h>
#include <fcitx-utils/handlertable.h>
#include <fcitx-utils/key.h>
#include <fcitx-utils/stringutils.h>
#include <fcitx/action.h>
#include <fcitx/addonfactory.h>
#include <fcitx/addoninstance.h>
#include <fcitx/addonmanager.h>
#include <fcitx/event.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/inputcontextproperty.h>
#include <fcitx/inputmethodengine.h>
#include <fcitx/instance.h>
#include <fcitx/menu.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/file_util.h"
#include "base/system_util.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "unix/fcitx5/i18nwrapper.h"
#include "voice/voice_input.h"
#include "zen/engine_reloader.h"
#include "zen/engine_settings.h"
#include "unix/fcitx5/mozc_client_interface.h"
#include "unix/fcitx5/mozc_client_pool.h"
#include "unix/fcitx5/mozc_state.h"

namespace fcitx {

class MozcResponseParser;
class MozcEngine;

enum class ExpandMode { Always, OnFocus, Hotkey };

enum class SharedStatePolicy { FollowGlobalConfig, All, Program, No };

using CompositionMode = mozc::commands::CompositionMode;

FCITX_CONFIG_ENUM_NAME_WITH_I18N(SharedStatePolicy,
                                 N_("Follow Global Configuration"), N_("All"),
                                 N_("Program"), N_("No"));

FCITX_CONFIG_ENUM_NAME_WITH_I18N(ExpandMode, N_("Always"), N_("On Focus"),
                                 N_("Hotkey"));

FCITX_CONFIG_ENUM_NAME_WITH_I18N(CompositionMode, N_("Direct"), N_("Hiragana"),
                                 N_("Full Katakana"), N_("Half ASCII"),
                                 N_("Full ASCII"), N_("Half Katakana"));

FCITX_CONFIGURATION(
    MozcEngineConfig, const std::string toolPath_ = mozc::FileUtil::JoinPath(
                          mozc::SystemUtil::GetServerDirectory(), "mozc_tool");
    std::string toolCommand(const char* arg) {
      return stringutils::concat(toolPath_, " ", arg);
    }

    OptionWithAnnotation<CompositionMode, CompositionModeI18NAnnotation>
        initialMode{this, "InitialMode", _("Initial Mode"),
                    mozc::commands::HIRAGANA};
    OptionWithAnnotation<SharedStatePolicy, SharedStatePolicyI18NAnnotation>
        sharedStatePolicy{this, "InputState", _("Shared Input State"),
                          SharedStatePolicy::FollowGlobalConfig};
    Option<bool> verticalList{this, "Vertical", _("Vertical candidate list"),
                              true};
    OptionWithAnnotation<ExpandMode, ExpandModeI18NAnnotation> expandMode{
        this, "ExpandMode",
        _("Expand Usage (Requires vertical candidate list)"),
        ExpandMode::OnFocus};
    Option<bool> preeditCursorPositionAtBeginning{
        this, "PreeditCursorPositionAtBeginning",
        _("Fix embedded preedit cursor at the beginning of the preedit"),
        false};
    Option<Key> expand{this, "ExpandKey", _("Hotkey to expand usage"),
                       Key("Control+Alt+H")};

    ExternalOption configTool{this, "ConfigTool", _("Configuration Tool"),
                              toolCommand("--mode=config_dialog")};
    ExternalOption dictTool{this, "Dictionary Tool", _("Dictionary Tool"),
                            toolCommand("--mode=dictionary_tool")};
    ExternalOption addTool{this, "Add Word", _("Add Word"),
                           toolCommand("--mode=word_register_dialog")};
    ExternalOption aboutTool{this, "About Mozc", _("About Mozc Zen"),
                             toolCommand("--mode=about_dialog")};);

// The menu of the composition modes; its icon and long text are the
// current mode's.
class MozcModeAction : public Action {
 public:
  explicit MozcModeAction(MozcEngine* engine) : engine_(engine) {}

  std::string shortText(fcitx::InputContext* ic) const override;
  std::string longText(fcitx::InputContext* ic) const override;
  std::string icon(fcitx::InputContext* ic) const override;

 private:
  MozcEngine* engine_;
};

class MozcModeSubAction : public SimpleAction {
 public:
  MozcModeSubAction(MozcEngine* engine, mozc::commands::CompositionMode mode);
  bool isChecked(fcitx::InputContext* ic) const override;
  void activate(fcitx::InputContext* ic) override;
  mozc::commands::CompositionMode mode() const { return mode_; }

 private:
  MozcEngine* engine_;
  mozc::commands::CompositionMode mode_;
};

class MozcEngine final : public InputMethodEngineV2 {
 public:
  MozcEngine(Instance* instance);
  ~MozcEngine();
  Instance* instance() { return instance_; }
  void activate(const InputMethodEntry& entry,
                InputContextEvent& event) override;
  void deactivate(const fcitx::InputMethodEntry& entry,
                  fcitx::InputContextEvent& event) override;
  void keyEvent(const InputMethodEntry& entry, KeyEvent& keyEvent) override;
  void reloadConfig() override;
  void reset(const InputMethodEntry& entry, InputContextEvent& event) override;
  void save() override;
  std::string subMode(const fcitx::InputMethodEntry& /*entry*/,
                      fcitx::InputContext& ic) override;
  std::string subModeIconImpl(const InputMethodEntry& entry,
                              InputContext& ic) override;

  const Configuration* getConfig() const override { return &config_; }
  void setConfig(const RawConfig& config) override;

  auto& config() const { return config_; }
  auto factory() const { return &factory_; }

  MozcState* mozcState(InputContext* ic);
  AddonInstance* clipboardAddon();

  void compositionModeUpdated(InputContext* ic);

  void SyncData(bool force);

  // The speech recognition engine; nullptr when unavailable (it follows
  // the machine's switch only: zen_settings.h).
  mozc::voice::VoiceInput* voice() const { return voice_.get(); }
  // Rebuilds the speech recognition engine in the background if the
  // settings it is built with changed (engine_settings.h); it is switched
  // to when it is ready and the one in use is idle.
  void UpdateVoice();
  // Voice input (Space held down): the engine, used by this user, as now.
  bool voiceUsed() const;
  // How long Space must be held to start voice input.
  // Mozc Zen's settings (the Mozc Zen tab of the settings tool), as now.
  mozc::config::Config::ZenConfig zenConfig() const;
  int voiceHoldMs() const { return zenConfig().hold_ms(); }
  // A key held for one of Mozc Zen's actions (FcitxKey_None: none).
  static KeySym ZenKey(const std::string& name);
  // Next-phrase completions (Tab held down accepts).
  // (as now: zenz used by this user, and its completions)
  bool completionEnabled() const;
  // Runs `task` on the event loop, from any thread, unless the engine is
  // gone by then.
  void RunOnEventLoop(std::function<void()> task);

  bool deactivating() const { return deactivating_; }
  auto* parser() const { return parser_.get(); }
  auto* pool() const { return pool_.get(); }

 private:
  void ResetClientPool();
  PropertyPropagatePolicy GetSharedStatePolicy();
  // Watches the profile directory for the config file the settings dialog
  // writes, so that its OK or Apply applies at once (Linux inotify).
  void WatchConfigFile();
  void OnConfigFileChanged();
  // Puts the voice engine waiting in pendingVoice_ in use once the one in
  // use is idle (checked again shortly while it is not).
  void SwapVoiceWhenIdle();

  Instance* instance_;
  const std::unique_ptr<MozcResponseParser> parser_;
  std::unique_ptr<MozcClientInterface> client_;
  std::unique_ptr<MozcClientPool> pool_;
  FactoryFor<MozcState> factory_;
  MozcModeAction modeAction_;
  SimpleAction toolAction_;
  std::vector<std::unique_ptr<MozcModeSubAction>> modeActions_;
  std::unique_ptr<HandlerTableEntry<EventHandler>> globalConfigReloadHandle_;
  // Brings background model updates onto the fcitx5 event loop. Shared with
  // the callback, which may still run on the worker thread while the engine
  // is destroyed; `alive_` is checked on the event loop.
  std::shared_ptr<EventDispatcher> dispatcher_;
  std::shared_ptr<bool> alive_;
  // The voice engine in use and the one built for new settings waiting for
  // it to be idle (nullptr: none wanted); event loop only. The reloader
  // builds them on its thread and destroys the retired ones.
  std::shared_ptr<mozc::voice::VoiceInput> voice_;
  std::optional<std::shared_ptr<mozc::voice::VoiceInput>> pendingVoice_;
  std::unique_ptr<EventSourceTime> voiceSwapTimer_;
  std::unique_ptr<mozc::zen::EngineReloader<mozc::zen::VoiceEngineSettings,
                                            mozc::voice::VoiceInput>>
      voiceReloader_;
  // The inotify descriptor watching the profile directory, and its event.
  int configWatchFd_ = -1;
  std::unique_ptr<EventSourceIO> configWatch_;

  SimpleAction configToolAction_, dictionaryToolAction_, addWordAction_,
      aboutAction_;
  Menu modeMenu_;
  Menu toolMenu_;
  MozcEngineConfig config_;
  bool deactivating_ = false;

  FCITX_ADDON_DEPENDENCY_LOADER(clipboard, instance_->addonManager());
};

}  // namespace fcitx

#endif  // _FCITX_UNIX_FCITX5_MOZC_ENGINE_H_

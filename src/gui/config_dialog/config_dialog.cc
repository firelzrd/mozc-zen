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

// Qt component of configure dialog for Mozc
#include "gui/config_dialog/config_dialog.h"

#include <QCoreApplication>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QStyle>
#include <QVBoxLayout>
#include <algorithm>
#include <cstdint>
#include <istream>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/string_view.h"
#include "base/config_file_stream.h"
#include "base/environ.h"
#include "base/port.h"
#include "base/run_level.h"
#include "base/system_util.h"
#include "client/client.h"
#include "config/config_handler.h"
#include "gui/base/stats_config_util.h"
#include "gui/base/util.h"
#include "gui/config_dialog/keymap_editor.h"
#include "gui/config_dialog/roman_table_editor.h"
#include "gui/config_dialog/zen_npu_boxes.h"
#include "protocol/config.pb.h"
#include "session/keymap.h"
#include "zen/zen_history.h"
#include "zen/zen_settings.h"
#include "zenz/gpu_device.h"
#include "zenz/npu_device.h"
#include "zenz/vulkan_devices.h"

#if defined(__ANDROID__) || defined(__wasm__)
#error "This platform is not supported."
#endif  // __ANDROID__ || __wasm__

#ifdef _WIN32
// clang-format off
#include <windows.h>
#include <QGuiApplication>
// clang-format on

#include "gui/base/win_util.h"
#endif  // _WIN32

#ifdef __APPLE__
#include "base/mac/mac_util.h"
#endif  // __APPLE__

namespace {
template <typename T>
void Connect(const QList<T*>& objects, const char* signal,
             const QObject* receiver, const char* slot) {
  for (typename QList<T*>::const_iterator itr = objects.begin();
       itr != objects.end(); ++itr) {
    QObject::connect(*itr, signal, receiver, slot);
  }
}
}  // namespace

namespace mozc {
namespace gui {

// Qt Style sheet for the config dialog.
// https://doc.qt.io/qt-6/stylesheet-reference.html
constexpr absl::string_view kQss = R"(
QFrame[class="setting-group-layout"] {
  padding: 0em 1em;
}
QFrame[class="setting-group-header"] {
}
QFrame[class="setting-group-line"] {
}
)";

ConfigDialog::ConfigDialog()
    : client_(client::ClientFactory::NewClient()),
      initial_preedit_method_(0),
      initial_use_keyboard_to_change_preedit_method_(false),
      initial_use_mode_indicator_(true) {
  setupUi(this);
  setStyleSheet(QString::fromUtf8(kQss.data(), kQss.size()));
  SetUpZenTab();

  // Remove the context help button (question mark button) from the window.
  Qt::WindowFlags flags = windowFlags();
  flags &= ~Qt::WindowContextHelpButtonHint;
  setWindowFlags(flags);

  setWindowModality(Qt::NonModal);

  if constexpr (port::IsWindows()) {
    miscStartupWidget->setVisible(false);
  } else if constexpr (port::IsAppleBase()) {
    miscDefaultIMEWidget->setVisible(false);
    miscAdministrationWidget->setVisible(false);
    setWindowTitle(tr("%1 Preferences").arg(GuiUtil::ProductName()));
  } else if constexpr (port::IsLinuxBase()) {
    miscDefaultIMEWidget->setVisible(false);
    miscAdministrationWidget->setVisible(false);
    miscStartupWidget->setVisible(false);
  }

#ifdef NDEBUG
  // disable logging options
  miscLoggingWidget->setVisible(false);

  if constexpr (port::IsLinuxBase()) {
    // The "misc" tab has no valid configs on Linux (removed as itself: the
    // Mozc Zen tabs come before it).
    configDialogTabWidget->removeTab(configDialogTabWidget->indexOf(miscTab));
  }
#endif  // NDEBUG

  suggestionsSizeSpinBox->setRange(1, 9);

  punctuationsSettingComboBox->addItem(QString::fromUtf8("、。"));
  punctuationsSettingComboBox->addItem(QString::fromUtf8("，．"));
  punctuationsSettingComboBox->addItem(QString::fromUtf8("、．"));
  punctuationsSettingComboBox->addItem(QString::fromUtf8("，。"));

  symbolsSettingComboBox->addItem(QString::fromUtf8("「」・"));
  symbolsSettingComboBox->addItem(QString::fromUtf8("[]／"));
  symbolsSettingComboBox->addItem(QString::fromUtf8("「」／"));
  symbolsSettingComboBox->addItem(QString::fromUtf8("[]・"));

  // Each item holds its Config::SessionKeymap (not its index: MOZC_ZEN is
  // after values not shown here).
  keymapSettingComboBox->addItem(tr("Custom keymap"), config::Config::CUSTOM);
  keymapSettingComboBox->addItem(tr("Mozc Zen"), config::Config::MOZC_ZEN);
  keymapSettingComboBox->addItem(tr("ATOK"), config::Config::ATOK);
  keymapSettingComboBox->addItem(tr("MS-IME"), config::Config::MSIME);
  keymapSettingComboBox->addItem(tr("Kotoeri"), config::Config::KOTOERI);

  keymapname_sessionkeymap_map_[tr("Mozc Zen")] = config::Config::MOZC_ZEN;
  keymapname_sessionkeymap_map_[tr("ATOK")] = config::Config::ATOK;
  keymapname_sessionkeymap_map_[tr("MS-IME")] = config::Config::MSIME;
  keymapname_sessionkeymap_map_[tr("Kotoeri")] = config::Config::KOTOERI;

  inputModeComboBox->addItem(tr("Romaji"));
  inputModeComboBox->addItem(tr("Kana"));
  if constexpr (port::IsWindows()) {
    // These options changing the preedit method by a hot key are only
    // supported by Windows.
    inputModeComboBox->addItem(tr("Romaji (switchable)"));
    inputModeComboBox->addItem(tr("Kana (switchable)"));
  }

  spaceCharacterFormComboBox->addItem(tr("Follow input mode"));
  spaceCharacterFormComboBox->addItem(tr("Fullwidth"));
  spaceCharacterFormComboBox->addItem(tr("Halfwidth"));

  selectionShortcutModeComboBox->addItem(tr("No shortcut"));
  selectionShortcutModeComboBox->addItem(tr("1 -- 9"));
  selectionShortcutModeComboBox->addItem(tr("A -- L"));

  historyLearningLevelComboBox->addItem(tr("Yes"));
  historyLearningLevelComboBox->addItem(tr("Yes (don't record new data)"));
  historyLearningLevelComboBox->addItem(tr("No"));

  shiftKeyModeSwitchComboBox->addItem(tr("Off"));
  shiftKeyModeSwitchComboBox->addItem(tr("Alphanumeric"));
  shiftKeyModeSwitchComboBox->addItem(tr("Katakana"));

  numpadCharacterFormComboBox->addItem(tr("Follow input mode"));
  numpadCharacterFormComboBox->addItem(tr("Fullwidth"));
  numpadCharacterFormComboBox->addItem(tr("Halfwidth"));
  numpadCharacterFormComboBox->addItem(tr("Direct input"));

  verboseLevelComboBox->addItem(tr("0"));
  verboseLevelComboBox->addItem(tr("1"));
  verboseLevelComboBox->addItem(tr("2"));

  yenSignComboBox->addItem(tr("Yen Sign ¥"));
  yenSignComboBox->addItem(tr("Backslash \\"));

  if constexpr (!port::IsAppleBase()) {
    // On Windows/Linux, yenSignCombBox can be hidden.
    yenSignLabel->hide();
    yenSignComboBox->hide();
    // On Windows/Linux, useJapaneseLayout checkbox should be invisible.
    useJapaneseLayout->hide();
  }

  if constexpr (!port::IsWindows()) {
    // Mode indicator is available only on Windows.
    useModeIndicator->hide();
  }

  // Reset texts explicitly for translations.
  configDialogButtonBox->button(QDialogButtonBox::Ok)->setText(tr("  Ok  "));
  configDialogButtonBox->button(QDialogButtonBox::Cancel)
      ->setText(tr("Cancel"));
  configDialogButtonBox->button(QDialogButtonBox::Apply)->setText(tr("Apply"));

  // signal/slot
  QObject::connect(configDialogButtonBox, SIGNAL(clicked(QAbstractButton*)),
                   this, SLOT(clicked(QAbstractButton*)));
  QObject::connect(clearUserHistoryButton, SIGNAL(clicked()), this,
                   SLOT(ClearUserHistory()));
  QObject::connect(editUserDictionaryButton, SIGNAL(clicked()), this,
                   SLOT(EditUserDictionary()));
  QObject::connect(editKeymapButton, SIGNAL(clicked()), this,
                   SLOT(EditKeymap()));
  QObject::connect(resetToDefaultsButton, SIGNAL(clicked()), this,
                   SLOT(ResetToDefaults()));
  QObject::connect(editRomanTableButton, SIGNAL(clicked()), this,
                   SLOT(EditRomanTable()));
  QObject::connect(inputModeComboBox, SIGNAL(currentIndexChanged(int)), this,
                   SLOT(SelectInputModeSetting(int)));
  QObject::connect(useAutoConversion, SIGNAL(stateChanged(int)), this,
                   SLOT(SelectAutoConversionSetting(int)));
  QObject::connect(historySuggestCheckBox, SIGNAL(stateChanged(int)), this,
                   SLOT(SelectSuggestionSetting(int)));
  QObject::connect(dictionarySuggestCheckBox, SIGNAL(stateChanged(int)), this,
                   SLOT(SelectSuggestionSetting(int)));
  QObject::connect(realtimeConversionCheckBox, SIGNAL(stateChanged(int)), this,
                   SLOT(SelectSuggestionSetting(int)));
  QObject::connect(launchAdministrationDialogButton, SIGNAL(clicked()), this,
                   SLOT(LaunchAdministrationDialog()));
  QObject::connect(launchAdministrationDialogButtonForUsageStats,
                   SIGNAL(clicked()), this, SLOT(LaunchAdministrationDialog()));

  // Event handlers to enable 'Apply' button.
  Connect(findChildren<QPushButton*>(), SIGNAL(clicked()), this,
          SLOT(EnableApplyButton()));
  Connect(findChildren<QCheckBox*>(), SIGNAL(clicked()), this,
          SLOT(EnableApplyButton()));
  Connect(findChildren<QComboBox*>(), SIGNAL(activated(int)), this,
          SLOT(EnableApplyButton()));
  Connect(findChildren<QSpinBox*>(), SIGNAL(editingFinished()), this,
          SLOT(EnableApplyButton()));
  // 'Apply' button is disabled on launching.
  configDialogButtonBox->button(QDialogButtonBox::Apply)->setEnabled(false);

  // When clicking these messages, CheckBoxs corresponding
  // to them should be toggled.
  // We cannot use connect/slot as QLabel doesn't define
  // clicked slot by default.
  usageStatsMessage->installEventFilter(this);
  incognitoModeMessage->installEventFilter(this);

  if constexpr (!port::IsWindows()) {
    checkDefaultCheckBox->setVisible(false);
    checkDefaultLine->setVisible(false);
    checkDefaultLabel->setVisible(false);
  }

  if constexpr (port::IsWindows()) {
    launchAdministrationDialogButton->setEnabled(true);
    // if the current application is not elevated by UAC,
    // add a shield icon
    if (!mozc::RunLevel::IsElevatedByUAC()) {
      const QIcon& vista_shield_icon =
          QApplication::style()->standardIcon(QStyle::SP_VistaShield);
      launchAdministrationDialogButton->setIcon(vista_shield_icon);
      launchAdministrationDialogButtonForUsageStats->setIcon(vista_shield_icon);
    }

    usageStatsCheckBox->setDisabled(true);
    usageStatsCheckBox->setVisible(false);
    usageStatsMessage->setDisabled(true);
    usageStatsMessage->setVisible(false);
  } else {
    launchAdministrationDialogButton->setEnabled(false);
    launchAdministrationDialogButton->setVisible(false);
    launchAdministrationDialogButtonForUsageStats->setEnabled(false);
    launchAdministrationDialogButtonForUsageStats->setVisible(false);
    administrationLine->setVisible(false);
    administrationLabel->setVisible(false);
    dictionaryPreloadingAndUACLabel->setVisible(false);
  }

  if constexpr (port::IsLinuxBase()) {
    // On Linux, disable all fields for UsageStats
    usageStatsLabel->setEnabled(false);
    usageStatsLabel->setVisible(false);
    usageStatsLine->setEnabled(false);
    usageStatsLine->setVisible(false);
    usageStatsMessage->setEnabled(false);
    usageStatsMessage->setVisible(false);
    usageStatsCheckBox->setEnabled(false);
    usageStatsCheckBox->setVisible(false);
  }

  GuiUtil::ReplaceWidgetLabels(this);

  Reload();

#ifdef _WIN32
  IMEHotKeyDisabledCheckBox->setChecked(WinUtil::GetIMEHotKeyDisabled());
#else   // _WIN32
  IMEHotKeyDisabledCheckBox->setVisible(false);
#endif  // _WIN32

  if constexpr (port::IsChannelDev()) {
    usageStatsCheckBox->setEnabled(false);
  }
}

bool ConfigDialog::SetConfig(const config::Config& config) {
  if (UseLocalConfig()) {
    // The input method reads the file again when it changes.
    config::ConfigHandler::SetConfig(config);
    return true;
  }
  if (!client_->CheckVersionOrRestartServer()) {
    LOG(ERROR) << "CheckVersionOrRestartServer failed";
    return false;
  }

  if (!client_->SetConfig(config)) {
    LOG(ERROR) << "SetConfig failed";
    return false;
  }

  return true;
}

// Mozc Zen runs its converter inside fcitx5, without a server: the dialog
// reads and writes the config file of the profile instead (a server would
// load the same profile and could overwrite its learning).
bool ConfigDialog::UseLocalConfig() const {
  return !Environ::GetEnv("MOZC_USER_PROFILE_DIRECTORY").empty() &&
         !client_->PingServer();
}

bool ConfigDialog::GetConfig(config::Config* config) {
  if (UseLocalConfig()) {
    *config = config::ConfigHandler::GetCopiedConfig();
    return true;
  }
  if (!client_->CheckVersionOrRestartServer()) {
    LOG(ERROR) << "CheckVersionOrRestartServer failed";
    return false;
  }

  if (!client_->GetConfig(config)) {
    LOG(ERROR) << "GetConfig failed";
    return false;
  }

  return true;
}

void ConfigDialog::Reload() {
  config::Config config;
  if (!GetConfig(&config)) {
    QMessageBox::critical(this, windowTitle(),
                          tr("Failed to get current config values."));
  }
  ConvertFromProto(config);

  SelectAutoConversionSetting(static_cast<int>(config.use_auto_conversion()));

  initial_preedit_method_ = static_cast<int>(config.preedit_method());
  initial_use_keyboard_to_change_preedit_method_ =
      config.use_keyboard_to_change_preedit_method();
  initial_use_mode_indicator_ = config.use_mode_indicator();
}

bool ConfigDialog::Update() {
  config::Config config;
  ConvertToProto(&config);

  if (config.session_keymap() == config::Config::CUSTOM &&
      config.custom_keymap_table().empty()) {
    QMessageBox::warning(this, windowTitle(),
                         tr("The current custom keymap table is empty. "
                            "When custom keymap is selected, "
                            "you must customize it."));
    return false;
  }

  if constexpr (port::IsWindows()) {
    if ((initial_preedit_method_ !=
         static_cast<int>(config.preedit_method())) ||
        (initial_use_keyboard_to_change_preedit_method_ !=
         config.use_keyboard_to_change_preedit_method())) {
      QMessageBox::information(this, windowTitle(),
                               tr("Romaji/Kana setting is enabled from"
                                  " new applications."));
      initial_preedit_method_ = static_cast<int>(config.preedit_method());
      initial_use_keyboard_to_change_preedit_method_ =
          config.use_keyboard_to_change_preedit_method();
    }
  }

  if constexpr (port::IsWindows()) {
    if (initial_use_mode_indicator_ != config.use_mode_indicator()) {
      QMessageBox::information(this, windowTitle(),
                               tr("Input mode indicator setting is enabled from"
                                  " new applications."));
      initial_use_mode_indicator_ = config.use_mode_indicator();
    }
  }

  if (!SetConfig(config)) {
    QMessageBox::critical(this, windowTitle(), tr("Failed to update config"));
  }

#ifdef _WIN32
  if (!WinUtil::SetIMEHotKeyDisabled(IMEHotKeyDisabledCheckBox->isChecked())) {
    // Do not show any dialog here, since this operation will not fail
    // in almost all cases.
    // TODO(taku): better to show dialog?
    LOG(ERROR) << "Failed to update IME HotKey status";
  }
#endif  // _WIN32

#ifdef __APPLE__
  if (startupCheckBox->isChecked()) {
    if (!MacUtil::CheckPrelauncherLoginItemStatus()) {
      MacUtil::AddPrelauncherLoginItem();
    }
  } else {
    if (MacUtil::CheckPrelauncherLoginItemStatus()) {
      MacUtil::RemovePrelauncherLoginItem();
    }
  }
#endif  // __APPLE__

  return true;
}

void ConfigDialog::SetSendStatsCheckBox() {
  // On windows, usage_stats flag is managed by
  // administration_dialog. http://b/2889759
  if constexpr (!port::IsWindows()) {
    const bool val = StatsConfigUtil::IsEnabled();
    usageStatsCheckBox->setChecked(val);
  }
}

void ConfigDialog::GetSendStatsCheckBox() const {
  // On windows, usage_stats flag is managed by
  // administration_dialog. http://b/2889759
  if constexpr (!port::IsWindows()) {
    const bool val = usageStatsCheckBox->isChecked();
    StatsConfigUtil::SetEnabled(val);
  }
}

#define SET_COMBOBOX(combobox, enumname, field)                    \
  do {                                                             \
    (combobox)->setCurrentIndex(static_cast<int>(config.field())); \
  } while (0)

#define SET_CHECKBOX(checkbox, field)       \
  do {                                      \
    (checkbox)->setChecked(config.field()); \
  } while (0)

#define GET_COMBOBOX(combobox, enumname, field)                              \
  do {                                                                       \
    config->set_##field(                                                     \
        static_cast<config::Config_##enumname>((combobox)->currentIndex())); \
  } while (0)

#define GET_CHECKBOX(checkbox, field)             \
  do {                                            \
    config->set_##field((checkbox)->isChecked()); \
  } while (0)

namespace {
static constexpr int kPreeditMethodSize = 2;

void SetComboboxForPreeditMethod(const config::Config& config,
                                 QComboBox* combobox) {
  int index = static_cast<int>(config.preedit_method());
  if constexpr (port::IsWindows()) {
    if (config.use_keyboard_to_change_preedit_method()) {
      index += kPreeditMethodSize;
    }
  }
  combobox->setCurrentIndex(index);
}

void GetComboboxForPreeditMethod(const QComboBox* combobox,
                                 config::Config* config) {
  int index = combobox->currentIndex();
  if (index >= kPreeditMethodSize) {
    // |use_keyboard_to_change_preedit_method| should be true and
    // |index| should be adjusted to smaller than kPreeditMethodSize.
    config->set_preedit_method(
        static_cast<config::Config_PreeditMethod>(index - kPreeditMethodSize));
    config->set_use_keyboard_to_change_preedit_method(true);
  } else {
    config->set_preedit_method(
        static_cast<config::Config_PreeditMethod>(index));
    config->set_use_keyboard_to_change_preedit_method(false);
  }
}
}  // namespace

// TODO(taku)
namespace {

// Keys that can be held for Mozc Zen's actions (X11 keysym names as stored in
// the config; empty: none).
struct ZenKey {
  const char* name;
  const char* label;
};
constexpr ZenKey kZenHoldKeys[] = {
    {"space", QT_TRANSLATE_NOOP("mozc::gui::ConfigDialog", "Space")},
    {"Tab", QT_TRANSLATE_NOOP("mozc::gui::ConfigDialog", "Tab")},
    {"Henkan", QT_TRANSLATE_NOOP("mozc::gui::ConfigDialog", "Henkan")},
    {"Muhenkan", QT_TRANSLATE_NOOP("mozc::gui::ConfigDialog", "Muhenkan")},
    {"Shift_R", QT_TRANSLATE_NOOP("mozc::gui::ConfigDialog", "Right Shift")},
    {"Shift_L", QT_TRANSLATE_NOOP("mozc::gui::ConfigDialog", "Left Shift")},
    {"Control_R", QT_TRANSLATE_NOOP("mozc::gui::ConfigDialog", "Right Ctrl")},
    {"Alt_R", QT_TRANSLATE_NOOP("mozc::gui::ConfigDialog", "Right Alt")},
    {"", QT_TRANSLATE_NOOP("mozc::gui::ConfigDialog", "None")},
};

void FillZenKeys(QComboBox* box) {
  for (const ZenKey& key : kZenHoldKeys) {
    box->addItem(QCoreApplication::translate("mozc::gui::ConfigDialog", key.label),
                 QString::fromLatin1(key.name));
  }
}

void SelectZenKey(QComboBox* box, const std::string& name) {
  const int i = box->findData(QString::fromStdString(name));
  box->setCurrentIndex(i >= 0 ? i : box->count() - 1);
}

QSpinBox* ZenSpinBox(int min, int max, const QString& suffix) {
  auto* box = new QSpinBox;
  box->setRange(min, max);
  box->setSuffix(suffix);
  return box;
}


}  // namespace

void ConfigDialog::SetUpZenTab() {
  // Three tabs: "Mozc Zen", what the conversion does while the user types;
  // "Keys and voice", the keys and the voice input; and "AI", how and where
  // the models run (later the system's settings, when
  // inference is a system service: only where their values are loaded and
  // saved would change).
  // All laid out as the other tabs (config_dialog.ui): a column without
  // spacing of groups, each a header (its title and a line) over its rows
  // (styled by kQss), then a stretch.
  auto* tab = new QWidget;
  auto* form = new QVBoxLayout(tab);
  form->setSpacing(0);
  auto* keys_tab = new QWidget;
  auto* keys_column = new QVBoxLayout(keys_tab);
  keys_column->setSpacing(0);
  auto* ai_tab = new QWidget;
  // (the groups at the top, the note on when they apply at the bottom)
  auto* ai = new QVBoxLayout(ai_tab);
  ai->setSpacing(0);
  zen_live_conversion_ =
      new QCheckBox(tr("Live conversion (show the conversion while typing)"));
  zen_zenz_ = new QCheckBox(tr("Use neural conversion"));
  zen_zenz_model_ = new QComboBox;
  zen_zenz_model_->addItem(tr("zenz v3.2 Small (standard)"));
  zen_zenz_model_->addItem(tr("zenz v3.2 XSmall (for slow CPUs)"));
  zen_zenz_threads_ = ZenSpinBox(0, 32, QString());
  zen_zenz_threads_->setSpecialValueText(tr("Automatic"));
  zen_gpu_ = new QCheckBox(tr("GPU acceleration (Vulkan)"));
  // The GPU, as the engine sees them (the Vulkan loader, if any, is loaded
  // here only to list them; no llama.cpp).
  zen_gpu_device_ = new QComboBox;
  for (zenz::GpuDevice& device : zenz::ListVulkanDevices()) {
    if (zenz::IsUsableGpu(device)) zen_gpu_devices_.push_back(std::move(device));
  }
  FillZenGpuDevices("", "");
  npu_present_ = zenz::HasSupportedNpu();
  zen_npu_ = new QCheckBox(tr("NPU acceleration (experimental)"));
  zen_completion_ = new QCheckBox(tr("Next-phrase completion"));
  zen_completion_threshold_ = ZenSpinBox(1, 100, QStringLiteral(" %"));
  zen_completion_key_ = new QComboBox;
  FillZenKeys(zen_completion_key_);
  zen_voice_ = new QCheckBox(tr("Use speech recognition"));
  zen_voice_key_ = new QComboBox;
  FillZenKeys(zen_voice_key_);
  zen_hold_ms_ = ZenSpinBox(100, 2000, tr(" ms"));
  zen_hold_ms_->setSingleStep(50);
  zen_voice_threads_ = ZenSpinBox(1, 16, QString());
  // The voice model, as installed (shown only).
  zen_voice_model_ = new QLabel(
      zen::FindZenDataFile("reazon-k2/tokens.txt").empty()
          ? tr("Not installed")
          : QStringLiteral("ReazonSpeech k2 v2"));
  // The breath (voice activity) detection model, as installed (shown only).
  zen_vad_model_ = new QLabel(
      zen::FindZenDataFile("silero_vad.onnx").empty()
          ? tr("Not installed")
          : QStringLiteral("Silero VAD"));
  zen_voice_min_level_ = ZenSpinBox(1, 500, QStringLiteral(" \u2030"));
  zen_peek_key_ = new QComboBox;
  FillZenKeys(zen_peek_key_);
  zen_auto_commit_ = new QCheckBox(
      tr("Auto-commit finished sentences of long input"));
  zen_auto_commit_chars_ = ZenSpinBox(20, 230, tr(" characters"));
  zen_auto_commit_chars_->setSingleStep(10);
  zen_henkan_muhenkan_ = new QCheckBox(
      tr("Henkan turns the IME on and Muhenkan off (whatever the keymap)"));
  zen_enter_commits_to_block_ =
      new QCheckBox(tr("Enter commits up to the current segment"));
  zen_resize_kana_ms_ = ZenSpinBox(0, 2000, tr(" ms"));
  zen_resize_kana_ms_->setSingleStep(50);
  zen_resize_kana_ms_->setSpecialValueText(tr("Off"));
  zen_short_kana_chars_ = ZenSpinBox(0, 5, tr(" characters"));
  zen_short_kana_chars_->setSpecialValueText(tr("Off"));

  // A titled group of rows, as the other tabs' (setting-group-header,
  // setting-group-line, setting-group-layout); a setting that depends on
  // the one above it is indented under it.
  auto group = [](QVBoxLayout* column, const QString& title) {
    auto* header = new QFrame;
    header->setFrameShape(QFrame::NoFrame);
    header->setProperty("class", QStringLiteral("setting-group-header"));
    auto* header_row = new QHBoxLayout(header);
    header_row->addWidget(new QLabel(title));
    auto* line = new QFrame;
    line->setFrameShape(QFrame::HLine);
    line->setFrameShadow(QFrame::Sunken);
    line->setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::Fixed);
    line->setProperty("class", QStringLiteral("setting-group-line"));
    header_row->addWidget(line);
    column->addWidget(header);
    auto* box = new QFrame;
    box->setFrameShape(QFrame::NoFrame);
    box->setProperty("class", QStringLiteral("setting-group-layout"));
    auto* rows = new QFormLayout(box);
    column->addWidget(box);
    return rows;
  };
  const int indent =
      zen_zenz_->style()->pixelMetric(QStyle::PM_IndicatorWidth) +
      zen_zenz_->style()->pixelMetric(QStyle::PM_CheckBoxLabelSpacing);
  auto under = [indent](QWidget* widget) {
    auto* row = new QWidget;
    auto* box = new QHBoxLayout(row);
    box->setContentsMargins(indent, 0, 0, 0);
    box->addWidget(widget, 1);
    return row;
  };
  auto under_label = [indent](const QString& text) {
    auto* label = new QLabel(text);
    label->setContentsMargins(indent, 0, 0, 0);
    return label;
  };

  // Mozc Zen: what the input method does for the user.
  QFormLayout* conversion = group(form, tr("Conversion", "settings group"));
  conversion->addRow(zen_live_conversion_);
  conversion->addRow(zen_zenz_);
  // What zenz does: next-phrase completion.
  conversion->addRow(under(zen_completion_));
  zen_completion_threshold_label_ =
      under_label(tr("Completion confidence threshold:"));
  // (completion_threshold: offered when the probability is at least it)
  const QString threshold_note =
      tr("Only completions at or above this probability are shown. Higher "
         "values show fewer, more reliable completions.");
  zen_completion_threshold_label_->setToolTip(threshold_note);
  zen_completion_threshold_->setToolTip(threshold_note);
  conversion->addRow(zen_completion_threshold_label_,
                     under(zen_completion_threshold_));
  zen_completion_key_label_ =
      under_label(tr("Accept-completion key (hold):"));
  conversion->addRow(zen_completion_key_label_, under(zen_completion_key_));
  QFormLayout* editing = group(form, tr("Editing and committing"));
  editing->addRow(zen_auto_commit_);
  zen_auto_commit_chars_label_ =
      under_label(tr("When the input is longer than:"));
  editing->addRow(zen_auto_commit_chars_label_, under(zen_auto_commit_chars_));
  // Live conversion: Enter after the cut or the blocks were used commits up
  // to the current block (else all that is shown).
  editing->addRow(zen_enter_commits_to_block_);
  // Live conversion: a segment being resized and the one after it are in
  // kana until this long after the last resize.
  const QString resize_kana_note =
      tr("While a segment is being resized, it and the next segment are "
         "shown in kana, so that the boundary is seen in the reading, until "
         "this long after the last resize key.");
  auto* resize_kana_label = new QLabel(tr("Kana while resizing a segment:"));
  resize_kana_label->setToolTip(resize_kana_note);
  zen_resize_kana_ms_->setToolTip(resize_kana_note);
  editing->addRow(resize_kana_label, zen_resize_kana_ms_);
  // Live conversion: an input this short or shorter is shown in kana.
  const QString short_kana_note =
      tr("An input of this many characters of reading or fewer is shown in "
         "kana, not converted (Space converts it).");
  auto* short_kana_label = new QLabel(tr("Kana for short input:"));
  short_kana_label->setToolTip(short_kana_note);
  zen_short_kana_chars_->setToolTip(short_kana_note);
  editing->addRow(short_kana_label, zen_short_kana_chars_);
  // Keys: turning the IME on / off, the key that shows the reading (as soon
  // as it is pressed: zen/hold_keys.cc PeekKey, no hold time), and the hold
  // time of the keys held (completion, voice).
  QFormLayout* keys = group(keys_column, tr("Keys"));
  keys->addRow(zen_henkan_muhenkan_);
  keys->addRow(tr("Show-reading key (while pressed):"),
               zen_peek_key_);
  keys->addRow(tr("Hold time (completion, voice input):"), zen_hold_ms_);
  QFormLayout* voice = group(keys_column, tr("Voice input"));
  // (the engine is loaded while it is on, closed when it is turned off)
  voice->addRow(zen_voice_);
  zen_voice_key_label_ = under_label(tr("Voice input key (hold):"));
  voice->addRow(zen_voice_key_label_, under(zen_voice_key_));
  zen_voice_min_level_label_ = under_label(tr("Silence level:"));
  const QString silence_note =
      tr("Recordings whose peak stays below this level are discarded as "
         "silence.");
  zen_voice_min_level_label_->setToolTip(silence_note);
  zen_voice_min_level_->setToolTip(silence_note);
  voice->addRow(zen_voice_min_level_label_, under(zen_voice_min_level_));

  // AI: how the engines are built. An engine runs while its use switch on
  // the Mozc Zen tab is on (zen/engine_use.h); its settings here can be
  // changed whether or not it runs.
  {
    QFormLayout* rows = group(ai, tr("Neural conversion"));
    rows->addRow(tr("Conversion model:"), zen_zenz_model_);
    rows->addRow(tr("Conversion CPU threads:"), zen_zenz_threads_);
    // The GPU's menu to the right of its box.
    auto* gpu_row = new QWidget;
    auto* gpu_box = new QHBoxLayout(gpu_row);
    gpu_box->setContentsMargins(0, 0, 0, 0);
    gpu_box->addWidget(zen_gpu_);
    gpu_box->addWidget(zen_gpu_device_, 1);
    rows->addRow(gpu_row);
    rows->addRow(zen_npu_);
  }
  {
    QFormLayout* rows = group(ai, tr("Speech recognition"));
    rows->addRow(tr("Speech recognition model:"), zen_voice_model_);
    rows->addRow(tr("Breath detection model:"), zen_vad_model_);
    rows->addRow(tr("Speech recognition CPU threads:"),
                 zen_voice_threads_);
  }

  // AI, at the bottom (below the stretch, however tall the window): when
  // the settings here apply. The engines follow the saved config (on Linux
  // fcitx5 watches the file, on Windows the server gets it and the voice
  // process looks at it) and are rebuilt in the background
  // (zen/engine_reloader.h), so no restart is needed.
  {
    auto* note = new QLabel(
        tr("Changing the settings on this tab restarts the engines."));
    note->setWordWrap(true);
    ai->addStretch(1);
    ai->addWidget(note);
  }

  // What can be changed follows the boxes it depends on (across the tabs).
  for (QCheckBox* box :
       {zen_zenz_, zen_completion_, zen_auto_commit_, zen_voice_, zen_npu_,
        zen_gpu_}) {
    connect(box, &QCheckBox::toggled, this,
            [this] { UpdateZenEnabled(); });
  }

  form->addStretch(1);
  keys_column->addStretch(1);
  configDialogTabWidget->insertTab(0, tab, tr("Mozc Zen"));
  configDialogTabWidget->insertTab(1, keys_tab, tr("Keys and voice"));
  configDialogTabWidget->insertTab(2, ai_tab, tr("AI"));
  configDialogTabWidget->setCurrentIndex(0);
}

void ConfigDialog::ZenFromProto(const config::Config::ZenConfig& zen) {
  zen_live_conversion_->setChecked(zen.live_conversion());
  zen_zenz_->setChecked(zen.zenz());
  zen_zenz_model_->setCurrentIndex(
      zen.zenz_model() == config::Config::ZenConfig::XSMALL ? 1 : 0);
  zen_zenz_threads_->setValue(zen.zenz_threads());
  // Without a usable GPU, or NPU acceleration (zenz/npu_device.h), their boxes
  // are off (and disabled: UpdateZenEnabled), whatever is stored (kept as
  // it is, for a machine that has one).
  zen_gpu_->setChecked(ZenGpuBoxShown(GpuPresent(), zen.gpu()).checked);
  FillZenGpuDevices(zen.gpu_device(), zen.gpu_device_pci());
  zen_npu_->setChecked(ZenNpuBoxShown(npu_present_, zen.npu()).checked);
  zen_completion_->setChecked(zen.completion());
  zen_completion_threshold_->setValue(zen.completion_threshold_percent());
  SelectZenKey(zen_completion_key_, zen.completion_key());
  zen_voice_->setChecked(zen.voice());
  SelectZenKey(zen_voice_key_, zen.voice_key());
  zen_hold_ms_->setValue(zen.hold_ms());
  zen_voice_threads_->setValue(zen.voice_threads());
  zen_voice_min_level_->setValue(zen.voice_min_level_permille());
  SelectZenKey(zen_peek_key_, zen.peek_key());
  zen_auto_commit_->setChecked(zen.auto_commit());
  zen_auto_commit_chars_->setValue(zen.auto_commit_chars());
  zen_enter_commits_to_block_->setChecked(zen.enter_commits_to_block());
  zen_resize_kana_ms_->setValue(zen.resize_kana_ms());
  zen_short_kana_chars_->setValue(zen.short_kana_chars());
  zen_henkan_muhenkan_->setChecked(zen.henkan_muhenkan_on_off());
  UpdateZenEnabled();
}

void ConfigDialog::UpdateZenEnabled() {
  const ZenTabState state = ZenTabStateOf({
      .npu_supported = npu_present_,
      .gpu_present = GpuPresent(),
      .gpu = zen_gpu_->isChecked(),
      .zenz = zen_zenz_->isChecked(),
      .completion = zen_completion_->isChecked(),
      .auto_commit = zen_auto_commit_->isChecked(),
      .voice = zen_voice_->isChecked(),
      .npu = zen_npu_->isChecked(),
  });
  zen_completion_->setEnabled(state.completion_enabled);
  for (QWidget* w : {static_cast<QWidget*>(zen_completion_threshold_),
                     static_cast<QWidget*>(zen_completion_threshold_label_),
                     static_cast<QWidget*>(zen_completion_key_),
                     static_cast<QWidget*>(zen_completion_key_label_)}) {
    w->setEnabled(state.completion_options_enabled);
  }
  zen_auto_commit_chars_->setEnabled(state.auto_commit_chars_enabled);
  zen_auto_commit_chars_label_->setEnabled(state.auto_commit_chars_enabled);
  for (QWidget* w : {static_cast<QWidget*>(zen_voice_key_),
                     static_cast<QWidget*>(zen_voice_key_label_),
                     static_cast<QWidget*>(zen_voice_min_level_),
                     static_cast<QWidget*>(zen_voice_min_level_label_)}) {
    w->setEnabled(state.voice_options_enabled);
  }
  zen_npu_->setEnabled(state.npu.enabled);
  zen_gpu_->setEnabled(state.gpu.enabled);
  // (shown whatever the box, as the other settings that follow one)
  zen_gpu_device_->setEnabled(state.gpu.device_enabled);
}

void ConfigDialog::FillZenGpuDevices(const std::string& name,
                                     const std::string& pci) {
  auto data = [](const std::string& n, const std::string& p) {
    return QStringList{QString::fromStdString(n), QString::fromStdString(p)};
  };
  zen_gpu_device_->clear();
  zen_gpu_device_->addItem(tr("Automatic"), data("", ""));
  for (const zenz::GpuDevice& device : zen_gpu_devices_) {
    // Identical cards are told apart by their PCI bus ids.
    int same = 0;
    for (const zenz::GpuDevice& other : zen_gpu_devices_) {
      same += other.description == device.description;
    }
    QString label = QString::fromStdString(device.description);
    if (same > 1 && !device.pci_bus_id.empty()) {
      label += QStringLiteral(" (%1)").arg(
          QString::fromStdString(device.pci_bus_id));
    }
    zen_gpu_device_->addItem(label,
                             data(device.description, device.pci_bus_id));
  }
  if (name.empty()) {
    zen_gpu_device_->setCurrentIndex(0);
    return;
  }
  // The item the engine would use for the stored choice.
  bool missing = false;
  const std::optional<size_t> chosen =
      zenz::ChooseGpuDevice(zen_gpu_devices_, {name, pci}, &missing);
  if (!missing && chosen.has_value()) {
    zen_gpu_device_->setCurrentIndex(static_cast<int>(*chosen) + 1);
    return;
  }
  // Not on this machine now (the engine uses the automatic choice): kept,
  // so that saving the dialog does not lose it.
  zen_gpu_device_->addItem(
      tr("%1 (not found)").arg(QString::fromStdString(name)), data(name, pci));
  zen_gpu_device_->setCurrentIndex(zen_gpu_device_->count() - 1);
}

void ConfigDialog::ZenToProto(config::Config::ZenConfig* zen) const {
  zen->set_live_conversion(zen_live_conversion_->isChecked());
  zen->set_zenz(zen_zenz_->isChecked());
  zen->set_zenz_model(zen_zenz_model_->currentIndex() == 1
                          ? config::Config::ZenConfig::XSMALL
                          : config::Config::ZenConfig::SMALL);
  zen->set_zenz_threads(zen_zenz_threads_->value());
  const QStringList gpu_device = zen_gpu_device_->currentData().toStringList();
  ZenGpuBoxToConfig(GpuPresent(), zen_gpu_->isChecked(),
                    gpu_device.value(0).toStdString(),
                    gpu_device.value(1).toStdString(), zen);
  ZenNpuBoxToConfig(npu_present_, zen_npu_->isChecked(), zen);
  zen->set_completion(zen_completion_->isChecked());
  zen->set_completion_threshold_percent(zen_completion_threshold_->value());
  zen->set_completion_key(
      zen_completion_key_->currentData().toString().toStdString());
  zen->set_voice(zen_voice_->isChecked());
  zen->set_voice_key(zen_voice_key_->currentData().toString().toStdString());
  zen->set_hold_ms(zen_hold_ms_->value());
  zen->set_voice_threads(zen_voice_threads_->value());
  zen->set_voice_min_level_permille(zen_voice_min_level_->value());
  zen->set_peek_key(zen_peek_key_->currentData().toString().toStdString());
  zen->set_auto_commit(zen_auto_commit_->isChecked());
  zen->set_auto_commit_chars(zen_auto_commit_chars_->value());
  zen->set_enter_commits_to_block(zen_enter_commits_to_block_->isChecked());
  zen->set_resize_kana_ms(zen_resize_kana_ms_->value());
  zen->set_short_kana_chars(zen_short_kana_chars_->value());
  zen->set_henkan_muhenkan_on_off(zen_henkan_muhenkan_->isChecked());
}

// Actually ConvertFromProto and ConvertToProto are almost the same.
// The difference only SET_ and GET_. We would like to unify the twos.
void ConfigDialog::ConvertFromProto(const config::Config& config) {
  base_config_ = config;
  ZenFromProto(config.zen_config());
  // tab1
  SetComboboxForPreeditMethod(config, inputModeComboBox);
  SET_COMBOBOX(punctuationsSettingComboBox, PunctuationMethod,
               punctuation_method);
  SET_COMBOBOX(symbolsSettingComboBox, SymbolMethod, symbol_method);
  SET_COMBOBOX(spaceCharacterFormComboBox, FundamentalCharacterForm,
               space_character_form);
  SET_COMBOBOX(selectionShortcutModeComboBox, SelectionShortcut,
               selection_shortcut);
  SET_COMBOBOX(numpadCharacterFormComboBox, NumpadCharacterForm,
               numpad_character_form);
  keymapSettingComboBox->setCurrentIndex(std::max(
      0, keymapSettingComboBox->findData(
             static_cast<int>(config.session_keymap()))));

  custom_keymap_table_ = config.custom_keymap_table();
  custom_roman_table_ = config.custom_roman_table();

  // tab2
  SET_COMBOBOX(historyLearningLevelComboBox, HistoryLearningLevel,
               history_learning_level);
  SET_CHECKBOX(singleKanjiConversionCheckBox, use_single_kanji_conversion);
  SET_CHECKBOX(symbolConversionCheckBox, use_symbol_conversion);
  SET_CHECKBOX(emoticonConversionCheckBox, use_emoticon_conversion);
  SET_CHECKBOX(dateConversionCheckBox, use_date_conversion);
  SET_CHECKBOX(emojiConversionCheckBox, use_emoji_conversion);
  SET_CHECKBOX(numberConversionCheckBox, use_number_conversion);
  SET_CHECKBOX(calculatorCheckBox, use_calculator);
  SET_CHECKBOX(t13nConversionCheckBox, use_t13n_conversion);
  SET_CHECKBOX(zipcodeConversionCheckBox, use_zip_code_conversion);
  SET_CHECKBOX(spellingCorrectionCheckBox, use_spelling_correction);

  // InfoListConfig
  localUsageDictionaryCheckBox->setChecked(
      config.information_list_config().use_local_usage_dictionary());

  // tab3
  SET_CHECKBOX(autoSwitchCompositionMode, auto_switch_composition_mode);

  SET_CHECKBOX(useAutoConversion, use_auto_conversion);
  kutenCheckBox->setChecked(config.auto_conversion_key() &
                            config::Config::AUTO_CONVERSION_KUTEN);
  toutenCheckBox->setChecked(config.auto_conversion_key() &
                             config::Config::AUTO_CONVERSION_TOUTEN);
  questionMarkCheckBox->setChecked(
      config.auto_conversion_key() &
      config::Config::AUTO_CONVERSION_QUESTION_MARK);
  exclamationMarkCheckBox->setChecked(
      config.auto_conversion_key() &
      config::Config::AUTO_CONVERSION_EXCLAMATION_MARK);

  SET_COMBOBOX(shiftKeyModeSwitchComboBox, ShiftKeyModeSwitch,
               shift_key_mode_switch);

  SET_CHECKBOX(useJapaneseLayout, use_japanese_layout);

  SET_CHECKBOX(useModeIndicator, use_mode_indicator);

  // tab4
  SET_CHECKBOX(historySuggestCheckBox, use_history_suggest);
  SET_CHECKBOX(dictionarySuggestCheckBox, use_dictionary_suggest);
  SET_CHECKBOX(realtimeConversionCheckBox, use_realtime_conversion);

  suggestionsSizeSpinBox->setValue(
      std::clamp<int>(config.suggestions_size(), 1, 9));

  // tab5
  SetSendStatsCheckBox();
  SET_CHECKBOX(incognitoModeCheckBox, incognito_mode);
  SET_CHECKBOX(presentationModeCheckBox, presentation_mode);

  // tab6
  SET_COMBOBOX(verboseLevelComboBox, int, verbose_level);
  SET_CHECKBOX(checkDefaultCheckBox, check_default);
  SET_COMBOBOX(yenSignComboBox, YenSignCharacter, yen_sign_character);

  characterFormEditor->Load(config);

#ifdef __APPLE__
  startupCheckBox->setChecked(MacUtil::CheckPrelauncherLoginItemStatus());
#endif  // __APPLE__
}

void ConfigDialog::ConvertToProto(config::Config* config) const {
  *config = base_config_;
  ZenToProto(config->mutable_zen_config());

  // tab1
  GetComboboxForPreeditMethod(inputModeComboBox, config);
  GET_COMBOBOX(punctuationsSettingComboBox, PunctuationMethod,
               punctuation_method);
  GET_COMBOBOX(symbolsSettingComboBox, SymbolMethod, symbol_method);
  GET_COMBOBOX(spaceCharacterFormComboBox, FundamentalCharacterForm,
               space_character_form);
  GET_COMBOBOX(selectionShortcutModeComboBox, SelectionShortcut,
               selection_shortcut);
  GET_COMBOBOX(numpadCharacterFormComboBox, NumpadCharacterForm,
               numpad_character_form);
  config->set_session_keymap(static_cast<config::Config::SessionKeymap>(
      keymapSettingComboBox->currentData().toInt()));

  config->set_custom_keymap_table(custom_keymap_table_);

  config->clear_custom_roman_table();
  if (!custom_roman_table_.empty()) {
    config->set_custom_roman_table(custom_roman_table_);
  }

  // tab2
  GET_COMBOBOX(historyLearningLevelComboBox, HistoryLearningLevel,
               history_learning_level);
  GET_CHECKBOX(singleKanjiConversionCheckBox, use_single_kanji_conversion);
  GET_CHECKBOX(symbolConversionCheckBox, use_symbol_conversion);
  GET_CHECKBOX(emoticonConversionCheckBox, use_emoticon_conversion);
  GET_CHECKBOX(dateConversionCheckBox, use_date_conversion);
  GET_CHECKBOX(emojiConversionCheckBox, use_emoji_conversion);
  GET_CHECKBOX(numberConversionCheckBox, use_number_conversion);
  GET_CHECKBOX(calculatorCheckBox, use_calculator);
  GET_CHECKBOX(t13nConversionCheckBox, use_t13n_conversion);
  GET_CHECKBOX(zipcodeConversionCheckBox, use_zip_code_conversion);
  GET_CHECKBOX(spellingCorrectionCheckBox, use_spelling_correction);

  // InformationListConfig
  config->mutable_information_list_config()->set_use_local_usage_dictionary(
      localUsageDictionaryCheckBox->isChecked());

  // tab3
  GET_CHECKBOX(autoSwitchCompositionMode, auto_switch_composition_mode);

  GET_CHECKBOX(useAutoConversion, use_auto_conversion);

  GET_CHECKBOX(useJapaneseLayout, use_japanese_layout);

  GET_CHECKBOX(useModeIndicator, use_mode_indicator);

  uint32_t auto_conversion_key = 0;
  if (kutenCheckBox->isChecked()) {
    auto_conversion_key |= config::Config::AUTO_CONVERSION_KUTEN;
  }
  if (toutenCheckBox->isChecked()) {
    auto_conversion_key |= config::Config::AUTO_CONVERSION_TOUTEN;
  }
  if (questionMarkCheckBox->isChecked()) {
    auto_conversion_key |= config::Config::AUTO_CONVERSION_QUESTION_MARK;
  }
  if (exclamationMarkCheckBox->isChecked()) {
    auto_conversion_key |= config::Config::AUTO_CONVERSION_EXCLAMATION_MARK;
  }
  config->set_auto_conversion_key(auto_conversion_key);

  GET_COMBOBOX(shiftKeyModeSwitchComboBox, ShiftKeyModeSwitch,
               shift_key_mode_switch);

  // tab4
  GET_CHECKBOX(historySuggestCheckBox, use_history_suggest);
  GET_CHECKBOX(dictionarySuggestCheckBox, use_dictionary_suggest);
  GET_CHECKBOX(realtimeConversionCheckBox, use_realtime_conversion);

  config->set_suggestions_size(
      static_cast<uint32_t>(suggestionsSizeSpinBox->value()));

  // tab5
  GetSendStatsCheckBox();
  GET_CHECKBOX(incognitoModeCheckBox, incognito_mode);
  GET_CHECKBOX(presentationModeCheckBox, presentation_mode);

  // tab6
  config->set_verbose_level(verboseLevelComboBox->currentIndex());
  GET_CHECKBOX(checkDefaultCheckBox, check_default);
  GET_COMBOBOX(yenSignComboBox, YenSignCharacter, yen_sign_character);

  characterFormEditor->Save(config);
}

#undef SET_COMBOBOX
#undef SET_CHECKBOX
#undef GET_COMBOBOX
#undef GET_CHECKBOX

void ConfigDialog::clicked(QAbstractButton* button) {
  switch (configDialogButtonBox->buttonRole(button)) {
    case QDialogButtonBox::AcceptRole:
      if (Update()) {
        QWidget::close();
      }
      break;
    case QDialogButtonBox::ApplyRole:
      Update();
      break;
    case QDialogButtonBox::RejectRole:
      QWidget::close();
      break;
    default:
      break;
  }
}

void ConfigDialog::ClearUserHistory() {
  if (QMessageBox::Ok !=
      QMessageBox::question(
          this, windowTitle(), tr("Do you want to clear all history data?"),
          QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel)) {
    return;
  }

  if (UseLocalConfig()) {
    // The engine runs in the input method, which keeps the history in memory:
    // it clears it on its next check, when an input field gets the focus
    // (zen_history.h).
    // Nothing is shown when the request is made, as with a server.
    const std::string profile = SystemUtil::GetUserProfileDirectory();
    if (!zen::RequestClearHistory(profile)) {
      QMessageBox::critical(
          this, windowTitle(),
          tr("Could not ask the input method to clear the history. To clear "
             "it by hand, quit fcitx5 and delete segment.db, boundary.db, "
             ".history.db and zen_learning.db in %1.")
              .arg(QString::fromStdString(profile)));
    }
    return;
  }
  client_->CheckVersionOrRestartServer();

  if (!client_->ClearUserHistory() || !client_->ClearUserPrediction()) {
    QMessageBox::critical(this, windowTitle(),
                          tr("%1 Converter is not running. "
                             "Settings were not saved.")
                              .arg(GuiUtil::ProductName()));
  }
}

void ConfigDialog::EditUserDictionary() {
  client_->LaunchTool("dictionary_tool", "");
}

void ConfigDialog::EditKeymap() {
  std::string current_keymap_table = "";
  const QString keymap_name = keymapSettingComboBox->currentText();
  const std::map<QString, config::Config::SessionKeymap>::const_iterator itr =
      keymapname_sessionkeymap_map_.find(keymap_name);
  if (itr != keymapname_sessionkeymap_map_.end()) {
    // Load from predefined mapping file.
    const char* keymap_file =
        keymap::KeyMapManager::GetKeyMapFileName(itr->second);
    std::unique_ptr<std::istream> ifs(
        ConfigFileStream::LegacyOpen(keymap_file));
    CHECK(ifs.get() != nullptr);  // should never happen
    std::stringstream buffer;
    buffer << ifs->rdbuf();
    current_keymap_table = buffer.str();
  } else {
    current_keymap_table = custom_keymap_table_;
  }
  std::string output;
  if (gui::KeyMapEditorDialog::Show(this, current_keymap_table, &output)) {
    custom_keymap_table_ = output;
    // set keymapSettingComboBox to "Custom keymap"
    keymapSettingComboBox->setCurrentIndex(0);
  }
}

void ConfigDialog::EditRomanTable() {
  std::string output;
  if (gui::RomanTableEditorDialog::Show(this, custom_roman_table_, &output)) {
    custom_roman_table_ = output;
  }
}

void ConfigDialog::SelectInputModeSetting(int index) {
  // enable "EDIT" button if roman mode is selected
  editRomanTableButton->setEnabled((index == 0));
}

void ConfigDialog::SelectAutoConversionSetting(int state) {
  kutenCheckBox->setEnabled(static_cast<bool>(state));
  toutenCheckBox->setEnabled(static_cast<bool>(state));
  questionMarkCheckBox->setEnabled(static_cast<bool>(state));
  exclamationMarkCheckBox->setEnabled(static_cast<bool>(state));
}

void ConfigDialog::SelectSuggestionSetting(int state) {
  if (historySuggestCheckBox->isChecked() ||
      dictionarySuggestCheckBox->isChecked() ||
      realtimeConversionCheckBox->isChecked()) {
    presentationModeCheckBox->setEnabled(true);
  } else {
    presentationModeCheckBox->setEnabled(false);
  }
}

void ConfigDialog::ResetToDefaults() {
  const QString message =
      tr("When you reset %1 settings, any changes "
         "you've made will be reverted to the default settings. "
         "Do you want to reset settings? "
         "The following items are not reset with this operation.\n"
         " - Personalization data\n"
         " - Input history\n"
         " - Usage statistics and crash reports\n"
         " - Administrator settings")
          .arg(GuiUtil::ProductName());
  if (QMessageBox::Ok ==
      QMessageBox::question(this, windowTitle(), message,
                            QMessageBox::Ok | QMessageBox::Cancel,
                            QMessageBox::Cancel)) {
    // TODO(taku): remove the dependency to config::ConfigHandler
    // nice to have GET_DEFAULT_CONFIG command
    ConvertFromProto(config::ConfigHandler::DefaultConfig());
  }
}

void ConfigDialog::LaunchAdministrationDialog() {
  if constexpr (port::IsWindows()) {
    client_->LaunchTool("administration_dialog", "");
  }
}

void ConfigDialog::EnableApplyButton() {
  configDialogButtonBox->button(QDialogButtonBox::Apply)->setEnabled(true);
}

// Catch MouseButtonRelease event to toggle the CheckBoxes
bool ConfigDialog::eventFilter(QObject* obj, QEvent* event) {
  if (event->type() == QEvent::MouseButtonRelease) {
    if (obj == usageStatsMessage) {
      if constexpr (!port::IsChannelDev()) {
        usageStatsCheckBox->toggle();
      }
    } else if (obj == incognitoModeMessage) {
      incognitoModeCheckBox->toggle();
    }
  }
  return QObject::eventFilter(obj, event);
}

}  // namespace gui
}  // namespace mozc

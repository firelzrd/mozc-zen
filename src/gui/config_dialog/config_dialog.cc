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
#include <QDesktopServices>
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPushButton>
#include <QStandardItemModel>
#include <QStyle>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <cstdint>
#include <istream>
#include <map>
#include <memory>
#include <sstream>
#include <string>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/string_view.h"
#include "base/config_file_stream.h"
#include "base/environ.h"
#include "base/file_util.h"
#include "base/port.h"
#include "base/run_level.h"
#include "base/system_util.h"
#include "client/client.h"
#include "config/config_handler.h"
#include "gui/base/stats_config_util.h"
#include "gui/base/util.h"
#include "gui/config_dialog/keymap_editor.h"
#include "gui/config_dialog/roman_table_editor.h"
#include "gui/config_dialog/zen_model_download.h"
#include "protocol/config.pb.h"
#include "session/keymap.h"
#include "zen/zen_downloads.h"
#include "zen/zen_history.h"
#include "zen/zen_model_install.h"
#include "zen/zen_settings.h"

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
    // The last "misc" tab has no valid configs on Linux
    constexpr int kMiscTabIndex = 6;
    configDialogTabWidget->removeTab(kMiscTabIndex);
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

  keymapSettingComboBox->addItem(tr("Custom keymap"));
  keymapSettingComboBox->addItem(tr("ATOK"));
  keymapSettingComboBox->addItem(tr("MS-IME"));
  keymapSettingComboBox->addItem(tr("Kotoeri"));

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
  auto* tab = new QWidget;
  auto* form = new QFormLayout(tab);
  zen_live_conversion_ =
      new QCheckBox(tr("Live conversion (show the conversion while typing)"));
  zen_zenz_ = new QCheckBox(tr("Neural conversion (zenz)"));
  zen_zenz_model_ = new QComboBox;
  zen_zenz_model_->addItem(tr("Small (standard)"));
  zen_zenz_model_->addItem(tr("XSmall (for slow CPUs)"));
  zen_zenz_model_->addItem(tr("Medium (more accurate; a fast CPU or the GPU)"));
  // Medium is a separate download: without its file, it cannot be chosen.
  zen_medium_download_ = new QPushButton(tr("Download..."));
  zen_medium_remove_ = new QPushButton(tr("Delete"));
  zen_medium_folder_ = new QPushButton(tr("Open Folder"));
  zen_medium_status_ = new QLabel;
  zen_medium_status_->setTextFormat(Qt::PlainText);
  zen_medium_status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  zen_medium_link_ = new QLabel;
  zen_medium_link_->setTextFormat(Qt::RichText);
  zen_medium_link_->setTextInteractionFlags(Qt::TextBrowserInteraction);
  zen_medium_link_->setOpenExternalLinks(true);
  connect(zen_medium_download_, &QPushButton::clicked, this,
          &ConfigDialog::DownloadZenMedium);
  connect(zen_medium_remove_, &QPushButton::clicked, this,
          &ConfigDialog::RemoveZenMedium);
  connect(zen_medium_folder_, &QPushButton::clicked, this,
          &ConfigDialog::OpenZenDownloadFolder);
  UpdateZenMediumState();
  zen_zenz_threads_ = ZenSpinBox(0, 32, QString());
  zen_zenz_threads_->setSpecialValueText(tr("Automatic"));
  zen_gpu_ = new QCheckBox(tr("GPU acceleration (Vulkan)"));
  zen_completion_ = new QCheckBox(tr("Next-phrase completion"));
  zen_completion_threshold_ = ZenSpinBox(1, 100, QStringLiteral(" %"));
  zen_completion_key_ = new QComboBox;
  FillZenKeys(zen_completion_key_);
  zen_voice_ = new QCheckBox(tr("Voice input"));
  zen_voice_key_ = new QComboBox;
  FillZenKeys(zen_voice_key_);
  zen_hold_ms_ = ZenSpinBox(100, 2000, tr(" ms"));
  zen_hold_ms_->setSingleStep(50);
  zen_voice_threads_ = ZenSpinBox(1, 16, QString());
  zen_voice_min_level_ = ZenSpinBox(1, 500, QStringLiteral(" \u2030"));
  zen_peek_key_ = new QComboBox;
  FillZenKeys(zen_peek_key_);
  zen_auto_commit_ =
      new QCheckBox(tr("Commit finished sentences of long input by themselves"));
  zen_auto_commit_chars_ = ZenSpinBox(20, 230, tr(" characters"));
  zen_auto_commit_chars_->setSingleStep(10);
  zen_henkan_muhenkan_ = new QCheckBox(
      tr("Henkan turns the IME on and Muhenkan off (whatever the keymap)"));
  zen_cut_guide_ = new QCheckBox(
      tr("Show how to cancel the cut point while it is placed"));

  // A setting that changes only when the input method restarts: an
  // information icon after it says so (in a tooltip, as the setting's own).
  const QString restart_note =
      tr("Changes when the input method restarts (e.g. after logging in "
         "again).");
  auto restarts = [&](QWidget* widget) {
    auto* row = new QWidget;
    auto* box = new QHBoxLayout(row);
    box->setContentsMargins(0, 0, 0, 0);
    box->addWidget(widget, 1);
    auto* info = new QLabel;
    const int size = info->style()->pixelMetric(QStyle::PM_SmallIconSize);
    info->setPixmap(info->style()
                        ->standardIcon(QStyle::SP_MessageBoxInformation)
                        .pixmap(size, size));
    info->setToolTip(restart_note);
    widget->setToolTip(restart_note);
    box->addWidget(info);
    return row;
  };

  // Conversion.
  form->addRow(zen_live_conversion_);
  form->addRow(zen_zenz_);
  form->addRow(tr("Conversion model:"), restarts(zen_zenz_model_));
  {
    auto* medium = new QWidget;
    auto* rows = new QVBoxLayout(medium);
    rows->setContentsMargins(0, 0, 0, 0);
    auto* buttons = new QHBoxLayout;
    buttons->addWidget(zen_medium_download_);
    buttons->addWidget(zen_medium_remove_);
    buttons->addWidget(zen_medium_folder_);
    buttons->addStretch(1);
    rows->addLayout(buttons);
    rows->addWidget(zen_medium_status_);
    rows->addWidget(zen_medium_link_);
    form->addRow(tr("Medium model:"), medium);
  }
  form->addRow(tr("Conversion CPU threads:"), restarts(zen_zenz_threads_));
  form->addRow(restarts(zen_gpu_));
  // Committing and editing.
  form->addRow(zen_auto_commit_);
  form->addRow(tr("When the input is longer than:"), zen_auto_commit_chars_);
  form->addRow(zen_cut_guide_);
  // Keys: turning the IME on / off, and the keys held (the hold time is
  // theirs: the reading, completion, voice).
  form->addRow(zen_henkan_muhenkan_);
  form->addRow(tr("Hold time:"), zen_hold_ms_);
  form->addRow(tr("Hold to show the reading:"), zen_peek_key_);
  // Completion.
  form->addRow(zen_completion_);
  form->addRow(tr("Offer completions from:"), zen_completion_threshold_);
  form->addRow(tr("Hold to accept a completion:"), zen_completion_key_);
  // Voice input.
  form->addRow(restarts(zen_voice_));
  form->addRow(tr("Hold to talk:"), zen_voice_key_);
  form->addRow(tr("Speech recognition threads:"),
               restarts(zen_voice_threads_));
  form->addRow(tr("Silence level (quieter recordings are dropped):"),
               zen_voice_min_level_);

  configDialogTabWidget->insertTab(0, tab, tr("Mozc Zen"));
  configDialogTabWidget->setCurrentIndex(0);
}

namespace {

// The Medium model's item in the model choice.
constexpr int kZenMediumIndex = 2;

QString ZenDownloadDirForDisplay() {
  return QDir::toNativeSeparators(
      QString::fromStdString(zen::ZenDownloadDir()));
}

QString ZenMediumUrl() {
  return ZenModelDownload::Url(zen::kZenzMediumModel).toString();
}

// "about 333 MB"
QString ZenMediumMegabytes() {
  return QString::number((zen::kZenzMediumModel.size + 500000) / 1000000);
}

}  // namespace

void ConfigDialog::UpdateZenMediumState() {
  const zen::ZenModelFile& medium = zen::kZenzMediumModel;
  const std::string found = zen::FindZenDataFile(medium.name);
  const bool downloaded =
      !found.empty() &&
      found == FileUtil::JoinPath(zen::ZenDownloadDir(), medium.name);
  if (auto* model =
          qobject_cast<QStandardItemModel*>(zen_zenz_model_->model())) {
    QStandardItem* item = model->item(kZenMediumIndex);
    item->setEnabled(!found.empty());
    if (found.empty()) {
      item->setText(tr("Medium (not installed: zenz-medium.gguf)"));
      item->setToolTip(tr("The Medium model is not installed with Mozc Zen. "
                          "Without its file zenz-medium.gguf among the "
                          "conversion models, Small is used."));
    } else {
      item->setText(tr("Medium (more accurate; a fast CPU or the GPU)"));
      item->setToolTip(QString());
    }
  }
  zen_medium_download_->setVisible(found.empty());
  zen_medium_remove_->setVisible(downloaded);
  if (found.empty()) {
    zen_medium_status_->setText(tr("Not installed (about %1 MB). Folder: %2")
                                    .arg(ZenMediumMegabytes(),
                                         ZenDownloadDirForDisplay()));
  } else {
    zen_medium_status_->setText(
        tr("Installed: %1")
            .arg(QDir::toNativeSeparators(QString::fromStdString(found))));
  }
  // Where the file comes from, for downloading it elsewhere (no network
  // here): the URL is the link's (and its tooltip).
  const QUrl url = ZenModelDownload::Url(zen::kZenzMediumModel);
  zen_medium_link_->setVisible(found.empty());
  zen_medium_link_->setText(
      tr("Source: <a href=\"%1\">%2</a>")
          .arg(url.toString().toHtmlEscaped(),
               (url.host() + url.path().section('/', 0, 2)).toHtmlEscaped()));
  zen_medium_link_->setToolTip(
      url.toString() + "\n" +
      tr("Without a network connection here, download the file elsewhere "
         "and, as an administrator, put it in the folder as "
         "zenz-medium.gguf."));
}

namespace {

// Why the model helper did not succeed.
QString ZenModelHelperError(int code) {
  switch (code) {
    case kZenModelHelperRefused:
      return QCoreApplication::translate(
          "mozc::gui::ConfigDialog",
          "Administrator authorization was cancelled or refused.");
    case kZenModelHelperNotRun:
      return QCoreApplication::translate(
          "mozc::gui::ConfigDialog",
          "The model helper (mozc_zen_model_helper) could not be run.");
    case zen::kModelHelperVerificationFailed:
      return QCoreApplication::translate(
          "mozc::gui::ConfigDialog",
          "The downloaded file is not the expected one (its size or SHA-256 "
          "differs).");
    case zen::kModelHelperUnsafeDirectory:
      return QCoreApplication::translate(
                 "mozc::gui::ConfigDialog",
                 "%1 is not a folder that only the administrators can "
                 "change. Remove it and try again.")
          .arg(ZenDownloadDirForDisplay());
    default:
      return QCoreApplication::translate(
                 "mozc::gui::ConfigDialog",
                 "The model helper failed (exit code %1).")
          .arg(code);
  }
}

}  // namespace

void ConfigDialog::DownloadZenMedium() {
  const zen::ZenModelFile& medium = zen::kZenzMediumModel;
  const QUrl url = ZenModelDownload::Url(medium);
  QMessageBox confirm(QMessageBox::Question, windowTitle(),
                      tr("Download the Medium conversion model?"),
                      QMessageBox::Ok | QMessageBox::Cancel, this);
  confirm.setInformativeText(
      tr("From: %1\n"
         "Size: about %2 MB\n"
         "License: zenz-v2.5-medium by Keita Miwa, CC BY-SA 4.0 (converted "
         "to GGUF q8_0 in the repository above)\n"
         "Installed in: %3, for all users (administrator rights are "
         "needed)")
          .arg(url.toString(), ZenMediumMegabytes(),
               ZenDownloadDirForDisplay()));
  confirm.setTextInteractionFlags(Qt::TextSelectableByMouse);
  confirm.button(QMessageBox::Ok)->setText(tr("Download"));
  confirm.button(QMessageBox::Cancel)->setText(tr("Cancel"));
  if (confirm.exec() != QMessageBox::Ok) return;

  const int megabytes = static_cast<int>(medium.size / 1000000);
  QProgressDialog progress(tr("Downloading the Medium model..."),
                           tr("Cancel"), 0, megabytes, this);
  progress.setWindowTitle(windowTitle());
  progress.setWindowModality(Qt::WindowModal);
  progress.setMinimumDuration(0);
  progress.setAutoClose(false);
  progress.setAutoReset(false);
  // Its temporary file goes with it.
  auto download = std::make_unique<ZenModelDownload>(medium);
  connect(download.get(), &ZenModelDownload::progress, &progress,
          [&](qint64 received, qint64 total) {
            progress.setValue(static_cast<int>(received / 1000000));
            progress.setLabelText(
                tr("Downloading the Medium model... %1 / %2 MB")
                    .arg(received / 1000000)
                    .arg(total / 1000000));
          });
  connect(&progress, &QProgressDialog::canceled, download.get(),
          &ZenModelDownload::Cancel);
  int result = ZenModelDownload::kCancelled;
  QEventLoop loop;
  connect(download.get(), &ZenModelDownload::finished, &loop, [&](int r) {
    result = r;
    loop.quit();
  });
  download->Start(url, ZenModelDownloadDir());
  progress.show();
  loop.exec();
  if (result != ZenModelDownload::kOk) {
    progress.close();
    QString why;
    switch (result) {
      case ZenModelDownload::kCancelled:
        return;
      case ZenModelDownload::kVerificationFailed:
        why = ZenModelHelperError(zen::kModelHelperVerificationFailed);
        break;
      case ZenModelDownload::kFileError:
        why = tr("The file could not be saved: %1").arg(download->error());
        break;
      default:
        why = tr("The download failed: %1").arg(download->error());
        break;
    }
    QMessageBox::warning(this, windowTitle(),
                         tr("Nothing was installed. %1").arg(why));
    return;
  }

  // The privileged step: the helper checks the file again and installs it.
  progress.setCancelButton(nullptr);
  progress.setRange(0, 0);
  progress.setLabelText(tr("Installing (administrator rights are needed)..."));
  const int code = RunZenModelHelper(
      {QStringLiteral("install"), QDir::toNativeSeparators(download->path())});
  download.reset();
  progress.close();
  UpdateZenMediumState();
  if (code != zen::kModelHelperOk) {
    QMessageBox::warning(
        this, windowTitle(),
        tr("Nothing was installed. %1").arg(ZenModelHelperError(code)));
    return;
  }
  zen_zenz_model_->setCurrentIndex(kZenMediumIndex);
  QMessageBox::information(
      this, windowTitle(),
      tr("The Medium model is installed and chosen. Like the other "
         "conversion model settings, it changes when the input method "
         "restarts (e.g. after logging in again)."));
}

void ConfigDialog::RemoveZenMedium() {
  QMessageBox confirm(QMessageBox::Question, windowTitle(),
                      tr("Delete the Medium model from %1? Conversion uses "
                         "Small instead (when the input method restarts).")
                          .arg(ZenDownloadDirForDisplay()),
                      QMessageBox::Ok | QMessageBox::Cancel, this);
  confirm.button(QMessageBox::Ok)->setText(tr("Delete"));
  confirm.button(QMessageBox::Cancel)->setText(tr("Cancel"));
  if (confirm.exec() != QMessageBox::Ok) return;
  const int code = RunZenModelHelper({QStringLiteral("remove")});
  UpdateZenMediumState();
  if (code == zen::kModelHelperRemovedAtRestart) {
    QMessageBox::information(
        this, windowTitle(),
        tr("The input method is using the Medium model: it is deleted when "
           "Windows restarts."));
    return;
  }
  if (code != zen::kModelHelperOk) {
    QMessageBox::warning(
        this, windowTitle(),
        tr("Nothing was deleted. %1").arg(ZenModelHelperError(code)));
    return;
  }
  if (zen_zenz_model_->currentIndex() == kZenMediumIndex) {
    zen_zenz_model_->setCurrentIndex(0);
  }
}

void ConfigDialog::OpenZenDownloadFolder() {
  const QString dir = QString::fromStdString(zen::ZenDownloadDir());
  if (QFileInfo(dir).isDir()) {
    QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
    return;
  }
  QMessageBox box(QMessageBox::Information, windowTitle(),
                  tr("%1 does not exist yet: Download creates it.")
                      .arg(QDir::toNativeSeparators(dir)),
                  QMessageBox::Ok, this);
  box.setInformativeText(
      tr("To install the Medium model yourself (e.g. without a network "
         "connection here), download\n%1\nand, as an administrator, put it "
         "in that folder as zenz-medium.gguf.")
          .arg(ZenMediumUrl()));
  box.setTextInteractionFlags(Qt::TextSelectableByMouse);
  box.exec();
}

void ConfigDialog::ZenFromProto(const config::Config::ZenConfig& zen) {
  zen_live_conversion_->setChecked(zen.live_conversion());
  zen_zenz_->setChecked(zen.zenz());
  switch (zen.zenz_model()) {
    case config::Config::ZenConfig::XSMALL:
      zen_zenz_model_->setCurrentIndex(1);
      break;
    case config::Config::ZenConfig::MEDIUM:
      zen_zenz_model_->setCurrentIndex(2);
      break;
    default:
      zen_zenz_model_->setCurrentIndex(0);
      break;
  }
  zen_zenz_threads_->setValue(zen.zenz_threads());
  zen_gpu_->setChecked(zen.gpu());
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
  zen_cut_guide_->setChecked(zen.cut_guide());
  zen_henkan_muhenkan_->setChecked(zen.henkan_muhenkan_on_off());
}

void ConfigDialog::ZenToProto(config::Config::ZenConfig* zen) const {
  zen->set_live_conversion(zen_live_conversion_->isChecked());
  zen->set_zenz(zen_zenz_->isChecked());
  switch (zen_zenz_model_->currentIndex()) {
    case 1:
      zen->set_zenz_model(config::Config::ZenConfig::XSMALL);
      break;
    case 2:
      zen->set_zenz_model(config::Config::ZenConfig::MEDIUM);
      break;
    default:
      zen->set_zenz_model(config::Config::ZenConfig::SMALL);
      break;
  }
  zen->set_zenz_threads(zen_zenz_threads_->value());
  zen->set_gpu(zen_gpu_->isChecked());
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
  zen->set_cut_guide(zen_cut_guide_->isChecked());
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
  SET_COMBOBOX(keymapSettingComboBox, SessionKeymap, session_keymap);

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
  GET_COMBOBOX(keymapSettingComboBox, SessionKeymap, session_keymap);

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
             "it by hand, quit fcitx5 and delete segment.db, boundary.db and "
             ".history.db in %1.")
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

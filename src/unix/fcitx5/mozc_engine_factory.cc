/*
 * Copyright (C) 2020~2020 by CSSlayer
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
#include <fcitx-utils/fs.h>
#include <fcitx-utils/log.h>
#include <fcitx-utils/misc.h>
#include <fcitx-utils/stringutils.h>
#include <fcitx/addonfactory.h>
#include <fcitx/addoninstance.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>

#include "base/system_util.h"
#include "mozc_engine.h"
#include "unix/fcitx5/addon_identity.h"
#include "unix/fcitx5/i18nwrapper.h"

namespace fcitx {
namespace {

// The user dictionary is Mozc's: the dictionary tool (from the menu too)
// edits <config>/mozc/user_dictionary.db, and Mozc Zen reads it (never
// writes it) through a symlink in its profile. An older copy made on the
// first run is replaced if it holds nothing more (it is the same file, or
// Mozc has none); otherwise it is kept and stays in use.
void LinkUserDictionary(const std::string& config_home,
                        const std::string& profile_dir) {
  namespace sfs = std::filesystem;
  const sfs::path mozc_dict =
      sfs::path(config_home) / "mozc" / "user_dictionary.db";
  const sfs::path own = sfs::path(profile_dir) / "user_dictionary.db";
  std::error_code ec;
  if (sfs::is_symlink(own, ec)) return;
  if (sfs::exists(own, ec)) {
    std::ifstream a(own, std::ios::binary), b(mozc_dict, std::ios::binary);
    const std::string own_data((std::istreambuf_iterator<char>(a)), {});
    const std::string mozc_data((std::istreambuf_iterator<char>(b)), {});
    if (!b || own_data != mozc_data) {
      FCITX_WARN() << "Mozc Zen keeps its own " << own.string()
                   << " (it differs from " << mozc_dict.string() << ")";
      return;
    }
    sfs::remove(own, ec);
  }
  // A link to a file not there yet is fine: the tool creates it.
  sfs::create_symlink(mozc_dict, own, ec);
  if (ec) {
    FCITX_WARN() << "cannot link " << own.string() << ": " << ec.message();
  }
}

}  // namespace

class MozcEngineFactory : public AddonFactory {
 public:
  AddonInstance* create(AddonManager* manager) override {
    // We don't have a direct way to detect, so we simply try.
    auto baseDirectory = makeUniqueCPtr(
        realpath(mozc::SystemUtil::GetServerDirectory().data(), nullptr));
    int numberOfSlash = 0;
    if (baseDirectory) {
      std::string_view view(baseDirectory.get());
      for (auto c : view) {
        if (c == '/') {
          numberOfSlash += 1;
        }
      }
      if (view.empty()) {
        baseDirectory.reset();
      }
    }

    // Make sure we don't deadloop.
    while (baseDirectory && numberOfSlash >= 0) {
      auto path = stringutils::joinPath(baseDirectory.get(), "share/locale");
      if (fs::isdir(path)) {
        registerDomain(FCITX_GETTEXT_DOMAIN, path.data());
      }
      baseDirectory = cdUp(baseDirectory.get());
      if (baseDirectory && std::string_view(baseDirectory.get()).empty()) {
        baseDirectory.reset();
      }
      numberOfSlash -= 1;
    }
    // Keep user data apart from the distribution's fcitx5-mozc, which uses
    // $XDG_CONFIG_HOME/mozc and may be loaded into the same fcitx5.
    const char* xdg_config = getenv("XDG_CONFIG_HOME");
    const std::string config_home =
        (xdg_config && *xdg_config)
            ? std::string(xdg_config)
            : stringutils::joinPath(getenv("HOME") ? getenv("HOME") : "",
                                    ".config");
    const std::string profile_dir =
        stringutils::joinPath(config_home, MOZC_FCITX5_PROFILE_DIR_NAME);
    fs::makePath(profile_dir);
    // First run: start from the existing Mozc config (e.g. a custom keymap).
    // A copy; the original is never touched.
    {
      const std::string from =
          stringutils::joinPath(config_home, "mozc", "config1.db");
      const std::string to = stringutils::joinPath(profile_dir, "config1.db");
      std::error_code ec;
      if (!std::filesystem::exists(to, ec) &&
          std::filesystem::exists(from, ec)) {
        std::filesystem::copy_file(from, to, ec);
      }
    }
    LinkUserDictionary(config_home, profile_dir);
    mozc::SystemUtil::SetUserProfileDirectory(profile_dir);
    // The tools it starts (settings, dictionary) open the same profile.
    setenv("MOZC_USER_PROFILE_DIRECTORY", profile_dir.c_str(), 1);
    return new MozcEngine(manager->instance());
  }

 private:
  UniqueCPtr<char> cdUp(const char* path) {
    return makeUniqueCPtr(
        realpath(stringutils::joinPath(path, "..").data(), nullptr));
  }
};
}  // namespace fcitx

#ifdef FCITX_ADDON_FACTORY_V2
FCITX_ADDON_FACTORY_V2(mozc, fcitx::MozcEngineFactory)
#else
FCITX_ADDON_FACTORY(fcitx::MozcEngineFactory)
#endif

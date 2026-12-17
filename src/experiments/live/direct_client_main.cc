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

// Drives fcitx5's MozcDirectClient (the in-process engine used by the Mozc
// Live addon) without fcitx5: types romaji, presses Space, prints the
// preedit and candidates. Usage:
//   direct_client_main --profile=/tmp/dir [--context=左文脈] romaji ...
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "base/init_mozc.h"
#include "base/system_util.h"
#include "protocol/commands.pb.h"
#include "unix/fcitx5/mozc_direct_client.h"

ABSL_FLAG(std::string, profile, "", "user profile directory (required)");
ABSL_FLAG(std::string, context, "", "preceding text (surrounding text)");
ABSL_FLAG(bool, per_key, false, "print the preedit after every key");
ABSL_FLAG(bool, space, true, "press Space before Enter");
ABSL_FLAG(bool, tab, false, "press Tab instead of Space");
ABSL_FLAG(bool, reset_context, false,
          "send RESET_CONTEXT before each word (no left context from it)");
ABSL_FLAG(int, spaces, 1, "number of Space presses before Enter");
ABSL_FLAG(int, key_interval_ms, 0,
          "with --async: wait this long after each key and refresh when the "
          "background result arrived meanwhile (like typing)");
ABSL_FLAG(bool, complete, false,
          "ask for a next-phrase completion after typing and after the commit;"
          " with --accept, insert it before Enter");
ABSL_FLAG(bool, accept, false, "accept the completion after typing");
ABSL_FLAG(std::string, user_dictionary_before_second, "",
          "copy this user_dictionary.db into the profile before the second "
          "word, then reload it as the frontend does on focus in");
ABSL_FLAG(bool, async, false,
          "asynchronous zenz: refresh when the background result is ready");

namespace {

// The segments shown, the highlighted one in "<>", and the cursor.
std::string Segments(const mozc::commands::Output& out) {
  std::string text;
  for (const auto& seg : out.preedit().segment()) {
    if (!text.empty()) text += "|";
    const bool highlighted = seg.annotation() ==
                             mozc::commands::Preedit::Segment::HIGHLIGHT;
    text += highlighted ? "<" + seg.value() + ">" : seg.value();
  }
  return text + " @" + std::to_string(out.preedit().cursor());
}

using mozc::commands::KeyEvent;
using mozc::commands::Output;

void Print(const char* label, const Output& out) {
  std::string preedit;
  for (const auto& seg : out.preedit().segment()) {
    if (!preedit.empty()) preedit += "|";
    preedit += seg.value();
  }
  std::cout << label << " preedit=[" << preedit << "]";
  if (out.has_result()) std::cout << " result=[" << out.result().value() << "]";
  std::cout << "\n";
  int n = 0;
  for (const auto& c : out.candidate_window().candidate()) {
    if (n++ >= 8) break;
    std::cout << "    " << c.index() << ": " << c.value() << "\n";
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<char*> words = absl::ParseCommandLine(argc, argv);
  mozc::InitMozc(argv[0], &argc, &argv);
  const std::string profile = absl::GetFlag(FLAGS_profile);
  if (profile.empty()) {
    std::cerr << "--profile is required (never use the real profile)\n";
    return 1;
  }
  mozc::SystemUtil::SetUserProfileDirectory(profile);
  std::mutex mu;
  std::condition_variable cv;
  int updates = 0;
  if (absl::GetFlag(FLAGS_async)) {
    fcitx::SetBackgroundUpdateCallback([&] {
      std::lock_guard<std::mutex> lock(mu);
      ++updates;
      cv.notify_all();
    });
  }
  fcitx::MozcDirectClient client;
  mozc::commands::Context context;
  context.set_preceding_text(absl::GetFlag(FLAGS_context));
  Output out;
  KeyEvent on;
  on.set_special_key(KeyEvent::ON);
  client.SendKeyWithContext(on, context, &out);
  for (size_t i = 1; i < words.size(); ++i) {
    if (absl::GetFlag(FLAGS_reset_context)) {
      mozc::commands::SessionCommand reset;
      reset.set_type(mozc::commands::SessionCommand::RESET_CONTEXT);
      client.SendCommandWithContext(reset, context, &out);
    }
    if (const std::string dict =
            absl::GetFlag(FLAGS_user_dictionary_before_second);
        i == 2 && !dict.empty()) {
      std::filesystem::copy_file(
          dict,
          std::filesystem::path(absl::GetFlag(FLAGS_profile)) /
              "user_dictionary.db",
          std::filesystem::copy_options::overwrite_existing);
      fcitx::ReloadUserDictionary();
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    const std::string word(words[i]);
    for (size_t pos = 0; pos < word.size(); ++pos) {
      const char ch = word[pos];
      if (ch == '[') {
        // "[text]" is text recognized from speech.
        const size_t close = word.find(']', pos);
        mozc::commands::SessionCommand spoken;
        spoken.set_type(mozc::commands::SessionCommand::INSERT_SPOKEN_TEXT);
        spoken.set_text(word.substr(pos + 1, close - pos - 1));
        client.SendCommandWithContext(spoken, context, &out);
        if (absl::GetFlag(FLAGS_per_key)) {
          std::string preedit;
          for (const auto& seg : out.preedit().segment()) preedit += seg.value();
          std::cout << "  spoken [" << spoken.text() << "] preedit=[" << preedit
                    << "]\n";
        }
        pos = close == std::string::npos ? word.size() : close;
        continue;
      }
      KeyEvent k;
      std::string label(1, ch);
      if (ch == '<') {
        k.set_special_key(KeyEvent::BACKSPACE);  // '<' is Backspace
      } else if (ch == '{') {
        // "{L}" Left, "{R}" Right, "{SL}" / "{SR}" with Shift, "{E}" Enter,
        // "{SP}" Space, "{H}" Home, "{N}" End, "{D}" Delete, "{B}"
        // Backspace ("{SB}" / "{SD}" with Shift), "{U}" / "{V}" Up / Down,
        // "{X}" Esc.
        const size_t close = word.find('}', pos);
        std::string name = word.substr(pos + 1, close - pos - 1);
        label = name;
        pos = close;
        if (name.size() == 2 && name[0] == 'S' && name != "SP") {
          k.add_modifier_keys(KeyEvent::SHIFT);
          name = name.substr(1);
        }
        if (name == "L") k.set_special_key(KeyEvent::LEFT);
        else if (name == "R") k.set_special_key(KeyEvent::RIGHT);
        else if (name == "E") k.set_special_key(KeyEvent::ENTER);
        else if (name == "SP") k.set_special_key(KeyEvent::SPACE);
        else if (name == "H") k.set_special_key(KeyEvent::HOME);
        else if (name == "D") k.set_special_key(KeyEvent::DEL);
        else if (name == "N") k.set_special_key(KeyEvent::END);
        else if (name == "B") k.set_special_key(KeyEvent::BACKSPACE);
        else if (name == "U") k.set_special_key(KeyEvent::UP);
        else if (name == "V") k.set_special_key(KeyEvent::DOWN);
        else if (name == "X") k.set_special_key(KeyEvent::ESCAPE);
        else if (name == "W") {
          // Waits a second (background conversions), then refreshes.
          std::this_thread::sleep_for(std::chrono::seconds(1));
          name = "RF";
        }
        if (name == "RF") {
          // What the frontend does after a background update: refresh with
          // the surrounding text, which now has what was committed.
          mozc::commands::SessionCommand refresh;
          refresh.set_type(mozc::commands::SessionCommand::REFRESH_SUGGESTION);
          client.SendCommandWithContext(refresh, context, &out);
          const std::string preedit = Segments(out);
          std::cout << "  key 'RF' preedit=[" << preedit << "]\n";
          continue;
        }
      } else {
        k.set_key_code(ch);
      }
      const auto t0 = std::chrono::steady_clock::now();
      client.SendKeyWithContext(k, context, &out);
      if (out.has_result()) {
        // As in an application: the committed text is now before the cursor.
        context.set_preceding_text(context.preceding_text() +
                                   out.result().value());
      }
      const double ms = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - t0)
                            .count();
      if (absl::GetFlag(FLAGS_per_key)) {
        const std::string preedit = Segments(out);
        std::cout << "  key '" << label << "' " << static_cast<int>(ms)
                  << "ms preedit=[" << preedit << "]";
        if (out.has_result()) {
          std::cout << " committed=[" << out.result().value() << "]";
        }
        std::cout << "\n";
      }
      if (absl::GetFlag(FLAGS_async) && absl::GetFlag(FLAGS_key_interval_ms)) {
        std::unique_lock<std::mutex> lock(mu);
        const int before = updates;
        const bool arrived = cv.wait_for(
            lock,
            std::chrono::milliseconds(absl::GetFlag(FLAGS_key_interval_ms)),
            [&] { return updates > before; });
        lock.unlock();
        if (arrived) {
          mozc::commands::SessionCommand refresh;
          refresh.set_type(
              mozc::commands::SessionCommand::REFRESH_SUGGESTION);
          client.SendCommandWithContext(refresh, context, &out);
          if (absl::GetFlag(FLAGS_per_key)) {
            std::string preedit;
            for (const auto& seg : out.preedit().segment()) {
              preedit += seg.value();
            }
            std::cout << "    refreshed preedit=[" << preedit << "]\n";
          }
        }
      }
    }
    Print("typed", out);
    // A completion, as the frontend asks for it: synchronously here.
    auto complete = [&](const std::string& left, const mozc::commands::Output& o,
                        const char* label) {
      std::string reading, display;
      for (const auto& seg : o.preedit().segment()) {
        reading += seg.key();
        display += seg.value();
      }
      std::mutex m;
      std::condition_variable c;
      bool got = false;
      std::string r, v;
      fcitx::RequestCompletion(left, reading, display,
                               [&](std::string rr, std::string vv) {
                                 std::lock_guard<std::mutex> l(m);
                                 r = rr;
                                 v = vv;
                                 got = true;
                                 c.notify_all();
                               });
      const auto t0 = std::chrono::steady_clock::now();
      std::unique_lock<std::mutex> l(m);
      c.wait_for(l, std::chrono::seconds(10), [&] { return got; });
      std::cout << label << " completion=[" << v << "] reading=[" << r << "] "
                << std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - t0)
                       .count()
                << "ms\n";
      return std::make_pair(r, v);
    };
    if (absl::GetFlag(FLAGS_complete)) {
      const auto [r, v] = complete(context.preceding_text(), out, "typed");
      if (absl::GetFlag(FLAGS_accept) && !v.empty()) {
        mozc::commands::SessionCommand insert;
        insert.set_type(mozc::commands::SessionCommand::INSERT_SPOKEN_TEXT);
        insert.set_text(v);
        insert.set_reading(r);
        client.SendCommandWithContext(insert, context, &out);
        Print("accepted", out);
      }
    }
    if (absl::GetFlag(FLAGS_async)) {
      // Wait for the background result, then refresh like the frontend.
      std::unique_lock<std::mutex> lock(mu);
      const int before = updates;
      cv.wait_for(lock, std::chrono::seconds(5),
                  [&] { return updates > before; });
      lock.unlock();
      mozc::commands::SessionCommand refresh;
      refresh.set_type(mozc::commands::SessionCommand::REFRESH_SUGGESTION);
      client.SendCommandWithContext(refresh, context, &out);
      Print("refreshed", out);
    }
    if (absl::GetFlag(FLAGS_space)) {
      KeyEvent space;
      space.set_special_key(absl::GetFlag(FLAGS_tab) ? KeyEvent::TAB
                                                     : KeyEvent::SPACE);
      for (int n = 0; n < absl::GetFlag(FLAGS_spaces); ++n) {
        client.SendKeyWithContext(space, context, &out);
      }
      Print(absl::GetFlag(FLAGS_tab) ? "tab" : "space", out);
    }
    KeyEvent enter;
    enter.set_special_key(KeyEvent::ENTER);
    client.SendKeyWithContext(enter, context, &out);
    Print("enter", out);
    if (absl::GetFlag(FLAGS_complete)) {
      complete(context.preceding_text() + out.result().value(), out,
               "committed");
    }
  }
  return 0;
}

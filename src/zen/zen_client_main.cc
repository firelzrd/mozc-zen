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

// Types into Mozc Zen's engine (zen_engine, as the server or the fcitx5
// addon builds it) and prints what is shown after every key, without a
// frontend; for checking the engine on any platform (e.g. Windows).
//   zen_client_main --profile=DIR [--context=TEXT] [--key_interval_ms=N] INPUT...
// INPUT: romaji; "[text]" is spoken text; "<" Backspace; {L} {R} Left /
// Right, {SL} {SR} with Shift, {E} Enter, {SP} Space, {H} Home, {D} Delete,
// {T} Tab, {ESC} Escape, {F1}..{F12} function keys, {CD} Ctrl+Delete ("C" +
// a name: with Ctrl), {RF} refresh, {W} wait --key_interval_ms and refresh, {X} a new session
// (context, history and learning reset), {ZT<n>} {ZON} {ZOFF} {ZW} a new
// config for zenz in process and the wait for its model (see below). With
// --key_interval_ms, waits that long after each key and
// refreshes when zenz finished in the background meanwhile (like typing);
// with --poll, refreshes as long as the output asks for it. With --server it
// types into the installed server instead (no --profile).
// The model and data: $MOZC_ZENZ_MODEL, $MOZC_ZEN_DATA_DIR (see zen_engine).

#include <chrono>
#include <cstdio>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/strings/match.h"
#include "base/init_mozc.h"
#include "base/system_util.h"
#include "client/client.h"
#include "client/client_interface.h"
#include "config/config_handler.h"
#include "protocol/config.pb.h"
#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "session/session_handler.h"
#include "zen/zen_engine.h"
#include "zen/zenz_switcher.h"
#include "zenz/zenz_supplemental_model.h"

#ifdef _WIN32
#include <windows.h>
#endif  // _WIN32

ABSL_FLAG(std::string, profile, "", "user profile directory (required)");
ABSL_FLAG(std::string, context, "", "preceding text (surrounding text)");
ABSL_FLAG(int, key_interval_ms, 0,
          "wait this long after each key; refresh when zenz finished");
ABSL_FLAG(bool, server, false,
          "talk to the installed server (as the Windows TIP does: its own "
          "request, the IPC, the server's sandbox) instead of an engine in "
          "this process; implies --poll");
ABSL_FLAG(bool, client_request, false,
          "in process: send the request a Windows client sends (all the "
          "additional renderable character groups, SVS)");
ABSL_FLAG(bool, poll, false,
          "as the server's clients: not called back, refresh while the "
          "output asks for it (refresh_after_ms)");
ABSL_FLAG(std::string, gpu_device, "",
          "in process: GPU acceleration on this Vulkan device (its name, "
          "as vulkan_devices_main lists it; \"auto\": the automatic choice), "
          "set in the --profile config as the settings tool would");
ABSL_FLAG(std::string, gpu_device_pci, "",
          "with --gpu_device: the device's PCI bus id");

namespace {

using ::mozc::commands::Command;
using ::mozc::commands::Input;
using ::mozc::commands::KeyEvent;
using ::mozc::commands::Output;
using ::mozc::commands::SessionCommand;

#ifdef _WIN32
// What went wrong, instead of InitMozc()'s silent exit: the exception code
// and where (module and offset, for llvm-symbolizer with the .pdb).
LONG CALLBACK ReportException(EXCEPTION_POINTERS* info) {
  const void* address = info->ExceptionRecord->ExceptionAddress;
  HMODULE module = nullptr;
  char name[MAX_PATH] = "?";
  if (::GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCSTR>(address), &module)) {
    ::GetModuleFileNameA(module, name, MAX_PATH);
  }
  std::fprintf(stderr, "exception 0x%08lX at %s+0x%llx\n",
               info->ExceptionRecord->ExceptionCode, name,
               static_cast<unsigned long long>(
                   reinterpret_cast<uintptr_t>(address) -
                   reinterpret_cast<uintptr_t>(module)));
  std::fflush(stderr);
  ::ExitProcess(2);
  return EXCEPTION_EXECUTE_HANDLER;
}
#endif  // _WIN32

std::string Preedit(const Output& out, const char* sep) {
  std::string s;
  for (const auto& seg : out.preedit().segment()) {
    if (!s.empty()) s += sep;
    s += seg.value();
  }
  return s;
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<char*> words = absl::ParseCommandLine(argc, argv);
  mozc::InitMozc(argv[0], &argc, &argv);
#ifdef _WIN32
  ::SetUnhandledExceptionFilter(ReportException);
#endif  // _WIN32
  const bool server = absl::GetFlag(FLAGS_server);
  std::unique_ptr<mozc::SessionHandler> handler;
  std::unique_ptr<mozc::client::ClientInterface> client;
  if (server) {
    client = mozc::client::ClientFactory::NewClient();
    if (!client->EnsureSession()) {
      std::cerr << "no server\n";
      return 1;
    }
  } else {
    if (absl::GetFlag(FLAGS_profile).empty()) {
      std::cerr << "--profile is required (never use the real profile)\n";
      return 1;
    }
    mozc::SystemUtil::SetUserProfileDirectory(absl::GetFlag(FLAGS_profile));
    if (const std::string device = absl::GetFlag(FLAGS_gpu_device);
        !device.empty()) {
      mozc::config::Config config =
          mozc::config::ConfigHandler::GetCopiedConfig();
      config.mutable_zen_config()->set_gpu(true);
      config.mutable_zen_config()->set_gpu_device(device == "auto" ? ""
                                                                   : device);
      config.mutable_zen_config()->set_gpu_device_pci(
          absl::GetFlag(FLAGS_gpu_device_pci));
      mozc::config::ConfigHandler::SetConfig(config);
    }
    std::cerr << "creating the engine\n";
    handler = mozc::zen::CreateZenSessionHandler(/*serve_completions=*/true);
    std::cerr << "engine ready\n";
    // As fcitx5 at the focus: the settings tool's request to clear the
    // learning.
    if (mozc::zen::ClearHistoryIfRequested(*handler)) {
      std::cout << "(history cleared as the settings tool asked)\n";
    }
  }
  std::mutex mu;
  std::condition_variable cv;
  int updates = 0;
  if (server) {
    // Not called back: asks again (--poll).
  } else if (mozc::zen::ZenzSwitcher* zenz = mozc::zen::Zenz();
             zenz == nullptr) {
    std::cout << "(no zenz)\n";
  } else if (!absl::GetFlag(FLAGS_poll)) {
    zenz->SetUpdateCallback([&] {
      std::lock_guard<std::mutex> lock(mu);
      ++updates;
      cv.notify_all();
    });
  }
  mozc::commands::Context context;
  context.set_preceding_text(absl::GetFlag(FLAGS_context));
  uint64_t id = 0;
  auto eval = [&](Input input) {
    Output out;
    if (server) {
      if (input.type() == Input::SEND_KEY) {
        client->SendKeyWithContext(input.key(), context, &out);
      } else if (input.type() == Input::SEND_COMMAND) {
        client->SendCommandWithContext(input.command(), context, &out);
      }
    } else {
      Command command;
      input.set_id(id);
      *command.mutable_input() = std::move(input);
      *command.mutable_input()->mutable_context() = context;
      handler->EvalCommand(&command);
      if (command.output().has_id()) id = command.output().id();
      out = command.output();
    }
    if (out.has_result()) {
      // As in an application: the committed text is now before the cursor.
      context.set_preceding_text(context.preceding_text() +
                                 out.result().value());
    }
    return out;
  };
  // A session of its own, turned on (in process; the server's is its own).
  auto start_session = [&] {
    if (!server) {
      Input create;
      create.set_type(Input::CREATE_SESSION);
      eval(create);
      if (absl::GetFlag(FLAGS_client_request)) {
        Input set;
        set.set_type(Input::SET_REQUEST);
        mozc::commands::Request* request = set.mutable_request();
        const auto* groups =
            mozc::commands::Request::AdditionalRenderableCharacterGroup_descriptor();
        for (int i = 0; i < groups->value_count(); ++i) {
          request->add_additional_renderable_character_groups(
              static_cast<mozc::commands::Request::AdditionalRenderableCharacterGroup>(
                  groups->value(i)->number()));
        }
        request->mutable_decoder_experiment_params()
            ->set_variation_character_types(
                mozc::commands::DecoderExperimentParams::SVS_JAPANESE);
        eval(set);
      }
    }
    {
      Input on;
      on.set_type(Input::SEND_KEY);
      on.mutable_key()->set_special_key(KeyEvent::ON);
      eval(on);
    }
  };
  start_session();
  const int interval = absl::GetFlag(FLAGS_key_interval_ms);
  // {ZT<n>} ... {ZW}: when the config was sent, and the models put in use
  // before.
  std::chrono::steady_clock::time_point config_sent;
  uint64_t installs_before = 0;
  auto refresh = [&] {
    Input input;
    input.set_type(Input::SEND_COMMAND);
    input.mutable_command()->set_type(SessionCommand::REFRESH_SUGGESTION);
    return eval(input);
  };
  for (size_t w = 1; w < words.size(); ++w) {
    const std::string word = words[w];
    for (size_t pos = 0; pos < word.size(); ++pos) {
      const char ch = word[pos];
      Input input;
      std::string label(1, ch);
      if (ch == '[') {
        const size_t close = word.find(']', pos);
        input.set_type(Input::SEND_COMMAND);
        input.mutable_command()->set_type(SessionCommand::INSERT_SPOKEN_TEXT);
        input.mutable_command()->set_text(
            word.substr(pos + 1, close - pos - 1));
        const Output out = eval(input);
        std::cout << "  spoken [" << input.command().text() << "] preedit=["
                  << Preedit(out, "") << "]\n";
        pos = close == std::string::npos ? word.size() : close;
        continue;
      }
      input.set_type(Input::SEND_KEY);
      KeyEvent* k = input.mutable_key();
      if (ch == '<') {
        k->set_special_key(KeyEvent::BACKSPACE);
      } else if (ch == '{') {
        const size_t close = word.find('}', pos);
        std::string name = word.substr(pos + 1, close - pos - 1);
        label = name;
        pos = close;
        if (name == "RF") {
          std::cout << "  key 'RF' preedit=[" << Preedit(refresh(), "|")
                    << "]\n";
          continue;
        }
        if (name == "X") {
          // Each sentence on its own: a new session and context, nothing
          // learned from the earlier ones.
          context.set_preceding_text(absl::GetFlag(FLAGS_context));
          if (!server) {
            Input del;
            del.set_type(Input::DELETE_SESSION);
            eval(del);
            id = 0;
            for (const Input::CommandType type :
                 {Input::CLEAR_USER_HISTORY, Input::CLEAR_USER_PREDICTION}) {
              Input clear;
              clear.set_type(type);
              eval(clear);
            }
          }
          start_session();
          std::cout << "  key 'X' reset\n";
          continue;
        }
        if (name == "W") {  // wait --key_interval_ms, then refresh
          std::this_thread::sleep_for(std::chrono::milliseconds(interval));
          std::cout << "  key 'W' preedit=[" << Preedit(refresh(), "|")
                    << "]\n";
          continue;
        }
        // The settings dialog's OK in process: {ZT<n>} zenz_threads=n,
        // {ZON} / {ZOFF} the zenz use switch (SET_CONFIG, the config
        // file written in --profile); {ZW} waits for the engine to switch
        // to the model built for it (the keys between are served by the
        // old one) and tells how long it took from the config.
        if (!server && (absl::StartsWith(name, "ZT") || name == "ZON" ||
                        name == "ZOFF")) {
          mozc::config::Config config =
              mozc::config::ConfigHandler::GetCopiedConfig();
          auto* zen = config.mutable_zen_config();
          if (name == "ZON" || name == "ZOFF") {
            zen->set_zenz(name == "ZON");
          } else {
            zen->set_zenz_threads(std::atoi(name.c_str() + 2));
          }
          Input set;
          set.set_type(Input::SET_CONFIG);
          *set.mutable_config() = config;
          installs_before = mozc::zen::Zenz()->installs();
          config_sent = std::chrono::steady_clock::now();
          eval(set);
          std::cout << "  key '" << name << "' config sent ("
                    << std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - config_sent)
                           .count()
                    << "ms)\n";
          continue;
        }
        if (!server && name == "ZW") {
          while (mozc::zen::Zenz()->installs() == installs_before &&
                 std::chrono::steady_clock::now() - config_sent <
                     std::chrono::seconds(120)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
          }
          std::cout << "  key 'ZW' zenz switched "
                    << std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - config_sent)
                           .count()
                    << "ms after the config (available="
                    << mozc::zen::Zenz()->IsAvailable() << ")\n";
          continue;
        }
        if (name.size() == 2 && name[0] == 'S' && name != "SP") {
          k->add_modifier_keys(KeyEvent::SHIFT);
          name = name.substr(1);
        }
        if (name.size() >= 2 && name[0] == 'C') {
          k->add_modifier_keys(KeyEvent::CTRL);
          name = name.substr(1);
        }
        if (name == "L") k->set_special_key(KeyEvent::LEFT);
        else if (name == "R") k->set_special_key(KeyEvent::RIGHT);
        else if (name == "E") k->set_special_key(KeyEvent::ENTER);
        else if (name == "SP") k->set_special_key(KeyEvent::SPACE);
        else if (name == "H") k->set_special_key(KeyEvent::HOME);
        else if (name == "D") k->set_special_key(KeyEvent::DEL);
        else if (name == "T") k->set_special_key(KeyEvent::TAB);
        else if (name == "ESC") k->set_special_key(KeyEvent::ESCAPE);
        else if (name.size() >= 2 && name[0] == 'F' &&
                 name.find_first_not_of("0123456789", 1) == std::string::npos &&
                 std::atoi(name.c_str() + 1) >= 1 &&
                 std::atoi(name.c_str() + 1) <= 12) {
          k->set_special_key(static_cast<KeyEvent::SpecialKey>(
              KeyEvent::F1 + std::atoi(name.c_str() + 1) - 1));
        }
      } else {
        k->set_key_code(ch);
      }
      const auto t0 = std::chrono::steady_clock::now();
      const Output out = eval(input);
      const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - t0)
                          .count();
      std::cout << "  key '" << label << "' " << ms << "ms preedit=["
                << Preedit(out, "|") << "]";
      if (out.has_candidate_window()) {
        // The candidate window and its category (CONVERSION, PREDICTION
        // or SUGGESTION).
        std::cout << " candidates="
                  << mozc::commands::Category_Name(
                         out.candidate_window().category())
                  << "(" << out.candidate_window().size() << ")";
        {
          // The first ones, the focused one marked (the suggestions shown
          // while typing too: they are the list Tab goes on from).
          std::cout << " [";
          for (const auto& c : out.candidate_window().candidate()) {
            if (c.index() >= 6) break;
            std::cout << (c.index() == out.candidate_window().focused_index()
                              ? "*"
                              : "")
                      << c.value() << " ";
          }
          std::cout << "]";
        }
        if (out.candidate_window().footer().has_label()) {
          std::cout << " footer=[" << out.candidate_window().footer().label()
                    << "]";
        }
      }
      if (out.has_result()) {
        std::cout << " committed=[" << out.result().value() << "]";
      }
      std::cout << "\n";
      if (server || absl::GetFlag(FLAGS_poll)) {
        Output now = out;
        int asked = 0;
        while (now.has_refresh_after_ms() && asked < 200) {
          std::this_thread::sleep_for(
              std::chrono::milliseconds(now.refresh_after_ms()));
          now = refresh();
          ++asked;
        }
        if (asked > 0) {
          std::cout << "    refreshed x" << asked << " preedit=["
                    << Preedit(now, "") << "]\n";
        }
      } else if (interval > 0) {
        // Every background result within the interval, with the time since
        // the key (a decode, then e.g. the user word comparisons).
        const auto deadline = t0 + std::chrono::milliseconds(interval);
        std::unique_lock<std::mutex> lock(mu);
        int seen = updates;
        while (cv.wait_until(lock, deadline, [&] { return updates > seen; })) {
          seen = updates;
          lock.unlock();
          const auto since =
              std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - t0)
                  .count();
          const Output refreshed = refresh();
          std::cout << "    refreshed +" << since << "ms preedit=["
                    << Preedit(refreshed, "") << "]";
          if (refreshed.has_candidate_window()) {
            // What is on screen after the background result: the list Tab
            // goes on from.
            std::cout << " candidates="
                      << mozc::commands::Category_Name(
                             refreshed.candidate_window().category())
                      << "(" << refreshed.candidate_window().size() << ") [";
            for (const auto& c : refreshed.candidate_window().candidate()) {
              if (c.index() >= 6) break;
              std::cout << c.value() << " ";
            }
            std::cout << "]";
          }
          std::cout << "\n";
          lock.lock();
        }
      }
    }
  }
  return 0;
}

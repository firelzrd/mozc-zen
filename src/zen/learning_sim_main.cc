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

// A simulated user of the learning, with the real engine and model in this
// process (no key interval, no process per step): the user types a reading,
// waits for the background conversion, and when what is shown is not what
// they want, corrects it as a person does, then commits. The cases are
// learned in order (the learning pass) and typed again afterwards (the
// recall pass), and the controls, right before the learning, are typed
// again to see that the learning broke nothing.
//
//   learning_sim_main --profile=DIR --cases=CASES [--controls=CONTROLS]
//       [--probes=PROBES] [--strategy=space|blocks] [--passes=N]
//
// The model is MOZC_ZENZ_MODEL's, the data MOZC_ZEN_DATA_DIR's. DIR must be
// a new, empty directory: the learning is written there.
//
// CASES rows (tab separated): left, reading, surface, rest. The user types
// `reading` + `rest` (hiragana) after the text `left`, and wants the part
// of `reading` shown as `surface`; the part of `rest` may be anything. With
// `rest` empty the whole is `surface`. CONTROLS rows: left, reading,
// surface (the whole). PROBES: as CASES, never corrected: what the learning
// of the cases does to other sentences with their words.
//
// Strategies: space, the list of the whole sentence (Space, then Space
// until it is there); blocks, block by block from the first (each block
// not right chosen from its menu), and the list when the blocks do not
// line up with the part wanted.
//
// Per row it prints what was shown and done; at the end the counts.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "base/init_mozc.h"
#include "base/system_util.h"
#include "base/strings/unicode.h"
#include "base/util.h"
#include "composer/key_parser.h"
#include "protocol/commands.pb.h"
#include "session/session_handler.h"
#include "zen/learning/zen_learning.h"
#include "zen/zen_engine.h"
#include "zen/zenz_switcher.h"

ABSL_FLAG(std::string, profile, "", "a new, empty profile directory");
ABSL_FLAG(std::string, cases, "", "the cases (left, reading, surface, rest)");
ABSL_FLAG(std::string, controls, "", "the controls (left, reading, surface)");
ABSL_FLAG(std::string, probes, "",
          "cases not learned, typed before and after (as cases)");
ABSL_FLAG(std::string, strategy, "blocks", "space or blocks");
ABSL_FLAG(int, passes, 1, "how many times the cases are learned");
ABSL_FLAG(std::string, cancel, "esc",
          "how a look is cancelled: esc (the key, until empty) or revert");
ABSL_FLAG(bool, trace, false, "prints what each key shows");
ABSL_FLAG(bool, fast, false,
          "the user corrects at once, not waiting for the background");

namespace {

using ::mozc::commands::Command;
using ::mozc::commands::Input;
using ::mozc::commands::KeyEvent;
using ::mozc::commands::Output;
using ::mozc::commands::Preedit;
using ::mozc::commands::SessionCommand;

struct Case {
  std::string left, reading, surface, rest;
};

std::vector<Case> ReadCases(const std::string& path, const bool controls) {
  std::vector<Case> cases;
  std::ifstream in(path);
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::vector<std::string> f = absl::StrSplit(line, '\t');
    f.resize(4);
    if (f[1].empty() || f[2].empty()) continue;
    cases.push_back({f[0], f[1], f[2], controls ? "" : f[3]});
  }
  return cases;
}

// The keys typing `kana` (hiragana, the long vowel mark and punctuation;
// other characters as they are): Mozc's romaji table.
std::string Romaji(const std::string& kana) {
  static const std::vector<std::pair<std::string, std::string>> kTable = {
      {"きゃ", "kya"}, {"きゅ", "kyu"}, {"きょ", "kyo"}, {"しゃ", "sha"},
      {"しゅ", "shu"}, {"しょ", "sho"}, {"ちゃ", "cha"}, {"ちゅ", "chu"},
      {"ちょ", "cho"}, {"にゃ", "nya"}, {"にゅ", "nyu"}, {"にょ", "nyo"},
      {"ひゃ", "hya"}, {"ひゅ", "hyu"}, {"ひょ", "hyo"}, {"みゃ", "mya"},
      {"みゅ", "myu"}, {"みょ", "myo"}, {"りゃ", "rya"}, {"りゅ", "ryu"},
      {"りょ", "ryo"}, {"ぎゃ", "gya"}, {"ぎゅ", "gyu"}, {"ぎょ", "gyo"},
      {"じゃ", "ja"},  {"じゅ", "ju"},  {"じょ", "jo"},  {"びゃ", "bya"},
      {"びゅ", "byu"}, {"びょ", "byo"}, {"ぴゃ", "pya"}, {"ぴゅ", "pyu"},
      {"ぴょ", "pyo"}, {"ぢゃ", "dya"}, {"ぢゅ", "dyu"}, {"ぢょ", "dyo"},
      {"しぇ", "she"}, {"ちぇ", "che"}, {"じぇ", "je"},  {"てぃ", "thi"},
      {"でぃ", "dhi"}, {"ふぁ", "fa"},  {"ふぃ", "fi"},  {"ふぇ", "fe"},
      {"ふぉ", "fo"},  {"うぃ", "wi"},  {"うぇ", "we"},  {"うぉ", "who"},
      {"ゔぁ", "va"},  {"ゔぃ", "vi"},  {"ゔぇ", "ve"},  {"ゔぉ", "vo"},
      {"どぅ", "dwu"}, {"とぅ", "twu"},
      {"あ", "a"},   {"い", "i"},   {"う", "u"},   {"え", "e"},   {"お", "o"},
      {"か", "ka"},  {"き", "ki"},  {"く", "ku"},  {"け", "ke"},  {"こ", "ko"},
      {"さ", "sa"},  {"し", "shi"}, {"す", "su"},  {"せ", "se"},  {"そ", "so"},
      {"た", "ta"},  {"ち", "chi"}, {"つ", "tsu"}, {"て", "te"},  {"と", "to"},
      {"な", "na"},  {"に", "ni"},  {"ぬ", "nu"},  {"ね", "ne"},  {"の", "no"},
      {"は", "ha"},  {"ひ", "hi"},  {"ふ", "fu"},  {"へ", "he"},  {"ほ", "ho"},
      {"ま", "ma"},  {"み", "mi"},  {"む", "mu"},  {"め", "me"},  {"も", "mo"},
      {"や", "ya"},  {"ゆ", "yu"},  {"よ", "yo"},  {"ら", "ra"},  {"り", "ri"},
      {"る", "ru"},  {"れ", "re"},  {"ろ", "ro"},  {"わ", "wa"},  {"を", "wo"},
      {"ん", "nn"},  {"が", "ga"},  {"ぎ", "gi"},  {"ぐ", "gu"},  {"げ", "ge"},
      {"ご", "go"},  {"ざ", "za"},  {"じ", "ji"},  {"ず", "zu"},  {"ぜ", "ze"},
      {"ぞ", "zo"},  {"だ", "da"},  {"ぢ", "di"},  {"づ", "du"},  {"で", "de"},
      {"ど", "do"},  {"ば", "ba"},  {"び", "bi"},  {"ぶ", "bu"},  {"べ", "be"},
      {"ぼ", "bo"},  {"ぱ", "pa"},  {"ぴ", "pi"},  {"ぷ", "pu"},  {"ぺ", "pe"},
      {"ぽ", "po"},  {"ゔ", "vu"},  {"ゐ", "wyi"}, {"ゑ", "wye"},
      {"ぁ", "xa"},  {"ぃ", "xi"},  {"ぅ", "xu"},  {"ぇ", "xe"},  {"ぉ", "xo"},
      {"ゃ", "xya"}, {"ゅ", "xyu"}, {"ょ", "xyo"}, {"ゎ", "xwa"},
      {"ー", "-"},   {"、", ","},   {"。", "."},   {"！", "!"},   {"？", "?"},
      {"「", "["},   {"」", "]"},   {"・", "/"},   {"〜", "~"},
  };
  std::string out;
  size_t i = 0;
  bool sokuon = false;
  while (i < kana.size()) {
    const absl::string_view rest = absl::string_view(kana).substr(i);
    if (absl::StartsWith(rest, "っ")) {
      if (sokuon) out += "xtu";
      sokuon = true;
      i += std::string("っ").size();
      continue;
    }
    bool found = false;
    for (const auto& [k, r] : kTable) {
      if (!absl::StartsWith(rest, k)) continue;
      if (sokuon) {
        out += (r[0] == 'a' || r[0] == 'i' || r[0] == 'u' || r[0] == 'e' ||
                r[0] == 'o' || r[0] == 'n' || r[0] == '-' || r[0] == ',' ||
                r[0] == '.' || r[0] == 'x')
                   ? std::string("xtu")
                   : std::string(1, r[0] == 'c' ? 't' : r[0]);
        sokuon = false;
      }
      out += r;
      i += k.size();
      found = true;
      break;
    }
    if (found) continue;
    if (sokuon) out += "xtu";
    sokuon = false;
    // Anything else, one character as it is.
    const size_t len = mozc::strings::OneCharLen(kana.c_str() + i);
    out += kana.substr(i, len);
    i += len;
  }
  if (sokuon) out += "xtu";
  return out;
}

// What is shown as the text (not the completion offered after it).
std::string Shown(const Output& out) {
  std::string s;
  for (const auto& seg : out.preedit().segment()) {
    if (seg.annotation() == Preedit::Segment::COMPLETION) continue;
    s += seg.value();
  }
  return s;
}

class User {
 public:
  explicit User(mozc::SessionHandler* handler) : handler_(handler) {
    if (mozc::zen::ZenzSwitcher* zenz = mozc::zen::Zenz(); zenz != nullptr) {
      zenz->SetUpdateCallback([this] { updates_.fetch_add(1); });
    }
    Input create;
    create.set_type(Input::CREATE_SESSION);
    Eval(create);
    Key("ON");
  }

  Output Eval(Input input) {
    Command command;
    input.set_id(id_);
    *command.mutable_input() = std::move(input);
    command.mutable_input()->mutable_context()->set_preceding_text(left_);
    handler_->EvalCommand(&command);
    if (command.output().has_id()) id_ = command.output().id();
    if (command.output().has_result()) {
      left_ += command.output().result().value();
      committed_ = command.output().result().value();
    }
    return command.output();
  }

  // A key by its name (KeyParser), then the background waited for.
  Output Key(absl::string_view name) {
    Input input;
    input.set_type(Input::SEND_KEY);
    mozc::KeyParser::ParseKey(name, input.mutable_key());
    return Idle(Eval(std::move(input)));
  }

  Output Send(SessionCommand::CommandType type) {
    Input input;
    input.set_type(Input::SEND_COMMAND);
    input.mutable_command()->set_type(type);
    return Eval(std::move(input));
  }

  // Until what is shown no longer changes by itself: as fcitx5, called
  // back when the model has a result (ZenzSwitcher's update callback), and
  // as the server's clients, asked again while the output says so; settled
  // when neither came for kQuietMs.
  Output Idle(Output out) {
    static constexpr int kQuietMs = 60;
    std::string last = Shown(out);
    int quiet = 0;
    for (int i = 0; i < 20000 && quiet < kQuietMs; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      const int updates = updates_.load();
      if (updates != seen_ || out.has_refresh_after_ms()) {
        seen_ = updates;
        quiet = 0;
        out = Send(SessionCommand::REFRESH_SUGGESTION);
        if (absl::GetFlag(FLAGS_trace) && Shown(out) != last) {
          last = Shown(out);
          std::cerr << "  refresh " << i << "ms [" << last << "]\n";
        }
      } else {
        ++quiet;
      }
    }
    return out;
  }

  Output Type(const std::string& kana, const bool wait = true) {
    Output out;
    for (const char c : Romaji(kana)) {
      Input input;
      input.set_type(Input::SEND_KEY);
      input.mutable_key()->set_key_code(static_cast<unsigned char>(c));
      out = Eval(std::move(input));
      if (absl::GetFlag(FLAGS_trace)) {
        std::cerr << "  key " << c << " [" << Shown(out) << "]\n";
      }
    }
    if (!wait) return out;
    out = Idle(out);
    if (absl::GetFlag(FLAGS_trace)) {
      std::cerr << "  idle [" << Shown(out) << "] list";
      for (const auto& c : out.candidate_window().candidate()) {
        if (c.index() >= 4) break;
        std::cerr << " " << c.value();
      }
      std::cerr << " category=" << out.candidate_window().category() << "\n";
    }
    return out;
  }

  // A new text after `left`; the learning's background done first.
  void Begin(const std::string& left) {
    if (mozc::zen::ZenzSwitcher* zenz = mozc::zen::Zenz();
        zenz != nullptr && zenz->learning() != nullptr) {
      zenz->learning()->WaitForBackground();
    }
    left_ = left;
    committed_.clear();
  }
  void Cancel() {
    if (absl::GetFlag(FLAGS_cancel) == "revert") {
      Send(SessionCommand::REVERT);
      return;
    }
    for (int i = 0; i < 4 && Key("Escape").has_preedit(); ++i) {
    }
  }
  const std::string& committed() const { return committed_; }

 private:
  mozc::SessionHandler* handler_;
  std::atomic<int> updates_{0};
  int seen_ = 0;
  uint64_t id_ = 0;
  std::string left_;
  std::string committed_;
};

// Whether `shown` is what the case wants.
bool Wanted(const Case& c, const std::string& shown) {
  return c.rest.empty() ? shown == c.surface
                        : absl::StartsWith(shown, c.surface) &&
                              shown.size() > c.surface.size();
}

enum class Done { kAsShown, kCorrected, kNotFound };

// The list of the whole sentence: Space, then Space until it is there.
Done BySpace(User& user, const Case& c, Output out) {
  out = user.Key("Space");
  const int size = out.candidate_window().size();
  for (int i = 0; i < size + 1 && i < 60; ++i) {
    if (Wanted(c, Shown(out))) {
      user.Key("Enter");
      return Done::kCorrected;
    }
    out = user.Key("Space");
  }
  user.Cancel();
  return Done::kNotFound;
}

struct Block {
  std::string reading, value;
  bool highlighted;
};
std::vector<Block> Blocks(const Output& out) {
  std::vector<Block> blocks;
  for (const auto& seg : out.preedit().segment()) {
    if (seg.annotation() == Preedit::Segment::COMPLETION) continue;
    blocks.push_back({seg.key(), seg.value(),
                      seg.annotation() == Preedit::Segment::HIGHLIGHT});
  }
  return blocks;
}

// Block by block from the first: a block that is not right is chosen from
// its menu. The list when the blocks do not line up with what is wanted.
Done ByBlocks(User& user, const Case& c, Output shown) {
  Output out = user.Key("Right");  // the first block
  std::vector<Block> blocks = Blocks(out);
  // The blocks over the reading wanted.
  size_t chars = 0, n = 0;
  const size_t want = mozc::Util::CharsLen(c.reading);
  while (n < blocks.size() && chars < want) {
    chars += mozc::Util::CharsLen(blocks[n].reading);
    ++n;
  }
  if (chars != want) {
    user.Key("End");
    return BySpace(user, c, shown);
  }
  size_t pos = 0;  // in surface (bytes)
  for (size_t i = 0; i < n; ++i) {
    const std::string rest = c.surface.substr(pos);
    const bool last = i + 1 == n;
    auto good = [&](const std::string& v) {
      return last ? v == rest
                  : absl::StartsWith(rest, v) && v.size() < rest.size();
    };
    blocks = Blocks(out);
    std::string value = i < blocks.size() ? blocks[i].value : "";
    if (!good(value)) {
      out = user.Key("Space");  // the menu
      const int size = out.candidate_window().size();
      bool found = false;
      for (int k = 0; k < size + 1 && k < 60; ++k) {
        blocks = Blocks(out);
        value = i < blocks.size() ? blocks[i].value : "";
        if (good(value)) {
          found = true;
          break;
        }
        out = user.Key("Space");
      }
      if (!found) {
        user.Cancel();
        return Done::kNotFound;
      }
    }
    pos += value.size();
    if (!last) out = user.Key("Right");
  }
  out = user.Key("Enter");
  return Wanted(c, user.committed()) ? Done::kCorrected : Done::kNotFound;
}

}  // namespace

int main(int argc, char** argv) {
  absl::ParseCommandLine(argc, argv);
  mozc::InitMozc(argv[0], &argc, &argv);
  const std::string profile = absl::GetFlag(FLAGS_profile);
  if (profile.empty()) {
    std::cerr << "--profile is required (never the real profile)\n";
    return 1;
  }
  mozc::SystemUtil::SetUserProfileDirectory(profile);
  std::unique_ptr<mozc::SessionHandler> handler =
      mozc::zen::CreateZenSessionHandler(/*serve_completions=*/true);
  User user(handler.get());
  const bool blocks = absl::GetFlag(FLAGS_strategy) == "blocks";
  const std::vector<Case> cases = ReadCases(absl::GetFlag(FLAGS_cases), false);
  const std::vector<Case> controls =
      absl::GetFlag(FLAGS_controls).empty()
          ? std::vector<Case>()
          : ReadCases(absl::GetFlag(FLAGS_controls), true);
  // What is shown for `c`, cancelled (nothing committed, nothing learned).
  auto look = [&](const Case& c) {
    user.Begin(c.left);
    const std::string shown = Shown(user.Type(c.reading + c.rest));
    user.Cancel();
    return shown;
  };
  const auto t0 = std::chrono::steady_clock::now();
  std::vector<bool> control_before;
  for (const Case& c : controls) control_before.push_back(Wanted(c, look(c)));
  const std::vector<Case> probes =
      absl::GetFlag(FLAGS_probes).empty()
          ? std::vector<Case>()
          : ReadCases(absl::GetFlag(FLAGS_probes), false);
  std::vector<bool> probe_before;
  for (const Case& c : probes) probe_before.push_back(Wanted(c, look(c)));
  std::vector<bool> before;
  for (const Case& c : cases) before.push_back(Wanted(c, look(c)));

  int corrected = 0, as_shown = 0, not_found = 0;
  for (int pass = 0; pass < absl::GetFlag(FLAGS_passes); ++pass) {
    for (const Case& c : cases) {
      user.Begin(c.left);
      const Output out =
          user.Type(c.reading + c.rest, !absl::GetFlag(FLAGS_fast));
      const std::string shown = Shown(out);
      Done done = Done::kAsShown;
      if (Wanted(c, shown)) {
        user.Key("Enter");
      } else {
        done = blocks ? ByBlocks(user, c, out) : BySpace(user, c, out);
      }
      (done == Done::kAsShown    ? as_shown
       : done == Done::kCorrected ? corrected
                                  : not_found)++;
      std::cout << "learn\t" << pass << "\t" << c.reading << c.rest << "\t"
                << c.surface << "\t" << shown << "\t"
                << (done == Done::kAsShown    ? "as-shown"
                    : done == Done::kCorrected ? "corrected"
                                               : "not-found")
                << "\t" << user.committed() << "\n";
    }
  }

  int recalled = 0, still_wrong = 0, newly_right = 0, newly_wrong = 0;
  for (size_t i = 0; i < cases.size(); ++i) {
    const std::string shown = look(cases[i]);
    const bool ok = Wanted(cases[i], shown);
    recalled += ok;
    still_wrong += !before[i] && !ok;
    newly_right += !before[i] && ok;
    newly_wrong += before[i] && !ok;
    std::cout << "recall\t" << (ok ? "ok" : "wrong") << "\t"
              << (before[i] ? "was-ok" : "was-wrong") << "\t"
              << cases[i].reading << cases[i].rest << "\t" << cases[i].surface
              << "\t" << shown << "\n";
  }
  int probes_right = 0, probes_fixed = 0, probes_broken = 0;
  for (size_t i = 0; i < probes.size(); ++i) {
    const std::string shown = look(probes[i]);
    const bool ok = Wanted(probes[i], shown);
    probes_right += ok;
    probes_fixed += !probe_before[i] && ok;
    probes_broken += probe_before[i] && !ok;
    std::cout << "probe\t" << (ok ? "ok" : "wrong") << "\t"
              << (probe_before[i] ? "was-ok" : "was-wrong") << "\t"
              << probes[i].reading << probes[i].rest << "\t"
              << probes[i].surface << "\t" << shown << "\n";
  }
  int controls_broken = 0, controls_ok = 0;
  for (size_t i = 0; i < controls.size(); ++i) {
    const std::string shown = look(controls[i]);
    const bool ok = Wanted(controls[i], shown);
    controls_ok += control_before[i];
    controls_broken += control_before[i] && !ok;
    if (control_before[i] && !ok) {
      std::cout << "broken\t" << controls[i].reading << "\t"
                << controls[i].surface << "\t" << shown << "\n";
    }
  }
  const double seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - t0)
          .count();
  int right_before = 0;
  for (const bool b : before) right_before += b;
  std::cout << "summary\tcases " << cases.size() << "\tright before "
            << right_before << "\tlearning: "
            << corrected << " corrected, " << as_shown << " as shown, "
            << not_found << " not found\trecall: " << recalled << " right, "
            << newly_right << " fixed, " << still_wrong << " still wrong, "
            << newly_wrong << " broken\tprobes: " << probes_right << " of "
            << probes.size() << " right, " << probes_fixed << " fixed, "
            << probes_broken << " broken\tcontrols: " << controls_broken
            << " of " << controls_ok << " broken\t" << seconds << " s\n";
  return 0;
}

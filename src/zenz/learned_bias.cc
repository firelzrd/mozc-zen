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

#include "zenz/learned_bias.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "base/util.h"
#include "zenz/learning_policy.h"
#include "zenz/reading_alignment.h"

namespace mozc::zenz {
namespace {

// `s` with its complete katakana characters as hiragana (the same bytes
// long; an incomplete character at the end is left).
std::string HiraganaFolded(absl::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size();) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    // U+30A1..U+30F6 are E3 82 A1..E3 83 B6: three bytes.
    if (c == 0xE3 && i + 2 < s.size()) {
      const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
      const unsigned char c2 = static_cast<unsigned char>(s[i + 2]);
      char32_t cp = 0x3000 | ((c1 & 0x3F) << 6) | (c2 & 0x3F);
      if (cp >= 0x30A1 && cp <= 0x30F6) {
        cp -= 0x60;
        out.push_back(static_cast<char>(0xE3));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        i += 3;
        continue;
      }
    }
    out.push_back(s[i]);
    ++i;
  }
  return out;
}

std::vector<char32_t> HiraganaCodepoints(absl::string_view s) {
  std::vector<char32_t> out;
  while (!s.empty()) {
    size_t len = 0;
    char32_t c = Util::Utf8ToCodepoint(s, &len);
    if (c >= 0x30A1 && c <= 0x30F6) c -= 0x60;  // katakana -> hiragana
    out.push_back(c);
    s.remove_prefix(len > 0 ? len : 1);
  }
  return out;
}

bool EndsWith(absl::string_view text, absl::string_view suffix) {
  return text.size() >= suffix.size() &&
         text.substr(text.size() - suffix.size()) == suffix;
}

// Drops the model's tag characters (U+EE00 .. U+EEFF).
std::string WithoutTags(absl::string_view s) {
  std::string out;
  while (!s.empty()) {
    size_t len = 0;
    const char32_t c = Util::Utf8ToCodepoint(s, &len);
    len = len > 0 ? len : 1;
    if (c < 0xEE00 || c > 0xEEFF) out.append(s.substr(0, len));
    s.remove_prefix(len);
  }
  return out;
}

// The function words (§5: a right context made of them only does not
// count; §2: a correction leaves them out at its end): a closed list of readings, the particles and the auxiliaries
// and forms of する that follow a word, matched as a whole sequence
// (IsFunctionWordsOnly). It is part of the strength policy and changes
// with it.
constexpr absl::string_view kFunctionWords[] = {
    // particles
    "が", "を", "に", "は", "へ", "と", "で", "や", "の", "も", "か", "ね",
    "よ", "な", "から", "まで", "より",
    // the copula and auxiliaries
    "だ", "だった", "です", "でした", "ます", "ました", "ません", "た", "て",
    "ない",
    // する
    "する", "した", "して", "します", "しました",
};

}  // namespace

bool IsFunctionWordsOnly(absl::string_view reading) {
  if (reading.empty()) return false;
  // ok[i]: reading[0, i) is a sequence of function words.
  std::vector<bool> ok(reading.size() + 1, false);
  ok[0] = true;
  for (size_t i = 0; i < reading.size(); ++i) {
    if (!ok[i]) continue;
    for (const absl::string_view w : kFunctionWords) {
      if (reading.substr(i, w.size()) == w) ok[i + w.size()] = true;
    }
  }
  return ok[reading.size()];
}

namespace {
uint32_t HashGram(const char32_t* c) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < learning_policy::kGramChars; ++i) {
    h ^= static_cast<uint32_t>(c[i]);
    h *= 16777619u;
  }
  return h;
}

// The hashes of the grams (learning_policy::kGramChars characters) of `r`
// that are not made of function words, none of them over a position marked
// in `cut`.
std::vector<uint32_t> GramHashes(const std::vector<char32_t>& r,
                                    const std::vector<bool>& cut) {
  constexpr size_t kN = learning_policy::kGramChars;
  std::vector<uint32_t> out;
  for (size_t i = 0; i + kN <= r.size(); ++i) {
    if (std::any_of(cut.begin() + i, cut.begin() + i + kN,
                    [](bool b) { return b; })) {
      continue;
    }
    std::string gram;
    for (size_t k = 0; k < kN; ++k) {
      Util::CodepointToUtf8Append(r[i + k], &gram);
    }
    if (IsFunctionWordsOnly(gram)) continue;
    out.push_back(HashGram(r.data() + i));
  }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}
}  // namespace

std::vector<uint32_t> ReadingGrams(absl::string_view reading,
                                   absl::string_view own, size_t limit) {
  const std::vector<char32_t> r = HiraganaCodepoints(reading);
  const std::vector<char32_t> o = HiraganaCodepoints(own);
  // Where the unit's own reading stands, none of its positions is in a
  // gram, nor is any that crosses its edge: what the sentence has beside
  // the unit is the same for any reading that stands there.
  std::vector<bool> cut(r.size(), false);
  if (!o.empty()) {
    for (size_t i = 0; i + o.size() <= r.size(); ++i) {
      if (std::equal(o.begin(), o.end(), r.begin() + i)) {
        std::fill(cut.begin() + i, cut.begin() + i + o.size(), true);
      }
    }
  }
  std::vector<uint32_t> all = GramHashes(r, cut);
  if (limit > 0 && all.size() > limit) all.resize(limit);
  return all;
}

size_t SharedWords(const std::vector<uint32_t>& a,
                   const std::vector<uint32_t>& b) {
  size_t n = 0;
  for (size_t i = 0, j = 0; i < a.size() && j < b.size();) {
    if (a[i] < b[j]) {
      ++i;
    } else if (b[j] < a[i]) {
      ++j;
    } else {
      ++n;
      ++i;
      ++j;
    }
  }
  return n;
}

double StrengthPolicy(const LearnedEntry& entry,
                      absl::Span<const ContextMatch> matches, uint64_t model) {
  // How well a context matches sets the weight of the least push
  // (learning_policy::Bonus), until the context tree reads the evidence by
  // the longest match: both (or two to the left) > left > right only >
  // none.
  constexpr double kBoth = 1.33;  // left and right, or two to the left
  constexpr double kLeft = 1.0;
  constexpr double kRightOnly = 0.67;
  constexpr double kWordsOnly = 1.33;  // the words of the sentence match
  // No context matches: by kind; for kHomophone, a surface committed after
  // this many different left contexts is a preference regardless of the
  // context, with kNonePromoted.
  constexpr double kNoneAnyContext = 1.0;  // kName, kDictionary, kOrthographic
  constexpr double kNoneContextBound = 0.0;  // kHomophone
  constexpr double kNonePromoted = 0.33;
  constexpr size_t kPromotingLefts = 2;

  double none = kNoneContextBound;
  switch (entry.kind) {
    case LearnedKind::kName:
    case LearnedKind::kDictionary:
    case LearnedKind::kOrthographic:
      none = kNoneAnyContext;
      break;
    case LearnedKind::kHomophone: {
      std::vector<absl::string_view> lefts;
      for (const LearnedContext& c : entry.contexts) {
        if (!c.left.empty() &&
            std::find(lefts.begin(), lefts.end(), c.left) == lefts.end()) {
          lefts.push_back(c.left);
        }
      }
      if (lefts.size() >= kPromotingLefts) none = kNonePromoted;
      break;
    }
  }

  // The best match: both (or two to the left) > left > right only > none.
  // A right context of function words only does not count. Of the contexts
  // that match best, the one with the most wins (then the larger gap, with
  // `model`) gives the evidence.
  enum Level { kNoMatch, kWords, kRight, kLeftMatch, kBothMatch };
  Level best = kNoMatch;
  int best_context = -1;
  uint32_t best_shared = 0;
  auto gap_of = [&](const LearnedContext& c) {
    return model != 0 && c.gap_model == model ? std::max(c.gap, 0.0) : 0.0;
  };
  Evidence none_evidence;  // the whole entry's: the sum of its contexts'
  for (size_t i = 0; i < matches.size() && i < entry.contexts.size(); ++i) {
    const LearnedContext& c = entry.contexts[i];
    none_evidence.wins += c.count;
    none_evidence.losses += c.losses;
    const ContextMatch& m = matches[i];
    const bool right = m.right && !IsFunctionWordsOnly(c.right);
    // A context that matches by its words alone (the context tree): the
    // input has enough of the words of the sentence it was made in, or it
    // has some of them and the contexts that say otherwise (as many losses
    // as wins) have fewer: the words tell this context from them.
    // An entry that holds in any context anyway (a name, a dictionary
    // word, an orthographic variant) loses nothing to a chance match: one
    // shared word lets it use the gap of its context. A homophone, bound to
    // its context, needs kMinSharedWords of them (zenz_learning.md 10.9).
    const uint32_t min_shared =
        none >= kNoneAnyContext ? 1 : learning_policy::kMinSharedWords;
    bool words = m.shared_words >= min_shared;
    if (!words && m.shared_words > 0 && c.count > c.losses) {
      for (size_t j = 0; j < matches.size() && j < entry.contexts.size();
           ++j) {
        const LearnedContext& other = entry.contexts[j];
        if (other.losses >= other.count && !other.words.empty() &&
            matches[j].shared_words < m.shared_words) {
          words = true;
        }
      }
    }
    const Level level = (m.left && right) || m.left2 ? kBothMatch
                        : m.left                     ? kLeftMatch
                        : right                      ? kRight
                        : words                      ? kWords
                                                     : kNoMatch;
    if (level == kNoMatch) continue;
    if (level > best) {
      best = level;
      best_context = static_cast<int>(i);
      best_shared = m.shared_words;
    } else if (level == best) {
      // The more words it shares, the more specific the context is that
      // matches (the same left and right made in another sentence: the
      // sentence that the input is like decides); then the more wins.
      const LearnedContext& b = entry.contexts[best_context];
      if (m.shared_words > best_shared ||
          (m.shared_words == best_shared &&
           (c.count > b.count ||
            (c.count == b.count && gap_of(c) > gap_of(b))))) {
        best_context = static_cast<int>(i);
        best_shared = m.shared_words;
      }
    }
  }
  // An entry is a correction made at least once.
  none_evidence.wins = std::clamp<uint32_t>(none_evidence.wins, 1,
                                            learning_policy::kMaxCount);
  none_evidence.losses =
      std::min(none_evidence.losses, learning_policy::kMaxCount);
  double matched = 0.0;
  switch (best) {
    case kBothMatch:
      matched = kBoth;
      break;
    case kLeftMatch:
      matched = kLeft;
      break;
    case kWords:
      matched = kWordsOnly;
      break;
    case kRight:
      matched = kRightOnly;
      break;
    case kNoMatch:
      break;
  }
  const double weight = std::max(none, matched);
  if (best != kNoMatch) {
    // A matching context never weakens an entry by its weight, and it is
    // learned at once (as Mozc's learning): its evidence is its own.
    const LearnedContext& c = entry.contexts[best_context];
    return learning_policy::Bonus({c.count, c.losses}, gap_of(c), weight);
  }
  // No context matches (an entry that holds in any context): the gap of
  // the correction is of another context, so none is used; the evidence is
  // all the wins and losses of the entry's contexts (the whole of what is
  // known of it, as the root of the contexts).
  return learning_policy::Bonus(none_evidence, 0.0, weight);
}

namespace {
std::atomic<double> g_right_weight{1.5};
std::atomic<double> g_left_weight{1.0};
std::atomic<double> g_word_weight{0.5};

bool IsEndPunctuation(char32_t c) {
  switch (c) {
    case U'、': case U'。': case U'，': case U'．': case U'！': case U'？':
    case U'!': case U'?': case U',': case U'.': case U'…': case U'」':
      return true;
    default:
      return false;
  }
}

// The score of `entry`'s best context where it ends at the reading's `rest`
// (hiragana code points after it) and `text` is the text before.
double ConflictScore(const LearnedEntry& entry, absl::string_view text,
                     const std::vector<char32_t>& rest,
                     const std::vector<uint32_t>& grams) {
  const double wr = g_right_weight.load();
  const double wl = g_left_weight.load();
  const double ww = g_word_weight.load();
  const bool at_end = std::all_of(rest.begin(), rest.end(), IsEndPunctuation);
  double best = 0.0;
  for (const LearnedContext& c : entry.contexts) {
    if (c.count == 0) continue;  // only losses were seen there: no claim
    double right = 0.0;
    if (c.right_end) {
      right = at_end ? 1.0 : 0.0;
    } else if (!c.right.empty()) {
      const std::vector<char32_t> r = HiraganaCodepoints(c.right);
      size_t n = 0;
      while (n < r.size() && n < rest.size() && r[n] == rest[n]) ++n;
      right = static_cast<double>(n);
    }
    double left = 0.0;
    if (!c.left.empty() && EndsWith(text, c.left)) {
      left = static_cast<double>(Util::CharsLen(c.left));
      if (!c.left2.empty() &&
          EndsWith(text.substr(0, text.size() - c.left.size()), c.left2)) {
        left += static_cast<double>(Util::CharsLen(c.left2));
      }
    }
    const double words =
        c.words.empty() ? 0.0
                        : static_cast<double>(SharedWords(c.words, grams));
    best = std::max(best, wr * right + wl * left + ww * words);
  }
  return best;
}
}  // namespace

void SetConflictScoring(const ConflictScoring& s) {
  g_right_weight = s.right_weight;
  g_left_weight = s.left_weight;
  g_word_weight = s.word_weight;
}

const std::vector<std::pair<std::string, zen::form::FormRecord>>*
LearnedBias::FormsForReading(absl::string_view reading) const {
  const auto it = forms_.find(reading);
  return it == forms_.end() ? nullptr : &it->second;
}

const zen::form::FormRecord* LearnedBias::FormsOf(
    absl::string_view reading, absl::string_view text) const {
  const auto* texts = FormsForReading(reading);
  if (texts == nullptr) return nullptr;
  for (auto it = texts->rbegin(); it != texts->rend(); ++it) {
    if (it->first == text) return &it->second;
  }
  return nullptr;
}

LearnedBias::LearnedBias(std::vector<LearnedEntry> entries,
                         std::vector<LearnedForm> forms)
    : entries_(std::move(entries)) {
  // Later entries are more recent: they replace the earlier ones.
  for (LearnedForm& form : forms) {
    auto& texts = forms_[form.reading];
    std::erase_if(texts, [&](const auto& t) { return t.first == form.text; });
    texts.emplace_back(std::move(form.text), std::move(form.forms));
  }
  readings_.reserve(entries_.size());
  for (size_t e = 0; e < entries_.size(); ++e) {
    readings_.push_back(HiraganaCodepoints(entries_[e].reading));
    if (readings_.back().empty() || entries_[e].surface.empty()) continue;
    by_first_[readings_.back()[0]].push_back(static_cast<int>(e));
  }
  conflicts_.resize(entries_.size());
  for (size_t e = 0; e < entries_.size(); ++e) {
    if (entries_[e].original.empty()) continue;
    for (size_t f = e + 1; f < entries_.size(); ++f) {
      if (entries_[f].original.empty() || readings_[f] != readings_[e]) {
        continue;
      }
      if (entries_[f].surface == entries_[e].original ||
          entries_[f].original == entries_[e].surface) {
        conflicts_[e].push_back(static_cast<int>(f));
        conflicts_[f].push_back(static_cast<int>(e));
      }
    }
  }
  // Forced entries that share their reading would each be "always": none
  // of them is forced, all are pushed (§7.5).
  for (size_t e = 0; e < entries_.size(); ++e) {
    if (!entries_[e].forced) continue;
    bool shared = false;
    for (size_t f = e + 1; f < entries_.size(); ++f) {
      if (entries_[f].forced && readings_[f] == readings_[e]) {
        entries_[f].forced = false;
        shared = true;
      }
    }
    if (shared) entries_[e].forced = false;
  }
}

struct LearnedBias::Tracker::Plan {
  struct Start {
    int entry;
    // Per context of the entry: whether the reading after the entry's
    // starts with its `right`.
    std::vector<bool> right;
    // Per context of the entry: how many words of its bag the input's bag
    // has too.
    std::vector<uint32_t> shared;
  };
  // Per reading position: the entries whose reading starts there.
  std::vector<std::vector<Start>> starts;
  std::string hiragana;         // the reading
  std::vector<size_t> offsets;  // its bytes per position (and the end)
  std::vector<uint32_t> grams;  // its bag of words (ReadingGrams)
};

LearnedBias::Tracker::Tracker(std::shared_ptr<const LearnedBias> bias,
                              absl::string_view reading,
                              absl::string_view left_context,
                              absl::Span<const MozcSegment> segments,
                              uint64_t model)
    : bias_(std::move(bias)),
      aligned_(reading),
      text_(WithoutTags(left_context)),
      model_(model) {
  const std::vector<char32_t> r = HiraganaCodepoints(reading);
  auto plan = std::make_shared<Plan>();
  for (const char32_t c : r) {
    plan->offsets.push_back(plan->hiragana.size());
    Util::CodepointToUtf8Append(c, &plan->hiragana);
  }
  plan->offsets.push_back(plan->hiragana.size());
  plan->grams = ReadingGrams(plan->hiragana, "");
  plan->starts.resize(r.size() + 1);
  for (size_t p = 0; p < r.size(); ++p) {
    const auto it = bias_->by_first_.find(r[p]);
    if (it == bias_->by_first_.end()) continue;
    for (const int e : it->second) {
      const std::vector<char32_t>& key = bias_->readings_[e];
      if (p + key.size() > r.size() ||
          !std::equal(key.begin(), key.end(), r.begin() + p)) {
        continue;
      }
      // A user dictionary word: only where Mozc's conversion has a segment
      // of its reading.
      if (bias_->entries_[e].original.empty() &&
          std::none_of(segments.begin(), segments.end(),
                       [&](const MozcSegment& s) {
                         return s.start == p &&
                                HiraganaCodepoints(s.content_key) == key;
                       })) {
        continue;
      }
      const size_t q = p + key.size();
      Plan::Start start{e, {}};
      for (const LearnedContext& c : bias_->entries_[e].contexts) {
        const std::vector<char32_t> right = HiraganaCodepoints(c.right);
        start.right.push_back(
            !right.empty() && q + right.size() <= r.size() &&
            std::equal(right.begin(), right.end(), r.begin() + q));
        start.shared.push_back(
            c.words.empty()
                ? 0
                : static_cast<uint32_t>(SharedWords(c.words, plan->grams)));
      }
      plan->starts[p].push_back(std::move(start));
    }
  }
  plan_ = std::move(plan);
}

AppliedRef LearnedBias::Tracker::AppliedOf(const Match& m) const {
  for (const auto& [entry, unit] : units_) {
    if (entry == m.entry) return unit;
  }
  const LearnedEntry& e = bias_->entries_[m.entry];
  auto unit = std::make_shared<AppliedUnit>();
  unit->reading = e.reading;
  unit->original = e.original;
  unit->surface = e.surface;
  units_.emplace_back(m.entry, unit);
  return unit;
}

bool LearnedBias::Tracker::Written(int entry, size_t start) const {
  // A forced entry is written at each of its starts, any other once.
  const bool forced = bias_->entries_[entry].forced;
  for (const auto& [e, s] : written_) {
    if (e == entry && (!forced || s == start)) return true;
  }
  return false;
}

std::vector<LearnedBias::Tracker::Match> LearnedBias::Tracker::Candidates(
    absl::string_view top) const {
  std::vector<Match> out;
  for (const Match& m : matches_) {
    if (!Written(m.entry, m.start)) out.push_back(m);
  }
  if (!partial_.empty()) return out;  // only at character boundaries
  const absl::string_view text = text_;
  std::vector<ContextMatch> context;
  for (const size_t p : aligned_.Ends()) {
    for (const Plan::Start& s : plan_->starts[p]) {
      if (Written(s.entry, p)) continue;
      bool known = false;
      for (const Match& m : out) known |= m.entry == s.entry && m.written == 0;
      if (known) continue;
      const LearnedEntry& e = bias_->entries_[s.entry];
      // A conflicted entry applies only where its contexts match longer
      // than its rivals' (ties: the newer); else the model decides.
      if (!bias_->conflicts_[s.entry].empty()) {
        const size_t q = p + bias_->readings_[s.entry].size();
        const std::vector<char32_t> rest = HiraganaCodepoints(
            absl::string_view(plan_->hiragana).substr(plan_->offsets[q]));
        const double mine = ConflictScore(e, text, rest, plan_->grams);
        bool wins = mine > 0.0;
        for (const int r : bias_->conflicts_[s.entry]) {
          const double theirs =
              ConflictScore(bias_->entries_[r], text, rest, plan_->grams);
          if (theirs > mine || (theirs == mine && r > s.entry)) wins = false;
        }
        if (!wins) continue;
      }
      // The trigger: such a correction applies only where zenz would write
      // what it corrected (its most probable token begins the original).
      // Katakana and hiragana of one reading are one original (the model
      // writes アギ for あぎ as it wrote あぎ when the user corrected it).
      if (e.triggered &&
          (top.empty() || e.original.empty() ||
           (absl::string_view(e.original).substr(0, top.size()) != top &&
            absl::string_view(HiraganaFolded(e.original))
                    .substr(0, top.size()) != HiraganaFolded(top)))) {
        continue;
      }
      context.clear();
      for (size_t i = 0; i < e.contexts.size(); ++i) {
        const LearnedContext& c = e.contexts[i];
        ContextMatch m;
        // The bare correction (nothing before, nothing after) matches the
        // bare text: nothing before this reading either.
        const bool bare = c.left.empty() && c.right.empty() && c.right_end &&
                          text.empty() && p == 0 &&
                          p + bias_->readings_[s.entry].size() + 1 ==
                              plan_->offsets.size();
        m.left = bare || (!c.left.empty() && EndsWith(text, c.left));
        m.left2 = m.left && !c.left2.empty() &&
                  EndsWith(text.substr(0, text.size() - c.left.size()),
                           c.left2);
        m.right = s.right[i];
        m.shared_words = s.shared[i];
        context.push_back(m);
      }
      const double bonus = StrengthPolicy(e, context, model_);
      if (bonus <= 0.0) continue;
      out.push_back(
          {s.entry, 0, bonus, p, p + bias_->readings_[s.entry].size()});
    }
  }
  return out;
}

std::vector<LearnedBias::Target> LearnedBias::Tracker::Targets(
    absl::string_view top) const {
  std::vector<Target> out;
  for (const Match& m : Candidates(top)) {
    out.push_back(
        {absl::string_view(bias_->entries_[m.entry].surface).substr(m.written),
         m.bonus});
  }
  if (kana_bonus_ > 0.0 && partial_.empty()) {
    out.push_back({absl::string_view(plan_->hiragana)
                       .substr(plan_->offsets[kana_from_]),
                   kana_bonus_});
  }
  return out;
}

void LearnedBias::Tracker::Append(absl::string_view piece,
                                  absl::string_view top) {
  std::vector<Match> next;
  std::vector<size_t> pins;  // the ends of the surfaces this piece completes
  double pin_bonus = 0.0;
  bool pin_kana = false;  // a name or a dictionary word completes here
  AppliedRef piece_applied;  // what wrote this piece, if the bias did
  for (Match m : Candidates(top)) {
    const absl::string_view rest =
        absl::string_view(bias_->entries_[m.entry].surface).substr(m.written);
    // Kept while the surface goes on (one the output left is dropped).
    if (piece.empty() || rest.substr(0, piece.size()) != piece) continue;
    // Written by the bias: it started the surface or goes on with one it
    // started (the model's own choice was another token), or, further in,
    // where the model's own choice was another token than the surface's
    // (the model did not write 漢 of かな漢字変換: it would have gone on
    // with 感), so that the model's confidence is not what its probability
    // says (§6). Tokens the model would have written itself are not.
    if (m.forced || bias_->entries_[m.entry].forced || top.empty() ||
        rest.substr(0, top.size()) != top) {
      if (piece_applied == nullptr) piece_applied = AppliedOf(m);
    }
    if (piece.size() == rest.size()) {  // written to its end
      pins.push_back(m.end);
      pin_bonus = std::max(pin_bonus, m.bonus);
      pin_kana = pin_kana ||
                 bias_->entries_[m.entry].kind == LearnedKind::kName ||
                 bias_->entries_[m.entry].kind == LearnedKind::kDictionary;
      if (!Written(m.entry, m.start)) written_.emplace_back(m.entry, m.start);
      continue;
    }
    // Started here by the bias, not by the model, or a forced entry:
    // written to its end.
    if (m.written == 0 &&
        (bias_->entries_[m.entry].forced || top.empty() ||
         rest.substr(0, top.size()) != top)) {
      m.forced = true;
    }
    m.written += piece.size();
    next.push_back(m);
  }
  matches_ = std::move(next);
  partial_.append(piece.data(), piece.size());
  if (partial_applied_ == nullptr) partial_applied_ = std::move(piece_applied);
  if (!Util::IsValidUtf8(partial_)) return;
  const std::string text = WithoutTags(partial_);
  partial_.clear();
  AppliedRef applied = std::move(partial_applied_);
  partial_applied_ = nullptr;
  if (text.empty()) return;
  applied_chars_.resize(applied_chars_.size() + Util::CharsLen(text), applied);
  aligned_.Append(text);
  text_ += text;
  kana_bonus_ = 0.0;
  if (!pins.empty() && aligned_.Restrict(pins)) {
    pinned_ = true;
    // The reading goes on from the end of the entry's: its kana get the
    // bonus for the next token (歩 then ち of あゆみちゃん, not 美).
    const std::vector<size_t> ends = aligned_.Ends();
    if (ends.size() == 1 && ends[0] < plan_->offsets.size() - 1) {
      kana_from_ = ends[0];
      // Only after a name or a dictionary word, which a kanji may follow
      // wrongly (歩美ちゃん for あゆみちゃん); after a spelling or a
      // homophone the kana would push the next word out of its kanji
      // (いま何時 written いまなんじ, zenz_learning.md §6).
      kana_bonus_ = pin_kana ? pin_bonus : 0.0;
    }
  }
}

absl::string_view LearnedBias::Tracker::Forced() const {
  for (const Match& m : matches_) {
    if (m.forced) {
      return absl::string_view(bias_->entries_[m.entry].surface)
          .substr(m.written);
    }
  }
  // A forced entry starts only at a character boundary, not inside a
  // surface being written.
  if (!partial_.empty() || !matches_.empty()) return {};
  // Only where the output is surely at the word's start: after a kanji
  // that may read more or fewer characters (太 of 太田 for おおた), the
  // word would be forced over what the output means to write (太光瑠 for
  // おおたひかる); there it is only pushed.
  const std::vector<size_t> ends = aligned_.Ends();
  if (ends.size() != 1) return {};
  for (const Plan::Start& s : plan_->starts[ends[0]]) {
    const LearnedEntry& e = bias_->entries_[s.entry];
    if (e.forced && !Written(s.entry, ends[0])) return e.surface;
  }
  return {};
}

bool LearnedBias::Tracker::Fits(absl::string_view piece) const {
  if (!pinned_) return true;
  const std::string bytes = partial_ + std::string(piece);
  if (!Util::IsValidUtf8(bytes)) return true;
  const std::string text = WithoutTags(bytes);
  return text.empty() || aligned_.CanAppend(text);
}

}  // namespace mozc::zenz

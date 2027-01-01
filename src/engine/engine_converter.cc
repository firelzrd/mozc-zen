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

// A class handling the converter on the session layer.

#include "engine/engine_converter.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/string_view.h"
#include "base/port.h"
#include "base/text_normalizer.h"
#include "base/strings/japanese.h"
#include "base/util.h"
#include "base/vlog.h"
#include "composer/composer.h"
#include "engine/voice_segmenter.h"
#include "live/voice_segments.h"
#include "config/config_handler.h"
#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/inner_segment.h"
#include "converter/converter_interface.h"
#include "prediction/result.h"
#include "engine/supplemental_model_interface.h"
#include "converter/converter_util.h"
#include "converter/segments.h"
#include "engine/candidate_list.h"
#include "engine/engine_converter_interface.h"
#include "engine/engine_output.h"
#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "transliteration/transliteration.h"
#include "engine/commit_record_forms.h"
#include "zen/form/form_layer.h"
#include "zenz/reading_alignment.h"

namespace mozc {
namespace engine {
namespace {

// Puts `shown` first in `segment`: the candidate of its value there, or
// `shown` itself.
void MoveOrInsertFirst(Segment* segment, const converter::Candidate& shown) {
  for (size_t i = 0; i < segment->candidates_size(); ++i) {
    if (segment->candidate(i).value == shown.value) {
      if (i != 0) segment->move_candidate(i, 0);
      return;
    }
  }
  *segment->push_front_candidate() = shown;
}

// A writing as it looks: without U+FE0E (VARIATION SELECTOR-15, text
// presentation), which the model may write after a symbol ("↑" U+FE0E) and
// which changes nothing there. U+FE0F (emoji presentation) does, and stays.
std::string AsItLooks(absl::string_view value) {
  return absl::StrReplaceAll(value, {{"\xEF\xB8\x8E", ""}});
}

// Keeps one candidate of each writing of a reading: the first, with the
// description of a later one when it has none (the model's "↑" U+FE0E and
// Mozc's symbol "↑" [矢印(上)] look the same).
void MergeSameWritings(Segment* segment) {
  for (size_t i = 0; i < segment->candidates_size(); ++i) {
    const std::string looks = AsItLooks(segment->candidate(i).value);
    for (size_t j = segment->candidates_size(); j-- > i + 1;) {
      const converter::Candidate& later = segment->candidate(j);
      converter::Candidate* first = segment->mutable_candidate(i);
      if (later.key != first->key || AsItLooks(later.value) != looks) {
        continue;
      }
      if (first->description.empty()) first->description = later.description;
      segment->erase_candidate(j);
    }
  }
}

using ::mozc::commands::Request;
using ::mozc::config::Config;

// Whether a candidate's key is the prediction query. The query has the
// symbols in half-width ("?"), but the user history's keys are as the preedit
// had them ("？"): such a key is the query too, else live conversion would
// show the reading instead of the first candidate (a learned word, then "？"
// typed after it).
bool IsQueryKey(absl::string_view key, absl::string_view query) {
  return key == query ||
         (!key.empty() && japanese::FullWidthAsciiToHalfWidthAscii(key) ==
                              query);
}

// Whether `value` is written in kana or Latin letters only (long vowel
// marks, punctuation and other symbols not counted): such a way of writing
// the reading is F6 to F10's, not one of the list's (candidate_lists.md
// §2.1). Digits and kanji are not.
bool IsKanaOrLatinOnly(absl::string_view value) {
  bool any = false;
  while (!value.empty()) {
    size_t len = 0;
    switch (Util::GetFirstScriptType(value, &len)) {
      case Util::HIRAGANA:
      case Util::KATAKANA:
      case Util::ALPHABET:
        any = true;
        break;
      case Util::UNKNOWN_SCRIPT:
        break;
      default:
        return false;
    }
    if (len == 0) break;
    value.remove_prefix(len);
  }
  return any;
}

absl::string_view GetCandidateShortcuts(
    config::Config::SelectionShortcut selection_shortcut) {
  // Keyboard shortcut for candidates.
  constexpr absl::string_view kShortcut123456789 = "123456789";
  constexpr absl::string_view kShortcutASDFGHJKL = "asdfghjkl";
  constexpr absl::string_view kNoShortcut = "";

  absl::string_view shortcut = kNoShortcut;
  switch (selection_shortcut) {
    case config::Config::SHORTCUT_123456789:
      shortcut = kShortcut123456789;
      break;
    case config::Config::SHORTCUT_ASDFGHJKL:
      shortcut = kShortcutASDFGHJKL;
      break;
    case config::Config::NO_SHORTCUT:
      break;
    default:
      LOG(WARNING) << "Unknown shortcuts type: " << selection_shortcut;
      break;
  }
  return shortcut;
}

// Calculate cursor offset for committed text.
int32_t CalculateCursorOffset(absl::string_view committed_text) {
  // If committed_text is a bracket pair, set the cursor in the middle.
  return Util::IsBracketPairText(committed_text) ? -1 : 0;
}

// Mozc Zen (zenz_learning.md §2): who wrote each character of `value`, the
// supplemental model or not (none was: empty), for a conversion with
// `attributes` and `unwritten` (Candidate::model_unwritten).
std::vector<live::Writer> Writers(absl::string_view value, uint32_t attributes,
                                  const std::vector<bool>& unwritten) {
  if (!(attributes & converter::Attribute::SUPPLEMENTAL_MODEL)) return {};
  const size_t length = Util::CharsLen(value);
  // Of another length: changed since (by a rewriter), not the model's.
  if (!unwritten.empty() && unwritten.size() != length) return {};
  std::vector<live::Writer> writer(length, live::Writer::kModel);
  for (size_t i = 0; i < unwritten.size(); ++i) {
    if (unwritten[i]) writer[i] = live::Writer::kOther;
  }
  return writer;
}

std::vector<live::Writer> Writers(const converter::Candidate& candidate) {
  return Writers(candidate.value, candidate.attributes,
                 candidate.model_unwritten);
}

// The part of `writer` for the characters [begin, begin + length).
std::vector<zenz::AppliedRef> AppliedSlice(
    const std::vector<zenz::AppliedRef>& applied, size_t begin,
    size_t length) {
  if (begin + length > applied.size()) return {};
  return std::vector<zenz::AppliedRef>(applied.begin() + begin,
                                       applied.begin() + begin + length);
}

std::vector<live::Writer> WriterSlice(const std::vector<live::Writer>& writer,
                                      size_t begin, size_t length) {
  if (begin + length > writer.size()) return {};
  return std::vector<live::Writer>(writer.begin() + begin,
                                   writer.begin() + begin + length);
}

// Mozc Zen (voice_segments.md): a part of the composition kept as
// recognized, where the query still has its reading: a block of a voice
// result, or a completion.
struct SpokenUnit {
  size_t start = 0;  // in characters of the query
  std::string reading;
  std::string surface;
  std::string asr;
  live::Origin origin = live::Origin::kSpoken;  // kMachine: a completion
};

std::vector<SpokenUnit> SpokenUnits(const composer::Composer& composer) {
  std::vector<SpokenUnit> units;
  const composer::ComposerData data = composer.CreateComposerData();
  if (data.spoken_spans().empty()) return units;
  const std::vector<std::string> query =
      Util::SplitStringToUtf8Chars(composer.GetQueryForPrediction());
  for (const composer::SpokenSpan& span : data.spoken_spans()) {
    std::vector<live::VoiceSegment> segments = span.segments;
    if (segments.empty()) {
      segments.push_back({span.reading, span.value, span.value});
    }
    size_t at = span.start;
    for (const live::VoiceSegment& segment : segments) {
      const size_t length = Util::CharsLen(segment.reading);
      std::string here;
      for (size_t i = at; i < at + length && i < query.size(); ++i) {
        here += query[i];
      }
      if (here != segment.reading) break;  // edited since
      live::Origin origin = live::Origin::kMachine;
      if (span.source == composer::SpokenSpan::Source::kVoice) {
        origin = segment.kind == live::VoiceSegment::Kind::kWord
                     ? live::Origin::kWord
                     : live::Origin::kSpoken;
      }
      units.push_back(
          {at, segment.reading, segment.surface, segment.asr, origin});
      at += length;
    }
  }
  return units;
}

// The spans of a voice result's blocks as such: origin, the text as
// recognized and who wrote them (voice_segments.md §5 ④). `spans` are over
// the query's characters from its start.
void MarkSpoken(const std::vector<SpokenUnit>& units,
                std::vector<live::Span>& spans) {
  size_t pos = 0;
  for (live::Span& span : spans) {
    const size_t start = pos;
    pos += Util::CharsLen(span.reading);
    for (const SpokenUnit& unit : units) {
      if (unit.start != start || unit.reading != span.reading ||
          unit.surface != span.display ||
          unit.origin == live::Origin::kMachine) {
        continue;
      }
      span.origin = unit.origin;
      span.asr = unit.asr;
      span.writer.assign(Util::CharsLen(span.display),
                         unit.origin == live::Origin::kWord
                             ? live::Writer::kWord
                             : live::Writer::kAsr);
    }
  }
}

// Whether `spans` show each of `fixed` as it is.
bool ShowsFixed(const std::vector<live::Span>& spans,
                const std::vector<live::FixedSpan>& fixed) {
  for (const live::FixedSpan& f : fixed) {
    const size_t end = f.start + Util::CharsLen(f.reading);
    std::string display;
    size_t pos = 0;
    bool begins = false, ends = false;
    for (const live::Span& span : spans) {
      const size_t b = pos;
      pos += Util::CharsLen(span.reading);
      begins = begins || b == f.start;
      ends = ends || pos == end;
      if (b >= f.start && pos <= end) display += span.display;
    }
    if (!begins || !ends || display != f.display) return false;
  }
  return true;
}

// `candidate` as the spans of `key`, its reading: its inner segments where
// they make it up, else one.
std::vector<CommitRecord::Shown> CandidateSpans(
    const converter::Candidate& candidate, absl::string_view key) {
  std::vector<live::Writer> writer = Writers(candidate);
  std::vector<CommitRecord::Shown> spans;
  if (candidate.inner_segment_boundary.size() > 1) {
    std::string keys;
    for (const auto& segment : candidate.inner_segments()) {
      keys += segment.GetKey();
    }
    if (keys == key) {
      size_t pos = 0;
      for (const auto& segment : candidate.inner_segments()) {
        const size_t length = Util::CharsLen(segment.GetValue());
        spans.push_back({std::string(segment.GetKey()),
                         std::string(segment.GetValue()),
                         WriterSlice(writer, pos, length),
                         AppliedSlice(candidate.applied, pos, length)});
        pos += length;
      }
      return spans;
    }
  }
  spans.push_back({std::string(key), candidate.value, std::move(writer),
                   candidate.applied});
  return spans;
}

// Mozc Zen (zenz_learning.md §2): the spans of `record.committed` (reading,
// surface) that are what the model showed (`record.shown`, S0) over the same
// reading, committed unchanged, the model having written at least one of
// their characters. The user did not choose them, so the user history does
// not learn their content words from the commit (ConversionRequest::
// IsModelOutputAsShown()). Spans over pieces of S0 that they cut into, and
// spans of what Mozc alone showed, are not among them.
std::vector<std::pair<std::string, std::string>> ModelOutputAsShown(
    const CommitRecord& record) {
  std::vector<std::pair<std::string, std::string>> spans;
  size_t at = record.shown_offset;  // in characters of the reading shown
  for (const CommitRecord::Committed& committed : record.committed) {
    const size_t length = Util::CharsLen(committed.reading);
    // The pieces of S0 over exactly [at, at + length).
    std::string surface;
    bool written = false;
    bool aligned = false;
    size_t begin = 0;
    for (const CommitRecord::Shown& shown : record.shown) {
      const size_t end = begin + Util::CharsLen(shown.reading);
      if (begin >= at && end <= at + length && end > begin) {
        surface += shown.surface;
        if (shown.writer.size() == Util::CharsLen(shown.surface) &&
            std::find(shown.writer.begin(), shown.writer.end(),
                      live::Writer::kModel) != shown.writer.end()) {
          written = true;
        }
        if (end == at + length) {
          aligned = true;
          break;
        }
      } else if (begin < at + length && end > at) {
        break;  // a piece cut into by the span
      }
      begin = end;
    }
    if (aligned && written && surface == committed.surface) {
      spans.emplace_back(committed.reading, committed.surface);
    }
    at += length;
  }
  return spans;
}

}  // namespace

EngineConverter::EngineConverter(
    std::shared_ptr<const ConverterInterface> converter)
    : EngineConverter(std::move(converter), composer::GetSharedDefaultRequest(),
                      config::ConfigHandler::GetSharedDefaultConfig()) {}

EngineConverter::EngineConverter(
    std::shared_ptr<const ConverterInterface> converter,
    std::shared_ptr<const commands::Request> request,
    std::shared_ptr<const Config> config)
    : EngineConverterInterface(),
      converter_(std::move(converter)),
      segments_(),
      incognito_segments_(),
      segment_index_(0),
      result_(),
      candidate_list_(true),
      request_(std::move(request)),
      state_(COMPOSITION),
      request_type_(ConversionRequest::CONVERSION),
      client_revision_(0),
      candidate_list_visible_(false) {
  DCHECK(request_);
  DCHECK(converter_);
  DCHECK(config);
  conversion_preferences_.use_history = true;
  conversion_preferences_.request_suggestion = true;
  candidate_list_.set_page_size(request_->candidate_page_size());
  SetConfig(std::move(config));
}

bool EngineConverter::CheckState(
    EngineConverterInterface::States states) const {
  return ((state_ & states) != NO_STATE);
}

bool EngineConverter::IsActive() const {
  return CheckState(SUGGESTION | PREDICTION | CONVERSION);
}

const ConversionPreferences& EngineConverter::conversion_preferences() const {
  return conversion_preferences_;
}

bool EngineConverter::Convert(const composer::Composer& composer,
                              const commands::Context& context,
                              const ConversionPreferences& preferences) {
  DCHECK(CheckState(COMPOSITION | SUGGESTION | CONVERSION));

  DCHECK(request_);
  DCHECK(config_);
  ConversionRequest::Options options;
  options.enable_user_history_for_conversion = preferences.use_history;
  SetRequestType(ConversionRequest::CONVERSION, options);
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetComposer(composer)
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .Build();

  if (!converter_->StartConversion(conversion_request, &segments_)) {
    LOG(WARNING) << "StartConversion() failed";
    ResetState();
    return false;
  }
  live_context_ = context;

  segment_index_ = 0;
  state_ = CONVERSION;
  // If TalkBack is enabled, the candidate list should be always visible to
  // propagate the candidate words to TalkBack. Otherwise, the candidate list
  // is not visible on the first conversion.
  candidate_list_visible_ = request_->is_a11y_talkback_enabled();
  UpdateCandidateList();
  InitializeSelectedCandidateIndices();
  SaveShown();
  return true;
}

void EngineConverter::SaveShown() {
  shown_.clear();
  shown_committed_ = 0;
  model_output_as_shown_.clear();
  for (size_t i = 0; i < segments_.conversion_segments_size();) {
    const Segment& segment = segments_.conversion_segment(i);
    if (segment.candidates_size() == 0) {
      shown_.push_back(
          {std::string(segment.key()), std::string(segment.key()), {}});
      ++i;
      continue;
    }
    const converter::Candidate& candidate = segment.candidate(0);
    // A candidate of several segments: of their readings.
    const size_t span = std::min<size_t>(
        candidate.effective_converted_segment_count(),
        segments_.conversion_segments_size() - i);
    std::string key;
    for (size_t j = i; j < i + span; ++j) {
      key += segments_.conversion_segment(j).key();
    }
    for (CommitRecord::Shown& s : CandidateSpans(candidate, key)) {
      shown_.push_back(std::move(s));
    }
    i += span;
  }
}

std::vector<CommitRecord::Committed> EngineConverter::CommittedSpans(
    const size_t begin, const size_t end) const {
  std::vector<CommitRecord::Committed> committed;
  for (size_t i = begin; i < end;) {
    const size_t span = std::max<size_t>(
        1, std::min(GetSegmentSpan(i), end - i));
    std::string key;
    for (size_t j = i; j < i + span; ++j) {
      key += segments_.conversion_segment(j).key();
    }
    for (CommitRecord::Shown& s : CandidateSpans(GetSelectedCandidate(i), key)) {
      committed.push_back({std::move(s.reading), std::move(s.surface)});
    }
    i += span;
  }
  return committed;
}

void EngineConverter::Learn(const ConversionRequest& request,
                            CommitRecord record) const {
  const SupplementalModelInterface* model =
      converter_->GetLoadedSupplementalModel();
  if (model == nullptr) return;
  // The last spans committed before: the history segments.
  const size_t history = segments_.history_segments_size();
  for (size_t i = history >= 2 ? history - 2 : 0; i < history; ++i) {
    const Segment& segment = segments_.segment(i);
    record.history.push_back(
        segment.candidates_size() > 0 ? segment.candidate(0).value : "");
  }
  record.preceding_text = request.context().preceding_text();
  // Zen sees no width (form_layer.md §13): the texts are canonical.
  CanonicalizeForLearning(&record);
  model->Learn(request, record);
}

std::vector<live::VoiceSegment> EngineConverter::GetVoiceSegments(
    const absl::string_view text) const {
  return SegmentVoiceResult(*converter_, text);
}

bool EngineConverter::GetReadingText(absl::string_view source_text,
                                     std::string* reading) {
  DCHECK(reading);
  reading->clear();
  Segments reverse_segments;
  // TODO(team): Replace with StartReverseConversionForRequest()
  // once it is implemented.
  if (!converter_->StartReverseConversion(&reverse_segments, source_text)) {
    return false;
  }
  if (reverse_segments.segments_size() == 0) {
    LOG(WARNING) << "no segments from reverse conversion";
    return false;
  }
  for (const Segment& segment : reverse_segments) {
    if (segment.candidates_size() == 0) {
      LOG(WARNING) << "got an empty segment from reverse conversion";
      return false;
    }
    reading->append(segment.candidate(0).value);
  }
  return true;
}

namespace {
Attributes GetT13nAttributes(const transliteration::TransliterationType type) {
  Attributes attributes = NO_ATTRIBUTES;
  switch (type) {
    case transliteration::HIRAGANA:  // "ひらがな"
      attributes = HIRAGANA;
      break;
    case transliteration::FULL_KATAKANA:  // "カタカナ"
      attributes = (FULL_WIDTH | KATAKANA);
      break;
    case transliteration::HALF_ASCII:  // "ascII"
      attributes = (HALF_WIDTH | ASCII | ASIS);
      break;
    case transliteration::HALF_ASCII_UPPER:  // "ASCII"
      attributes = (HALF_WIDTH | ASCII | UPPER);
      break;
    case transliteration::HALF_ASCII_LOWER:  // "ascii"
      attributes = (HALF_WIDTH | ASCII | LOWER);
      break;
    case transliteration::HALF_ASCII_CAPITALIZED:  // "Ascii"
      attributes = (HALF_WIDTH | ASCII | CAPITALIZED);
      break;
    case transliteration::FULL_ASCII:  // "ａｓｃＩＩ"
      attributes = (FULL_WIDTH | ASCII | ASIS);
      break;
    case transliteration::FULL_ASCII_UPPER:  // "ＡＳＣＩＩ"
      attributes = (FULL_WIDTH | ASCII | UPPER);
      break;
    case transliteration::FULL_ASCII_LOWER:  // "ａｓｃｉｉ"
      attributes = (FULL_WIDTH | ASCII | LOWER);
      break;
    case transliteration::FULL_ASCII_CAPITALIZED:  // "Ａｓｃｉｉ"
      attributes = (FULL_WIDTH | ASCII | CAPITALIZED);
      break;
    case transliteration::HALF_KATAKANA:  // "ｶﾀｶﾅ"
      attributes = (HALF_WIDTH | KATAKANA);
      break;
    default:
      LOG(ERROR) << "Unknown type: " << type;
      break;
  }
  return attributes;
}

// Cycles ASCII (= Alphanumeric) cases to ASIS → UPPER → LOWER → CAPITALIZED.
// example:
//   "moZc": moZc (ASIS) → MOZC (UPPER) → mozc (LOWER) → Mozc (CAPITALIZED) →
//           moZc (ASIS) → ...
//
// If UPPER, LOWER, or CAPITALIZED is the same as ASIS, skip it and cycle to the
// next case.
// example:
//   "mozc": mozc (ASIS | LOWER) → MOZC (UPPER) → Mozc (CAPITALIZED) →
//           mozc (ASIS | LOWER) →
//   "MOZC": MOZC (ASIS | UPPER) → mozc (LOWER) → Mozc (CAPITALIZED) →
//           MOZC (ASIS | UPPER) →
//   "m": m (ASIS | LOWER) → M (UPPER | CAPACALIZED) → m (ASIS | LOWER) →
//   "M": M (ASIS | UPPER | CAPACALIZED) → m (LOWER) →
//        M (ASIS | UPPER | CAPACALIZED) →
void CycleAlphaCase(Attributes query_attr, CandidateList& candidate_list) {
  Attributes current_attr =
      candidate_list.GetDeepestFocusedCandidate().attributes();

  // If the current case is same as the user typed, move to the next case.
  if (current_attr & ASIS) {
    // The next case is basically UPPER.
    // However, if the ASIS is also UPPER, skip it and move to the LOWER case.
    query_attr |= ((current_attr & UPPER) ? LOWER : UPPER);
    candidate_list.MoveNextAttributes(query_attr);
    return;
  }

  // Move to the next case. If the next case is also ASIS, skip it as it's
  // already cycled before.
  // Try up to 3 times as there are 4 cases and avoid infinite loop.
  const Attributes base_query_attr = query_attr;
  for (int i = 0; i < 3; ++i) {
    // Set query_attr to the next case and move it.
    if (current_attr & UPPER) {
      query_attr = base_query_attr | LOWER;
    } else if (current_attr & LOWER) {
      query_attr = base_query_attr | CAPITALIZED;
    } else if (current_attr & CAPITALIZED) {
      query_attr = base_query_attr | ASIS;
    } else {  // nothing.
      query_attr = base_query_attr | UPPER;
    }
    candidate_list.MoveNextAttributes(query_attr);

    // If the next case is intentional ASIS, no need to skip it.
    if (query_attr & ASIS) {
      break;
    }

    const Attributes new_attr =
        candidate_list.GetDeepestFocusedCandidate().attributes();

    // If the next case is not ASIS, no need to skip it.
    if (!(new_attr & ASIS)) {
      break;
    }

    // This checks an edge case. Even if the next case is also ASIS,
    // but the next case is only available case, we should not skip it.
    // If all possible attributes are covered by the current and next cases,
    // it means the next case is only available case.
    const Attributes sum_attr = new_attr | current_attr;
    if ((sum_attr & ASIS) && (sum_attr & UPPER) && (sum_attr & LOWER) &&
        (sum_attr & CAPITALIZED)) {
      break;
    }

    // The new case also contains ASIS, skip it and get the next case.
    current_attr = new_attr;
  }
}
}  // namespace

bool EngineConverter::ConvertToTransliteration(
    const composer::Composer& composer,
    const transliteration::TransliterationType type) {
  DCHECK(CheckState(COMPOSITION | SUGGESTION | PREDICTION | CONVERSION));
  if (CheckState(PREDICTION)) {
    // TODO(komatsu): A better way is to transliterate the key of the
    // focused candidate.  However it takes a long time.
    Cancel();
    DCHECK(CheckState(COMPOSITION));
  }

  Attributes query_attr =
      (GetT13nAttributes(type) &
       (HALF_WIDTH | FULL_WIDTH | ASCII | HIRAGANA | KATAKANA));

  if (CheckState(COMPOSITION | SUGGESTION)) {
    if (!Convert(composer)) {
      LOG(ERROR) << "Conversion failed";
      return false;
    }

    // TODO(komatsu): This is a workaround to transliterate the whole
    // preedit as a single segment.  We should modify
    // converter/converter.cc to enable to accept mozc::Segment::FIXED
    // from the session layer.
    if (segment_index_ + 1 != segments_.conversion_segments_size()) {
      size_t offset = 0;
      for (const Segment& segment :
           segments_.conversion_segments().drop(segment_index_ + 1)) {
        offset += segment.key_len();
      }
      ResizeSegmentWidth(composer, offset);
    }

    DCHECK(CheckState(CONVERSION));

    // The initial transliteration to ASCII is always as-is case.
    // e.g. もZc → moZc
    if (query_attr & ASCII) {
      query_attr |= ASIS;
    }
    candidate_list_.MoveToAttributes(query_attr);
  } else {
    DCHECK(CheckState(CONVERSION));
    Attributes current_attr =
        candidate_list_.GetDeepestFocusedCandidate().attributes();
    const Attributes common_attr = current_attr & query_attr;

    // Transliterations among half-width and full-width will keep the case.
    // e.g. Mozc → Ｍｏｚｃ
    if ((common_attr & ASCII) &&
        ((((query_attr & HALF_WIDTH) && (current_attr & FULL_WIDTH))) ||
         (((query_attr & FULL_WIDTH) && (current_attr & HALF_WIDTH))))) {
      query_attr |= (current_attr & (UPPER | LOWER | CAPITALIZED | ASIS));
    }

    if ((common_attr & ASCII) &&
        ((common_attr & HALF_WIDTH) || (common_attr & FULL_WIDTH))) {
      CycleAlphaCase(query_attr, candidate_list_);
    } else {
      candidate_list_.MoveNextAttributes(query_attr);
    }
  }
  candidate_list_visible_ = false;
  // Treat as top conversion candidate on usage stats.
  selected_candidate_indices_[segment_index_] = 0;
  SegmentFocus();
  return true;
}

bool EngineConverter::ConvertToHalfWidth(const composer::Composer& composer) {
  DCHECK(CheckState(COMPOSITION | SUGGESTION | PREDICTION | CONVERSION));
  if (CheckState(PREDICTION)) {
    // TODO(komatsu): A better way is to transliterate the key of the
    // focused candidate.  However it takes a long time.
    Cancel();
    DCHECK(CheckState(COMPOSITION));
  }

  std::string composition;
  if (CheckState(COMPOSITION | SUGGESTION)) {
    composition = composer.GetStringForPreedit();
  } else {
    composition = GetSelectedCandidate(segment_index_).value;
  }

  // TODO(komatsu): make a function to return a logical sum of ScriptType.
  // If composition_ is "あｂｃ", it should be treated as Katakana.
  if (Util::ContainsScriptType(composition, Util::KATAKANA) ||
      Util::ContainsScriptType(composition, Util::HIRAGANA) ||
      Util::ContainsScriptType(composition, Util::KANJI) ||
      Util::IsKanaSymbolContained(composition)) {
    return ConvertToTransliteration(composer, transliteration::HALF_KATAKANA);
  } else {
    return ConvertToTransliteration(composer, transliteration::HALF_ASCII);
  }
}

bool EngineConverter::SwitchKanaType(const composer::Composer& composer) {
  DCHECK(CheckState(COMPOSITION | SUGGESTION | PREDICTION | CONVERSION));
  if (CheckState(PREDICTION)) {
    // TODO(komatsu): A better way is to transliterate the key of the
    // focused candidate.  However it takes a long time.
    Cancel();
    DCHECK(CheckState(COMPOSITION));
  }

  Attributes attributes = NO_ATTRIBUTES;
  if (CheckState(COMPOSITION | SUGGESTION)) {
    if (!Convert(composer)) {
      LOG(ERROR) << "Conversion failed";
      return false;
    }

    // TODO(komatsu): This is a workaround to transliterate the whole
    // preedit as a single segment.  We should modify
    // converter/converter.cc to enable to accept mozc::Segment::FIXED
    // from the session layer.
    if (segments_.conversion_segments_size() != 1) {
      uint8_t offset = 0;
      for (size_t i = 0; i < segments_.conversion_segments_size(); ++i) {
        offset += segments_.conversion_segment(i).key_len();
      }
      DCHECK(request_);
      DCHECK(config_);
      const ConversionRequest conversion_request =
          ConversionRequestBuilder()
              .SetComposer(composer)
              .SetRequestView(*request_)
              .SetConfigView(*config_)
              .SetRequestType(ConversionRequest::CONVERSION)
              .Build();
      if (!converter_->ResizeSegments(&segments_, conversion_request, 0,
                                      {offset})) {
        LOG(WARNING) << "ResizeSegment failed for segments.";
        DLOG(WARNING) << segments_.DebugString();
      }
      UpdateCandidateList();
    }

    attributes = (FULL_WIDTH | KATAKANA);
  } else {
    const Attributes current_attributes =
        candidate_list_.GetDeepestFocusedCandidate().attributes();
    // "漢字" -> "かんじ" -> "カンジ" -> "ｶﾝｼﾞ" -> "かんじ" -> ...
    if (current_attributes & HIRAGANA) {
      attributes = (FULL_WIDTH | KATAKANA);
    } else if ((current_attributes & KATAKANA) &&
               (current_attributes & FULL_WIDTH)) {
      attributes = (HALF_WIDTH | KATAKANA);
    } else {
      attributes = HIRAGANA;
    }
  }

  DCHECK(CheckState(CONVERSION));
  candidate_list_.MoveNextAttributes(attributes);
  candidate_list_visible_ = false;
  // Treat as top conversion candidate on usage stats.
  selected_candidate_indices_[segment_index_] = 0;
  SegmentFocus();
  return true;
}

bool EngineConverter::Suggest(const composer::Composer& composer,
                              const commands::Context& context,
                              const ConversionPreferences& preferences) {
  DCHECK(CheckState(COMPOSITION | SUGGESTION));
  candidate_list_visible_ = false;

  // Normalize the current state by resetting the previous state.
  ResetState();

  // If we are on a password field, suppress suggestion.
  if (!preferences.request_suggestion ||
      composer.GetInputFieldType() == commands::Context::PASSWORD) {
    return false;
  }

  // Initialize the conversion request and segments for suggestion.
  ConversionRequest::Options options;
  options.enable_user_history_for_conversion = preferences.use_history;
  segments_.clear_conversion_segments();

  const size_t cursor = composer.GetCursor();

  // We have four (2x2) conditions for
  // (use_prediction_candidate, use_partial_composition):
  // - (false, false): Original suggestion behavior on desktop.
  // - (false, true): Never happens.
  // - (true, false): Mobile suggestion with richer candidates through
  //                  prediction API.
  // - (true, true): Mobile suggestion with richer candidates through
  //                  prediction API, using partial composition text.
  const bool use_prediction_candidate = request_->mixed_conversion();
  const bool use_partial_composition =
      (cursor != composer.GetLength() && cursor != 0 &&
       request_->mixed_conversion());

  // Setup request based on the above two flags.
  options.use_actual_converter_for_realtime_conversion = true;
  options.is_keystroke_suggestion = true;
  // The user history's results stay in the list (Tab goes on from it); the
  // first, what is shown, is not one of them (zenz_learning.md §0).
  options.live_display_first = ModelDecidesLiveConversion();
  if (use_partial_composition) {
    // Auto partial suggestion should be activated only when we use all the
    // composition.
    // Note: For now, use_partial_composition is only for mobile typing.
    SetRequestType(ConversionRequest::PARTIAL_PREDICTION, options);
  } else {
    options.create_partial_candidates = request_->auto_partial_suggestion();
    if (use_prediction_candidate) {
      SetRequestType(ConversionRequest::PREDICTION, options);
    } else {
      SetRequestType(ConversionRequest::SUGGESTION, options);
    }
  }

  DCHECK(config_);
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetComposer(composer)
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .Build();

  // Start actual suggestion/prediction.
  bool result = converter_->StartPrediction(conversion_request, &segments_);
  if (!result) {
    MOZC_VLOG(1)
        << "Start(Partial?)(Suggestion|Prediction)ForRequest() returns no "
           "suggestions.";
    // Clear segments and keep the context
    converter_->CancelConversion(&segments_);
    return false;
  }

  // Fill incognito candidates if required.
  // The candidates are always from suggestion API
  // as richer results are not needed.
  if (request_->fill_incognito_candidate_words()) {
    ConversionRequest::Options incognito_options = conversion_request.options();
    incognito_options.enable_user_history_for_conversion = false;
    incognito_options.request_type = use_partial_composition
                                         ? ConversionRequest::PARTIAL_SUGGESTION
                                         : ConversionRequest::SUGGESTION;
    incognito_options.incognito_mode = true;
    const ConversionRequest incognito_conversion_request =
        ConversionRequestBuilder()
            .SetConversionRequestView(conversion_request)
            .SetConfigView(*config_)
            .SetOptions(std::move(incognito_options))
            .Build();
    incognito_segments_.Clear();
    result = converter_->StartPrediction(incognito_conversion_request,
                                         &incognito_segments_);
    if (!result) {
      MOZC_VLOG(1)
          << "Start(Partial?)SuggestionForRequest() for incognito request "
             "returned no suggestions.";
      // TODO(noriyukit): Check if fall through here is ok.
    }
  }
  DCHECK_EQ(segments_.conversion_segments_size(), 1);

  KeepSpokenInSuggestion(composer);
  // A short input shown in kana: the list while typing starts with what is
  // shown, as for a longer input (the kana writings after it are dropped
  // below, and Tab goes on to the next).
  if (const std::optional<converter::Candidate> kana =
          KanaOfShortInput(composer);
      kana.has_value() && segments_.conversion_segments_size() == 1) {
    MoveOrInsertFirst(segments_.mutable_conversion_segment(0), *kana);
  }
  DropKanaWritings(composer);
  if (request_->enable_live_conversion() &&
      segments_.conversion_segments_size() == 1) {
    MergeSameWritings(segments_.mutable_conversion_segment(0));
  }

  // Copy current suggestions so that we can merge
  // prediction/suggestions later
  previous_suggestions_ = segments_.conversion_segment(0);

  // Overwrite the request type to SUGGESTION.
  // Without this logic, a candidate gets focused that is unexpected behavior.
  request_type_ = ConversionRequest::SUGGESTION;

  // TODO(komatsu): the next line can be deleted.
  segment_index_ = 0;
  state_ = SUGGESTION;
  UpdateCandidateList();
  candidate_list_visible_ = true;
  InitializeSelectedCandidateIndices();
  return true;
}

void EngineConverter::DropKanaWritings(const composer::Composer& composer) {
  if (!ModelDecidesLiveConversion() ||
      segments_.conversion_segments_size() != 1) {
    return;
  }
  Segment* segment = segments_.mutable_conversion_segment(0);
  // After what is shown, Mozc's order, readings that match or not
  // (completions among the others); without the reading's writings in kana
  // or Latin letters only (F6 to F10 give them).
  const std::string query = composer.GetQueryForPrediction();
  for (size_t i = segment->candidates_size(); i-- > 1;) {
    const converter::Candidate& c = segment->candidate(i);
    if (IsQueryKey(c.key, query) && IsKanaOrLatinOnly(c.value)) {
      segment->erase_candidate(i);
    }
  }
}

void EngineConverter::KeepSpokenInSuggestion(
    const composer::Composer& composer) {
  // With a supplemental model, it shows the spoken text as recognized
  // (ZenzSupplementalModel's SplitBySpoken).
  if (!request_->enable_live_conversion() ||
      converter_->GetLoadedSupplementalModel() != nullptr ||
      segments_.conversion_segments_size() != 1 ||
      segments_.conversion_segment(0).candidates_size() == 0) {
    return;
  }
  const std::vector<SpokenUnit> units = SpokenUnits(composer);
  if (units.empty()) return;
  converter::Candidate* candidate =
      segments_.mutable_conversion_segment(0)->mutable_candidate(0);
  const std::vector<std::string> key =
      Util::SplitStringToUtf8Chars(candidate->key);
  if (!IsQueryKey(candidate->key, composer.GetQueryForPrediction())) return;
  // Mozc's segments (start, end, value) in characters of the key.
  struct Part {
    size_t begin, end;
    std::string value;
  };
  std::vector<Part> mozc;
  size_t pos = 0;
  for (const auto& segment : candidate->inner_segments()) {
    const size_t length = Util::CharsLen(segment.GetKey());
    mozc.push_back({pos, pos + length, std::string(segment.GetValue())});
    pos += length;
  }
  // The spoken parts as recognized, Mozc's segments that lie between them,
  // the rest in kana.
  std::vector<Part> parts;
  auto typed = [&](size_t begin, const size_t end) {
    for (const Part& part : mozc) {
      if (part.begin < begin || part.end > end) continue;
      if (part.begin > begin) {
        std::string kana;
        for (size_t i = begin; i < part.begin; ++i) kana += key[i];
        parts.push_back({begin, part.begin, kana});
      }
      parts.push_back(part);
      begin = part.end;
    }
    if (begin < end) {
      std::string kana;
      for (size_t i = begin; i < end; ++i) kana += key[i];
      parts.push_back({begin, end, kana});
    }
  };
  pos = 0;
  for (const SpokenUnit& unit : units) {
    const size_t end = unit.start + Util::CharsLen(unit.reading);
    if (unit.start < pos || end > key.size()) continue;
    typed(pos, unit.start);
    parts.push_back({unit.start, end, unit.surface});
    pos = end;
  }
  typed(pos, key.size());
  converter::InnerSegmentBoundaryBuilder builder;
  std::string value;
  for (const Part& part : parts) {
    std::string part_key;
    for (size_t i = part.begin; i < part.end; ++i) part_key += key[i];
    builder.Add(part_key.size(), part.value.size(), part_key.size(),
                part.value.size());
    value += part.value;
  }
  candidate->value = value;
  candidate->content_value = value;
  candidate->content_key = candidate->key;
  candidate->inner_segment_boundary = builder.Build(candidate->key, value);
}

bool EngineConverter::IsEmptySegment(const Segment& segment) const {
  return ((segment.candidates_size() == 0) &&
          (segment.meta_candidates_size() == 0));
}

bool EngineConverter::Predict(const composer::Composer& composer,
                              const commands::Context& context,
                              const ConversionPreferences& preferences) {
  // TODO(komatsu): DCHECK should be
  // DCHECK(CheckState(COMPOSITION | SUGGESTION | PREDICTION));
  DCHECK(CheckState(COMPOSITION | SUGGESTION | CONVERSION | PREDICTION));
  ResetResult();

  // Initialize the segments and conversion_request for prediction
  ConversionRequest::Options options;
  options.enable_user_history_for_conversion = preferences.use_history;
  DCHECK(request_);
  DCHECK(config_);
  SetRequestType(ConversionRequest::PREDICTION, options);
  options.use_actual_converter_for_realtime_conversion = true;
  options.exact_key_only = exact_key_prediction_;
  // Space's list under live conversion leaves the user history's results
  // out; Tab's prediction has them, after the first, which is not one of
  // them as in what is typed (zenz_learning.md §0).
  options.exclude_user_history_results =
      exact_key_prediction_ && ModelDecidesLiveConversion();
  options.live_display_first =
      !exact_key_prediction_ && ModelDecidesLiveConversion();
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetComposer(composer)
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .Build();

  const bool predict_first =
      !CheckState(PREDICTION) && IsEmptySegment(previous_suggestions_);

  const bool predict_expand =
      (CheckState(PREDICTION) && !IsEmptySegment(previous_suggestions_) &&
       candidate_list_.size() > 0 && candidate_list_.focused() &&
       candidate_list_.focused_index() == candidate_list_.last_index());

  segments_.clear_conversion_segments();

  if (predict_expand || predict_first) {
    const bool result = converter_->StartPredictionWithPreviousSuggestion(
        conversion_request, previous_suggestions_, &segments_);
    if (!result && predict_first) {
      // Returns false if we failed at the first prediction.
      // If predict_expand is true, it means we have prevous_suggestions_.
      // So we can use it as the result of this prediction.
      ResetState();
      return false;
    }
  } else {
    converter_->PrependCandidates(conversion_request, previous_suggestions_,
                                  &segments_);
  }

  segment_index_ = 0;
  state_ = PREDICTION;
  UpdateCandidateList();
  candidate_list_visible_ = true;
  InitializeSelectedCandidateIndices();
  return true;
}

bool EngineConverter::PredictForLiveConversion(
    const composer::Composer& composer, const commands::Context& context) {
  std::string shown;
  std::string pending;
  // A copy of what is shown, the first of the candidates below.
  std::optional<converter::Candidate> shown_candidate;
  if (const converter::Candidate* live = GetLiveCandidate(composer, &pending)) {
    shown = absl::StrCat(live->value, pending);
    if (pending.empty()) shown_candidate = *live;
  }
  // A short input shown in kana: the kana is the first candidate, and Space
  // goes on to the next, the conversion it would have shown.
  const std::optional<converter::Candidate> kana = ShortInputInKana(composer);
  if (kana.has_value()) shown = kana->value;
  // Space lists conversions of what was typed; completions of longer
  // readings ("ありがとう" -> "ありがとうございます") are Tab's prediction.
  // The dictionary predictor does not even look them up; other predictors
  // (e.g. user history) may still add some, which are dropped below.
  exact_key_prediction_ = true;
  // With the model, Space's list starts as the list while typing (Tab's)
  // without the longer readings, the user history's results included
  // (candidate_lists.md §2.2, §4); the new prediction follows.
  std::vector<converter::Candidate> typed;
  if (ModelDecidesLiveConversion()) {
    const std::string query = composer.GetQueryForPrediction();
    for (size_t i = 0; i < previous_suggestions_.candidates_size(); ++i) {
      const converter::Candidate& c = previous_suggestions_.candidate(i);
      if (IsQueryKey(c.key, query)) typed.push_back(c);
    }
  }
  // A new prediction, not only the suggestions shown while typing
  // (Predict() would only prepend those).
  previous_suggestions_.Clear();
  const bool predicted = Predict(composer, context);
  exact_key_prediction_ = false;
  if (!predicted) {
    return false;
  }
  if (segments_.conversion_segments_size() == 1) {
    const std::string query = composer.GetQueryForPrediction();
    Segment* segment = segments_.mutable_conversion_segment(0);
    bool has_exact = false;
    for (size_t i = 0; i < segment->candidates_size(); ++i) {
      has_exact |= IsQueryKey(segment->candidate(i).key, query);
    }
    if (has_exact) {
      for (int i = static_cast<int>(segment->candidates_size()) - 1; i >= 0;
           --i) {
        if (!IsQueryKey(segment->candidate(i).key, query)) {
          segment->erase_candidate(i);
        }
      }
      UpdateCandidateList();
      InitializeSelectedCandidateIndices();
    }
  }
  // With the model, the first of the new prediction is its conversion of
  // all that is typed (waited for if the keystrokes had not decoded it yet):
  // the first candidate, before the list while typing.
  std::optional<converter::Candidate> model_top;
  if (ModelDecidesLiveConversion() &&
      segments_.conversion_segments_size() == 1 &&
      segments_.conversion_segment(0).candidates_size() > 0) {
    model_top = segments_.conversion_segment(0).candidate(0);
  }
  if (!typed.empty() && segments_.conversion_segments_size() == 1) {
    Segment* segment = segments_.mutable_conversion_segment(0);
    for (int i = static_cast<int>(segment->candidates_size()) - 1; i >= 0;
         --i) {
      const std::string& value = segment->candidate(i).value;
      if (std::any_of(typed.begin(), typed.end(),
                      [&](const converter::Candidate& c) {
                        return c.value == value;
                      })) {
        segment->erase_candidate(i);
      }
    }
    for (size_t i = 0; i < typed.size(); ++i) {
      *segment->insert_candidate(i) = std::move(typed[i]);
    }
    UpdateCandidateList();
    InitializeSelectedCandidateIndices();
  }
  // The model's conversion is the first candidate. Space goes from what was
  // shown to the next: when that is it (the keystrokes had decoded it), the
  // second is selected; else (an interim display, or the shown text from an
  // older keystroke) the first, which the user has not seen yet, and the
  // shown text follows it.
  if (model_top.has_value() && segments_.conversion_segments_size() == 1) {
    Segment* segment = segments_.mutable_conversion_segment(0);
    for (size_t i = 0; i < segment->candidates_size(); ++i) {
      if (segment->candidate(i).value == model_top->value) {
        if (i != 0) segment->move_candidate(i, 0);
        break;
      }
    }
    if (shown_candidate.has_value() && shown != model_top->value) {
      bool found = false;
      for (size_t i = 0; i < segment->candidates_size(); ++i) {
        if (segment->candidate(i).value == shown) {
          if (i > 1) segment->move_candidate(i, 1);
          found = true;
          break;
        }
      }
      if (!found) *segment->insert_candidate(1) = *shown_candidate;
    }
    UpdateCandidateList();
    InitializeSelectedCandidateIndices();
  }
  // Without the model: what live conversion showed is the first candidate,
  // whatever order the prediction found the others in, so that Space goes
  // from it to the next.
  if (!model_top.has_value() && shown_candidate.has_value() &&
      segments_.conversion_segments_size() == 1) {
    Segment* segment = segments_.mutable_conversion_segment(0);
    int found = -1;
    for (size_t i = 0; i < segment->candidates_size(); ++i) {
      if (segment->candidate(i).value == shown) {
        found = static_cast<int>(i);
        break;
      }
    }
    if (found != 0) {
      if (found > 0) {
        segment->move_candidate(found, 0);
      } else {
        *segment->push_front_candidate() = *shown_candidate;
      }
      UpdateCandidateList();
      InitializeSelectedCandidateIndices();
    }
  }
  if (kana.has_value()) PutShownFirst(*kana);
  MergeSameWritingsInList();
  // What was shown before Space: the first candidate.
  SaveShown();
  if (!shown.empty() && segments_.conversion_segments_size() == 1 &&
      candidate_list_.size() > 1 && GetSelectedCandidateValue(0) == shown) {
    CandidateNext(composer);
  }
  return true;
}

bool EngineConverter::PredictFromShown(const composer::Composer& composer,
                                       const commands::Context& context) {
  std::string shown;
  std::string pending;
  if (const converter::Candidate* live = GetLiveCandidate(composer, &pending)) {
    shown = absl::StrCat(live->value, pending);
  }
  const std::optional<converter::Candidate> kana = ShortInputInKana(composer);
  if (!Predict(composer, context)) return false;
  if (kana.has_value()) {
    shown = kana->value;
    PutShownFirst(*kana);
  }
  MergeSameWritingsInList();
  // What was shown is the first candidate (live_display_first): Tab goes
  // on to the next, as Space does.
  if (!shown.empty() && segments_.conversion_segments_size() == 1 &&
      candidate_list_.size() > 1 && GetSelectedCandidateValue(0) == shown) {
    CandidateNext(composer);
  }
  return true;
}

void EngineConverter::MaybeExpandPrediction(
    const composer::Composer& composer) {
  DCHECK(CheckState(PREDICTION | CONVERSION));

  // Expand the current suggestions and fill with Prediction results.
  if (!CheckState(PREDICTION) || IsEmptySegment(previous_suggestions_) ||
      !candidate_list_.focused() ||
      candidate_list_.focused_index() != candidate_list_.last_index()) {
    return;
  }

  DCHECK(CheckState(PREDICTION));
  ResetResult();

  const size_t previous_index = candidate_list_.focused_index();
  if (!Predict(composer, conversion_preferences_)) {
    return;
  }

  DCHECK_LT(previous_index, candidate_list_.size());
  candidate_list_.MoveToId(candidate_list_.candidate(previous_index).id());
  UpdateSelectedCandidateIndex();
}

void EngineConverter::Cancel() {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  ResetResult();

  // Clear segments and keep the context
  converter_->CancelConversion(&segments_);
  ResetState();
}

void EngineConverter::Reset() {
  DCHECK(CheckState(COMPOSITION | SUGGESTION | PREDICTION | CONVERSION));

  // Even if composition mode, call ResetConversion
  // in order to clear history segments.
  converter_->ResetConversion(&segments_);

  if (CheckState(COMPOSITION)) {
    return;
  }

  ResetResult();
  // Reset segments (and its internal context)
  ResetState();
}

void EngineConverter::Commit(const composer::Composer& composer,
                             const commands::Context& context) {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  ResetResult();

  if (!UpdateResult(0, segments_.conversion_segments_size(), nullptr)) {
    Cancel();
    ResetState();
    return;
  }

  // A prediction chosen with Tab (prediction_history.md §2.9): an explicit
  // act, compared with the model's own conversion of its reading in the
  // background. Taken before the segments are committed.
  std::string predicted_reading, predicted_surface;
  if (CheckState(PREDICTION) && shown_.empty() &&
      segments_.conversion_segments_size() == 1) {
    const Segment& segment = segments_.conversion_segment(0);
    const int index = GetCandidateIndexForConverter(0);
    if (segment.is_valid_index(index)) {
      const converter::Candidate& candidate = segment.candidate(index);
      predicted_reading = candidate.key;
      predicted_surface = candidate.value;
    }
  }
  // What zenz's learning takes (zenz_learning.md §2), as selected.
  CommitRecord record;
  if (!shown_.empty()) {
    record.shown = shown_;
    record.shown_offset = shown_committed_;
    record.committed =
        CommittedSpans(0, segments_.conversion_segments_size());
  }

  for (size_t i = 0; i < segments_.conversion_segments_size();
       i += GetSegmentSpan(i)) {
    const int cand_idx = GetCandidateIndexForConverter(i);
    if (!converter_->CommitSegmentValue(&segments_, i, cand_idx)) {
      LOG(WARNING) << "Failed to commit segment " << i;
    }
  }
  CommitSegmentsSize(state_, context);
  DCHECK(request_);
  DCHECK(config_);
  const ConversionRequest conversion_request = ConversionRequestBuilder()
                                                   .SetComposer(composer)
                                                   .SetRequestView(*request_)
                                                   .SetContextView(context)
                                                   .SetConfigView(*config_)
                                                   .Build();
  if (!predicted_reading.empty()) {
    if (const SupplementalModelInterface* model =
            converter_->GetLoadedSupplementalModel()) {
      model->LearnPrediction(conversion_request,
                             zen::form::Canonicalize(predicted_reading).text.str(),
                             zen::form::Canonicalize(predicted_surface).text.str());
    }
  }
  if (!record.committed.empty()) {
    // What the model showed and the user committed unchanged: not learned as
    // a choice (also of the segments committed before, one by one).
    std::vector<std::pair<std::string, std::string>> as_shown =
        std::move(model_output_as_shown_);
    for (auto& span : ModelOutputAsShown(record)) {
      as_shown.push_back(std::move(span));
    }
    Learn(conversion_request, std::move(record));
    const ConversionRequest finish_request =
        ConversionRequestBuilder()
            .SetConversionRequestView(conversion_request)
            .SetModelOutputAsShown(std::move(as_shown))
            .Build();
    FinishConversion(finish_request);
    ResetState();
    return;
  }
  FinishConversion(conversion_request);
  ResetState();
}

void EngineConverter::CommitContext(const composer::Composer& composer,
                                    const commands::Context& context) {
  const ConversionRequest conversion_request = ConversionRequestBuilder()
                                                   .SetComposer(composer)
                                                   .SetRequestView(*request_)
                                                   .SetContextView(context)
                                                   .SetConfigView(*config_)
                                                   .Build();
  converter_->CommitContext(conversion_request);
}

void EngineConverter::SaveModelWrittenSuggestion() {
  // The live conversion's commit has set its own.
  if (!model_output_as_shown_.empty()) return;
  if (segments_.conversion_segments_size() == 0) return;
  const Segment& segment = segments_.conversion_segment(0);
  const int index = GetCandidateIndexForConverter(0);
  if (!segment.is_valid_index(index)) return;
  const converter::Candidate& candidate = segment.candidate(index);
  // Written by the model as a whole: what the user takes (a completion zenz
  // wrote) is not their choice, but is remembered for prediction.
  const std::vector<live::Writer> writer = Writers(candidate);
  if (writer.empty() ||
      std::find(writer.begin(), writer.end(), live::Writer::kOther) !=
          writer.end()) {
    return;
  }
  model_output_as_shown_.emplace_back(candidate.key, candidate.value);
}

bool EngineConverter::CommitSuggestionInternal(
    const composer::Composer& composer, const commands::Context& context,
    size_t* consumed_key_size) {
  DCHECK(consumed_key_size);
  DCHECK(CheckState(SUGGESTION));
  ResetResult();
  const std::string preedit = composer.GetStringForPreedit();

  if (!UpdateResult(0, segments_.conversion_segments_size(),
                    consumed_key_size)) {
    // Do not need to call Cancel like Commit because the current
    // state is SUGGESTION.
    ResetState();
    return false;
  }

  const size_t preedit_length = Util::CharsLen(preedit);

  // TODO(horo): When we will support hardware keyboard and introduce
  // shift+enter keymap in Android, this if condition may be insufficient.
  if (request_->zero_query_suggestion() &&
      *consumed_key_size < composer.GetLength()) {
    // A candidate was chosen from partial suggestion.
    if (!converter_->CommitPartialSuggestionSegmentValue(
            &segments_, 0, GetCandidateIndexForConverter(0),
            Util::Utf8SubString(preedit, 0, *consumed_key_size),
            Util::Utf8SubString(preedit, *consumed_key_size,
                                preedit_length - *consumed_key_size))) {
      LOG(WARNING) << "CommitPartialSuggestionSegmentValue failed";
      return false;
    }
    CommitSegmentsSize(EngineConverterInterface::SUGGESTION, context);
    InitializeSelectedCandidateIndices();
    // One or more segments must exist because new segment is inserted
    // just after the committed segment.
    DCHECK_GT(segments_.conversion_segments_size(), 0);
  } else {
    // Not partial suggestion so let's reset the state.
    SaveModelWrittenSuggestion();
    if (!converter_->CommitSegmentValue(&segments_, 0,
                                        GetCandidateIndexForConverter(0))) {
      LOG(WARNING) << "CommitSegmentValue failed";
      return false;
    }
    CommitSegmentsSize(EngineConverterInterface::SUGGESTION, context);
    DCHECK(config_);
    const ConversionRequest conversion_request =
        ConversionRequestBuilder()
            .SetComposer(composer)
            .SetRequestView(*request_)
            .SetContextView(context)
            .SetConfigView(*config_)
            .SetModelOutputAsShown(std::move(model_output_as_shown_))
            .Build();
    FinishConversion(conversion_request);
    DCHECK_EQ(0, segments_.conversion_segments_size());
    ResetState();
  }
  return true;
}

bool EngineConverter::CommitSuggestionByIndex(
    const size_t index, const composer::Composer& composer,
    const commands::Context& context, size_t* consumed_key_size) {
  DCHECK(CheckState(SUGGESTION));
  if (index >= candidate_list_.size()) {
    LOG(ERROR) << "index is out of the range: " << index;
    return false;
  }
  candidate_list_.MoveToPageIndex(index);
  UpdateSelectedCandidateIndex();
  return CommitSuggestionInternal(composer, context, consumed_key_size);
}

bool EngineConverter::CommitSuggestionById(const int id,
                                           const composer::Composer& composer,
                                           const commands::Context& context,
                                           size_t* consumed_key_size) {
  DCHECK(CheckState(SUGGESTION));
  if (!candidate_list_.MoveToId(id)) {
    // Don't use CandidateMoveToId() method, which overwrites candidates.
    // This is harmful for EXPAND_SUGGESTION session command.
    LOG(ERROR) << "No id found";
    return false;
  }
  UpdateSelectedCandidateIndex();
  return CommitSuggestionInternal(composer, context, consumed_key_size);
}

void EngineConverter::CommitHeadToFocusedSegments(
    const composer::Composer& composer, const commands::Context& context,
    size_t* consumed_key_size) {
  CommitSegmentsInternal(composer, context,
                         segment_index_ + GetSegmentSpan(segment_index_),
                         consumed_key_size);
}

void EngineConverter::CommitFirstSegment(const composer::Composer& composer,
                                         const commands::Context& context,
                                         size_t* consumed_key_size) {
  CommitSegmentsInternal(composer, context, GetSegmentSpan(0),
                         consumed_key_size);
}

void EngineConverter::CommitSegmentsInternal(const composer::Composer& composer,
                                             const commands::Context& context,
                                             size_t segments_to_commit,
                                             size_t* consumed_key_size) {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  DCHECK(segments_.conversion_segments_size() >= segments_to_commit);
  ResetResult();
  candidate_list_visible_ = false;
  *consumed_key_size = 0;

  // If the selected candidate on the first segment covers all conversion
  // segments (e.g. full-sentence candidate), commit the entire conversion
  // rather than partially committing only the first segment.
  if (IsFullSentenceCandidateSelected()) {
    Commit(composer, context);
    return;
  }

  // If commit all segments, just call Commit.
  if (segments_.conversion_segments_size() <= segments_to_commit) {
    Commit(composer, context);
    return;
  }

  // Store the first conversion segment to the result.
  if (!UpdateResult(0, segments_to_commit, nullptr)) {
    // If the selected candidate of the first segment has the command
    // attribute, Cancel is performed instead of Commit.
    Cancel();
    ResetState();
    return;
  }

  for (size_t i = 0; i < segments_to_commit; ++i) {
    // Accumulate the size of i-th segment's key.
    // The caller will remove corresponding characters from the composer.
    *consumed_key_size += segments_.conversion_segment(i).key_len();
  }

  // What zenz's learning takes (zenz_learning.md §2): the segments
  // committed, followed by the next one.
  if (!shown_.empty()) {
    CommitRecord record;
    record.shown = shown_;
    record.shown_offset = shown_committed_;
    record.committed = CommittedSpans(0, segments_to_commit);
    record.following = segments_.conversion_segment(segments_to_commit).key();
    for (auto& span : ModelOutputAsShown(record)) {
      model_output_as_shown_.push_back(std::move(span));
    }
    for (size_t i = 0; i < segments_to_commit; ++i) {
      shown_committed_ += segments_.conversion_segment(i).key_len();
    }
    Learn(ConversionRequestBuilder()
              .SetComposer(composer)
              .SetRequestView(*request_)
              .SetContextView(context)
              .SetConfigView(*config_)
              .Build(),
          std::move(record));
  }

  std::vector<size_t> candidate_ids;
  for (size_t i = 0; i < segments_to_commit; i += GetSegmentSpan(i)) {
    // Collect candidate's id for each logical segment.
    candidate_ids.push_back(GetCandidateIndexForConverter(i));
  }
  if (!converter_->CommitSegments(&segments_, candidate_ids)) {
    LOG(WARNING) << "CommitSegments failed";
  }

  // Commit the [0, segments_to_commit - 1] conversion segment.
  CommitSegmentsSize(segments_to_commit);

  // Adjust the segment_index, since the [0, segment_to_commit - 1] segments
  // disappeared.
  // Note that segment_index_ is unsigned.
  segment_index_ = segment_index_ > segments_to_commit
                       ? segment_index_ - segments_to_commit
                       : 0;
  UpdateCandidateList();
}

void EngineConverter::CommitPreedit(const composer::Composer& composer,
                                    const commands::Context& context) {
  CommitPreeditInternal(composer, context, /*use_live_conversion=*/true);
}

void EngineConverter::CommitReading(const composer::Composer& composer,
                                    const commands::Context& context,
                                    const bool learn) {
  CommitPreeditInternal(composer, context, /*use_live_conversion=*/false,
                        learn);
}

void EngineConverter::CommitPreeditInternal(const composer::Composer& composer,
                                            const commands::Context& context,
                                            bool use_live_conversion,
                                            const bool learn) {
  // Live conversion: Enter commits what the preedit shows.
  std::string pending;
  const converter::Candidate* live =
      use_live_conversion ? GetLiveCandidate(composer, &pending) : nullptr;
  if (live != nullptr && pending.empty()) {
    size_t consumed_key_size = 0;
    // What live conversion shows is what the model wrote, committed as it
    // is (ConversionRequest::IsModelOutputAsShown()).
    const std::vector<live::Writer> writer = Writers(*live);
    if (std::find(writer.begin(), writer.end(), live::Writer::kModel) !=
        writer.end()) {
      model_output_as_shown_.emplace_back(live->key, live->value);
    }
    if (CommitSuggestionByIndex(0, composer, context, &consumed_key_size)) {
      return;
    }
    model_output_as_shown_.clear();
    LOG(WARNING) << "Failed to commit the live conversion candidate";
  }
  const std::string key = composer.GetQueryForConversion();
  std::string preedit = composer.GetStringForSubmission();
  if (live != nullptr && !pending.empty()) {
    // Romaji still being typed ("東k"): the conversion followed by the
    // pending part as it is submitted.
    preedit = absl::StrCat(
        live->value,
        Util::Utf8SubString(preedit,
                            Util::CharsLen(composer.GetQueryForPrediction())));
  }
  std::string normalized_preedit = TextNormalizer::NormalizeText(preedit);
  output::FillPreeditResult(preedit, &result_);

  // Add ResultToken
  commands::ResultToken* token = result_.add_tokens();
  token->set_key(preedit);
  token->set_value(preedit);

  // Cursor offset needs to be calculated based on normalized text.
  output::FillCursorOffsetResult(CalculateCursorOffset(normalized_preedit),
                                 &result_);
  segments_.InitForCommit(key, normalized_preedit);
  CommitSegmentsSize(EngineConverterInterface::COMPOSITION, context);
  DCHECK(request_);
  DCHECK(config_);
  // the request mode is CONVERSION, as the user experience
  // is similar to conversion. UserHistoryPredictor distinguishes
  // CONVERSION from SUGGESTION now.
  ConversionRequest::Options options;
  SetRequestType(ConversionRequest::CONVERSION, options);
  // Not learned (the user history, segments and boundaries all skip an
  // incognito request): a reading committed with the peek is for this once.
  options.incognito_mode = !learn;
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetComposer(composer)
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .Build();
  FinishConversion(conversion_request);
  ResetState();
}

void EngineConverter::CommitHead(size_t count,
                                 const composer::Composer& composer,
                                 size_t* consumed_key_size) {
  std::string preedit = composer.GetStringForSubmission();
  if (count > preedit.length()) {
    *consumed_key_size = preedit.length();
  } else {
    *consumed_key_size = count;
  }
  Util::Utf8SubString(preedit, 0, *consumed_key_size, &preedit);
  const std::string composition = TextNormalizer::NormalizeText(preedit);
  output::FillPreeditResult(composition, &result_);
  output::FillCursorOffsetResult(CalculateCursorOffset(composition), &result_);
}

void EngineConverter::Revert() { converter_->RevertConversion(&segments_); }

bool EngineConverter::DeleteCandidateFromHistory(std::optional<int> id) {
  if (id == std::nullopt) {
    if (!candidate_list_.focused()) {
      return false;
    }
    const Candidate& cand = candidate_list_.focused_candidate();
    id = cand.id();
  } else {
    if (segment_index_ >= segments_.conversion_segments_size()) {
      return false;
    }
    const Segment& segment = segments_.conversion_segment(segment_index_);
    if (!segment.is_valid_index(*id)) {
      return false;
    }
  }
  DCHECK(id.has_value());
  return converter_->DeleteCandidateFromHistory(
      segments_, segments_.history_segments_size() + segment_index_, *id);
}

void EngineConverter::SegmentFocusInternal(size_t index) {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  candidate_list_visible_ = false;
  if (CheckState(PREDICTION)) {
    return;  // Do nothing.
  }
  ResetResult();

  if (segment_index_ == index) {
    return;
  }

  SegmentFix();
  segment_index_ = index;
  UpdateCandidateList();
}

void EngineConverter::SegmentFocusRight() {
  DCHECK_LT(segment_index_, segments_.conversion_segments_size());
  const size_t span =
      GetSelectedCandidate(segment_index_).effective_converted_segment_count();
  if (segment_index_ + span >= segments_.conversion_segments_size()) {
    // If the next segment position reaches or exceeds the tail of the
    // segments, focus on the head.
    SegmentFocusLeftEdge();
  } else {
    SegmentFocusInternal(segment_index_ + span);
  }
}

void EngineConverter::SegmentFocusLast() {
  const size_t r_edge = segments_.conversion_segments_size() - 1;
  SegmentFocusInternal(r_edge);
}

void EngineConverter::SegmentFocusLeft() {
  if (segment_index_ <= 0) {
    // If |segment_index_| is at the head of the segments,
    // focus on the tail.
    SegmentFocusLast();
  } else {
    // With multi-segment candidates, the previous segment's start index is not
    // necessarily `segment_index_ - 1`. Traverse from the beginning using
    // segment spans to find the start index of the segment immediately
    // preceding `segment_index_`.
    size_t prev = 0;
    for (size_t i = 0; i < segment_index_; i += GetSegmentSpan(i)) {
      prev = i;
    }
    SegmentFocusInternal(prev);
  }
}

void EngineConverter::SegmentFocusLeftEdge() { SegmentFocusInternal(0); }

void EngineConverter::ResizeSegmentWidth(const composer::Composer& composer,
                                         int delta) {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  candidate_list_visible_ = false;
  if (CheckState(PREDICTION)) {
    return;  // Do nothing.
  }
  ResetResult();

  DCHECK(request_);
  DCHECK(config_);
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetComposer(composer)
          .SetRequestView(*request_)
          .SetConfigView(*config_)
          .SetRequestType(ConversionRequest::CONVERSION)
          .Build();
  const Segment& segment = segments_.conversion_segment(segment_index_);
  const converter::Candidate& candidate = GetSelectedCandidate(segment_index_);

  // For multi-segment candidates with step resize (+/-1), resize based on
  // the full candidate key length.
  // e.g. For 2-segment candidate "私の名前は" (key: "わたしのなまえは", 8
  // chars) when segment(0).key_len() is 4, delta=+1 should target 9 chars
  // (offset = 9 - 4 = +5) rather than 5 chars (4 + 1).
  const size_t current_len =
      (std::abs(delta) == 1 &&
       candidate.effective_converted_segment_count() > 1 &&
       !candidate.key.empty())
          ? Util::CharsLen(candidate.key)
          : segment.key_len();

  // target_len: The desired absolute key length after resizing (+/- delta).
  const int target_len = static_cast<int>(current_len) + delta;
  // offset_length: The relative offset from segment.key_len() passed to
  // ResizeSegment.
  const int offset_length = target_len - static_cast<int>(segment.key_len());

  if (target_len <= 0 || target_len > std::numeric_limits<uint8_t>::max() ||
      offset_length == 0) {
    return;
  }

  if (!converter_->ResizeSegment(&segments_, conversion_request, segment_index_,
                                 offset_length)) {
    return;
  }

  UpdateCandidateList();
  // Clears selected index of a focused segment and trailing segments.
  // TODO(hsumita): Keep the indices if the segment type is FIXED_VALUE.
  selected_candidate_indices_.resize(segments_.conversion_segments_size());
  std::fill(selected_candidate_indices_.begin() + segment_index_ + 1,
            selected_candidate_indices_.end(), 0);
  UpdateSelectedCandidateIndex();
}

void EngineConverter::SegmentWidthExpand(const composer::Composer& composer) {
  ResizeSegmentWidth(composer, 1);
}

void EngineConverter::SegmentWidthShrink(const composer::Composer& composer) {
  ResizeSegmentWidth(composer, -1);
}

bool EngineConverter::GetLivePrefix(const composer::Composer& composer,
                                    size_t chars, bool at_least,
                                    std::string* key,
                                    std::string* value) const {
  std::string pending;
  const converter::Candidate* live = GetLiveCandidate(composer, &pending);
  if (live == nullptr || !pending.empty() || chars == 0) return false;
  key->clear();
  value->clear();
  size_t key_chars = 0;
  for (const auto& segment : live->inner_segments()) {
    if (key_chars >= chars) break;
    key->append(segment.GetKey());
    value->append(segment.GetValue());
    key_chars += Util::CharsLen(segment.GetKey());
  }
  // Not the whole reading: something stays to be edited.
  if (key_chars >= Util::CharsLen(live->key)) return false;
  return at_least ? key_chars >= chars : key_chars == chars;
}

namespace {

// The reading as Zen sees it: the canonical text of the form layer
// (docs/design_doc/form_layer.md), which is the composer's query form (the
// ASCII in half width). Where the layer would change the length of the
// reading (a half-width voiced kana is two characters of the preedit and one
// of the canonical text), the spans could not keep the reading's characters,
// one for one, so the reading is left as it is: readings are hiragana, this
// does not happen.
std::string QueryFormOfReading(const std::string& reading) {
  const zen::form::Folded folded = zen::form::Canonicalize(reading);
  if (folded.positions.canonical_size() != folded.positions.ime_size()) {
    return reading;
  }
  return folded.text.str();
}

// A conversion request for `key` after `left` (the client's following text
// as the right context), Mozc's conversion alone (the live editor asks the
// supplemental model itself). The key has the ASCII in half width, as the
// composer's query has it (GetQueryForConversion: what the typing-time
// display converts): the editor's reading is the preedit, whose digits and
// letters may be full width, and a conversion of ２０２６ねん is not the
// display's of 2026ねん (the learning would take the difference for a
// correction of the user's). The spans keep the reading's characters, one
// for one.
ConversionRequest LiveConversionRequest(
    const commands::Request& request, const config::Config& config,
    commands::Context context, const std::string& left,
    const std::string& key, const std::vector<live::FixedSpan>& fixed = {}) {
  context.set_preceding_text(left);
  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.skip_supplemental_model = true;
  // The parts shown as they are, as spoken text (the supplemental model
  // converts around it, voice_segments.md §5 ④).
  composer::ComposerData data = composer::Composer().CreateComposerData();
  std::vector<composer::SpokenSpan> spoken;
  for (const live::FixedSpan& f : fixed) {
    spoken.push_back({f.start, f.reading, f.display});
  }
  data.set_spoken_spans(std::move(spoken));
  return ConversionRequestBuilder()
      .SetComposerData(std::move(data))
      .SetRequest(request)
      .SetContext(context)
      .SetConfig(config)
      .SetOptions(std::move(options))
      .SetKey(QueryFormOfReading(key))
      .Build();
}

}  // namespace

std::vector<live::Span> EngineConverter::MozcAround(
    const std::string& left, const std::string& reading,
    const std::vector<live::FixedSpan>& fixed) const {
  std::vector<live::Span> spans;
  std::string context = left;
  auto convert = [&](const std::string& piece) {
    if (piece.empty()) return;
    Segments mozc;
    if (!converter_->StartConversion(
            LiveConversionRequest(*request_, *config_, live_context_, context,
                                  piece),
            &mozc) ||
        mozc.conversion_segments_size() == 0) {
      spans.push_back({piece, piece, live::Origin::kMachine});
      context += piece;
      return;
    }
    size_t pos = 0;
    for (const Segment& segment : mozc.conversion_segments()) {
      const size_t length = segment.key_len();
      const std::string key(Util::Utf8SubString(piece, pos, length));
      const std::string value =
          segment.candidates_size() > 0 ? segment.candidate(0).value : key;
      spans.push_back({key, value, live::Origin::kMachine});
      context += value;
      pos += length;
    }
    if (pos < Util::CharsLen(piece)) {
      const std::string rest(Util::Utf8SubString(piece, pos));
      spans.push_back({rest, rest, live::Origin::kMachine});
    }
  };
  size_t pos = 0;
  for (const live::FixedSpan& f : fixed) {
    if (f.start < pos) continue;
    convert(std::string(Util::Utf8SubString(reading, pos, f.start - pos)));
    spans.push_back({f.reading, f.display, live::Origin::kMachine});
    context += f.display;
    pos = f.start + Util::CharsLen(f.reading);
  }
  convert(std::string(Util::Utf8SubString(reading, pos)));
  return spans;
}

std::optional<std::vector<live::Span>> EngineConverter::LiveSpans(
    const std::string& left, const std::string& reading, const bool start,
    const std::vector<live::FixedSpan>& fixed) const {
  const ConversionRequest request = LiveConversionRequest(
      *request_, *config_, live_context_, left, reading, fixed);
  const engine::SupplementalModelInterface* model =
      converter_->GetLoadedSupplementalModel();
  if (!fixed.empty() && model == nullptr) {
    // Mozc's conversion around what is shown as it is.
    return MozcAround(left, reading, fixed);
  }
  Segments mozc;
  if (!converter_->StartConversion(request, &mozc) ||
      mozc.conversion_segments_size() == 0) {
    if (!fixed.empty()) return MozcAround(left, reading, fixed);
    return std::vector<live::Span>{{reading, reading, live::Origin::kMachine}};
  }
  const std::optional<prediction::Result> base =
      ConversionSegmentsToResult(mozc.conversion_segments());
  if (!base.has_value()) return std::nullopt;
  prediction::Result result = *base;
  if (model != nullptr) {
    std::optional<prediction::Result> live =
        model->LiveDisplay(request, *base, start);
    if (!live.has_value()) return std::nullopt;  // not decoded yet
    result = *std::move(live);
  }
  // Over `reading`'s characters (the result's key may differ in width).
  const std::vector<live::Writer> writer =
      Writers(result.value, result.attributes, result.model_unwritten);
  std::vector<live::Span> spans;
  size_t pos = 0;
  size_t value_pos = 0;
  for (const auto& segment : result.inner_segments()) {
    const size_t length = Util::CharsLen(segment.GetKey());
    const size_t value_length = Util::CharsLen(segment.GetValue());
    spans.push_back({std::string(Util::Utf8SubString(reading, pos, length)),
                     std::string(segment.GetValue()), live::Origin::kMachine,
                     /*interim=*/false,
                     WriterSlice(writer, value_pos, value_length),
                     /*asr=*/"",
                     AppliedSlice(result.applied, value_pos, value_length)});
    pos += length;
    value_pos += value_length;
  }
  if (pos < Util::CharsLen(reading)) {
    const std::string rest(Util::Utf8SubString(reading, pos));
    spans.push_back({rest, rest, live::Origin::kMachine});
  }
  // What is to be shown as it is must be (else the model gave Mozc's
  // conversion of all, e.g. for a reading too long for it).
  if (!ShowsFixed(spans, fixed)) return MozcAround(left, reading, fixed);
  return spans;
}

bool EngineConverter::IsBackgroundBusy() const {
  const engine::SupplementalModelInterface* model =
      converter_->GetLoadedSupplementalModel();
  return model != nullptr && model->IsBackgroundBusy();
}

namespace {

// The spans of `candidate`'s inner segments (the phrases a whole-sentence
// candidate is made of) over the first `length` characters of `preedit`;
// false (nothing appended) if it has none or they do not cover the key.
bool AppendInnerSpans(const converter::Candidate& candidate,
                      absl::string_view preedit, size_t length,
                      std::vector<live::Span>* spans) {
  std::vector<live::Span> out;
  const std::vector<live::Writer> writer = Writers(candidate);
  size_t key_pos = 0;
  size_t value_pos = 0;
  for (const auto& segment : candidate.inner_segments()) {
    const size_t key_length = Util::CharsLen(segment.GetKey());
    const size_t value_length = Util::CharsLen(segment.GetValue());
    out.push_back({std::string(Util::Utf8SubString(preedit, key_pos, key_length)),
                   std::string(segment.GetValue()), live::Origin::kUser,
                   /*interim=*/false,
                   WriterSlice(writer, value_pos, value_length),
                   /*asr=*/"",
                   AppliedSlice(candidate.applied, value_pos, value_length)});
    key_pos += key_length;
    value_pos += value_length;
  }
  if (out.empty() || key_pos != length ||
      value_pos != Util::CharsLen(candidate.value)) {
    return false;
  }
  spans->insert(spans->end(), out.begin(), out.end());
  return true;
}

// The candidate's surface cut at the readings `keys` (Mozc's bunsetsu of
// `reading`) by the alignment of surface to reading; where a boundary falls
// inside a run of the surface (a kanji word, a Latin run) the blocks around
// it are merged, so the cuts are at the nearest boundaries the surface
// allows. False (nothing appended) if it does not align or leaves one block.
bool AppendAlignedSpans(const converter::Candidate& candidate,
                        absl::string_view reading,
                        const std::vector<std::string>& keys,
                        std::vector<live::Span>* spans) {
  if (keys.size() < 2) return false;
  std::string joined;
  for (const std::string& key : keys) joined += key;
  if (joined != reading) return false;
  const std::optional<std::vector<zenz::AlignedSpan>> aligned =
      zenz::AlignToSpans(reading, candidate.value, keys);
  if (!aligned.has_value() || aligned->size() < 2) return false;
  const std::vector<live::Writer> writer = Writers(candidate);
  std::vector<live::Span> out;
  size_t key_pos = 0;
  size_t value_pos = 0;
  for (const zenz::AlignedSpan& piece : *aligned) {
    const size_t key_length = Util::CharsLen(piece.key);
    const size_t value_length = Util::CharsLen(piece.value);
    out.push_back({std::string(Util::Utf8SubString(reading, key_pos, key_length)),
                   piece.value, live::Origin::kUser, /*interim=*/false,
                   WriterSlice(writer, value_pos, value_length), /*asr=*/"",
                   AppliedSlice(candidate.applied, value_pos, value_length)});
    key_pos += key_length;
    value_pos += value_length;
  }
  if (key_pos != Util::CharsLen(reading) ||
      value_pos != Util::CharsLen(candidate.value)) {
    return false;
  }
  spans->insert(spans->end(), out.begin(), out.end());
  return true;
}

}  // namespace

std::vector<std::string> EngineConverter::GetBunsetsuReadings(
    const std::string& reading) const {
  std::vector<std::string> keys;
  if (reading.empty()) return keys;
  const ConversionRequest request =
      LiveConversionRequest(*request_, *config_, live_context_, "", reading);
  Segments mozc;
  if (!converter_->StartConversion(request, &mozc)) return keys;
  std::string joined;
  for (const Segment& segment : mozc.conversion_segments()) {
    keys.push_back(std::string(segment.key()));
    joined += segment.key();
  }
  if (joined != reading) keys.clear();
  return keys;
}

std::vector<live::Span> EngineConverter::GetLiveSpans(
    const composer::Composer& composer) const {
  // Over the preedit's characters (the candidate's key is the query, whose
  // widths may differ: "?" for "？").
  const std::string preedit = composer.GetStringForPreedit();
  std::vector<live::Span> spans;
  std::string pending;
  size_t pos = 0;
  if (CheckState(CONVERSION | PREDICTION)) {
    // The candidates chosen (e.g. a whole-sentence one, with Space; the
    // prediction chosen, with Tab).
    for (size_t i = 0; i < segments_.conversion_segments_size(); ++i) {
      const converter::Candidate& candidate = GetSelectedCandidate(i);
      // A prediction goes on past the reading typed (taken in by the caller;
      // never past the preedit).
      size_t length = segments_.conversion_segment(i).key_len();
      if (CheckState(PREDICTION)) {
        length = std::min(std::max(length, Util::CharsLen(candidate.key)),
                          Util::CharsLen(preedit) - pos);
      }
      // One block (a whole-sentence candidate, a prediction): in the phrases
      // it is made of, so a cut keeps what is chosen after it.
      // The candidate was chosen by the user (Space, Tab): the blocks made
      // of it are fixed, not converted again behind the user's back.
      const bool single = segments_.conversion_segments_size() == 1;
      if (single) {
        // The candidate's own phrases if it has several, else Mozc's bunsetsu
        // of the reading aligned to its surface; else as one block.
        std::vector<live::Span> inner;
        bool has_inner = AppendInnerSpans(candidate, preedit, length, &inner);
        const std::string part(Util::Utf8SubString(preedit, pos, length));
        if (!(has_inner && inner.size() > 1)) {
          std::vector<live::Span> derived;
          if (AppendAlignedSpans(candidate, part, GetBunsetsuReadings(part),
                                 &derived)) {
            inner = std::move(derived);
            has_inner = true;
          }
        }
        if (has_inner) {
          spans.insert(spans.end(), inner.begin(), inner.end());
          pos += length;
          continue;
        }
      }
      spans.push_back({std::string(Util::Utf8SubString(preedit, pos, length)),
                       candidate.value,
                       single ? live::Origin::kUser : live::Origin::kMachine,
                       /*interim=*/false, Writers(candidate), /*asr=*/"",
                       candidate.applied});
      pos += length;
    }
  } else if (const converter::Candidate* live =
                 GetLiveCandidate(composer, &pending)) {
    const std::vector<live::Writer> writer = Writers(*live);
    size_t value_pos = 0;
    for (const auto& segment : live->inner_segments()) {
      const size_t length = Util::CharsLen(segment.GetKey());
      const size_t value_length = Util::CharsLen(segment.GetValue());
      spans.push_back({std::string(Util::Utf8SubString(preedit, pos, length)),
                       std::string(segment.GetValue()),
                       live::Origin::kMachine, /*interim=*/false,
                       WriterSlice(writer, value_pos, value_length),
                       /*asr=*/"",
                       AppliedSlice(live->applied, value_pos, value_length)});
      pos += length;
      value_pos += value_length;
    }
  }
  const std::string rest(Util::Utf8SubString(preedit, pos));
  if (!rest.empty()) spans.push_back({rest, rest, live::Origin::kMachine});
  // The blocks of voice results (voice_segments.md §5 ④).
  MarkSpoken(SpokenUnits(composer), spans);
  return spans;
}

std::vector<live::Span> EngineConverter::GetSpokenSpans(
    const composer::Composer& composer, const size_t start) const {
  std::vector<live::Span> spans;
  for (const SpokenUnit& unit : SpokenUnits(composer)) {
    if (unit.start < start) continue;
    // A completion is the user's choice, shown as it was accepted.
    spans.push_back({unit.reading, unit.surface, live::Origin::kUser});
  }
  std::vector<SpokenUnit> units = SpokenUnits(composer);
  std::erase_if(units,
                [start](const SpokenUnit& unit) { return unit.start < start; });
  for (SpokenUnit& unit : units) unit.start -= start;
  MarkSpoken(units, spans);
  return spans;
}

std::string EngineConverter::GetPredictionReading() const {
  if (!CheckState(PREDICTION) || segments_.conversion_segments_size() != 1) {
    return "";
  }
  return GetSelectedCandidate(0).key;
}

std::vector<live::Span> EngineConverter::GetLiveShownFirst(
    const composer::Composer& composer) const {
  if (shown_.empty() || !CheckState(PREDICTION | CONVERSION)) {
    return GetLiveSpans(composer);
  }
  // What the conversion showed first, of the reading not committed yet,
  // over the preedit's characters; a span the commit cut into, as its
  // reading (not the model's).
  const std::string preedit = composer.GetStringForPreedit();
  std::vector<live::Span> spans;
  size_t at = 0;   // in the reading shown
  size_t pos = 0;  // in the preedit
  for (const CommitRecord::Shown& shown : shown_) {
    const size_t length = Util::CharsLen(shown.reading);
    const size_t begin = at;
    at += length;
    if (at <= shown_committed_) continue;
    const size_t part =
        begin < shown_committed_ ? at - shown_committed_ : length;
    const std::string reading(Util::Utf8SubString(preedit, pos, part));
    if (part == length) {
      spans.push_back({reading, shown.surface, live::Origin::kMachine,
                       /*interim=*/false, shown.writer, /*asr=*/"",
                       shown.applied});
    } else {
      spans.push_back({reading, reading, live::Origin::kMachine});
    }
    pos += part;
  }
  if (pos != Util::CharsLen(preedit)) return GetLiveSpans(composer);
  return spans;
}

void EngineConverter::CommitLiveBlocks(const composer::Composer& composer,
                                       const commands::Context& context,
                                       CommitRecord record) {
  // The blocks as the conversion segments after the history, committed.
  segments_.clear_conversion_segments();
  for (const CommitRecord::Committed& block : record.committed) {
    if (block.reading.empty()) continue;
    Segment* segment = segments_.add_segment();
    segment->set_key(block.reading);
    segment->set_segment_type(Segment::FIXED_VALUE);
    converter::Candidate* candidate = segment->add_candidate();
    candidate->key = block.reading;
    candidate->content_key = block.reading;
    candidate->value = block.surface;
    candidate->content_value = block.surface;
  }
  if (segments_.conversion_segments_size() == 0) {
    ResetState();
    return;
  }
  ConversionRequest::Options options;
  SetRequestType(ConversionRequest::CONVERSION, options);
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetComposer(composer)
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .Build();
  // What the model showed and the user committed unchanged is not learned as
  // a choice (ConversionRequest::IsModelOutputAsShown()).
  const ConversionRequest finish_request =
      ConversionRequestBuilder()
          .SetConversionRequestView(conversion_request)
          .SetModelOutputAsShown(ModelOutputAsShown(record))
          .Build();
  Learn(conversion_request, std::move(record));
  FinishConversion(finish_request);
  // FinishConversion leaves the history only: no conversion segments any
  // more, so a state that shows them (the suggestion before the commit)
  // would index past them in FillOutput (a crash of the server, seen by the
  // Windows TIP as the rest of the text vanishing). What is shown goes on in
  // the live editor and the composer.
  ResetState();
}

std::optional<std::vector<live::Span>> EngineConverter::Display(
    const std::string& left, const std::string& reading,
    const std::vector<live::FixedSpan>& fixed) {
  return LiveSpans(left, reading, /*start=*/true, fixed);
}

std::optional<std::vector<live::Span>> EngineConverter::Peek(
    const std::string& left, const std::string& reading,
    const std::vector<live::FixedSpan>& fixed) {
  return LiveSpans(left, reading, /*start=*/false, fixed);
}

std::string EngineConverter::Quick(const std::string& left,
                                   const std::string& reading) {
  std::string value;
  for (const live::Span& span : MozcAround(left, reading, {})) {
    value += span.display;
  }
  return value;
}

std::vector<std::string> EngineConverter::Candidates(
    const std::string& left, const std::string& reading,
    const bool words_first) {
  std::vector<std::string> values;
  auto add = [&](const std::string& value) {
    if (!value.empty() &&
        std::find(values.begin(), values.end(), value) == values.end()) {
      values.push_back(value);
    }
  };
  const ConversionRequest request = LiveConversionRequest(
      *request_, *config_, live_context_, left, reading);
  // A word block: the user dictionary's words of the reading first
  // (voice_segments.md §5 ⑤), among Mozc's candidates for it as one
  // segment.
  Segments one;
  const bool one_ok = converter_->StartConversion(request, &one) &&
                      one.conversion_segments_size() > 0;
  if (words_first && one_ok) {
    Segments words = one;
    const size_t length = Util::CharsLen(reading);
    const size_t first = words.conversion_segment(0).key_len();
    if (words.conversion_segments_size() == 1 ||
        (first < length &&
         converter_->ResizeSegment(&words, request, 0,
                                   static_cast<int>(length - first)))) {
      const Segment& segment = words.conversion_segment(0);
      for (size_t i = 0; i < segment.candidates_size(); ++i) {
        const converter::Candidate& c = segment.candidate(i);
        if ((c.attributes & converter::Attribute::USER_DICTIONARY) &&
            c.key == request.key()) {
          add(c.value);
        }
      }
    }
  }
  // No new conversion by the supplemental model: what the block shows is
  // already its conversion (made while typing), the first of the menu (the
  // editor puts it there); a conversion of the block alone would make the
  // user wait for the model (a full decode, its prompt never cached) for a
  // candidate rarely other than that (candidate_lists.md §2.6).
  // Mozc's candidates for the reading as one segment.
  if (one_ok) {
    const size_t length = Util::CharsLen(reading);
    const size_t first = one.conversion_segment(0).key_len();
    if (one.conversion_segments_size() > 1 && first < length &&
        !converter_->ResizeSegment(&one, request, 0,
                                   static_cast<int>(length - first))) {
      // Several segments: their top candidates together.
      std::string value;
      for (const Segment& segment : one.conversion_segments()) {
        if (segment.candidates_size() > 0) value += segment.candidate(0).value;
      }
      add(value);
    }
    if (one.conversion_segments_size() == 1) {
      const Segment& segment = one.conversion_segment(0);
      for (size_t i = 0; i < segment.candidates_size(); ++i) {
        add(segment.candidate(i).value);
      }
    }
  }
  add(reading);
  return values;
}

void EngineConverter::ApplySegmentResize(const composer::Composer& composer,
                                         int offset_length) {
  DCHECK(request_);
  DCHECK(config_);
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetComposer(composer)
          .SetRequestView(*request_)
          .SetConfigView(*config_)
          .SetRequestType(ConversionRequest::CONVERSION)
          .Build();
  if (!converter_->ResizeSegment(&segments_, conversion_request, segment_index_,
                                 offset_length)) {
    return;
  }
  UpdateCandidateList();
  // Clears selected index of a focused segment and trailing segments.
  selected_candidate_indices_.resize(segments_.conversion_segments_size());
  std::fill(selected_candidate_indices_.begin() + segment_index_ + 1,
            selected_candidate_indices_.end(), 0);
  UpdateSelectedCandidateIndex();
}

void EngineConverter::CandidateNext(const composer::Composer& composer) {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  ResetResult();

  MaybeExpandPrediction(composer);
  candidate_list_.MoveNext();
  candidate_list_visible_ = true;
  UpdateSelectedCandidateIndex();
  SegmentFocus();
}

void EngineConverter::CandidateNextPage() {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  ResetResult();

  candidate_list_.MoveNextPage();
  candidate_list_visible_ = true;
  UpdateSelectedCandidateIndex();
  SegmentFocus();
}

void EngineConverter::CandidatePrev() {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  ResetResult();

  candidate_list_.MovePrev();
  candidate_list_visible_ = true;
  UpdateSelectedCandidateIndex();
  SegmentFocus();
}

void EngineConverter::CandidatePrevPage() {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  ResetResult();

  candidate_list_.MovePrevPage();
  candidate_list_visible_ = true;
  UpdateSelectedCandidateIndex();
  SegmentFocus();
}

void EngineConverter::CandidateMoveToId(const int id,
                                        const composer::Composer& composer) {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  ResetResult();

  if (CheckState(SUGGESTION)) {
    // This method makes a candidate focused but SUGGESTION state cannot
    // have focused candidate.
    // To solve this conflict we call Predict() method to transit to
    // PREDICTION state, on which existence of focused candidate is acceptable.
    Predict(composer);
  }
  DCHECK(CheckState(PREDICTION | CONVERSION));

  candidate_list_.MoveToId(id);
  candidate_list_visible_ = false;
  UpdateSelectedCandidateIndex();
  SegmentFocus();
}

void EngineConverter::CandidateMoveToPageIndex(const size_t index) {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  ResetResult();

  candidate_list_.MoveToPageIndex(index);
  candidate_list_visible_ = false;
  UpdateSelectedCandidateIndex();
  SegmentFocus();
}

bool EngineConverter::CandidateMoveToShortcut(const char shortcut) {
  DCHECK(CheckState(PREDICTION | CONVERSION));

  if (!candidate_list_visible_) {
    MOZC_VLOG(1) << "Candidate list is not displayed.";
    return false;
  }

  const absl::string_view shortcuts(GetCandidateShortcuts(selection_shortcut_));
  if (shortcuts.empty()) {
    MOZC_VLOG(1) << "No shortcuts";
    return false;
  }

  // Check if the input character is in the shortcut.
  // TODO(komatsu): Support non ASCII characters such as Unicode and
  // special keys.
  const absl::string_view::size_type index = shortcuts.find(shortcut);
  if (index == absl::string_view::npos) {
    MOZC_VLOG(1) << "shortcut is not a member of shortcuts.";
    return false;
  }

  if (!candidate_list_.MoveToPageIndex(index)) {
    MOZC_VLOG(1) << "shortcut is out of the range.";
    return false;
  }
  UpdateSelectedCandidateIndex();
  ResetResult();
  SegmentFocus();
  return true;
}

void EngineConverter::SetCandidateListVisible(bool visible) {
  candidate_list_visible_ = visible;
}

void EngineConverter::PopOutput(const composer::Composer& composer,
                                commands::Output* output) {
  FillOutput(composer, output);
  updated_command_ = converter::Candidate::DEFAULT_COMMAND;
  ResetResult();
}

namespace {
void MaybeFillConfig(converter::Candidate::Command command,
                     const config::Config& base_config,
                     commands::Output* output) {
  if (command == converter::Candidate::DEFAULT_COMMAND) {
    return;
  }

  *output->mutable_config() = base_config;
  switch (command) {
    case converter::Candidate::ENABLE_INCOGNITO_MODE:
      output->mutable_config()->set_incognito_mode(true);
      break;
    case converter::Candidate::DISABLE_INCOGNITO_MODE:
      output->mutable_config()->set_incognito_mode(false);
      break;
    case converter::Candidate::ENABLE_PRESENTATION_MODE:
      output->mutable_config()->set_presentation_mode(true);
      break;
    case converter::Candidate::DISABLE_PRESENTATION_MODE:
      output->mutable_config()->set_presentation_mode(false);
      break;
    default:
      LOG(WARNING) << "Unknown command: " << command;
      break;
  }
}
}  // namespace

bool EngineConverter::ModelDecidesLiveConversion() const {
  return request_->enable_live_conversion() &&
         converter_->GetLoadedSupplementalModel() != nullptr;
}

void EngineConverter::FinishConversion(const ConversionRequest& request) {
  if (!ModelDecidesLiveConversion()) {
    converter_->FinishConversion(request, &segments_);
    return;
  }
  ConversionRequest::Options options = request.options();
  options.history_prediction_only = true;
  const ConversionRequest finish_request = ConversionRequestBuilder()
                                               .SetConversionRequestView(request)
                                               .SetOptions(std::move(options))
                                               .Build();
  converter_->FinishConversion(finish_request, &segments_);
}

const converter::Candidate* EngineConverter::GetLiveCandidate(
    const composer::Composer& composer, std::string* pending) const {
  if (!request_->enable_live_conversion() || !CheckState(SUGGESTION) ||
      composer.Empty() || segments_.conversion_segments_size() != 1) {
    return nullptr;
  }
  const Segment& segment = segments_.conversion_segment(0);
  if (segment.candidates_size() == 0) {
    return nullptr;
  }
  const converter::Candidate& candidate = segment.candidate(0);
  // Only a candidate for the whole reading, possibly followed by romaji that
  // is still being typed (the prediction query drops it). Compare with the
  // query rather than the preedit: their character widths differ ("?" vs
  // "？"). Longer predictions and anything else show the kana as usual.
  const std::string query = composer.GetQueryForPrediction();
  if (candidate.key.empty() || !IsQueryKey(candidate.key, query)) {
    return nullptr;
  }
  // A short input is shown in kana: converted, it would flicker at the
  // start of every input and is mostly wrong without context. What is shown,
  // Enter, Space and Tab all go by this. A spoken part is shown as spoken.
  if (IsShortInput(composer)) return nullptr;
  const std::string preedit = composer.GetStringForPreedit();
  const absl::string_view rest =
      Util::Utf8SubString(preedit, Util::CharsLen(query));
  if (!rest.empty() && Util::GetScriptType(rest) != Util::ALPHABET) {
    return nullptr;
  }
  if (pending) *pending = std::string(rest);
  return &candidate;
}

bool EngineConverter::IsShortInput(const composer::Composer& composer) const {
  const int32_t short_kana = std::clamp<int32_t>(
      config_->zen_config().short_kana_chars(), 0, 5);
  return Util::CharsLen(composer.GetQueryForPrediction()) <=
             static_cast<size_t>(short_kana) &&
         SpokenUnits(composer).empty();
}

std::optional<converter::Candidate> EngineConverter::ShortInputInKana(
    const composer::Composer& composer) const {
  // Only while live conversion shows the input (a password field shows no
  // suggestion: nothing is shown in kana there).
  if (!CheckState(SUGGESTION)) return std::nullopt;
  return KanaOfShortInput(composer);
}

std::optional<converter::Candidate> EngineConverter::KanaOfShortInput(
    const composer::Composer& composer) const {
  if (!request_->enable_live_conversion() || composer.Empty() ||
      !IsShortInput(composer)) {
    return std::nullopt;
  }
  const std::string query = composer.GetQueryForPrediction();
  // Romaji still being typed ("わｎ") is shown as it is, not a candidate.
  if (Util::CharsLen(composer.GetStringForPreedit()) !=
      Util::CharsLen(query)) {
    return std::nullopt;
  }
  converter::Candidate kana;
  kana.key = query;
  kana.content_key = query;
  kana.value = composer.GetStringForSubmission();
  kana.content_value = kana.value;
  converter::InnerSegmentBoundaryBuilder builder;
  builder.Add(kana.key.size(), kana.value.size(), kana.key.size(),
              kana.value.size());
  kana.inner_segment_boundary = builder.Build(kana.key, kana.value);
  return kana;
}

void EngineConverter::MergeSameWritingsInList() {
  if (segments_.conversion_segments_size() != 1) return;
  Segment* segment = segments_.mutable_conversion_segment(0);
  const size_t size = segment->candidates_size();
  MergeSameWritings(segment);
  if (segment->candidates_size() == size) return;
  UpdateCandidateList();
  InitializeSelectedCandidateIndices();
}

void EngineConverter::PutShownFirst(const converter::Candidate& shown) {
  if (segments_.conversion_segments_size() != 1) return;
  MoveOrInsertFirst(segments_.mutable_conversion_segment(0), shown);
  UpdateCandidateList();
  InitializeSelectedCandidateIndices();
}

void EngineConverter::FillPreedit(const composer::Composer& composer,
                                  commands::Preedit* preedit) const {
  output::FillPreedit(composer, preedit);
}

void EngineConverter::FillOutput(const composer::Composer& composer,
                                 commands::Output* output) const {
  if (!output) {
    LOG(ERROR) << "output is nullptr.";
    return;
  }
  if (result_.has_value()) {
    FillResult(output->mutable_result());
  }
  if (CheckState(COMPOSITION)) {
    if (!composer.Empty()) {
      output::FillPreedit(composer, output->mutable_preedit());
    }
  }

  MaybeFillConfig(updated_command_, *config_, output);

  if (!IsActive()) {
    return;
  }

  // Composition on Suggestion
  if (CheckState(SUGGESTION)) {
    // When the suggestion comes from zero query suggestion, the
    // composer is empty.  In that case, preedit is not rendered.
    std::string pending;
    if (const converter::Candidate* live = GetLiveCandidate(composer, &pending)) {
      output::FillLivePreedit(composer.GetStringForPreedit(),
                              absl::StrCat(live->value, pending),
                              output->mutable_preedit());
    } else if (!composer.Empty()) {
      output::FillPreedit(composer, output->mutable_preedit());
    }
  } else if (CheckState(PREDICTION | CONVERSION)) {
    // Conversion on Prediction or Conversion
    FillConversion(output->mutable_preedit());
  }
  // Candidate list
  if (CheckState(SUGGESTION | PREDICTION | CONVERSION) &&
      candidate_list_visible_) {
    FillCandidateWindow(output->mutable_candidate_window());
  }

  // All candidate words
  if (CheckState(SUGGESTION | PREDICTION | CONVERSION)) {
    FillAllCandidateWords(output->mutable_all_candidate_words());
    // The bounds check must happen before mutable_incognito_candidate_words()
    // so that the field is not materialized (and hence
    // has_incognito_candidate_words() stays false) when the incognito
    // prediction produced no segments.
    if (request_->fill_incognito_candidate_words() &&
        segment_index_ < incognito_segments_.conversion_segments_size()) {
      FillIncognitoCandidateWords(output->mutable_incognito_candidate_words());
    }
  }

  // For debug. Removed candidate words through the conversion process.
  if (CheckState(SUGGESTION | PREDICTION | CONVERSION) &&
      segment_index_ < segments_.conversion_segments_size()) {
    output::FillRemovedCandidates(
        segments_.conversion_segment(segment_index_),
        output->mutable_removed_candidate_words_for_debug());
  }
}

EngineConverter* EngineConverter::Clone() const {
  EngineConverter* engine_converter =
      new EngineConverter(converter_, request_, config_);
  *engine_converter = *this;

  if (engine_converter->CheckState(SUGGESTION | PREDICTION | CONVERSION)) {
    // UpdateCandidateList() is not simple setter and it uses some members.
    engine_converter->UpdateCandidateList();
    engine_converter->candidate_list_.MoveToId(candidate_list_.focused_id());
    engine_converter->SetCandidateListVisible(candidate_list_visible_);
  }

  return engine_converter;
}

void EngineConverter::ResetResult() { result_.Clear(); }

void EngineConverter::ResetState() {
  state_ = COMPOSITION;
  segment_index_ = 0;
  shown_.clear();
  shown_committed_ = 0;
  model_output_as_shown_.clear();
  previous_suggestions_.clear();
  candidate_list_visible_ = false;
  candidate_list_.Clear();
  selected_candidate_indices_.clear();
  incognito_segments_.Clear();
}

void EngineConverter::SegmentFocus() {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  if (!converter_->FocusSegmentValue(
          &segments_, segment_index_,
          GetCandidateIndexForConverter(segment_index_))) {
    LOG(ERROR) << "FocusSegmentValue failed";
  }
}

void EngineConverter::SegmentFix() {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  if (!converter_->CommitSegmentValue(
          &segments_, segment_index_,
          GetCandidateIndexForConverter(segment_index_))) {
    LOG(WARNING) << "CommitSegmentValue failed";
    return;
  }
  // CommitSegmentValue moves the selected candidate to candidate(0),
  // so reset the selected index for this segment to 0.
  if (segment_index_ < selected_candidate_indices_.size()) {
    selected_candidate_indices_[segment_index_] = 0;
  }
}

void EngineConverter::GetPreedit(const size_t index, const size_t size,
                                 std::string* preedit) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  DCHECK(index + size <= segments_.conversion_segments_size());
  DCHECK(preedit);

  preedit->clear();
  if (CheckState(CONVERSION)) {
    const size_t end = index + size;
    for (size_t i = index; i < end; i += GetSegmentSpan(i)) {
      const Segment& segment = segments_.conversion_segment(i);
      const converter::Candidate& candidate = GetSelectedCandidate(i);
      if (candidate.effective_converted_segment_count() > 1 &&
          !candidate.key.empty()) {
        preedit->append(candidate.key);
      } else {
        preedit->append(segment.key());
      }
    }
  } else {
    DCHECK(CheckState(SUGGESTION | PREDICTION));
    // In suggestion or prediction modes, each key may have
    // different keys, so content_key is used although it is
    // possibly dropped the conjugational word (ex. the content_key
    // of "はしる" is "はし").
    for (size_t i = index; i < size; ++i) {
      preedit->append(GetSelectedCandidate(i).content_key);
    }
  }
}

void EngineConverter::GetConversion(const size_t index, const size_t size,
                                    std::string* conversion) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  DCHECK(index + size <= segments_.conversion_segments_size());
  DCHECK(conversion);

  conversion->clear();
  const size_t end = index + size;
  for (size_t i = index; i < end; i += GetSegmentSpan(i)) {
    conversion->append(GetSelectedCandidateValue(i));
  }
}

void EngineConverter::UpdateResultTokens(const size_t index,
                                         const size_t size) {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  DCHECK(index + size <= segments_.conversion_segments_size());

  auto add_tokens = [this](absl::string_view content_key,
                           absl::string_view content_value,
                           absl::string_view functional_key,
                           absl::string_view functional_value) {
    commands::ResultToken* token1 = result_.add_tokens();
    token1->set_key(content_key);
    token1->set_value(content_value);
    if (!functional_key.empty() || !functional_value.empty()) {
      commands::ResultToken* token2 = result_.add_tokens();
      token2->set_key(functional_key);
      token2->set_value(functional_value);
    }
  };

  const size_t end = index + size;
  for (size_t i = index; i < end; i += GetSegmentSpan(i)) {
    const int cand_idx = GetCandidateIndexForConverter(i);
    const converter::Candidate& candidate =
        segments_.conversion_segment(i).candidate(cand_idx);
    const int first_token_idx = result_.tokens_size();

    for (const auto& it : candidate.inner_segments()) {
      add_tokens(it.GetContentKey(), it.GetContentValue(),
                 it.GetFunctionalKey(), it.GetFunctionalValue());
    }
    // Set lid and rid to the first and last tokens respectively.
    // Other lids and rids are filled with the default POS (i.e. -1 as unknown).
    const int last_token_idx = result_.tokens_size() - 1;
    DCHECK_GE(last_token_idx, first_token_idx);
    result_.mutable_tokens(first_token_idx)->set_lid(candidate.lid);
    result_.mutable_tokens(last_token_idx)->set_rid(candidate.rid);
  }
}

size_t EngineConverter::GetConsumedPreeditSize(const size_t index,
                                               const size_t size) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  DCHECK(index + size <= segments_.conversion_segments_size());

  if (CheckState(SUGGESTION | PREDICTION)) {
    DCHECK_EQ(1, size);
    const Segment& segment = segments_.conversion_segment(0);
    const int id = GetCandidateIndexForConverter(0);
    const converter::Candidate& candidate = segment.candidate(id);
    return (candidate.attributes & converter::Attribute::PARTIALLY_KEY_CONSUMED)
               ? candidate.consumed_key_size
               : kConsumedAllCharacters;
  }

  DCHECK(CheckState(CONVERSION));
  // If the selected candidate on the first segment covers all conversion
  // segments, all characters are considered consumed.
  if (IsFullSentenceCandidateSelected()) {
    return kConsumedAllCharacters;
  }
  size_t result = 0;
  for (size_t i = index; i < size; ++i) {
    const int id = GetCandidateIndexForConverter(i);
    const converter::Candidate& candidate =
        segments_.conversion_segment(i).candidate(id);
    DCHECK(
        !(candidate.attributes & converter::Attribute::PARTIALLY_KEY_CONSUMED));
    result += segments_.conversion_segment(i).key_len();
  }
  return result;
}

bool EngineConverter::MaybePerformCommandCandidate(const size_t index,
                                                   const size_t size) {
  // If a candidate has the command attribute, Cancel is performed
  // instead of Commit after executing the specified action.
  for (size_t i = index; i < size; ++i) {
    const int id = GetCandidateIndexForConverter(i);
    const converter::Candidate& candidate =
        segments_.conversion_segment(i).candidate(id);
    if (candidate.attributes & converter::Attribute::COMMAND_CANDIDATE) {
      switch (candidate.command) {
        case converter::Candidate::DEFAULT_COMMAND:
          // Do nothing
          break;
        case converter::Candidate::ENABLE_INCOGNITO_MODE:
        case converter::Candidate::DISABLE_INCOGNITO_MODE:
        case converter::Candidate::ENABLE_PRESENTATION_MODE:
        case converter::Candidate::DISABLE_PRESENTATION_MODE:
          updated_command_ = candidate.command;
          break;
        default:
          LOG(WARNING) << "Unknown command: " << candidate.command;
          break;
      }
      return true;
    }
  }
  return false;
}

bool EngineConverter::UpdateResult(size_t index, size_t size,
                                   size_t* consumed_key_size) {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));

  // If command candidate is performed, result is not updated and
  // returns false.
  if (MaybePerformCommandCandidate(index, size)) {
    return false;
  }

  std::string preedit, conversion;
  GetPreedit(index, size, &preedit);
  GetConversion(index, size, &conversion);
  if (consumed_key_size) {
    *consumed_key_size = GetConsumedPreeditSize(index, size);
  }
  output::FillConversionResult(preedit, conversion, &result_);
  output::FillCursorOffsetResult(CalculateCursorOffset(conversion), &result_);
  UpdateResultTokens(index, size);
  return true;
}

namespace {
// Convert transliteration::TransliterationType to id used in the
// converter.  The id number are negative values, and 0 of
// transliteration::TransliterationType is bound for -1 of the id.
int GetT13nId(const transliteration::TransliterationType type) {
  return -(type + 1);
}
}  // namespace

void EngineConverter::AppendCandidateList() {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));

  // Meta candidates are added iff |candidate_list_| is empty.
  // This is because if |candidate_list_| is not empty we cannot decide
  // where to add meta candidates, especially use_cascading_window flag
  // is true (If there are two or more sub candidate lists, and existent
  // meta candidates are not located in the same list (distributed over
  // some lists), the most appropriate location to be added new meta candidates
  // cannot be decided).
  const bool add_meta_candidates = (candidate_list_.size() == 0);

  DCHECK_LT(segment_index_, segments_.conversion_segments_size());
  const Segment& segment = segments_.conversion_segment(segment_index_);

  auto get_candidate_dedup_key =
      [](const converter::Candidate& c) -> absl::string_view {
    return c.value;
  };

  for (size_t i = candidate_list_.next_available_id();
       i < segment.candidates_size(); ++i) {
    const converter::Candidate& c = segment.candidate(i);
    candidate_list_.AddCandidate(i, get_candidate_dedup_key(c));
    // if candidate has spelling correction attribute,
    // always display the candidate to let user know the
    // miss spelled candidate.
    if (i < 10 && (segment.candidate(i).attributes &
                   converter::Attribute::READING_CORRECTION)) {
      candidate_list_visible_ = true;
    }
  }

  const bool focused =
      (request_type_ != ConversionRequest::SUGGESTION &&
       request_type_ != ConversionRequest::PARTIAL_SUGGESTION &&
       request_type_ != ConversionRequest::PARTIAL_PREDICTION);
  candidate_list_.set_focused(focused);

  if (segment.meta_candidates_size() == 0) {
    // For suggestion mode, it is natural that T13N is not initialized.
    if (CheckState(SUGGESTION)) {
      return;
    }
    // For other modes, records |segment| just in case.
    MOZC_VLOG(1) << "T13N is not initialized: " << segment.key();
    return;
  }

  if (!add_meta_candidates) {
    return;
  }

  // Set transliteration candidates
  CandidateList* transliterations;
  if (use_cascading_window_) {
    transliterations = candidate_list_.AddSubCandidateList();
    transliterations->set_rotate(false);
    transliterations->set_focused(true);

    constexpr char kT13nLabel[] = "そのほかの文字種";
    transliterations->set_name(kT13nLabel);
  } else {
    transliterations = &candidate_list_;
  }

  // Add transliterations.
  for (size_t i = 0; i < transliteration::NUM_T13N_TYPES; ++i) {
    const transliteration::TransliterationType type =
        transliteration::TransliterationTypeArray[i];
    transliterations->AddCandidateWithAttributes(
        GetT13nId(type), get_candidate_dedup_key(segment.meta_candidate(i)),
        GetT13nAttributes(type));
  }
}

void EngineConverter::UpdateCandidateList() {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  candidate_list_.Clear();
  AppendCandidateList();
}

int EngineConverter::GetCandidateIndexForConverter(
    const size_t segment_index) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  // If segment_index does not point to the focused segment, the value
  // should be always zero.
  if (segment_index != segment_index_) {
    return 0;
  }
  return candidate_list_.focused_id();
}

std::string EngineConverter::GetSelectedCandidateValue(
    const size_t segment_index) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  const int id = GetCandidateIndexForConverter(segment_index);
  const converter::Candidate& candidate =
      segments_.conversion_segment(segment_index).candidate(id);
  if (candidate.attributes & converter::Attribute::COMMAND_CANDIDATE) {
    // Return an empty string, however this path should not be reached.
    return "";
  }
  return candidate.value;
}

const converter::Candidate& EngineConverter::GetSelectedCandidate(
    const size_t segment_index) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  const int id = GetCandidateIndexForConverter(segment_index);
  return segments_.conversion_segment(segment_index).candidate(id);
}

size_t EngineConverter::GetSegmentSpan(const size_t segment_index) const {
  const converter::Candidate& candidate = GetSelectedCandidate(segment_index);
  const size_t count = candidate.effective_converted_segment_count();
  if (segment_index < segment_index_ &&
      segment_index + count > segment_index_) {
    return segment_index_ - segment_index;
  }
  return count;
}

bool EngineConverter::IsFullSentenceCandidateSelected() const {
  if (segment_index_ != 0) {
    return false;
  }
  return GetSelectedCandidate(0).effective_converted_segment_count() >=
         segments_.conversion_segments_size();
}

void EngineConverter::FillConversion(commands::Preedit* preedit) const {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  output::FillConversion(segments_, segment_index_,
                         candidate_list_.focused_id(), preedit);
}

void EngineConverter::FillResult(commands::Result* result) const {
  *result = result_;
}

void EngineConverter::FillCandidateWindow(
    commands::CandidateWindow* candidate_window) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  if (!candidate_list_visible_) {
    return;
  }

  // The position to display the candidate window.
  size_t position = 0;
  for (size_t i = 0; i < segment_index_; i += GetSegmentSpan(i)) {
    position += Util::CharsLen(GetSelectedCandidate(i).value);
  }

  // Temporarily added to see if this condition is really satisfied in the
  // real world or not.
  if constexpr (port::IsChannelDev()) {
    CHECK_LT(0, segments_.conversion_segments_size());
  }
  if (segment_index_ >= segments_.conversion_segments_size()) {
    LOG(WARNING) << "Invalid segment_index_: " << segment_index_
                 << ", segments_size: " << segments_.conversion_segments_size();
    return;
  }

  const Segment& segment = segments_.conversion_segment(segment_index_);
  output::FillCandidateWindow(segment, candidate_list_, position,
                              candidate_window);

  // Shortcut keys
  if (CheckState(PREDICTION | CONVERSION)) {
    output::FillShortcuts(GetCandidateShortcuts(selection_shortcut_),
                          candidate_window);
  }

  // Store category
  switch (request_type_) {
    case ConversionRequest::CONVERSION:
      candidate_window->set_category(commands::CONVERSION);
      break;
    case ConversionRequest::PREDICTION:
      candidate_window->set_category(commands::PREDICTION);
      break;
    case ConversionRequest::SUGGESTION:
      candidate_window->set_category(commands::SUGGESTION);
      break;
    case ConversionRequest::PARTIAL_PREDICTION:
      // Not PREDICTION because we do not want to get focused candidate.
      candidate_window->set_category(commands::SUGGESTION);
      break;
    case ConversionRequest::PARTIAL_SUGGESTION:
      candidate_window->set_category(commands::SUGGESTION);
      break;
    default:
      LOG(WARNING) << "Unknown request type: " << request_type_;
      candidate_window->set_category(commands::CONVERSION);
      break;
  }

  if (candidate_window->has_usages()) {
    candidate_window->mutable_usages()->set_category(commands::USAGE);
  }
  if (candidate_window->has_sub_candidate_window()) {
    // TODO(komatsu): Subcandidate is not always for transliterations.
    // The category of the sub candidate window should be checked.
    candidate_window->mutable_sub_candidate_window()->set_category(
        commands::TRANSLITERATION);
  }

  // Store display type
  candidate_window->set_display_type(commands::MAIN);
  if (candidate_window->has_usages()) {
    candidate_window->mutable_usages()->set_display_type(commands::CASCADE);
  }
  if (candidate_window->has_sub_candidate_window()) {
    // TODO(komatsu): Sub candidate window is not always for transliterations.
    // The category of the sub candidate window should be checked.
    candidate_window->mutable_sub_candidate_window()->set_display_type(
        commands::CASCADE);
  }

  // Store footer.
  output::FillFooter(candidate_window->category(), candidate_window);
}

void EngineConverter::FillAllCandidateWords(
    commands::CandidateList* candidates) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  commands::Category category;
  switch (request_type_) {
    case ConversionRequest::CONVERSION:
      category = commands::CONVERSION;
      break;
    case ConversionRequest::PREDICTION:
      category = commands::PREDICTION;
      break;
    case ConversionRequest::SUGGESTION:
      category = commands::SUGGESTION;
      break;
    case ConversionRequest::PARTIAL_PREDICTION:
      // Not PREDICTION because we do not want to get focused candidate.
      category = commands::SUGGESTION;
      break;
    case ConversionRequest::PARTIAL_SUGGESTION:
      category = commands::SUGGESTION;
      break;
    default:
      LOG(WARNING) << "Unknown request type: " << request_type_;
      category = commands::CONVERSION;
      break;
  }

  if (segment_index_ >= segments_.conversion_segments_size()) {
    LOG(WARNING) << "Invalid segment_index_: " << segment_index_
                 << ", segments_size: " << segments_.conversion_segments_size();
    return;
  }
  const Segment& segment = segments_.conversion_segment(segment_index_);
  output::FillAllCandidateWords(segment, candidate_list_, category, candidates);
}

void EngineConverter::FillIncognitoCandidateWords(
    commands::CandidateList* candidates) const {
  // |incognito_segments_| can be empty when the incognito prediction failed
  // to produce suggestions (e.g. no user history in incognito mode).  The
  // caller (FillOutput) checks the size before materializing the output field,
  // so this precondition is guaranteed to hold here.
  DCHECK_LT(segment_index_, incognito_segments_.conversion_segments_size());
  const Segment& segment =
      incognito_segments_.conversion_segment(segment_index_);
  for (size_t i = 0; i < segment.candidates_size(); ++i) {
    commands::CandidateWord* candidate_word_proto =
        candidates->add_candidates();
    const converter::Candidate cand = segment.candidate(i);

    candidate_word_proto->set_id(i);
    candidate_word_proto->set_index(i);
    candidate_word_proto->set_key(cand.key);
    candidate_word_proto->set_value(cand.value);
  }
}

void EngineConverter::SetRequest(
    std::shared_ptr<const commands::Request> request) {
  DCHECK(request);
  request_ = std::move(request);
  candidate_list_.set_page_size(request_->candidate_page_size());
}

void EngineConverter::SetConfig(std::shared_ptr<const config::Config> config) {
  DCHECK(config);
  config_ = std::move(config);
  updated_command_ = converter::Candidate::DEFAULT_COMMAND;
  selection_shortcut_ = config_->selection_shortcut();
  use_cascading_window_ = config_->use_cascading_window();
}

void EngineConverter::OnStartComposition(const commands::Context& context) {
  bool revision_changed = false;
  if (context.has_revision()) {
    revision_changed = (context.revision() != client_revision_);
    client_revision_ = context.revision();
  }
  if (!context.has_preceding_text()) {
    // In this case, reset history segments when the revision is mismatched.
    if (revision_changed) {
      converter_->ResetConversion(&segments_);
    }
    return;
  }

  absl::string_view preceding_text = context.preceding_text();
  // If preceding text is empty, it is OK to reset the history segments by
  // calling ResetConversion.
  if (preceding_text.empty()) {
    converter_->ResetConversion(&segments_);
    return;
  }

  // Hereafter, we keep the existing history segments as long as it is
  // consistent with the preceding text even when revision_changed is true.
  std::string history_text;
  for (const Segment& segment : segments_) {
    if (segment.segment_type() != Segment::HISTORY) {
      break;
    }
    if (segment.candidates_size() == 0) {
      break;
    }
    history_text.append(segment.candidate(0).value);
  }

  if (!history_text.empty()) {
    // Compare |preceding_text| with |history_text| to check if the history
    // segments are still valid or not.
    DCHECK(!preceding_text.empty());
    DCHECK(!history_text.empty());
    if (preceding_text.size() > history_text.size()) {
      if (preceding_text.ends_with(history_text)) {
        // History segments seem to be consistent with preceding text.
        return;
      }
    } else {
      if (history_text.ends_with(preceding_text)) {
        // History segments seem to be consistent with preceding text.
        return;
      }
    }
  }

  // Here we reconstruct history segments from |preceding_text| regardless
  // of revision mismatch. If it fails the history segments is cleared anyway.
  if (!converter_->ReconstructHistory(&segments_, preceding_text)) {
    LOG(WARNING) << "ReconstructHistory failed.";
    DLOG(WARNING) << "preceding_text: " << preceding_text
                  << ", segments: " << segments_.DebugString();
  }
}

void EngineConverter::UpdateSelectedCandidateIndex() {
  int index;
  const Candidate& focused_candidate = candidate_list_.focused_candidate();
  if (focused_candidate.HasSubcandidateList()) {
    const int t13n_index =
        focused_candidate.subcandidate_list().focused_index();
    index = -1 - t13n_index;
  } else {
    // TODO(hsumita): Use id instead of focused index.
    index = candidate_list_.focused_index();
  }
  selected_candidate_indices_[segment_index_] = index;
}

void EngineConverter::InitializeSelectedCandidateIndices() {
  selected_candidate_indices_.clear();
  selected_candidate_indices_.resize(segments_.conversion_segments_size());
}

void EngineConverter::UpdateCandidateStats(absl::string_view base_name,
                                           int32_t index) {
  std::string name;
  if (index < 0) {
    name = "TransliterationCandidates";
    index = -1 - index;
  } else {
    absl::StrAppend(&name, base_name, "Candidates");
  }

  if (index <= 9) {
    absl::StrAppend(&name, index);
  } else {
    name += "GE10";
  }
}

void EngineConverter::CommitSegmentsSize(
    EngineConverterInterface::State commit_state,
    const commands::Context& context) {
  size_t commit_segment_size = 0;
  switch (commit_state) {
    case COMPOSITION:
      commit_segment_size = 0;
      break;
    case SUGGESTION:
    case PREDICTION:
      commit_segment_size = 1;
      break;
    case CONVERSION:
      commit_segment_size = segments_.conversion_segments_size();
      break;
    default:
      LOG(DFATAL) << "Unexpected state: " << commit_state;
  }
  CommitSegmentsSize(commit_segment_size);
}

void EngineConverter::CommitSegmentsSize(size_t commit_segments_size) {
  CHECK_LE(commit_segments_size, selected_candidate_indices_.size());
  const auto it = selected_candidate_indices_.begin();
  selected_candidate_indices_.erase(it, it + commit_segments_size);
}

// Sets request type and update the engine_converter's state
void EngineConverter::SetRequestType(
    ConversionRequest::RequestType request_type,
    ConversionRequest::Options& options) {
  request_type_ = request_type;
  options.request_type = request_type;
}

}  // namespace engine
}  // namespace mozc

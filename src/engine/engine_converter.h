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

// A class handling the converter as an interface for the session layer.

#ifndef MOZC_ENGINE_ENGINE_CONVERTER_H_
#define MOZC_ENGINE_ENGINE_CONVERTER_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/string_view.h"
#include "converter/candidate.h"
#include "converter/converter_interface.h"
#include "converter/segments.h"
#include "engine/candidate_list.h"
#include "engine/commit_record.h"
#include "engine/engine_converter_interface.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "transliteration/transliteration.h"

namespace mozc {
namespace engine {

// Class handling ConverterInterface with a session state.  This class
// support stateful operations related with the converter.
class EngineConverter : public EngineConverterInterface,
                        public live::ConversionProvider {
 public:
  EngineConverter(std::shared_ptr<const ConverterInterface> converter,
                  std::shared_ptr<const commands::Request> request,
                  std::shared_ptr<const config::Config> config);
  explicit EngineConverter(std::shared_ptr<const ConverterInterface> converter);
  EngineConverter(const EngineConverter&) = delete;

  // Checks if the current state is in the state bitmap.
  bool CheckState(States) const override;

  // Indicates if the conversion session is active or not.  In general,
  // Convert functions make it active and Cancel, Reset and Commit
  // functions make it deactive.
  bool IsActive() const override;

  // Returns the default conversion preferences to be used for custom
  // conversion.
  const ConversionPreferences& conversion_preferences() const override;

  // Sends a conversion request to the converter.
  // Brings base class overloads into scope to avoid name hiding.
  using EngineConverterInterface::Convert;
  bool Convert(const composer::Composer& composer,
               const commands::Context& context,
               const ConversionPreferences& preferences) override;

  // Gets reading text (e.g. from "猫" to "ねこ").
  bool GetReadingText(absl::string_view source_text,
                      std::string* reading) override;

  // Sends a transliteration request to the converter.
  bool ConvertToTransliteration(
      const composer::Composer& composer,
      transliteration::TransliterationType type) override;

  // Converts the current composition to half-width characters.
  // NOTE(komatsu): This function might be merged to ConvertToTransliteration.
  bool ConvertToHalfWidth(const composer::Composer& composer) override;

  // Switches the composition to Hiragana, full-width Katakana or
  // half-width Katakana by rotation.
  bool SwitchKanaType(const composer::Composer& composer) override;

  // Sends a suggestion request to the converter.
  // Brings base class overloads into scope to avoid name hiding.
  using EngineConverterInterface::Suggest;
  bool Suggest(const composer::Composer& composer,
               const commands::Context& context,
               const ConversionPreferences& preferences) override;

  // Sends a prediction request to the converter.
  // Brings base class overloads into scope to avoid name hiding.
  using EngineConverterInterface::Predict;
  bool Predict(const composer::Composer& composer,
               const commands::Context& context,
               const ConversionPreferences& preferences) override;
  bool PredictForLiveConversion(const composer::Composer& composer,
                                const commands::Context& context) override;
  bool PredictFromShown(const composer::Composer& composer,
                        const commands::Context& context) override;

  // Clears conversion segments, but keep the context.
  void Cancel() override;

  // Clears conversion segments and the context.
  void Reset() override;

  // Fixes the conversion with the current status.
  void Commit(const composer::Composer& composer,
              const commands::Context& context) override;

  // Syncs user-modified context.
  void CommitContext(const composer::Composer& composer,
                     const commands::Context& context) override;

  // Fixes the suggestion candidate. Stores the number of characters in the key
  // of the committed candidate to committed_key_size.
  // For example, assume that "日本語" was suggested as a candidate for "にほ".
  // The key of the candidate is "にほんご". Therefore, when the candidate is
  // committed by this function, consumed_key_size will be set to 4.
  // |consumed_key_size| can be very large value
  // (i.e. EngineConverter::kConsumedAllCharacters).
  // In this case all the composition characters are consumed.
  // Examples:
  // - {composition: "にほんご|", value: "日本語", consumed_key_size: 4}
  //   This is usual case of suggestion/composition.
  // - {composition: "にほんg|", value: "日本語",
  //    consumed_key_size: kConsumedAllCharacters}
  //   kConsumedAllCharacters can be very large value.
  // - {composition: "わた|しのなまえ", value: "綿",
  //    consumed_key_size: 2}
  //   (Non-Auto) Partial suggestion.
  //   New composition is "しのなまえ".
  // - {composition: "わたしのなまえ|", value: "私の",
  //    consumed_key_size: 4}
  //   Auto partial suggestion.
  //   Consumed the composition partially and "なまえ" becomes composition.
  // - {composition: "じゅえり", value: "クエリ",
  //    consumed_key_size: 4}
  //   Typing correction.
  //   The value クエリ corresponds to raw composition "じゅえり".
  // True is returned if the suggestion is successfully committed.
  bool CommitSuggestionByIndex(size_t index, const composer::Composer& composer,
                               const commands::Context& context,
                               size_t* consumed_key_size) override;

  // Selects a candidate and commit the selected candidate.  True is
  // returned if the suggestion is successfully committed.
  // c.f. CommitSuggestionInternal
  bool CommitSuggestionById(int id, const composer::Composer& composer,
                            const commands::Context& context,
                            size_t* consumed_key_size) override;

  // Fixes only the conversion of the first segment, and keep the rest.
  // The caller should delete characters from composer based on returned
  // |committed_key_size|.
  // If |consumed_key_size| is 0, this means that there is only a segment
  // so Commit() method is called instead. In this case, the caller
  // should not delete any characters.
  // c.f. CommitSuggestionInternal
  void CommitFirstSegment(const composer::Composer& composer,
                          const commands::Context& context,
                          size_t* consumed_key_size) override;

  // Does almost the same thing as CommitFirstSegment.
  // The only difference is to fix the segments from the head to the focused.
  void CommitHeadToFocusedSegments(const composer::Composer& composer,
                                   const commands::Context& context,
                                   size_t* consumed_key_size) override;

  // Commits the preedit string represented by Composer.
  void CommitPreedit(const composer::Composer& composer,
                     const commands::Context& context) override;
  void CommitReading(const composer::Composer& composer,
                     const commands::Context& context,
                     bool learn = true) override;

  // Commits the specified number of characters at the head of the preedit
  // string represented by Composer.
  // The caller should delete characters from composer based on returned
  // |consumed_key_size|.
  // c.f. CommitSuggestionInternal
  // TODO(yamaguchi): Enhance to support the conversion mode.
  void CommitHead(size_t count, const composer::Composer& composer,
                  size_t* consumed_key_size) override;

  // Reverts the last "Commit" operation
  void Revert() override;

  // Delete candidate from user input history.
  // Try to delete the current selected candidate if |id| is not specified.
  // Returns false if the candidate was not found or deletion failed.
  bool DeleteCandidateFromHistory(std::optional<int> id) override;

  // Moves the focus of segments.
  void SegmentFocusRight() override;
  void SegmentFocusLast() override;
  void SegmentFocusLeft() override;
  void SegmentFocusLeftEdge() override;

  // Resizes the focused segment.
  void SegmentWidthExpand(const composer::Composer& composer) override;
  void SegmentWidthShrink(const composer::Composer& composer) override;
  live::ConversionProvider* GetLiveProvider() override { return this; }
  bool IsBackgroundBusy() const override;
  void SetLiveContext(const commands::Context& context) override {
    live_context_ = context;
  }
  std::vector<live::Span> GetLiveSpans(
      const composer::Composer& composer) const override;
  std::vector<live::Span> GetSpokenSpans(const composer::Composer& composer,
                                         size_t start) const override;
  std::vector<live::Span> GetLiveShownFirst(
      const composer::Composer& composer) const override;
  std::string GetPredictionReading() const override;
  std::vector<std::string> GetBunsetsuReadings(
      const std::string& reading) const override;
  void CommitLiveBlocks(const composer::Composer& composer,
                        const commands::Context& context,
                        CommitRecord record) override;
  // live::ConversionProvider
  std::optional<std::vector<live::Span>> Display(
      const std::string& left, const std::string& reading,
      const std::vector<live::FixedSpan>& fixed) override;
  std::string Quick(const std::string& left,
                    const std::string& reading) override;
  std::optional<std::vector<live::Span>> Peek(
      const std::string& left, const std::string& reading,
      const std::vector<live::FixedSpan>& fixed) override;
  std::vector<std::string> Candidates(const std::string& left,
                                      const std::string& reading,
                                      bool words_first) override;
  std::vector<live::VoiceSegment> GetVoiceSegments(
      absl::string_view text) const override;
  bool GetLivePrefix(const composer::Composer& composer, size_t chars,
                     bool at_least, std::string* key,
                     std::string* value) const override;

  // Moves the focus of candidates.
  void CandidateNext(const composer::Composer& composer) override;
  void CandidateNextPage() override;
  void CandidatePrev() override;
  void CandidatePrevPage() override;
  // Moves the focus to the candidate represented by the id.
  void CandidateMoveToId(int id, const composer::Composer& composer) override;
  // Moves the focus to the index from the beginning of the current page.
  void CandidateMoveToPageIndex(size_t index) override;
  // Moves the focus to the candidate represented by the shortcut.  If
  // the shortcut is not bound with any candidate, false is returned.
  bool CandidateMoveToShortcut(char shortcut) override;

  // Operation for the candidate list.
  void SetCandidateListVisible(bool visible) override;

  // Fills protocol buffers and update the internal status.
  void PopOutput(const composer::Composer& composer,
                 commands::Output* output) override;

  // Fills preedit
  // Returns the suggestion shown as the preedit in live conversion: the top
  // suggestion when it covers the whole reading, optionally followed by
  // pending romaji ("とうk" shows "東k"), or nullptr. `pending` receives the
  // pending part.
  // Set while PredictForLiveConversion runs Predict().
  bool exact_key_prediction_ = false;

  // Mozc Zen (zenz_learning.md §0): live conversion is on and the
  // supplemental model is loaded, so what is shown is the model's, with its
  // learning as the only conversion learner: the first result of what is
  // typed and of Tab's prediction is not an entry of the user history (which
  // stays in the list after it), and Space's list leaves the history out.
  // Without the model the history is the only learner and stays (the user
  // may overrule this).
  bool ModelDecidesLiveConversion() const;

  // Commits the segments to Mozc's learning (Converter::FinishConversion).
  // Under live conversion with the model (ModelDecidesLiveConversion()) the
  // history records what the user commits prediction-only (it feeds Tab,
  // never conversion: the model's learning is the only conversion learner,
  // zenz_learning.md §0); otherwise the history is the learner, as before.
  void FinishConversion(const ConversionRequest& request);

  void CommitPreeditInternal(const composer::Composer& composer,
                             const commands::Context& context,
                             bool use_live_conversion, bool learn = true);

  const converter::Candidate* GetLiveCandidate(
      const composer::Composer& composer, std::string* pending = nullptr) const;

  // Whether the input is short enough to be shown in kana under live
  // conversion (zen_config.short_kana_chars; a spoken part is shown as
  // spoken).
  bool IsShortInput(const composer::Composer& composer) const;

  // The candidate lists (candidate_lists.md §8): the list while typing,
  // Space's and Tab's.
  enum class ListKind { kTyping, kSpace, kTab };

  // What is shown when it is the input in kana (live conversion shows no
  // conversion: a short input, IsShortInput, or a first candidate of a
  // longer reading), as a candidate: what Enter commits. Nothing when a
  // conversion is shown or romaji is still being typed.
  std::optional<converter::Candidate> ShownInKana(
      const composer::Composer& composer) const;
  // The input in kana as a candidate; nothing while romaji is being typed.
  std::optional<converter::Candidate> KanaOfInput(
      const composer::Composer& composer) const;

  // The rules of the lists in one place, after a path has gathered the
  // candidates of the single conversion segment (L1 to L5): `front` in
  // front in its order (what is shown; Space's: the model's conversion and
  // what was shown), no writings of the reading in kana or Latin letters
  // only after them (while typing and Tab's), a writing once. Kept for
  // ArrangeList again when the prediction is expanded.
  void FinishList(ListKind kind, const composer::Composer& composer,
                  std::vector<converter::Candidate> front);
  void ArrangeList(const composer::Composer& composer);
  // Space and Tab go from what was shown to the next (L2): the second when
  // the first is `shown`.
  void GoOnFromShown(const composer::Composer& composer,
                     absl::string_view shown);

  void FillPreedit(const composer::Composer& composer,
                   commands::Preedit* preedit) const override;

  // Fills protocol buffers
  void FillOutput(const composer::Composer& composer,
                  commands::Output* output) const override;

  // Sets setting by the request;
  void SetRequest(std::shared_ptr<const commands::Request> request) override;

  // Sets setting by the config;
  void SetConfig(std::shared_ptr<const config::Config> config) override;

  // Set setting by the context.
  void OnStartComposition(const commands::Context& context) override;

  // Copies EngineConverter
  EngineConverter* Clone() const override;

  void set_selection_shortcut(
      config::Config::SelectionShortcut selection_shortcut) override {
    selection_shortcut_ = selection_shortcut;
  }

  void set_use_cascading_window(bool use_cascading_window) override {
    use_cascading_window_ = use_cascading_window;
  }

  // Meaning that all the composition characters are consumed.
  // c.f. CommitSuggestionInternal
  static constexpr size_t kConsumedAllCharacters =
      std::numeric_limits<size_t>::max();

 private:
  // Uses default copy operator to simply copy all members.
  EngineConverter& operator=(const EngineConverter&) = default;

  friend class EngineConverterTest;

  // Resets the result value stored at the previous command.
  void ResetResult();

  // Resets the session state variables.
  void ResetState();

  // Notifies the converter that the current segment is focused.
  void SegmentFocus();

  // Notifies the converter that the current segment is fixed.
  // Sets the segment type to FIXED_VALUE and moves the selected candidate to
  // candidate(0).
  void SegmentFix();

  // Fixes the conversion of the [0, segments_to_commit -1 ] segments,
  // and keep the rest.
  // Internal implementation for CommitFirstSegment and
  // CommitHeadToFocusedSegment.
  void CommitSegmentsInternal(const composer::Composer& composer,
                              const commands::Context& context,
                              size_t segments_to_commit,
                              size_t* consumed_key_size);

  // Gets preedit from segment(index) to segment(index + size).
  void GetPreedit(size_t index, size_t size, std::string* preedit) const;
  // Gets conversion from segment(index) to segment(index + size).
  void GetConversion(size_t index, size_t size, std::string* conversion) const;
  // Gets consumed size of the preedit characters.
  // c.f. CommitSuggestionInternal
  size_t GetConsumedPreeditSize(size_t index, size_t size) const;

  // Performs the command if the command candidate is selected.  True
  // is returned if a command is performed.
  bool MaybePerformCommandCandidate(size_t index, size_t size);

  // Updates internal states and fill result_.
  bool UpdateResult(size_t index, size_t size, size_t* consumed_key_size);

  // Updates ResultTokens of result_.
  void UpdateResultTokens(size_t index, size_t size);

  // Fills the candidate list with the focused segment's candidates.
  // This method does not clear the candidate list before processing.
  // Only the candidates of which id is not existent in the candidate list
  // are appended. Other candidates are ignored.
  void AppendCandidateList();
  // Clears the candidate list and fill it with the focused segment's
  // candidates.
  void UpdateCandidateList();

  // Returns the candidate index to be used by the converter.
  int GetCandidateIndexForConverter(size_t segment_index) const;

  // If focus_id is pointing to the last of suggestions,
  // call StartPrediction().
  void MaybeExpandPrediction(const composer::Composer& composer);

  // Returns the value of candidate to be used by the converter.
  std::string GetSelectedCandidateValue(size_t segment_index) const;

  // Returns the candidate to be used by the converter.
  const converter::Candidate& GetSelectedCandidate(size_t segment_index) const;

  // Returns the number of segments covered by candidate at segment_index,
  // clamped to avoid overlapping the focused segment.
  size_t GetSegmentSpan(size_t segment_index) const;

  // Returns true if the selected candidate on the first segment covers all
  // conversion segments.
  bool IsFullSentenceCandidateSelected() const;

  // Returns the length of committed candidate's key in characters.
  // True is returned if the selected candidate is successfully committed.
  bool CommitSuggestionInternal(const composer::Composer& composer,
                                const commands::Context& context,
                                size_t* consumed_key_size);

  void SegmentFocusInternal(size_t segment_index);
  void ResizeSegmentWidth(const composer::Composer& composer, int delta);
  // Resizes the focused segment by `offset_length` characters and updates
  // the candidate list.
  void ApplySegmentResize(const composer::Composer& composer,
                          int offset_length);
  // The live editor's display of `reading` after `left`: Mozc's conversion
  // (its segments are the spans), and the supplemental model's on them if
  // there is one (nullopt while not decoded; `start` asks for it); `fixed`
  // as they are, converted around (voice_segments.md §5 ④).
  std::optional<std::vector<live::Span>> LiveSpans(
      const std::string& left, const std::string& reading, bool start,
      const std::vector<live::FixedSpan>& fixed) const;
  // Mozc's conversion of `reading` after `left`, piece by piece around
  // `fixed` (which are shown as they are).
  std::vector<live::Span> MozcAround(
      const std::string& left, const std::string& reading,
      const std::vector<live::FixedSpan>& fixed) const;
  // Without a supplemental model: the live suggestion shows the spoken text
  // as recognized (voice_segments.md §5 ④).
  void KeepSpokenInSuggestion(const composer::Composer& composer);
  // Under live conversion with the model: the list while typing (Tab's) in
  // Mozc's order after the first `front` candidates (what is shown),
  // without the reading's writings in kana or Latin letters only
  // (candidate_lists.md §2.1).
  void DropKanaWritings(const composer::Composer& composer, size_t front);

  // Mozc Zen (zenz_learning.md §2): what the conversion shows first, as
  // what was shown before the user changed it (S0).
  void SaveShown();

  // Mozc Zen (prediction_history.md §2.3): when the candidate to commit from
  // the suggestions was written by the model as a whole, it is committed as
  // shown (model_output_as_shown_): only observed for prediction, not learned.
  void SaveModelWrittenSuggestion();
  // The spans committed of the conversion segments [begin, end) with the
  // candidates selected.
  std::vector<CommitRecord::Committed> CommittedSpans(size_t begin,
                                                      size_t end) const;
  // Hands the commit `record` made under `request` to the supplemental
  // model's learning, with the history before it; before Mozc's learning
  // (FinishConversion) takes it.
  void Learn(const ConversionRequest& request, CommitRecord record) const;

  void FillConversion(commands::Preedit* preedit) const;
  void FillResult(commands::Result* result) const;
  void FillCandidateWindow(commands::CandidateWindow* candidate_window) const;

  // Fills protocol buffers with all flatten candidate words.
  void FillAllCandidateWords(commands::CandidateList* candidates) const;
  void FillIncognitoCandidateWords(commands::CandidateList* candidates) const;

  bool IsEmptySegment(const Segment& segment) const;

  // Handles selected_indices for usage stats.
  void InitializeSelectedCandidateIndices();
  void UpdateSelectedCandidateIndex();
  void UpdateCandidateStats(absl::string_view base_name, int32_t index);
  void CommitSegmentsSize(EngineConverterInterface::State commit_state,
                          const commands::Context& context);
  void CommitSegmentsSize(size_t commit_segments_size);

  // Sets request type and update the engine_converter's state
  void SetRequestType(ConversionRequest::RequestType request_type,
                      ConversionRequest::Options& options);

  std::shared_ptr<const ConverterInterface> converter_;

  // Conversion stats used by converter_.
  Segments segments_;

  // Segments for Text Conversion API to fill incognito_candidate_words
  // Note:
  // Text Conversion API is available in Android Gboard.
  // It provides the converted candidates from the composition texts.
  Segments incognito_segments_;
  size_t segment_index_;

  // Previous suggestions to be merged with the current predictions.
  Segment previous_suggestions_;

  // The list's kind and front (FinishList), and whether the list while
  // typing starts with the input in kana (ShownInKana).
  ListKind list_kind_ = ListKind::kTyping;
  std::vector<converter::Candidate> list_front_;
  bool kana_shown_ = false;

  // A part of Output protobuf to be returned to the client side.
  commands::Result result_;

  // Component of the candidate list converted from segments_to result_.
  CandidateList candidate_list_;

  std::shared_ptr<const commands::Request> request_;
  std::shared_ptr<const config::Config> config_;

  EngineConverterInterface::State state_;

  // Remembers request type to manage state.
  // TODO(team): Check whether we can switch behaviors using state_
  // instead of request_type_.
  ConversionRequest::RequestType request_type_;

  // Default conversion preferences.
  ConversionPreferences conversion_preferences_;

  config::Config::SelectionShortcut selection_shortcut_;

  // Selected index data of each segments for usage stats.
  std::vector<int> selected_candidate_indices_;

  // Indicates whether config_ will be updated by the command candidate.
  converter::Candidate::Command updated_command_;

  // Revision number of client context with which the converter determines when
  // the history segments should be invalidated. See the implementation of
  // OnStartComposition for details.
  int32_t client_revision_;

  bool candidate_list_visible_;

  // The client's context for the live editor's conversions
  // (SetLiveContext()).
  commands::Context live_context_;

  // Mozc Zen: what the conversion showed first (SaveShown), over the reading
  // converted, and how many characters of that reading were committed
  // (CommitFirstSegment and the like); empty when not converting.
  std::vector<CommitRecord::Shown> shown_;
  size_t shown_committed_ = 0;
  // Of the segments committed one by one so far: the (reading, surface)
  // spans the model showed and the user committed unchanged
  // (ConversionRequest::IsModelOutputAsShown()).
  std::vector<std::pair<std::string, std::string>> model_output_as_shown_;

  // Mutable values of |config_|.  These values may be changed temporarily per
  // session.
  bool use_cascading_window_;
};

}  // namespace engine
}  // namespace mozc

#endif  // MOZC_ENGINE_ENGINE_CONVERTER_H_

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

#include "voice/voice_input.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "absl/log/log.h"

#ifdef MOZC_HAVE_SHERPA
#ifdef _WIN32
#include <windows.h>
#else  // _WIN32
#include <dlfcn.h>
#endif  // _WIN32

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <optional>
#include <thread>
#include <type_traits>
#include <utility>

#include "absl/base/thread_annotations.h"
#include "absl/synchronization/mutex.h"
#include "sherpa-onnx/c-api/c-api.h"
#include "voice/microphone.h"
#endif  // MOZC_HAVE_SHERPA

namespace mozc::voice {

#ifdef MOZC_HAVE_SHERPA
namespace {

constexpr int kSampleRate = Microphone::kSampleRate;
// Microphone reads: small, so that stopping is quick.
constexpr int kReadSamples = kSampleRate / 50;  // 20 ms
// Kept recording after the key is released: the end of the last word.
constexpr auto kTail = std::chrono::milliseconds(150);
// Silence around each decoded piece for the recognizer.
constexpr int kPadSamples = kSampleRate * 3 / 10;  // 300 ms
// Silero VAD: a pause this long ends a piece of speech; the recording is cut
// in the pause (half of it after the speech), and each piece is recognized
// once. On JSUT (experiments/asr/vad_chunk.py) this keeps single sentences
// as accurate as recognizing the whole recording (CER 6.82% vs 6.76%) and
// halves the errors of long utterances (three sentences: 6.97% vs 13.16%,
// where the whole recording loses its beginning).
constexpr float kMinSilenceSeconds = 0.4f;
constexpr int kCutAfterSpeech = static_cast<int>(kSampleRate * 0.2f);

// The sherpa-onnx C API from libsherpa-onnx-mozczen.so (see
// experiments/asr/setup_sherpa.sh; on Windows sherpa-onnx-c-api.dll next to
// the program), loaded at run time.
struct Sherpa {
  decltype(&SherpaOnnxCreateOfflineRecognizer) create_recognizer;
  decltype(&SherpaOnnxDestroyOfflineRecognizer) destroy_recognizer;
  decltype(&SherpaOnnxCreateOfflineStream) create_stream;
  decltype(&SherpaOnnxDestroyOfflineStream) destroy_stream;
  decltype(&SherpaOnnxAcceptWaveformOffline) accept_waveform;
  decltype(&SherpaOnnxDecodeOfflineStream) decode;
  decltype(&SherpaOnnxGetOfflineStreamResult) get_result;
  decltype(&SherpaOnnxDestroyOfflineRecognizerResult) destroy_result;
  decltype(&SherpaOnnxCreateVoiceActivityDetector) create_vad;
  decltype(&SherpaOnnxDestroyVoiceActivityDetector) destroy_vad;
  decltype(&SherpaOnnxVoiceActivityDetectorAcceptWaveform) vad_accept;
  decltype(&SherpaOnnxVoiceActivityDetectorEmpty) vad_empty;
  decltype(&SherpaOnnxVoiceActivityDetectorFront) vad_front;
  decltype(&SherpaOnnxVoiceActivityDetectorPop) vad_pop;
  decltype(&SherpaOnnxVoiceActivityDetectorFlush) vad_flush;
  decltype(&SherpaOnnxVoiceActivityDetectorReset) vad_reset;
  decltype(&SherpaOnnxDestroySpeechSegment) destroy_segment;
};

#ifdef _WIN32
using LibraryHandle = HMODULE;
LibraryHandle OpenLibrary(const std::string& path) {
  return ::LoadLibraryA(path.c_str());
}
void* Symbol(LibraryHandle handle, const char* name) {
  return reinterpret_cast<void*>(::GetProcAddress(handle, name));
}
#else   // _WIN32
using LibraryHandle = void*;
LibraryHandle OpenLibrary(const std::string& path) {
  return dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
}
void* Symbol(LibraryHandle handle, const char* name) {
  return dlsym(handle, name);
}
#endif  // _WIN32

// First found of $MOZC_ZEN_SHERPA_LIB and, on Linux,
// /usr{/local,}/lib/mozc-zen/libsherpa-onnx-mozczen.so, on Windows
// sherpa-onnx-c-api.dll (from the program's directory); never unloaded.
const Sherpa* LoadSherpa() {
  static const Sherpa* const sherpa = []() -> const Sherpa* {
    std::vector<std::string> paths;
    if (const char* env = std::getenv("MOZC_ZEN_SHERPA_LIB"); env && *env) {
      paths.push_back(env);
    }
#ifdef _WIN32
    paths.push_back("sherpa-onnx-c-api.dll");
#else   // _WIN32
    paths.push_back("/usr/local/lib/mozc-zen/libsherpa-onnx-mozczen.so");
    paths.push_back("/usr/lib/mozc-zen/libsherpa-onnx-mozczen.so");
#endif  // _WIN32
    LibraryHandle handle = nullptr;
    for (const std::string& path : paths) {
      handle = OpenLibrary(path);
      if (handle != nullptr) break;
    }
    if (handle == nullptr) {
      LOG(INFO) << "voice input disabled: no sherpa-onnx library";
      return nullptr;
    }
    auto* s = new Sherpa;
    bool ok = true;
    auto get = [&](auto& fn, const char* name) {
      fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(
          Symbol(handle, name));
      ok = ok && fn != nullptr;
    };
    get(s->create_recognizer, "SherpaOnnxCreateOfflineRecognizer");
    get(s->destroy_recognizer, "SherpaOnnxDestroyOfflineRecognizer");
    get(s->create_stream, "SherpaOnnxCreateOfflineStream");
    get(s->destroy_stream, "SherpaOnnxDestroyOfflineStream");
    get(s->accept_waveform, "SherpaOnnxAcceptWaveformOffline");
    get(s->decode, "SherpaOnnxDecodeOfflineStream");
    get(s->get_result, "SherpaOnnxGetOfflineStreamResult");
    get(s->destroy_result, "SherpaOnnxDestroyOfflineRecognizerResult");
    get(s->create_vad, "SherpaOnnxCreateVoiceActivityDetector");
    get(s->destroy_vad, "SherpaOnnxDestroyVoiceActivityDetector");
    get(s->vad_accept, "SherpaOnnxVoiceActivityDetectorAcceptWaveform");
    get(s->vad_empty, "SherpaOnnxVoiceActivityDetectorEmpty");
    get(s->vad_front, "SherpaOnnxVoiceActivityDetectorFront");
    get(s->vad_pop, "SherpaOnnxVoiceActivityDetectorPop");
    get(s->vad_flush, "SherpaOnnxVoiceActivityDetectorFlush");
    get(s->vad_reset, "SherpaOnnxVoiceActivityDetectorReset");
    get(s->destroy_segment, "SherpaOnnxDestroySpeechSegment");
    if (!ok) {
      LOG(WARNING) << "voice input disabled: the sherpa-onnx library lacks "
                      "the C API";
      delete s;
      return nullptr;
    }
    return s;
  }();
  return sherpa;
}

// For tests: samples played as the microphone, at real-time pace; silence
// after the end.
class FakeMicrophone : public Microphone {
 public:
  explicit FakeMicrophone(const std::vector<float>& samples)
      : samples_(samples) {}
  bool Read(float* samples, size_t count) override {
    std::this_thread::sleep_for(
        std::chrono::milliseconds(1000 * count / kSampleRate));
    for (size_t i = 0; i < count; ++i) {
      samples[i] = pos_ < samples_.size() ? samples_[pos_++] : 0.0f;
    }
    return true;
  }

 private:
  const std::vector<float>& samples_;
  size_t pos_ = 0;
};

float PeakFrameRms(const float* samples, size_t size) {
  float peak = 0;
  for (size_t i = 0; i < size; i += kReadSamples) {
    const size_t end = std::min(size, i + kReadSamples);
    double sum = 0;
    for (size_t j = i; j < end; ++j) sum += samples[j] * samples[j];
    peak = std::max(peak, static_cast<float>(std::sqrt(sum / (end - i))));
  }
  return peak;
}

class VoiceInputImpl : public VoiceInput {
 public:
  VoiceInputImpl(const Options& options, const Sherpa* sherpa)
      : options_(options), sherpa_(*sherpa),
        min_peak_rms_(options.min_peak_rms) {
    worker_ = std::thread([this] { WorkerLoop(); });
  }

  ~VoiceInputImpl() override {
    Cancel();
    JoinCapture();
    {
      absl::MutexLock lock(mutex_);
      stop_worker_ = true;
    }
    worker_.join();
    // What the worker left: no text, but an answer.
    std::deque<Job> left;
    {
      absl::MutexLock lock(mutex_);
      left.swap(jobs_);
    }
    for (Job& job : left) {
      if (job.done) job.done("");
    }
    if (vad_ != nullptr) sherpa_.destroy_vad(vad_);
    if (recognizer_ != nullptr) sherpa_.destroy_recognizer(recognizer_);
  }

  void SetMinPeakRms(float min_peak_rms) override {
    min_peak_rms_ = min_peak_rms;
  }

  bool Start() override {
    JoinCapture();  // a previous recording finishing its tail
    absl::MutexLock lock(mutex_);
    if (capturing_) return false;
    ++session_;
    samples_.clear();
    pieces_.clear();
    last_cut_ = 0;
    capturing_ = true;
    stop_at_.reset();
    cancel_ = false;
    last_partial_samples_ = 0;
    // Pieces need the VAD, loaded with the model; before that a recording is
    // recognized whole.
    const SherpaOnnxVoiceActivityDetector* vad = vad_ready_ ? vad_ : nullptr;
    capture_ = std::thread(
        [this, session = session_, vad] { CaptureLoop(session, vad); });
    return true;
  }

  void Finish(std::function<void(std::string)> done) override {
    absl::MutexLock lock(mutex_);
    if (!capturing_ || stop_at_.has_value()) {
      if (done) done("");
      return;
    }
    stop_at_ = std::chrono::steady_clock::now() + kTail;
    jobs_.push_back(
        {.session = session_, .kind = Job::kFinal, .done = std::move(done)});
  }

  void Cancel() override {
    absl::MutexLock lock(mutex_);
    for (Job& job : jobs_) {
      if (job.session == session_) job.dropped = true;
    }
    if (capturing_) cancel_ = true;
  }

  bool recording() const override {
    absl::MutexLock lock(mutex_);
    return capturing_ && !stop_at_.has_value() && !cancel_;
  }

  void WaitUntilLoaded() override {
    absl::MutexLock lock(mutex_);
    mutex_.Await(absl::Condition(&loaded_));
  }

  bool idle() const override {
    absl::MutexLock lock(mutex_);
    return !capturing_ && jobs_.empty() && !job_running_;
  }

  void Recognize(std::vector<float> samples,
                 std::function<void(std::string)> done) override {
    absl::MutexLock lock(mutex_);
    Job job{.session = session_, .kind = Job::kFinal, .done = std::move(done)};
    job.recording = Recording{.samples = std::move(samples)};
    jobs_.push_back(std::move(job));
  }

  void SetPartialCallback(std::function<void(std::string)> partial,
                          int interval_ms) override {
    absl::MutexLock lock(mutex_);
    partial_ = std::move(partial);
    partial_interval_samples_ = kSampleRate * interval_ms / 1000;
  }

 private:
  // A piece of the recording between cuts in pauses; `text` once recognized.
  struct Piece {
    size_t begin = 0, end = 0;
    std::optional<std::string> text;
  };
  // A finished recording: its pieces, or none if it was not split (no VAD).
  struct Recording {
    std::vector<float> samples;
    bool split = false;
    std::vector<Piece> pieces;
  };
  struct Job {
    uint64_t session = 0;
    enum Kind { kFinal, kPartial, kPiece } kind = kFinal;
    size_t piece = 0;  // kPiece: index in pieces_
    std::function<void(std::string)> done;  // kFinal
    // kFinal: set when the recording has ended (or given to Recognize()).
    std::optional<Recording> recording;
    bool dropped = false;
  };

  void JoinCapture() {
    std::thread capture;
    {
      absl::MutexLock lock(mutex_);
      capture = std::move(capture_);
    }
    if (capture.joinable()) capture.join();
  }

  // Takes the speech segments the VAD has finished: each makes a piece up to
  // a cut in the pause after it.
  void TakeSegments(const SherpaOnnxVoiceActivityDetector* vad)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_) {
    while (!sherpa_.vad_empty(vad)) {
      const SherpaOnnxSpeechSegment* segment = sherpa_.vad_front(vad);
      const size_t end = static_cast<size_t>(segment->start) + segment->n;
      sherpa_.destroy_segment(segment);
      sherpa_.vad_pop(vad);
      const size_t cut = std::min(samples_.size(), end + kCutAfterSpeech);
      if (cut <= last_cut_) continue;
      pieces_.push_back({last_cut_, cut, std::nullopt});
      last_cut_ = cut;
      jobs_.push_back({.session = session_,
                       .kind = Job::kPiece,
                       .piece = pieces_.size() - 1});
    }
  }

  void CaptureLoop(uint64_t session,
                   const SherpaOnnxVoiceActivityDetector* vad) {
    if (vad != nullptr) sherpa_.vad_reset(vad);
    std::unique_ptr<Microphone> microphone =
        options_.fake_microphone.empty()
            ? OpenMicrophone()
            : std::make_unique<FakeMicrophone>(options_.fake_microphone);
    std::vector<float> chunk(kReadSamples);
    bool ended = false;  // by Finish(), not cancelled
    while (microphone != nullptr &&
           microphone->Read(chunk.data(), chunk.size())) {
      // The VAD is used by this thread only (one recording at a time).
      if (vad != nullptr) {
        sherpa_.vad_accept(vad, chunk.data(),
                           static_cast<int32_t>(chunk.size()));
      }
      absl::MutexLock lock(mutex_);
      if (cancel_ || session != session_) break;
      samples_.insert(samples_.end(), chunk.begin(), chunk.end());
      if (vad != nullptr) TakeSegments(vad);
      if (stop_at_.has_value() &&
          std::chrono::steady_clock::now() >= *stop_at_) {
        ended = true;
        break;
      }
      if (!stop_at_.has_value() && partial_ && partial_interval_samples_ > 0 &&
          samples_.size() >=
              last_partial_samples_ + partial_interval_samples_ &&
          !HasPartialJobLocked()) {
        last_partial_samples_ = samples_.size();
        jobs_.push_back({.session = session_, .kind = Job::kPartial});
      }
    }
    microphone.reset();
    if (vad != nullptr && ended) sherpa_.vad_flush(vad);
    absl::MutexLock lock(mutex_);
    if (vad != nullptr && ended && session == session_) TakeSegments(vad);
    capturing_ = false;
    for (Job& job : jobs_) {
      if (job.kind == Job::kFinal && job.session == session &&
          !job.recording.has_value()) {
        // The VAD was flushed, so speech up to the release is in the
        // pieces; with no speech at all there is nothing to recognize.
        job.recording = Recording{.samples = std::move(samples_),
                                  .split = vad != nullptr,
                                  .pieces = pieces_};
      }
    }
    samples_.clear();
  }

  bool HasPartialJobLocked() const ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_) {
    for (const Job& job : jobs_) {
      if (job.kind == Job::kPartial) return true;
    }
    return partial_running_;
  }

  // A final job can run once its recording has ended.
  static bool Ready(const Job& job) {
    return job.kind != Job::kFinal || job.recording.has_value() || job.dropped;
  }

  void WorkerLoop() {
    Load();
    {
      absl::MutexLock lock(mutex_);
      loaded_ = true;
    }
    while (true) {
      Job job;
      {
        absl::MutexLock lock(mutex_);
        mutex_.Await(absl::Condition(
            +[](VoiceInputImpl* self) ABSL_EXCLUSIVE_LOCKS_REQUIRED(
                 self->mutex_) {
              return self->stop_worker_ ||
                     (!self->jobs_.empty() && Ready(self->jobs_.front()));
            },
            this));
        if (stop_worker_) return;
        job = std::move(jobs_.front());
        jobs_.pop_front();
        job_running_ = true;
      }
      RunJob(job);
      absl::MutexLock lock(mutex_);
      job_running_ = false;
    }
  }

  void RunJob(Job& job) {
    if (job.dropped) {
      if (job.done) job.done("");
      return;
    }
    switch (job.kind) {
      case Job::kFinal:
        job.done(RecognizeRecording(*job.recording));
        break;
      case Job::kPiece:
        RecognizePiece(job.session, job.piece);
        break;
      case Job::kPartial:
        RecognizePartial(job.session);
        break;
    }
  }

  std::string RecognizeRecording(const Recording& recording) {
    const std::vector<float>& samples = recording.samples;
    if (!recording.split) return Decode(samples.data(), samples.size());
    std::string text;
    for (const Piece& piece : recording.pieces) {
      text += piece.text.has_value()
                  ? *piece.text
                  : Decode(samples.data() + piece.begin,
                           piece.end - piece.begin);
    }
    return text;
  }

  void RecognizePiece(uint64_t session, size_t index) {
    std::vector<float> samples;
    {
      absl::MutexLock lock(mutex_);
      // A recording that has ended moved its samples to the final job,
      // which recognizes the pieces still missing.
      if (session != session_ || index >= pieces_.size() ||
          pieces_[index].end > samples_.size()) {
        return;
      }
      const Piece& piece = pieces_[index];
      samples.assign(samples_.begin() + piece.begin,
                     samples_.begin() + piece.end);
    }
    std::string text = Decode(samples.data(), samples.size());
    absl::MutexLock lock(mutex_);
    if (session == session_ && index < pieces_.size()) {
      pieces_[index].text = std::move(text);
    }
  }

  // The pieces recognized so far, then what follows the last cut.
  void RecognizePartial(uint64_t session) {
    std::string text;
    std::vector<float> tail;
    std::function<void(std::string)> partial;
    {
      absl::MutexLock lock(mutex_);
      if (session != session_ || !capturing_ || stop_at_.has_value() ||
          last_cut_ > samples_.size()) {
        return;
      }
      for (const Piece& piece : pieces_) {
        if (piece.text.has_value()) text += *piece.text;
      }
      tail.assign(samples_.begin() + last_cut_, samples_.end());
      partial = partial_;
      partial_running_ = true;
    }
    text += Decode(tail.data(), tail.size());
    bool current = false;
    {
      absl::MutexLock lock(mutex_);
      partial_running_ = false;
      current = session == session_ && capturing_ && !stop_at_.has_value();
    }
    if (current && partial) partial(std::move(text));
  }

  void Load() {
    const std::filesystem::path dir(options_.model_dir);
    const std::string encoder = (dir / "encoder-epoch-99-avg-1.int8.onnx").string();
    const std::string decoder = (dir / "decoder-epoch-99-avg-1.int8.onnx").string();
    const std::string joiner = (dir / "joiner-epoch-99-avg-1.int8.onnx").string();
    const std::string tokens = (dir / "tokens.txt").string();
    SherpaOnnxOfflineRecognizerConfig config = {};
    config.feat_config.sample_rate = kSampleRate;
    config.feat_config.feature_dim = 80;
    config.model_config.transducer.encoder = encoder.c_str();
    config.model_config.transducer.decoder = decoder.c_str();
    config.model_config.transducer.joiner = joiner.c_str();
    config.model_config.tokens = tokens.c_str();
    config.model_config.num_threads = options_.num_threads;
    config.model_config.provider = "cpu";
    config.decoding_method = "greedy_search";
    const auto start = std::chrono::steady_clock::now();
    recognizer_ = sherpa_.create_recognizer(&config);
    if (recognizer_ == nullptr) {
      LOG(WARNING) << "voice input: cannot load the model in "
                   << options_.model_dir;
      return;
    }
    if (!options_.vad_model.empty()) {
      SherpaOnnxVadModelConfig vad_config = {};
      vad_config.silero_vad.model = options_.vad_model.c_str();
      vad_config.silero_vad.threshold = 0.5f;
      vad_config.silero_vad.min_silence_duration = kMinSilenceSeconds;
      vad_config.silero_vad.min_speech_duration = 0.1f;
      vad_config.silero_vad.window_size = 512;
      vad_config.silero_vad.max_speech_duration = 15.0f;
      vad_config.sample_rate = kSampleRate;
      vad_config.num_threads = 1;
      vad_config.provider = "cpu";
      const SherpaOnnxVoiceActivityDetector* vad =
          sherpa_.create_vad(&vad_config, /*buffer_size_in_seconds=*/120.0f);
      if (vad == nullptr) {
        LOG(WARNING) << "voice input: cannot load the VAD "
                     << options_.vad_model;
      } else {
        absl::MutexLock lock(mutex_);
        vad_ = vad;
        vad_ready_ = true;
      }
    }
    LOG(INFO) << "voice input: model loaded in "
              << std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::steady_clock::now() - start)
                     .count()
              << " ms" << (vad_ready_ ? " (with VAD)" : "");
  }

  std::string Decode(const float* samples, size_t size) {
    if (recognizer_ == nullptr || size == 0) return "";
    const float peak = PeakFrameRms(samples, size);
    if (peak < min_peak_rms_.load()) {
      VLOG(1) << "voice input: silence (peak RMS " << peak << ")";
      return "";
    }
    std::vector<float> padded(kPadSamples, 0.0f);
    padded.insert(padded.end(), samples, samples + size);
    padded.resize(padded.size() + kPadSamples, 0.0f);
    const SherpaOnnxOfflineStream* stream = sherpa_.create_stream(recognizer_);
    sherpa_.accept_waveform(stream, kSampleRate, padded.data(),
                            static_cast<int32_t>(padded.size()));
    sherpa_.decode(recognizer_, stream);
    const SherpaOnnxOfflineRecognizerResult* result =
        sherpa_.get_result(stream);
    std::string text = result && result->text ? result->text : "";
    if (result != nullptr) sherpa_.destroy_result(result);
    sherpa_.destroy_stream(stream);
    return text;
  }

  const Options options_;
  std::atomic<float> min_peak_rms_;
  const Sherpa& sherpa_;
  // Worker thread only (created before any job runs).
  const SherpaOnnxOfflineRecognizer* recognizer_ = nullptr;
  std::thread worker_;

  mutable absl::Mutex mutex_;
  // Set once by the worker; then used by one capture thread at a time.
  const SherpaOnnxVoiceActivityDetector* vad_ ABSL_GUARDED_BY(mutex_) =
      nullptr;
  bool vad_ready_ ABSL_GUARDED_BY(mutex_) = false;
  std::thread capture_ ABSL_GUARDED_BY(mutex_);
  bool capturing_ ABSL_GUARDED_BY(mutex_) = false;
  bool cancel_ ABSL_GUARDED_BY(mutex_) = false;
  std::optional<std::chrono::steady_clock::time_point> stop_at_
      ABSL_GUARDED_BY(mutex_);
  uint64_t session_ ABSL_GUARDED_BY(mutex_) = 0;
  std::vector<float> samples_ ABSL_GUARDED_BY(mutex_);
  std::vector<Piece> pieces_ ABSL_GUARDED_BY(mutex_);
  size_t last_cut_ ABSL_GUARDED_BY(mutex_) = 0;
  std::deque<Job> jobs_ ABSL_GUARDED_BY(mutex_);
  bool stop_worker_ ABSL_GUARDED_BY(mutex_) = false;
  std::function<void(std::string)> partial_ ABSL_GUARDED_BY(mutex_);
  size_t partial_interval_samples_ ABSL_GUARDED_BY(mutex_) = 0;
  size_t last_partial_samples_ ABSL_GUARDED_BY(mutex_) = 0;
  bool partial_running_ ABSL_GUARDED_BY(mutex_) = false;
  // The model has been loaded (or failed to).
  bool loaded_ ABSL_GUARDED_BY(mutex_) = false;
  // The worker runs a job (taken from jobs_).
  bool job_running_ ABSL_GUARDED_BY(mutex_) = false;
};

}  // namespace

std::unique_ptr<VoiceInput> VoiceInput::Create(const Options& options) {
  const std::filesystem::path dir(options.model_dir);
  for (const char* name :
       {"encoder-epoch-99-avg-1.int8.onnx", "decoder-epoch-99-avg-1.int8.onnx",
        "joiner-epoch-99-avg-1.int8.onnx", "tokens.txt"}) {
    std::error_code error;
    if (options.model_dir.empty() ||
        !std::filesystem::exists(dir / name, error)) {
      LOG(INFO) << "voice input disabled: no " << name << " in "
                << options.model_dir;
      return nullptr;
    }
  }
  const Sherpa* sherpa = LoadSherpa();
  if (sherpa == nullptr) return nullptr;
  return std::make_unique<VoiceInputImpl>(options, sherpa);
}

#else  // MOZC_HAVE_SHERPA

std::unique_ptr<VoiceInput> VoiceInput::Create(const Options& options) {
  LOG(INFO) << "voice input disabled: built without sherpa-onnx";
  return nullptr;
}

#endif  // MOZC_HAVE_SHERPA

}  // namespace mozc::voice

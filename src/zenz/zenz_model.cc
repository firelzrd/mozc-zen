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

#include "zenz/zenz_model.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <cstring>
#include <system_error>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/synchronization/mutex.h"
#include "base/strings/japanese.h"
#include "base/util.h"
#include "zenz/cpu_load.h"
#include "zenz/cpu_variant.h"
#include "zenz/gpu_device.h"
#include "zenz/npu_device.h"
#include "zenz/learned_bias.h"
#include "zenz/reading_alignment.h"
#include "zenz/zenz_limits.h"

#ifdef MOZC_HAVE_LLAMA
#include "ggml-backend.h"
#include "llama.h"

#ifdef MOZC_LLAMA_BACKEND_DL
#ifdef _WIN32
#include <windows.h>
#else  // _WIN32
#include <dlfcn.h>
#endif  // _WIN32
#endif  // MOZC_LLAMA_BACKEND_DL
#ifdef __linux__
// The NPU engine (MOZC_ZENZ_NPU), loaded at run time when present.
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#define MOZC_ZENZ_NPU 1
#include "zenz/npu_weights.h"
#include "zenz/zenz_npu_api.h"
#endif  // __linux__
#endif  // MOZC_HAVE_LLAMA

namespace mozc::zenz {

uint64_t ModelIdentityOf(const std::string& gguf_path) {
  std::error_code error;
  const std::uintmax_t size = std::filesystem::file_size(gguf_path, error);
  if (error) return 0;
  const std::string name = std::filesystem::path(gguf_path).filename().string();
  uint64_t hash = 14695981039346656037ull;
  auto mix = [&hash](unsigned char c) {
    hash ^= c;
    hash *= 1099511628211ull;
  };
  for (const char c : name) mix(static_cast<unsigned char>(c));
  mix(0);
  for (int i = 0; i < 8; ++i) mix(static_cast<unsigned char>(size >> (8 * i)));
  return hash == 0 ? 1 : hash;
}
namespace {

// Counts a call waiting for (or holding) a model's mutex.
class Waiting {
 public:
  explicit Waiting(std::atomic<int>& count) : count_(count) { ++count_; }
  ~Waiting() { --count_; }
  Waiting(const Waiting&) = delete;
  Waiting& operator=(const Waiting&) = delete;

 private:
  std::atomic<int>& count_;
};

// Special tags of the zenz prompt (U+EE00..U+EE07).
constexpr absl::string_view kInputTag = "\xEE\xB8\x80";         // U+EE00
constexpr absl::string_view kOutputTag = "\xEE\xB8\x81";        // U+EE01
constexpr absl::string_view kContextTag = "\xEE\xB8\x82";       // U+EE02
constexpr absl::string_view kRightContextTag = "\xEE\xB8\x87";  // U+EE07

// Last `n` characters of `s`.
std::string Suffix(absl::string_view s, int n) {
  const size_t len = Util::CharsLen(s);
  if (len <= static_cast<size_t>(n)) return std::string(s);
  return std::string(Util::Utf8SubString(s, len - n));
}

std::string Prefix(absl::string_view s, int n) {
  return std::string(Util::Utf8SubString(s, 0, n));
}

}  // namespace

// zenz's control tags (U+EE00 input, U+EE01 output, ..., U+EE08 the
// alignment separator) are not text; the model sometimes writes one at the
// end of the output ("武闘会" + U+EE08, drawn as a stray glyph).
bool IsTag(char32_t c) { return c >= 0xEE00 && c <= 0xEEFF; }

std::string StripTags(absl::string_view s) {
  std::string out;
  for (absl::string_view rest = s; !rest.empty();) {
    size_t n = 0;
    const char32_t c = Util::Utf8ToCodepoint(rest, &n);
    n = std::max<size_t>(n, 1);
    if (!IsTag(c)) out.append(rest.substr(0, n));
    rest.remove_prefix(n);
  }
  return out;
}

std::string HiraganaToKatakana(absl::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (absl::string_view rest = s; !rest.empty();) {
    size_t n = 0;
    Util::Utf8ToCodepoint(rest, &n);
    absl::string_view ch = rest.substr(0, std::max<size_t>(n, 1));
    rest.remove_prefix(ch.size());
    if (ch.size() == 3) {
      uint32_t cp = ((ch[0] & 0x0F) << 12) | ((ch[1] & 0x3F) << 6) |
                    (ch[2] & 0x3F);
      if (cp >= 0x3041 && cp <= 0x3096) {
        cp += 0x60;
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
        continue;
      }
    }
    out.append(ch);
  }
  return out;
}

#ifdef MOZC_HAVE_LLAMA

struct ZenzModel::Impl {
  Options options;
  llama_model* model = nullptr;
  llama_context* ctx = nullptr;
  const llama_vocab* vocab = nullptr;
  int n_vocab = 0;
  int n_seq_max = 0;
  llama_token end_token = -1;  // "</s>"

  // On the CPU (with options.adapt_threads): the threads of each decode,
  // scaled to the CPUs other programs leave free (cpu_load.h), and the
  // count the context has now.
  std::optional<CpuThreads> cpu_threads;
  int n_threads = 0;

  // ConvertGreedy's state: tokens whose key/value entries are in sequence 0
  // (prompt followed by output), the prompt length, and the last output.
  // Invalidated by beam search, which uses the whole memory.
  std::vector<llama_token> cached;
  size_t cached_prompt_len = 0;
  std::vector<llama_token> last_output;
  ZenzModel::GreedyResult last_result;
  // The segments last_result was decoded with (the learned bias's user
  // dictionary words apply there).
  std::vector<MozcSegment> last_segments;
  // The last decode's prompt: tokens decoded, and all (PromptDecodedForTest).
  std::pair<size_t, size_t> prompt_decoded;

  // The learned bias (SetLearnedBias; null: none), and the tokens by their
  // bytes (built when a bias is first set), to find those that continue a
  // surface.
  std::shared_ptr<const LearnedBias> bias;
  // ModelIdentityOf the file (for the gaps the bias's entries were measured
  // with).
  uint64_t identity = 0;
  std::unordered_map<std::string, std::vector<llama_token>> piece_tokens;
  size_t max_piece = 0;
  // The bytes of the most probable token of `logits` (the model's, before
  // any bonus), for the learned bias's trigger; empty for the end.
  std::string TopPiece(const float* logits) const {
    const llama_token t = static_cast<llama_token>(
        std::max_element(logits, logits + n_vocab) - logits);
    return IsEnd(t) ? std::string() : Piece(t);
  }
  // The tokens that continue `rest` (the rest of a surface the bias
  // started: LearnedBias::Tracker::Forced).
  std::vector<llama_token> Continuing(absl::string_view rest) const {
    std::vector<llama_token> out;
    for (size_t n = 1; n <= std::min(rest.size(), max_piece); ++n) {
      auto it = piece_tokens.find(std::string(rest.substr(0, n)));
      if (it == piece_tokens.end()) continue;
      out.insert(out.end(), it->second.begin(), it->second.end());
    }
    return out;
  }
  // `logits` with the bonus of the surfaces `tracker` may continue added
  // (a token gets the largest bonus of the surfaces it continues), where
  // the model's most probable token is `top` (TopPiece).
  void ApplyBias(const LearnedBias::Tracker& tracker, absl::string_view top,
                 std::vector<float>& logits) const {
    std::unordered_map<llama_token, double> bonus;
    for (const LearnedBias::Target& target : tracker.Targets(top)) {
      for (size_t n = 1; n <= std::min(target.rest.size(), max_piece); ++n) {
        auto it = piece_tokens.find(std::string(target.rest.substr(0, n)));
        if (it == piece_tokens.end()) continue;
        for (const llama_token t : it->second) {
          bonus[t] = std::max(bonus[t], target.bonus);
        }
      }
    }
    for (const auto& [t, b] : bonus) logits[t] += b;
  }

#ifdef MOZC_ZENZ_NPU
  // The NPU engine (an AMD XDNA NPU, libzenz_npu.so), when MOZC_ZENZ_NPU
  // names its directory: decoding then runs there, and llama.cpp only
  // tokenizes. Sequence s is the engine's cache slot s; the tokens each slot
  // holds are tracked, so that a copy moves only the positions where the
  // two sequences differ.
  struct Npu {
    void* lib = nullptr;
    ZenzNpu* npu = nullptr;
    decltype(&zenz_npu_eval) eval = nullptr;
    decltype(&zenz_npu_eval_beams) eval_beams = nullptr;
    decltype(&zenz_npu_copy) copy = nullptr;
    decltype(&zenz_npu_close) close = nullptr;
    decltype(&zenz_npu_weights) weights = nullptr;
    decltype(&zenz_npu_embeddings) embeddings = nullptr;
    decltype(&zenz_npu_load) load = nullptr;
    int n_slots = 0;
    int n_ctx = 0;  // positions of a slot
    int columns = 4;  // of the array its design uses (meta.txt "cols")
    // Per slot: the tokens whose entries it holds (positions 0 ..), kept
    // after a removal for later copies, and the sequence's length.
    std::vector<std::vector<llama_token>> tokens;
    std::vector<int> len;
    // Logits of the last Decode, by batch index.
    std::vector<float> logits;
    std::vector<int> logit_index;  // batch index -> row of logits, or -1
    int last_row = -1;

    ~Npu() {
      if (npu) close(npu);
      if (lib) dlclose(lib);
    }
  };
  std::unique_ptr<Npu> npu;
#endif  // MOZC_ZENZ_NPU

  // A request runs on llama.cpp (the CPU) instead of the engine: one that
  // does not fit in the engine's context (npu_overflow, set when found).
  // Without the engine, both stay false and Fitting just runs the request.
  bool cpu_only = false;
  bool npu_overflow = false;
#ifdef MOZC_ZENZ_NPU
  bool OnNpu() const { return npu != nullptr && !cpu_only; }
#endif  // MOZC_ZENZ_NPU
  // Runs a request on the engine; if it does not fit there, again on
  // llama.cpp (the cache entries of either are not used by the other).
  template <typename F>
  auto Fitting(F run) -> decltype(run()) {
    auto result = run();
#ifdef MOZC_ZENZ_NPU
    if (npu_overflow) {
      LOG_EVERY_N_SEC(INFO, 60)
          << "zenz: a request beyond the NPU engine's context ("
          << (npu ? npu->n_ctx : 0) << " positions) runs on the CPU";
      SwitchBackend();
      cpu_only = true;
      result = run();
      SwitchBackend();
      cpu_only = false;
    }
#endif  // MOZC_ZENZ_NPU
    return result;
  }
  // Forgets what is cached (the other backend's), before and after a
  // request on llama.cpp.
  void SwitchBackend() {
    llama_memory_clear(llama_get_memory(ctx), true);
    cached.clear();
    cached_prompt_len = 0;
    last_output.clear();
    last_result = {};
    DropUnfinishedSpec();
    npu_overflow = false;
  }

#ifdef MOZC_ZENZ_NPU
  // Opens the engine for the NPU's generation and this model's shape
  // (<root>/xdna1/<n_embd>x<n_layer>; or root itself, or <root>/<gguf
  // stem>, holding one engine): decoding then runs there; else (logged)
  // nothing changes.
  void OpenNpu(const std::string& gguf_path, const std::string& root);
  // Packs the model's weights (npu_pack.h) into the engine's buffers and
  // loads them to the NPU.
  static bool LoadNpuWeights(Npu* n, const std::string& gguf_path,
                             std::string* error);
  // An engine call failed: logged, and decoding goes on with llama.cpp.
  int NpuFailed(int status);
#endif  // MOZC_ZENZ_NPU

  // Decoding, on llama.cpp or the NPU engine (the subset of llama.cpp's
  // context and memory calls this file uses, same meanings).
  int Decode(const llama_batch& batch);
  const float* Logits(int i);
  void MemClear();
  bool SeqRm(llama_seq_id seq, llama_pos p0, llama_pos p1);
  void SeqCp(llama_seq_id src, llama_seq_id dst, llama_pos p0, llama_pos p1);
  llama_pos SeqPosMax(llama_seq_id seq);

  // The sequence scoring uses (ScoreTails): the last one, after those of
  // the beams (1 ..), so that a search kept for later (spec) survives it.
  int ScratchSeq() const {
#ifdef MOZC_ZENZ_NPU
    if (OnNpu()) return npu->n_slots - 1;
#endif  // MOZC_ZENZ_NPU
    return n_seq_max - 1;
  }
  // The sequence the greedy cache (sequence 0) is kept in while
  // ConvertGreedyAside decodes another input there: the one before the
  // scratch (none, -1, without one).
  int KeepSeq() const { return ScratchSeq() > 1 ? ScratchSeq() - 1 : -1; }

  // A beam search, resumable between its steps: the root (the prompt) and
  // then the beams in sequences 1 .. B.
  struct BeamSearch {
    struct Beam {
      std::vector<llama_token> out;
      double lp = 0;  // the model's log probability
      int seq = 0;
      // With a learned bias: the log probability with the bonus, which
      // ranks the beams (else lp ranks them), and the bias's state.
      double rank = 0;
      std::optional<LearnedBias::Tracker> tracker;
    };
    std::string key;  // the input, beam width and segments
    std::string left;  // the left context and the input, for the bias
    std::string reading;
    std::vector<MozcSegment> segments;  // for the bias
    std::vector<llama_token> pt;
    int B = 0;
    int max_len = 0;
    int step = 0;
    bool started = false;   // the root decoded
    bool finished = false;  // `done` final
    std::vector<Beam> beams;
    std::vector<std::vector<float>> logits;  // of each beam
    std::vector<Beam> done;
  };
  // The latest search (computed ahead, or the last Convert's): one under
  // way while its sequences are untouched, a finished one (its results are
  // in `done`, it needs no cache entries) until another search replaces it.
  // So Space after Esc returns at once even though calls in between (e.g.
  // PredictReading for a completion) cleared the cache.
  std::unique_ptr<BeamSearch> spec;
  // The cache entries are gone (or the other backend's): drops a search
  // under way, keeps a finished one.
  void DropUnfinishedSpec() {
    if (spec && !spec->finished) spec.reset();
  }
  // Beam searches started (BeamStart), for tests.
  int beam_starts = 0;
  // Null if the input is too long (or, on the engine, the search might
  // not fit in its context: npu_overflow).
  std::unique_ptr<BeamSearch> NewBeamSearch(
      absl::string_view left_context, absl::string_view right_context,
      absl::string_view reading, int beam_width,
      absl::Span<const MozcSegment> segments);
  bool BeamStart(BeamSearch& s);
  // One step: 1 if there is more, 0 when finished, -1 on failure.
  int BeamStep(BeamSearch& s);
  std::vector<Candidate> BeamResults(const BeamSearch& s) const;

  ~Impl() {
    if (ctx) llama_free(ctx);
    if (model) llama_model_free(model);
  }

  std::vector<llama_token> Tokenize(absl::string_view text,
                                    bool add_special = true) const {
    std::vector<llama_token> tokens(text.size() + 8);
    int n = llama_tokenize(vocab, text.data(), text.size(), tokens.data(),
                           tokens.size(), add_special,
                           /*parse_special=*/false);
    if (n < 0) {
      tokens.resize(-n);
      n = llama_tokenize(vocab, text.data(), text.size(), tokens.data(),
                         tokens.size(), add_special, false);
    }
    tokens.resize(std::max(n, 0));
    return tokens;
  }

  std::string Piece(llama_token t) const {
    char buf[64];
    const int n = llama_token_to_piece(vocab, t, buf, sizeof(buf), 0, false);
    return n > 0 ? std::string(buf, n) : std::string();
  }

  bool IsEnd(llama_token t) const {
    return t == end_token || llama_vocab_is_eog(vocab, t);
  }

  std::string BuildPrompt(absl::string_view left_context,
                          absl::string_view right_context,
                          absl::string_view reading) const;
  // The contexts as prompts take them: the last (first) characters, at
  // most max_left_context_chars (max_right_context_chars) and
  // kMaxLeftContextTokens (kMaxRightContextTokens) tokens (zenz_limits.h).
  std::string LeftContext(absl::string_view left_context) const {
    std::string s = Suffix(left_context, options.max_left_context_chars);
    while (!s.empty() &&
           static_cast<int>(Tokenize(s, false).size()) > kMaxLeftContextTokens) {
      s = Suffix(s, static_cast<int>(Util::CharsLen(s)) - 1);
    }
    return s;
  }
  std::string RightContext(absl::string_view right_context) const {
    std::string s = Prefix(right_context, options.max_right_context_chars);
    while (!s.empty() &&
           static_cast<int>(Tokenize(s, false).size()) > kMaxRightContextTokens) {
      s = Prefix(s, static_cast<int>(Util::CharsLen(s)) - 1);
    }
    return s;
  }
};

namespace {

#ifdef MOZC_LLAMA_BACKEND_DL
// The directory of the llama.cpp library this process runs: its backends
// (ggml-cpu-*, loaded at run time) are next to it.
std::string LlamaLibraryDir() {
  std::string path;
#ifdef _WIN32
  HMODULE module = nullptr;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(&llama_backend_init),
                         &module)) {
    wchar_t buffer[MAX_PATH];
    const DWORD n = GetModuleFileNameW(module, buffer, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
      // ggml takes the path in the ANSI code page: the installation
      // directory ("C:\Program Files\Mozc Zen") is ASCII.
      char narrow[MAX_PATH * 4];
      const int m = WideCharToMultiByte(CP_ACP, 0, buffer, n, narrow,
                                        sizeof(narrow), nullptr, nullptr);
      if (m > 0) path.assign(narrow, m);
    }
  }
#else   // _WIN32
  Dl_info info;
  if (dladdr(reinterpret_cast<void*>(&llama_backend_init), &info) != 0 &&
      info.dli_fname != nullptr) {
    path = info.dli_fname;
  }
#endif  // _WIN32
  const size_t slash = path.find_last_of("/\\");
  return slash == std::string::npos ? "." : path.substr(0, slash);
}

// Loads the CPU backend of our choice (cpu_variant.h) once; whether it is
// loaded.
bool LoadCpuBackend() {
  static const bool loaded = [] {
    const CpuInfo cpu = GetCpuInfo();
    const CpuVariant variant = ChooseCpuVariant(cpu);
    if (variant == CpuVariant::kNone) {
      LOG(ERROR) << "zenz: the CPU has no AVX2 (" << DescribeCpu(cpu)
                 << "): no neural conversion";
      return false;
    }
    const std::string path =
        absl::StrCat(LlamaLibraryDir(), "/", CpuVariantLibrary(variant));
    const bool ok = ggml_backend_load(path.c_str()) != nullptr;
    LOG(INFO) << "zenz: CPU " << DescribeCpu(cpu) << ": backend " << path
              << (ok ? " loaded" : " failed to load");
    return ok;
  }();
  return loaded;
}

// Loads the Vulkan backend once; its devices, or none if Vulkan is
// missing.
struct VulkanDevices {
  std::vector<ggml_backend_dev_t> devs;
  std::vector<GpuDevice> devices;  // as gpu_device.h sees them
};
const VulkanDevices& LoadVulkan() {
  static const VulkanDevices* const vulkan = []() {
    auto* vulkan = new VulkanDevices;
#ifdef _WIN32
    constexpr absl::string_view kLibrary = "ggml-vulkan.dll";
#else   // _WIN32
    constexpr absl::string_view kLibrary = "libggml-vulkan.so";
#endif  // _WIN32
    const std::string path = absl::StrCat(LlamaLibraryDir(), "/", kLibrary);
    ggml_backend_reg_t reg = ggml_backend_load(path.c_str());
    if (reg == nullptr) {
      LOG(WARNING) << "zenz: GPU: cannot load " << path
                   << " (no Vulkan loader or driver?): using the CPU";
      return vulkan;
    }
    for (size_t i = 0; i < ggml_backend_reg_dev_count(reg); ++i) {
      ggml_backend_dev_t dev = ggml_backend_reg_dev_get(reg, i);
      const enum ggml_backend_dev_type type = ggml_backend_dev_type(dev);
      ggml_backend_dev_props props = {};
      ggml_backend_dev_get_props(dev, &props);
      GpuDevice device{.description = ggml_backend_dev_description(dev),
                       .type = type == GGML_BACKEND_DEVICE_TYPE_GPU
                                   ? GpuDevice::Type::kDiscrete
                               : type == GGML_BACKEND_DEVICE_TYPE_IGPU
                                   ? GpuDevice::Type::kIntegrated
                                   : GpuDevice::Type::kOther,
                       .pci_bus_id = props.device_id ? props.device_id : ""};
      LOG(INFO) << "zenz: Vulkan device " << ggml_backend_dev_name(dev) << ": "
                << device.description << " [" << device.pci_bus_id << "] ("
                << (device.type == GpuDevice::Type::kDiscrete ? "GPU"
                    : device.type == GpuDevice::Type::kIntegrated
                        ? "integrated GPU"
                        : "other")
                << ")"
                << (IsUsableGpu(device)
                        ? ""
                        : ": skipped, not a GPU (a CPU or software device)");
      vulkan->devs.push_back(dev);
      vulkan->devices.push_back(std::move(device));
    }
    return vulkan;
  }();
  return *vulkan;
}

// The GPU to use: the one chosen if it is there, else a discrete one
// first, else an integrated one, never a CPU device such as lavapipe
// (gpu_device.h); null if there is none or Vulkan is missing.
ggml_backend_dev_t LoadGpu(const GpuChoice& choice) {
  const VulkanDevices& vulkan = LoadVulkan();
  bool missing = false;
  const std::optional<size_t> best =
      ChooseGpuDevice(vulkan.devices, choice, &missing);
  if (missing) {
    LOG(WARNING) << "zenz: GPU: the device chosen, " << choice.name << " ["
                 << choice.pci_bus_id << "], is not there: automatic";
  }
  if (!best.has_value()) {
    LOG(WARNING) << "zenz: GPU: no Vulkan GPU: using the CPU";
    return nullptr;
  }
  LOG(INFO) << "zenz: GPU: using " << vulkan.devices[*best].description
            << " [" << vulkan.devices[*best].pci_bus_id << "]"
            << (choice.name.empty() || missing ? " (automatic)"
                                               : " (chosen)");
  return vulkan.devs[*best];
}
#endif  // MOZC_LLAMA_BACKEND_DL

// log-sum-exp over the logits.
double LogSumExp(const float* logits, int n) {
  const float mx = *std::max_element(logits, logits + n);
  double sum = 0;
  for (int i = 0; i < n; ++i) sum += std::exp(logits[i] - mx);
  return mx + std::log(sum);
}

}  // namespace

absl::StatusOr<std::unique_ptr<ZenzModel>> ZenzModel::Create(
    const std::string& gguf_path, const Options& options) {
  static const bool backend_initialized = [] {
    llama_log_set([](ggml_log_level level, const char* text, void*) {
      // GGML_LOG_LEVEL_CONT (progress dots) is numerically above ERROR.
      if (level == GGML_LOG_LEVEL_ERROR) LOG(ERROR) << "llama: " << text;
    }, nullptr);
#ifdef MOZC_LLAMA_BACKEND_DL
    // The backends are loaded at run time (else they are linked in). Ours
    // first: with no backend registered, llama_backend_init() loads every
    // one it finds next to the executable or in the current directory (on
    // Windows, where the DLLs are next to mozc_server.exe, ggml's "best" CPU
    // backend and Vulkan even when GPU acceleration is off).
    if (!LoadCpuBackend()) return false;
#endif  // MOZC_LLAMA_BACKEND_DL
    llama_backend_init();
    return true;
  }();
  if (!backend_initialized) {
    return absl::InternalError("no llama.cpp CPU backend");
  }

  // GPU acceleration: all layers on the GPU (Vulkan), else none.
  ggml_backend_dev_t gpu = nullptr;
  if (options.gpu) {
#ifdef MOZC_LLAMA_BACKEND_DL
    gpu = LoadGpu({options.gpu_device, options.gpu_device_pci});
#else   // MOZC_LLAMA_BACKEND_DL
    LOG(WARNING) << "zenz: GPU: llama.cpp without run-time backends: "
                    "using the CPU";
#endif  // MOZC_LLAMA_BACKEND_DL
  }
  auto impl = std::make_unique<Impl>();
  impl->options = options;
  // Enough sequences for the beams plus the prompt.
  constexpr int kMaxBeam = 8;
  impl->n_seq_max = kMaxBeam + 1;
  // The cache (cells shared by the sequences): every request keeps each of
  // its sequences within kMaxPositions (zenz_limits.h), and there are at
  // most n_seq_max of them (the greedy cache, the beams, a scratch), so it
  // never runs out.
  const int kMaxCells = impl->n_seq_max * kMaxPositions;
  static_assert((kMaxBeam + 1) * kMaxPositions <= 4096,
                "the cache of 4096 cells as before");
  llama_context_params cp = llama_context_default_params();
  cp.n_ctx = kMaxCells;
  cp.n_batch = 512;
  cp.n_ubatch = 512;
  cp.n_seq_max = impl->n_seq_max;
  cp.n_threads = options.n_threads;
  cp.n_threads_batch = options.n_threads;
  cp.kv_unified = true;
  // Loads the model and its context on `device` (null: the CPU).
  auto load = [&](ggml_backend_dev_t device) -> absl::Status {
    if (impl->ctx) llama_free(impl->ctx);
    if (impl->model) llama_model_free(impl->model);
    impl->ctx = nullptr;
    impl->model = nullptr;
    ggml_backend_dev_t devices[] = {device, nullptr};
    llama_model_params mp = llama_model_default_params();
    mp.devices = devices;  // only `device`, or none
    mp.n_gpu_layers = device != nullptr ? 999 : 0;
    mp.split_mode = LLAMA_SPLIT_MODE_NONE;
    mp.main_gpu = 0;
    impl->model = llama_model_load_from_file(gguf_path.c_str(), mp);
    if (!impl->model) {
      return absl::NotFoundError(
          absl::StrCat("cannot load zenz model: ", gguf_path));
    }
    impl->ctx = llama_init_from_model(impl->model, cp);
    if (!impl->ctx) {
      return absl::InternalError("cannot create llama context");
    }
    return absl::OkStatus();
  };
  absl::Status status = load(gpu);
  if (!status.ok() && gpu != nullptr) {
    LOG(WARNING) << "zenz: GPU: " << status.message() << ": using the CPU";
    gpu = nullptr;
    status = load(nullptr);
  }
  if (!status.ok()) return status;
  impl->vocab = llama_model_get_vocab(impl->model);
  impl->n_threads = options.n_threads;
  if (gpu == nullptr && options.adapt_threads) {
    impl->cpu_threads.emplace(options.n_threads);
  }
  impl->n_vocab = llama_vocab_n_tokens(impl->vocab);
  for (int i = 0; i < impl->n_vocab; ++i) {
    if (std::strcmp(llama_vocab_get_text(impl->vocab, i), "</s>") == 0) {
      impl->end_token = i;
      break;
    }
  }
  // The sizes the requests are kept within (zenz_limits.h) hold for this
  // model: its positions, the cache, and the reading weights (one token for
  // the characters ReadingWeight counts as one; else only the session's
  // early commits are less exact, the requests are still checked).
  if (llama_model_n_ctx_train(impl->model) < kMaxPositions ||
      static_cast<int>(llama_n_ctx(impl->ctx)) < kMaxCells) {
    return absl::InternalError(absl::StrCat(
        "zenz model with ", llama_model_n_ctx_train(impl->model),
        " positions or a cache of ", llama_n_ctx(impl->ctx), " cells"));
  }
  for (char32_t c = 0x20; c <= 0xFF5E; ++c) {
    if (!IsOneTokenChar(c)) continue;
    // (c < 0x10000: one to three bytes)
    std::string utf8;
    if (c < 0x80) {
      utf8 += static_cast<char>(c);
    } else if (c < 0x800) {
      utf8 += static_cast<char>(0xC0 | (c >> 6));
      utf8 += static_cast<char>(0x80 | (c & 0x3F));
    } else {
      utf8 += static_cast<char>(0xE0 | (c >> 12));
      utf8 += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
      utf8 += static_cast<char>(0x80 | (c & 0x3F));
    }
    if (impl->Tokenize(utf8, false).size() != 1) {
      LOG(WARNING) << "zenz: character " << static_cast<uint32_t>(c)
                   << " is not one token: reading weights are not exact";
      break;
    }
  }
#ifdef MOZC_ZENZ_NPU
  // NPU acceleration, when the GPU is not used (GPU, then NPU, then CPU).
  if (options.npu && gpu != nullptr) {
    LOG(INFO) << "zenz: NPU not used: GPU acceleration is on";
  } else if (options.npu) {
    std::string root = options.npu_root;
#ifdef MOZC_LLAMA_BACKEND_DL
    if (root.empty()) root = LlamaLibraryDir() + "/npu";
#endif  // MOZC_LLAMA_BACKEND_DL
    impl->OpenNpu(gguf_path, root);
  }
#endif  // MOZC_ZENZ_NPU
  LOG(INFO) << "zenz model loaded: " << gguf_path << " vocab=" << impl->n_vocab
            << " on "
            << (gpu != nullptr ? absl::StrCat("GPU (Vulkan) ",
                                              ggml_backend_dev_description(gpu))
#ifdef MOZC_ZENZ_NPU
                : impl->npu    ? std::string("NPU")
#endif  // MOZC_ZENZ_NPU
                               : absl::StrCat("CPU, ", options.n_threads,
                                              " threads"));
  const uint64_t identity = ModelIdentityOf(gguf_path);
  impl->identity = identity;
  std::unique_ptr<ZenzModel> created(new ZenzModel(std::move(impl)));
  created->identity_ = identity;
  return created;
}

#ifdef MOZC_ZENZ_NPU
bool ZenzModel::Impl::LoadNpuWeights(Npu* n, const std::string& gguf_path,
                                     std::string* error) {
  npu::Shape shape;
  shape.columns = n->columns;
  if (!npu::ReadShape(gguf_path, &shape, error)) return false;
  size_t bytes = 0, floats = 0;
  auto* blob = static_cast<uint8_t*>(n->weights(n->npu, &bytes));
  float* embed = n->embeddings(n->npu, &floats);
  if (!blob || bytes != shape.BlobBytes() || floats != shape.EmbedFloats()) {
    *error = "the engine's design is for another model shape";
    return false;
  }
  const auto t0 = std::chrono::steady_clock::now();
  if (!npu::PackFromGguf(gguf_path, shape, blob, embed, error)) return false;
  if (n->load(n->npu) != 0) {
    *error = "cannot load the weights to the NPU";
    return false;
  }
  LOG(INFO) << "zenz: NPU weights packed and loaded in "
            << std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - t0)
                   .count()
            << " ms";
  return true;
}

namespace {

// XRT opens the NPU (/dev/accel/accelN) without O_CLOEXEC. fcitx5 restarts
// itself by exec (its menu's Restart, fcitx5 -r in place), so the device
// file and the hardware context on it would survive into the new image,
// where nothing can close them: the NPU then stays taken and the new image
// cannot use it ("Resume failed: -22" from amdxdna) until the process
// exits. Marks every open NPU device file close-on-exec.
void CloseNpuOnExec() {
  DIR* dir = opendir("/proc/self/fd");
  if (dir == nullptr) return;
  const int own = dirfd(dir);
  while (const dirent* entry = readdir(dir)) {
    char* end = nullptr;
    const long fd = std::strtol(entry->d_name, &end, 10);
    if (end == entry->d_name || *end != '\0' || fd == own) continue;
    const std::string link = absl::StrCat("/proc/self/fd/", entry->d_name);
    char target[64];
    const ssize_t n = readlink(link.c_str(), target, sizeof(target) - 1);
    if (n <= 0) continue;
    target[n] = '\0';
    if (!absl::StartsWith(target, "/dev/accel/")) continue;
    const int flags = fcntl(static_cast<int>(fd), F_GETFD);
    if (flags >= 0 && !(flags & FD_CLOEXEC)) {
      fcntl(static_cast<int>(fd), F_SETFD, flags | FD_CLOEXEC);
    }
  }
  closedir(dir);
}

}  // namespace

void ZenzModel::Impl::OpenNpu(const std::string& gguf_path,
                              const std::string& root) {
  auto exists = [](const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "r");
    if (f) std::fclose(f);
    return f != nullptr;
  };
  std::string stem = gguf_path.substr(gguf_path.find_last_of('/') + 1);
  if (stem.size() > 5 && stem.substr(stem.size() - 5) == ".gguf") {
    stem.resize(stem.size() - 5);
  }
  // <root>/<NPU generation>/<n_embd>x<n_layer>
  std::string dir = absl::StrCat(root, "/", NpuGeneration(), "/",
                                 llama_model_n_embd(model), "x",
                                 llama_model_n_layer(model));
  for (const std::string& d : {root, root + "/" + stem}) {
    if (exists(d + "/meta.txt")) dir = d;
  }
  auto n = std::make_unique<Npu>();
  if (std::FILE* f = std::fopen((dir + "/meta.txt").c_str(), "r")) {
    char key[64];
    long long value;
    while (std::fscanf(f, "%63s %lld", key, &value) == 2) {
      if (std::strcmp(key, "cols") == 0) n->columns = static_cast<int>(value);
    }
    std::fclose(f);
  }
  std::string error;
  if (!exists(dir + "/meta.txt")) {
    error = "no engine for this model";
  } else if (!(n->lib = dlopen((dir + "/libzenz_npu.so").c_str(),
                               RTLD_NOW | RTLD_LOCAL))) {
    error = dlerror();
  } else {
    auto sym = [&](const char* name) { return dlsym(n->lib, name); };
    auto version = reinterpret_cast<decltype(&zenz_npu_api_version)>(
        sym("zenz_npu_api_version"));
    auto open = reinterpret_cast<decltype(&zenz_npu_open)>(sym("zenz_npu_open"));
    auto vocab_size =
        reinterpret_cast<decltype(&zenz_npu_n_vocab)>(sym("zenz_npu_n_vocab"));
    auto n_ctx = reinterpret_cast<decltype(&zenz_npu_n_ctx)>(sym("zenz_npu_n_ctx"));
    auto n_slots =
        reinterpret_cast<decltype(&zenz_npu_n_slots)>(sym("zenz_npu_n_slots"));
    n->eval = reinterpret_cast<decltype(&zenz_npu_eval)>(sym("zenz_npu_eval"));
    n->eval_beams = reinterpret_cast<decltype(&zenz_npu_eval_beams)>(
        sym("zenz_npu_eval_beams"));
    n->copy = reinterpret_cast<decltype(&zenz_npu_copy)>(sym("zenz_npu_copy"));
    n->close = reinterpret_cast<decltype(&zenz_npu_close)>(sym("zenz_npu_close"));
    n->weights = reinterpret_cast<decltype(&zenz_npu_weights)>(sym("zenz_npu_weights"));
    n->embeddings =
        reinterpret_cast<decltype(&zenz_npu_embeddings)>(sym("zenz_npu_embeddings"));
    n->load = reinterpret_cast<decltype(&zenz_npu_load)>(sym("zenz_npu_load"));
    char err[256] = "";
    if (!version || !open || !vocab_size || !n_slots || !n_ctx || !n->eval ||
        !n->eval_beams || !n->copy || !n->close || !n->weights ||
        !n->embeddings || !n->load ||
        version() != ZENZ_NPU_API_VERSION) {
      error = "incompatible libzenz_npu.so";
    } else if (!(n->npu = open(dir.c_str(), err, sizeof(err)))) {
      error = err;
    } else if (vocab_size(n->npu) != n_vocab) {
      error = "vocabulary mismatch";
    } else if (!LoadNpuWeights(n.get(), gguf_path, &error)) {
      // (error set)
    } else {
      CloseNpuOnExec();
      n->n_slots = n_slots(n->npu);
      n->n_ctx = n_ctx(n->npu);
      n->tokens.resize(n->n_slots);
      n->len.assign(n->n_slots, 0);
      LOG(INFO) << "zenz: decoding on the NPU (" << dir << ", " << n->n_slots
                << " slots)";
      npu = std::move(n);
      return;
    }
  }
  LOG(WARNING) << "zenz: NPU (" << dir << "): " << error << ": not used";
}

int ZenzModel::Impl::NpuFailed(int status) {
  LOG(ERROR) << "zenz: NPU engine error " << status
             << ": decoding goes on with llama.cpp";
  npu.reset();
  llama_memory_clear(llama_get_memory(ctx), true);
  cached.clear();  // it was in the engine's cache
  cached_prompt_len = 0;
  return -1;
}
#endif  // MOZC_ZENZ_NPU

int ZenzModel::Impl::Decode(const llama_batch& batch) {
#ifdef MOZC_ZENZ_NPU
  if (OnNpu()) {
    Npu& n = *npu;
    const int nt = batch.n_tokens;
    auto seq_of = [&](int i) { return batch.seq_id ? batch.seq_id[i][0] : 0; };
    auto wants = [&](int i) { return batch.logits ? batch.logits[i] != 0 : i + 1 == nt; };
    n.logit_index.assign(nt, -1);
    n.logits.clear();
    n.last_row = -1;
    for (int i = 0; i < nt; ++i) {
      const llama_seq_id s = seq_of(i);
      if (s < 0 || s >= n.n_slots) return -1;
      // beyond the engine's context: this request goes to the CPU
      if (batch.pos && batch.pos[i] >= n.n_ctx) {
        npu_overflow = true;
        return -1;
      }
    }
    std::vector<float> lg;
    auto keep = [&](int i, const float* row) {
      n.logit_index[i] = n.logits.size() / n_vocab;
      n.last_row = n.logit_index[i];
      n.logits.insert(n.logits.end(), row, row + n_vocab);
    };
    // Beams: one token each of consecutive sequences at one position.
    bool beams = nt > 1 && batch.pos;
    for (int i = 0; beams && i < nt; ++i) {
      beams = seq_of(i) == seq_of(0) + i && batch.pos[i] == batch.pos[0] &&
              n.len[seq_of(i)] >= batch.pos[0];
    }
    if (beams) {
      lg.resize(static_cast<size_t>(nt) * n_vocab);
      if (int r = n.eval_beams(n.npu, seq_of(0), batch.token, nt, batch.pos[0], lg.data())) {
        return r == -1 ? -1 : NpuFailed(r);  // -1: a bad request, not the NPU
      }
      for (int i = 0; i < nt; ++i) {
        auto& t = n.tokens[seq_of(i)];
        t.resize(batch.pos[0]);
        t.push_back(batch.token[i]);
        n.len[seq_of(i)] = t.size();
        if (wants(i)) keep(i, lg.data() + static_cast<size_t>(i) * n_vocab);
      }
      return 0;
    }
    // Else runs of consecutive positions of one sequence.
    for (int i = 0; i < nt;) {
      const llama_seq_id s = seq_of(i);
      auto& t = n.tokens[s];
      const int pos = batch.pos ? batch.pos[i] : n.len[s];
      if (pos > n.len[s]) return -1;  // a gap
      int m = 1;
      while (i + m < nt && seq_of(i + m) == s && (!batch.pos || batch.pos[i + m] == pos + m)) ++m;
      bool any = false, all_last = true;
      for (int k = 0; k < m; ++k) {
        any |= wants(i + k);
        all_last &= !wants(i + k) || k == m - 1;
      }
      lg.resize(static_cast<size_t>(all_last ? 1 : m) * n_vocab);
      if (int r = n.eval(n.npu, s, batch.token + i, m, pos, lg.data(), all_last)) {
        return r == -1 ? -1 : NpuFailed(r);  // -1: a bad request, not the NPU
      }
      t.resize(pos);
      t.insert(t.end(), batch.token + i, batch.token + i + m);
      n.len[s] = t.size();
      if (any) {
        for (int k = 0; k < m; ++k) {
          if (!wants(i + k)) continue;
          keep(i + k, lg.data() + (all_last ? 0 : static_cast<size_t>(k) * n_vocab));
        }
      }
      i += m;
    }
    return 0;
  }
#endif  // MOZC_ZENZ_NPU
  if (cpu_threads.has_value()) {
    if (const int n = cpu_threads->Next(); n != n_threads) {
      llama_set_n_threads(ctx, n, n);
      n_threads = n;
    }
  }
  return llama_decode(ctx, batch);
}

const float* ZenzModel::Impl::Logits(int i) {
#ifdef MOZC_ZENZ_NPU
  if (OnNpu()) {
    const int row = i < 0 ? npu->last_row
                          : i < static_cast<int>(npu->logit_index.size()) ? npu->logit_index[i] : -1;
    return row >= 0 ? npu->logits.data() + static_cast<size_t>(row) * n_vocab : nullptr;
  }
#endif  // MOZC_ZENZ_NPU
  return llama_get_logits_ith(ctx, i);
}

void ZenzModel::Impl::MemClear() {
  DropUnfinishedSpec();  // its sequences are gone
#ifdef MOZC_ZENZ_NPU
  if (OnNpu()) {
    std::fill(npu->len.begin(), npu->len.end(), 0);
    return;
  }
#endif  // MOZC_ZENZ_NPU
  llama_memory_clear(llama_get_memory(ctx), true);
}

bool ZenzModel::Impl::SeqRm(llama_seq_id seq, llama_pos p0, llama_pos p1) {
#ifdef MOZC_ZENZ_NPU
  if (OnNpu()) {
    if (seq < 0) {
      if (p0 > 0 || p1 >= 0) return false;
      MemClear();
      return true;
    }
    if (seq >= npu->n_slots) return false;
    int& len = npu->len[seq];
    if (p1 >= 0 && p1 < len) return false;  // a hole
    // The entries from p0 on stay in the slot (copies may reuse them).
    len = std::min(len, std::max<int>(p0, 0));
    return true;
  }
#endif  // MOZC_ZENZ_NPU
  return llama_memory_seq_rm(llama_get_memory(ctx), seq, p0, p1);
}

void ZenzModel::Impl::SeqCp(llama_seq_id src, llama_seq_id dst, llama_pos p0,
                            llama_pos p1) {
#ifdef MOZC_ZENZ_NPU
  if (OnNpu()) {
    // Positions from 0 on (as this file copies); only those where dst
    // holds other tokens move.
    if (src < 0 || dst < 0 || src >= npu->n_slots || dst >= npu->n_slots || src == dst) return;
    const auto& from = npu->tokens[src];
    auto& to = npu->tokens[dst];
    const int n = p1 < 0 ? npu->len[src] : std::min(npu->len[src], p1);
    int same = 0;
    while (same < n && same < static_cast<int>(to.size()) && to[same] == from[same]) ++same;
    if (same < n) npu->copy(npu->npu, src, dst, same, n);
    to.assign(from.begin(), from.begin() + n);
    npu->len[dst] = n;
    return;
  }
#endif  // MOZC_ZENZ_NPU
  llama_memory_seq_cp(llama_get_memory(ctx), src, dst, p0, p1);
}

llama_pos ZenzModel::Impl::SeqPosMax(llama_seq_id seq) {
#ifdef MOZC_ZENZ_NPU
  if (OnNpu()) {
    if (seq < 0 || seq >= npu->n_slots) return -1;
    return npu->len[seq] - 1;
  }
#endif  // MOZC_ZENZ_NPU
  return llama_memory_seq_pos_max(llama_get_memory(ctx), seq);
}

std::vector<ZenzModel::Candidate> ZenzModel::Convert(
    absl::string_view left_context, absl::string_view right_context,
    absl::string_view reading, int beam_width,
    absl::Span<const MozcSegment> segments) {
  called_ = true;
  Waiting waiting(waiting_);
  absl::MutexLock lock(mutex_);
  return impl_->Fitting([&] {
    return ConvertLocked(left_context, right_context, reading, beam_width,
                         [] { return false; }, segments);
  });
}

bool ZenzModel::Impl::BeamStart(BeamSearch& s) {
  // The root, the prompt, in sequence 1 (the first beams' place): the
  // greedy cache's entries (sequence 0, kept as it is) for the common
  // prefix are copied, the rest is decoded.
  const std::vector<llama_token>& pt = s.pt;
  size_t common = 0;
  const size_t limit = std::min(cached.size(), pt.size() - 1);
  while (common < limit && cached[common] == pt[common]) ++common;
  ++beam_starts;
  SeqRm(1, -1, -1);
  if (common > 0) SeqCp(0, 1, 0, common);
  llama_batch batch = llama_batch_init(pt.size(), 0, 1);
  auto free_batch = absl::Cleanup([&] { llama_batch_free(batch); });
  batch.n_tokens = 0;
  for (size_t i = common; i < pt.size(); ++i) {
    const int k = batch.n_tokens++;
    batch.token[k] = pt[i];
    batch.pos[k] = i;
    batch.n_seq_id[k] = 1;
    batch.seq_id[k][0] = 1;
    batch.logits[k] = (i + 1 == pt.size());
  }
  if (Decode(batch) != 0) return false;
  s.beams = {BeamSearch::Beam{{}, 0.0, 1}};
  if (bias) {
    s.beams[0].tracker.emplace(bias, s.reading, s.left, s.segments, identity);
  }
  const float* l0 = Logits(-1);
  s.logits.assign(1, std::vector<float>(l0, l0 + n_vocab));
  s.started = true;
  return true;
}

int ZenzModel::Impl::BeamStep(BeamSearch& s) {
  using Beam = BeamSearch::Beam;
  const int B = s.B;
  std::vector<Beam>& beams = s.beams;
  std::vector<Beam>& done = s.done;
  if (s.step >= s.max_len || beams.empty()) return 0;
  ++s.step;
  struct Expansion {
    double rank;  // with a learned bias the biased log probability, else lp
    double lp;
    int parent;
    llama_token token;
  };
  std::vector<Expansion> exps;
  std::vector<int> idx(n_vocab);
  std::vector<float> biased;
  // Per beam, with a learned bias: the model's most probable token.
  std::vector<std::string> tops(beams.size());
  for (size_t bi = 0; bi < beams.size(); ++bi) {
    const float* lg = s.logits[bi].data();
    const double lse = LogSumExp(lg, n_vocab);
    const LearnedBias::Tracker* tracker =
        beams[bi].tracker ? &*beams[bi].tracker : nullptr;
    if (tracker == nullptr) {
      for (int i = 0; i < n_vocab; ++i) idx[i] = i;
      std::partial_sort(idx.begin(), idx.begin() + B, idx.end(),
                        [lg](int a, int b) { return lg[a] > lg[b]; });
      for (int k = 0; k < B; ++k) {
        const double lp = beams[bi].lp + lg[idx[k]] - lse;
        exps.push_back({lp, lp, static_cast<int>(bi), idx[k]});
      }
      continue;
    }
    // With a learned bias: the bonus chooses the tokens and ranks the
    // beams, the model's log probability is kept as their score. After a
    // learned surface pinned the reading position, only tokens that fit
    // it (LearnedBias::Tracker::Fits), among more candidates.
    tops[bi] = TopPiece(lg);
    biased = s.logits[bi];
    ApplyBias(*tracker, tops[bi], biased);
    const float* bg = biased.data();
    const double blse = LogSumExp(bg, n_vocab);
    const bool pinned = tracker->pinned();
    // A surface the bias started goes on to its end: only the tokens that
    // continue it.
    const absl::string_view forced = tracker->Forced();
    int n_sorted;
    if (!forced.empty()) {
      const std::vector<llama_token> continuing = Continuing(forced);
      std::copy(continuing.begin(), continuing.end(), idx.begin());
      n_sorted = static_cast<int>(continuing.size());
      std::sort(idx.begin(), idx.begin() + n_sorted,
                [bg](int a, int b) { return bg[a] > bg[b]; });
    } else {
      n_sorted = std::min(n_vocab, pinned ? 8 * B : B);
      for (int i = 0; i < n_vocab; ++i) idx[i] = i;
      std::partial_sort(idx.begin(), idx.begin() + n_sorted, idx.end(),
                        [bg](int a, int b) { return bg[a] > bg[b]; });
    }
    for (int k = 0, taken = 0; k < n_sorted && taken < B; ++k) {
      if (pinned && !IsEnd(idx[k]) && !tracker->Fits(Piece(idx[k]))) continue;
      ++taken;
      exps.push_back({beams[bi].rank + bg[idx[k]] - blse,
                      beams[bi].lp + lg[idx[k]] - lse, static_cast<int>(bi),
                      idx[k]});
    }
  }
  std::sort(exps.begin(), exps.end(), [](const Expansion& a,
                                         const Expansion& b) {
    return a.rank > b.rank;
  });

  std::vector<Beam> next;
  for (const Expansion& e : exps) {
    if (static_cast<int>(next.size()) >= B) break;
    if (static_cast<int>(done.size()) >= B && e.rank < done[B - 1].rank) {
      break;
    }
    Beam nb = beams[e.parent];
    nb.lp = e.lp;
    nb.rank = e.rank;
    if (IsEnd(e.token)) {
      done.push_back(std::move(nb));
      std::sort(done.begin(), done.end(), [](const Beam& a, const Beam& b) {
        return a.rank > b.rank;
      });
      continue;
    }
    nb.out.push_back(e.token);
    if (nb.tracker) nb.tracker->Append(Piece(e.token), tops[e.parent]);
    next.push_back(std::move(nb));  // seq: the parent's, until placed
  }
  if (static_cast<int>(done.size()) >= B) {
    bool improvable = false;
    for (const Beam& nb : next) improvable |= nb.rank > done[B - 1].rank;
    if (!improvable) return 0;
  }
  beams = std::move(next);
  if (beams.empty()) return 0;
  // The beams take sequences 1 .. n in place: a beam keeps its parent's
  // when it is the first continuation of a parent there; the others copy
  // their parent into one no beam keeps (a parent without continuations:
  // never a source). With the NPU engine, a copy moves only the positions
  // where the two differ.
  const int n = static_cast<int>(beams.size());
  std::vector<int> keeper(B + 1, -1);  // sequence -> beam
  for (int i = 0; i < n; ++i) {
    const int p = beams[i].seq;
    if (p >= 1 && p <= n && keeper[p] < 0) keeper[p] = i;
  }
  std::vector<bool> placed(n, false);
  for (int q = 1; q <= n; ++q) {
    if (keeper[q] >= 0) placed[keeper[q]] = true;
  }
  for (int i = 0, q = 1; i < n; ++i) {
    if (placed[i]) continue;
    while (keeper[q] >= 0) ++q;
    keeper[q] = i;
    SeqRm(q, -1, -1);
    SeqCp(beams[i].seq, q, -1, -1);
  }
  for (int q = 1; q <= n; ++q) beams[keeper[q]].seq = q;
  for (int q = n + 1; q <= B; ++q) SeqRm(q, -1, -1);

  // in sequence order (the NPU engine runs consecutive sequences at once)
  llama_batch batch = llama_batch_init(n, 0, 1);
  auto free_batch = absl::Cleanup([&] { llama_batch_free(batch); });
  batch.n_tokens = 0;
  for (int q = 1; q <= n; ++q) {
    const Beam& b = beams[keeper[q]];
    batch.token[q - 1] = b.out.back();
    batch.pos[q - 1] = s.pt.size() + b.out.size() - 1;
    batch.n_seq_id[q - 1] = 1;
    batch.seq_id[q - 1][0] = q;
    batch.logits[q - 1] = 1;
    batch.n_tokens++;
  }
  if (Decode(batch) != 0) return -1;
  s.logits.assign(beams.size(), {});
  for (size_t bi = 0; bi < beams.size(); ++bi) {
    const float* lg = Logits(beams[bi].seq - 1);
    s.logits[bi].assign(lg, lg + n_vocab);
  }
  return 1;
}

std::vector<ZenzModel::Candidate> ZenzModel::Impl::BeamResults(
    const BeamSearch& s) const {
  std::vector<Candidate> results;
  for (const BeamSearch::Beam& b : s.done) {
    if (static_cast<int>(results.size()) >= s.B) break;
    std::string value;
    for (llama_token t : b.out) value += Piece(t);
    // A byte-level model can stop in the middle of a character.
    if (value.empty() || !Util::IsValidUtf8(value)) continue;
    value = StripTags(value);
    if (value.empty()) continue;
    Candidate c{std::move(value), b.lp};
    if (b.tracker) {
      const std::vector<AppliedRef>& applied = b.tracker->Applied();
      if (applied.size() == Util::CharsLen(c.value) &&
          std::any_of(applied.begin(), applied.end(),
                      [](const AppliedRef& a) { return a != nullptr; })) {
        c.applied = applied;
      }
    }
    results.push_back(std::move(c));
  }
  return results;
}

std::unique_ptr<ZenzModel::Impl::BeamSearch> ZenzModel::Impl::NewBeamSearch(
    absl::string_view left_context, absl::string_view right_context,
    absl::string_view reading, int beam_width,
    absl::Span<const MozcSegment> segments) {
  auto s = std::make_unique<BeamSearch>();
  // beams in sequences 1 .. B (the greedy cache in 0, a scratch after)
  s->B = std::clamp(beam_width, 1, ScratchSeq() - 1);
  s->pt = Tokenize(BuildPrompt(left_context, right_context, reading));
  s->left = std::string(left_context);
  s->reading = std::string(reading);
  s->segments.assign(segments.begin(), segments.end());
  s->key = absl::StrCat(left_context, "\x1f", right_context, "\x1f", reading,
                        "\x1f", s->B);
  for (const MozcSegment& segment : segments) {
    absl::StrAppend(&s->key, "\x1f", segment.start, ":", segment.content_key);
  }
  // Outputs are rarely longer than the input in characters.
  s->max_len = MaxOutputTokens(Util::CharsLen(reading));
  // Every beam within the positions the cache is sized for (zenz_limits.h).
  if (s->pt.empty() ||
      static_cast<int>(s->pt.size()) + s->max_len > kMaxPositions) {
    return nullptr;
  }
#ifdef MOZC_ZENZ_NPU
  if (OnNpu() && static_cast<int>(s->pt.size()) + s->max_len > npu->n_ctx) {
    npu_overflow = true;
    return nullptr;
  }
#endif  // MOZC_ZENZ_NPU
  return s;
}

std::vector<ZenzModel::Candidate> ZenzModel::ConvertLocked(
    absl::string_view left_context, absl::string_view right_context,
    absl::string_view reading, int beam_width, const Stop& stop,
    absl::Span<const MozcSegment> segments) {
  Impl& m = *impl_;
  std::unique_ptr<Impl::BeamSearch> s = std::move(m.spec);
  std::unique_ptr<Impl::BeamSearch> fresh = m.NewBeamSearch(
      left_context, right_context, reading, beam_width, segments);
  if (!fresh) return {};
  // The search computed ahead (SpeculateConvert) for this input, finished
  // or under way, else a new one.
  if (!s || s->key != fresh->key) s = std::move(fresh);
  if (!s->finished) {
    if (!s->started && !m.BeamStart(*s)) return {};
    int r;
    while ((r = m.BeamStep(*s)) > 0) {
      if (stop()) return {};
    }
    if (r < 0) return {};
    s->finished = true;
  }
  std::vector<Candidate> results = m.BeamResults(*s);
  m.spec = std::move(s);  // the latest result, for the same input again
  return results;
}

int ZenzModel::BeamSearchesForTest() {
  absl::MutexLock lock(mutex_);
  return impl_->beam_starts;
}

std::pair<size_t, size_t> ZenzModel::PromptDecodedForTest() {
  absl::MutexLock lock(mutex_);
  return impl_->prompt_decoded;
}

bool ZenzModel::SpeculateConvert(absl::string_view left_context,
                                 absl::string_view right_context,
                                 absl::string_view reading, int beam_width,
                                 const std::atomic<bool>* cancel,
                                 absl::Span<const MozcSegment> segments) {
  absl::MutexLock lock(mutex_);
  Impl& m = *impl_;
  // Only on the NPU (otherwise it would take the CPU or GPU from the rest
  // of the system).
#ifdef MOZC_ZENZ_NPU
  if (!m.OnNpu()) return false;
#else   // MOZC_ZENZ_NPU
  return false;
#endif  // MOZC_ZENZ_NPU
  // Gives way to any other call (waiting for the mutex) and to `cancel`.
  auto yield = [&] {
    return waiting_.load() > 0 || (cancel != nullptr && cancel->load());
  };
  std::unique_ptr<Impl::BeamSearch> fresh = m.NewBeamSearch(
      left_context, right_context, reading, beam_width, segments);
  if (!fresh) {
    m.npu_overflow = false;  // too long for the engine: Space runs on the CPU
    return false;
  }
  if (!m.spec || m.spec->key != fresh->key) m.spec = std::move(fresh);
  Impl::BeamSearch& s = *m.spec;
  if (s.finished) return true;
  if (yield()) return false;
  if (!s.started && !m.BeamStart(s)) {
    m.spec.reset();
    m.npu_overflow = false;
    return false;
  }
  while (true) {
    if (yield()) return false;  // kept, to go on later
    const int r = m.BeamStep(s);
    if (r < 0) {
      m.spec.reset();
      m.npu_overflow = false;
      return false;
    }
    if (r == 0) break;
  }
  s.finished = true;
  return true;
}

std::string ZenzModel::Impl::BuildPrompt(absl::string_view left_context,
                                         absl::string_view right_context,
                                         absl::string_view reading) const {
  std::string prompt;
  if (!left_context.empty()) {
    absl::StrAppend(&prompt, kContextTag, LeftContext(left_context));
  }
  if (!right_context.empty()) {
    absl::StrAppend(&prompt, kRightContextTag, RightContext(right_context));
  }
  absl::StrAppend(&prompt, kInputTag, HiraganaToKatakana(reading), kOutputTag);
  return prompt;
}

ZenzModel::GreedyResult ZenzModel::ConvertGreedy(
    absl::string_view left_context, absl::string_view right_context,
    absl::string_view reading, const std::atomic<bool>* cancel,
    absl::Span<const MozcSegment> segments) {
  called_ = true;
  Waiting waiting(waiting_);
  absl::MutexLock lock(mutex_);
  return impl_->Fitting([&] {
    return ConvertGreedyLocked(
        left_context, right_context, reading,
        [cancel] { return cancel != nullptr && cancel->load(); }, segments);
  });
}

ZenzModel::GreedyResult ZenzModel::ConvertGreedyAside(
    absl::string_view left_context, absl::string_view right_context,
    absl::string_view reading, const std::atomic<bool>* cancel) {
  called_ = true;
  Waiting waiting(waiting_);
  absl::MutexLock lock(mutex_);
  return impl_->Fitting([&] {
    Impl& m = *impl_;
    const Stop stop = [cancel] { return cancel != nullptr && cancel->load(); };
    const llama_seq_id keep = m.KeepSeq();
    if (keep < 0) {
      return ConvertGreedyLocked(left_context, right_context, reading, stop);
    }
    // The greedy cache, set aside (in llama.cpp's unified cache a copy only
    // marks the cells) and put back after.
    m.SeqRm(keep, -1, -1);
    const llama_pos kept = m.SeqPosMax(0) + 1;
    if (kept > 0) m.SeqCp(0, keep, -1, -1);
    std::vector<llama_token> cached = m.cached;
    const size_t cached_prompt_len = m.cached_prompt_len;
    std::vector<llama_token> last_output = m.last_output;
    GreedyResult last_result = m.last_result;
    std::vector<MozcSegment> last_segments = m.last_segments;
    GreedyResult result =
        ConvertGreedyLocked(left_context, right_context, reading, stop);
    m.SeqRm(0, -1, -1);
    if (m.SeqPosMax(keep) + 1 == kept) {
      if (kept > 0) m.SeqCp(keep, 0, -1, -1);
      m.cached = std::move(cached);
      m.cached_prompt_len = cached_prompt_len;
      m.last_output = std::move(last_output);
      m.last_result = std::move(last_result);
      m.last_segments = std::move(last_segments);
    } else {
      // Lost meanwhile (a failed decode clears everything): none.
      m.cached.clear();
      m.cached_prompt_len = 0;
      m.last_output.clear();
      m.last_result = {};
    }
    m.SeqRm(keep, -1, -1);
    return result;
  });
}

ZenzModel::GreedyResult ZenzModel::ConvertGreedyLocked(
    absl::string_view left_context, absl::string_view right_context,
    absl::string_view reading, const Stop& stop,
    absl::Span<const MozcSegment> segments) {
  if (stop()) return {};

  Impl& m = *impl_;
  const std::vector<llama_token> pt =
      m.Tokenize(m.BuildPrompt(left_context, right_context, reading));
  if (pt.empty()) return {};
  const int max_len = MaxOutputTokens(Util::CharsLen(reading));
  // Within the positions the cache is sized for (zenz_limits.h): else the
  // request is refused (the caller shows Mozc's conversion).
  if (static_cast<int>(pt.size()) + max_len > kMaxPositions) {
    GreedyResult refused;
    refused.refused = true;
    return refused;
  }
  // The same input again (one keystroke may ask more than once).
  if (m.cached_prompt_len == pt.size() &&
      std::equal(pt.begin(), pt.end(), m.cached.begin()) &&
      !m.last_result.value.empty() &&
      std::equal(segments.begin(), segments.end(), m.last_segments.begin(),
                 m.last_segments.end())) {
    return m.last_result;
  }

  // Reuse the cache for the common prefix with the new prompt (at least one
  // prompt token is decoded again, for its logits).
  size_t common = 0;
  const size_t limit = std::min(pt.size() - 1, m.cached_prompt_len);
  while (common < limit && m.cached[common] == pt[common]) ++common;
  if (!m.SeqRm(0, common, -1)) {
    m.MemClear();
    common = 0;
  }
  m.cached.resize(common);

  // The previous output as a draft.
  std::vector<llama_token> draft = m.last_output;
  if (static_cast<int>(draft.size()) > max_len) draft.resize(max_len);

  // Decode the rest of the prompt followed by the draft, with logits at the
  // last prompt token and at every draft token (no draft if that does not
  // fit in one batch). The draft goes in chunks, as far as it is accepted:
  // a draft the output leaves early is not decoded to its end, and `stop`
  // is seen between chunks (a decode no longer needed stops soon, not after
  // all of the draft).
  constexpr size_t kMaxBatch = 512;  // n_batch / n_ubatch of the context
  constexpr size_t kDraftChunk = 8;
  if (pt.size() - common + draft.size() > kMaxBatch) draft.clear();
  const size_t n_prompt = pt.size() - common;
  llama_batch batch =
      llama_batch_init(std::max<size_t>(n_prompt + kDraftChunk, 1), 0, 1);
  auto free_batch = absl::Cleanup([&] { llama_batch_free(batch); });
  auto add = [&](llama_token t, size_t pos, bool logits) {
    const int k = batch.n_tokens++;
    batch.token[k] = t;
    batch.pos[k] = pos;
    batch.n_seq_id[k] = 1;
    batch.seq_id[k][0] = 0;
    batch.logits[k] = logits;
  };
  auto failed = [&] {
    m.MemClear();
    m.cached.clear();
    m.cached_prompt_len = 0;
    m.last_output.clear();
    m.last_result = {};
  };
  // Draft tokens decoded, and the batch index of draft token 0 in the last
  // batch (the draft tokens decoded by it: from draft_base_token on).
  size_t decoded_draft = 0, draft_base_token = 0;
  int draft_base_index = 0;
  batch.n_tokens = 0;
  for (size_t i = common; i < pt.size(); ++i) add(pt[i], i, i + 1 == pt.size());
  for (; decoded_draft < std::min(draft.size(), kDraftChunk); ++decoded_draft) {
    add(draft[decoded_draft], pt.size() + decoded_draft, true);
  }
  draft_base_index = static_cast<int>(n_prompt);
  if (m.Decode(batch) != 0) {
    failed();
    return {};
  }
  m.cached.insert(m.cached.end(), pt.begin() + common, pt.end());
  m.cached_prompt_len = pt.size();
  m.prompt_decoded = {n_prompt, pt.size()};
  const int prompt_logit = static_cast<int>(n_prompt) - 1;

  std::vector<llama_token> out;
  std::vector<double> token_probs;
  bool ended = false;
  // The token to output: the most probable by the logits with the learned
  // bias's bonus, if any (its probability is the model's); a surface the bias
  // started instead goes on to its end with the most probable token that
  // continues it (LearnedBias::Tracker::Forced: the bias finishes what it
  // starts). The output only goes on while it can still align to the reading
  // (the caller drops a conversion that does not, reading_alignment.h), from
  // the position a learned surface pinned once it has
  // (LearnedBias::Tracker::Fits): a token that does not fit, forced or not,
  // ends the output where it covers the reading, else is replaced by the most
  // probable kana or typed symbol that fits (or the end), among the kMaxRanked
  // most probable by the same logits (ReadingPrefix::Choose on the tracker's
  // pinned alignment, whose CanAppend is Fits). The model sometimes goes
  // astray: xsmall writes "正意識" and then "/" sixteen times for
  // "セイイシキ（" ("/" at 56% before "（" at 38%), runs on past the reading
  // ("の自社制作のためにの" for "ノジシャセイサク"), or reads a kanji as a word
  // the reading does not go on with ("が辛" and then "い" for
  // "ガカラノトキニ"); after 歩 pinned for あゆみ of あゆみちゃん, み (歩み)
  // does not fit and ち goes on.
  constexpr int kMaxRanked = 32;
  ReadingPrefix aligned(reading);
  std::optional<LearnedBias::Tracker> tracker;
  if (m.bias) {
    tracker.emplace(m.bias, reading, left_context, segments, m.identity);
  }
  std::vector<float> biased;
  std::string top;  // the model's most probable token at the last pick
  std::string partial;  // the bytes of a character not yet complete
  // The text `t` completes (empty if a character is still incomplete).
  auto text_of = [&](llama_token t) {
    const std::string text = partial + m.Piece(t);
    return Util::IsValidUtf8(text) ? StripTags(text) : std::string();
  };
  std::vector<llama_token> ranked;
  std::vector<std::optional<std::string>> texts;
  // The token to output (-1: none, the end).
  auto pick = [&](const float* model_lg) {
    const float* lg = model_lg;
    if (tracker) {
      top = m.TopPiece(model_lg);
      biased.assign(model_lg, model_lg + m.n_vocab);
      m.ApplyBias(*tracker, top, biased);
      lg = biased.data();
    }
    llama_token t =
        static_cast<llama_token>(std::max_element(lg, lg + m.n_vocab) - lg);
    if (tracker) {
      if (const absl::string_view rest = tracker->Forced(); !rest.empty()) {
        llama_token best = -1;
        for (const llama_token c : m.Continuing(rest)) {
          if (best < 0 || lg[c] > lg[best]) best = c;
        }
        if (best >= 0) t = best;
      }
    }
    const ReadingPrefix& fit =
        tracker && tracker->pinned() ? tracker->aligned() : aligned;
    if (!m.IsEnd(t) && !fit.CanAppend(text_of(t))) {
      // `t` first (as Choose takes the first one if it fits), then the
      // most probable others.
      const int n = std::min(kMaxRanked, m.n_vocab);
      ranked.resize(m.n_vocab);
      std::iota(ranked.begin(), ranked.end(), 0);
      std::partial_sort(ranked.begin(), ranked.begin() + n, ranked.end(),
                        [lg](llama_token a, llama_token b) {
                          return lg[a] > lg[b] || (lg[a] == lg[b] && a < b);
                        });
      ranked.resize(n);
      if (const auto it = std::find(ranked.begin(), ranked.end(), t);
          it != ranked.end()) {
        ranked.erase(it);
      } else {
        ranked.pop_back();
      }
      ranked.insert(ranked.begin(), t);
      texts.clear();
      for (const llama_token c : ranked) {
        texts.push_back(m.IsEnd(c) ? std::nullopt
                                   : std::make_optional(text_of(c)));
      }
      const int k = fit.Choose(texts);
      t = k < 0 ? -1 : ranked[k];
    }
    const double p =
        t < 0 ? 0.0 : std::exp(model_lg[t] - LogSumExp(model_lg, m.n_vocab));
    return std::make_pair(t, p);
  };
  auto output = [&](llama_token t, double p) {
    out.push_back(t);
    token_probs.push_back(p);
    if (tracker) tracker->Append(m.Piece(t), top);
    partial += m.Piece(t);
    if (Util::IsValidUtf8(partial)) {
      aligned.Append(StripTags(partial));
      partial.clear();
    }
  };
  size_t accepted = 0;
  for (; accepted <= draft.size(); ++accepted) {
    // The logits predicting output token `accepted`: the last prompt
    // token's, or draft token accepted - 1's (the next chunk decoded first).
    if (accepted > 0 && accepted - 1 >= decoded_draft) {
      if (stop()) {
        // Only the prompt is kept in the cache; the old output stays the
        // draft (as when stopped below).
        m.SeqRm(0, pt.size(), -1);
        m.last_result = {};
        return {};
      }
      batch.n_tokens = 0;
      draft_base_token = decoded_draft;
      draft_base_index = 0;
      for (; decoded_draft < std::min(draft.size(),
                                      draft_base_token + kDraftChunk);
           ++decoded_draft) {
        add(draft[decoded_draft], pt.size() + decoded_draft, true);
      }
      if (m.Decode(batch) != 0) {
        failed();
        return {};
      }
    }
    const int logit =
        accepted == 0 ? prompt_logit
                      : draft_base_index +
                            static_cast<int>(accepted - 1 - draft_base_token);
    const auto [t, p] = pick(m.Logits(logit));
    if (t < 0 || m.IsEnd(t)) {
      ended = true;
      break;
    }
    output(t, p);
    if (accepted == draft.size() || t != draft[accepted]) {
      ++accepted;  // `t` is new; the cache holds the draft up to here
      break;
    }
  }
  // Drop the cache entries of draft tokens that were not accepted; `out`
  // ends with a token not yet in the cache unless decoding ended.
  const size_t in_cache = std::min(accepted, draft.size());
  const size_t keep_out = ended ? out.size() : out.size() - 1;
  m.SeqRm(0, pt.size() + std::min(in_cache, keep_out), -1);
  m.cached.insert(m.cached.end(), out.begin(),
                  out.begin() + std::min(in_cache, keep_out));

  // Continue greedily.
  while (!ended && static_cast<int>(out.size()) < max_len) {
    if (stop()) {
      // Keep what is cached as the draft; forget the memoized result, whose
      // prompt is no longer the cached one.
      m.last_output = out;
      m.last_result = {};
      return {};
    }
    llama_token last = out.back();
    llama_batch one = llama_batch_get_one(&last, 1);
    if (m.Decode(one) != 0) {
      // No result rather than one cut short (nor remembered as the result
      // of this input).
      m.MemClear();
      m.cached.clear();
      m.cached_prompt_len = 0;
      m.last_output.clear();
      m.last_result = {};
      return {};
    }
    m.cached.push_back(last);
    const auto [t, p] = pick(m.Logits(-1));
    if (t < 0 || m.IsEnd(t)) break;
    output(t, p);
  }
  m.last_output = out;

  // Tokens -> characters with probabilities.
  GreedyResult result;
  std::string pending;
  double pending_prob = 1.0;
  for (size_t i = 0; i < out.size(); ++i) {
    pending += m.Piece(out[i]);
    pending_prob *= token_probs[i];
    if (!Util::IsValidUtf8(pending)) continue;
    bool first = true;
    for (absl::string_view rest = pending; !rest.empty();) {
      size_t n = 0;
      const char32_t c = Util::Utf8ToCodepoint(rest, &n);
      n = std::max<size_t>(n, 1);
      if (!IsTag(c)) {
        result.value.append(rest.substr(0, n));
        result.char_probs.push_back(first ? pending_prob : 1.0);
        first = false;
      }
      rest.remove_prefix(n);
    }
    pending.clear();
    pending_prob = 1.0;
  }
  // Nothing that aligns to the reading (decoding was not stopped): the
  // same for this input every time, as an input that is too long.
  if (result.value.empty()) result.refused = true;
  if (tracker) {
    const std::vector<AppliedRef>& applied = tracker->Applied();
    if (applied.size() == result.char_probs.size() &&
        std::any_of(applied.begin(), applied.end(),
                    [](const AppliedRef& a) { return a != nullptr; })) {
      result.applied = applied;
    }
  }
  m.last_result = result;
  m.last_segments.assign(segments.begin(), segments.end());
  return result;
}

ZenzModel::Prediction ZenzModel::PredictReading(
    absl::string_view left_context, absl::string_view reading, int max_chars,
    const std::atomic<bool>* cancel) {
  called_ = true;
  Waiting waiting(waiting_);
  absl::MutexLock lock(mutex_);
  return impl_->Fitting([&] {
    return PredictReadingLocked(left_context, reading, max_chars, [cancel] {
      return cancel != nullptr && cancel->load();
    });
  });
}

ZenzModel::Prediction ZenzModel::PredictReadingLocked(
    absl::string_view left_context, absl::string_view reading, int max_chars,
    const Stop& stop) {
  Impl& m = *impl_;
  std::string prompt;
  if (!left_context.empty()) {
    absl::StrAppend(&prompt, kContextTag, m.LeftContext(left_context));
  }
  absl::StrAppend(&prompt, kInputTag, HiraganaToKatakana(reading));
  std::vector<llama_token> tokens = m.Tokenize(prompt);
  // Positions for the prompt and the prediction, at most max_chars
  // characters of up to 4 tokens each (fewer if a character never ends),
  // within those the cache is sized for (zenz_limits.h).
  const int max_steps = 4 * std::max(max_chars, 0) + 4;
  if (tokens.empty() ||
      static_cast<int>(tokens.size()) + max_steps > kMaxPositions) {
    return {};
  }

  // In the scratch sequence, emptied before and after: the greedy cache
  // (sequence 0) stays for the keystrokes.
  const llama_seq_id kScratch = m.ScratchSeq();
  m.SeqRm(kScratch, -1, -1);
  auto remove_scratch = absl::Cleanup([&] { m.SeqRm(kScratch, -1, -1); });
  // After a failed decode nothing is trusted (as ConvertGreedy).
  auto forget_all = [&] {
    m.MemClear();
    m.cached.clear();
    m.cached_prompt_len = 0;
    m.last_output.clear();
    m.last_result = {};
  };
  llama_batch batch = llama_batch_init(512, 0, 1);
  auto free_batch = absl::Cleanup([&] { llama_batch_free(batch); });
  batch.n_tokens = 0;
  for (size_t i = 0; i < tokens.size(); ++i) {
    batch.token[i] = tokens[i];
    batch.pos[i] = i;
    batch.n_seq_id[i] = 1;
    batch.seq_id[i][0] = kScratch;
    batch.logits[i] = (i + 1 == tokens.size());
    batch.n_tokens++;
  }
  if (m.Decode(batch) != 0) {
    forget_all();
    return {};
  }

  Prediction prediction{.prob = 1.0};
  std::string pending;
  double pending_prob = 1.0;
  int chars = 0;
  int steps = 0;
  std::vector<float> logits(m.n_vocab);
  while (chars < max_chars && steps++ < max_steps) {
    if (stop()) return {};
    const float* lg = m.Logits(-1);
    logits.assign(lg, lg + m.n_vocab);
    const double lse = LogSumExp(logits.data(), m.n_vocab);
    // Repetition penalty as in azooKey: tokens seen recently, the closer the
    // stronger.
    for (size_t i = 0; i < tokens.size(); ++i) {
      logits[tokens[i]] -= 2.0f / static_cast<float>(tokens.size() - i);
    }
    const llama_token t = static_cast<llama_token>(
        std::max_element(logits.begin(), logits.end()) - logits.begin());
    if (m.IsEnd(t)) break;
    pending += m.Piece(t);
    pending_prob *= std::exp(lg[t] - lse);
    tokens.push_back(t);
    if (Util::IsValidUtf8(pending)) {
      // Only the reading (katakana, ー, punctuation) continues the input; the
      // output tag or anything else ends it.
      const bool punctuation = pending == "、" || pending == "。" ||
                               pending == "！" || pending == "？";
      if (!punctuation &&
          (Util::GetScriptType(pending) != Util::KATAKANA ||
           Util::CharsLen(pending) != 1)) {
        break;
      }
      prediction.reading += pending;
      prediction.prob *= pending_prob;
      pending.clear();
      pending_prob = 1.0;
      ++chars;
      if (punctuation && chars > 1) break;  // a leading one goes on
    }
    batch.n_tokens = 1;
    batch.token[0] = t;
    batch.pos[0] = static_cast<llama_pos>(tokens.size() - 1);
    batch.n_seq_id[0] = 1;
    batch.seq_id[0][0] = kScratch;
    batch.logits[0] = true;
    if (m.Decode(batch) != 0) {
      forget_all();
      break;
    }
  }
  prediction.reading = japanese::KatakanaToHiragana(prediction.reading);
  return prediction;
}

std::vector<double> ZenzModel::ScoreTails(
    absl::string_view left_context, absl::string_view right_context,
    absl::string_view reading, absl::Span<const std::string> values) {
  called_ = true;
  Waiting waiting(waiting_);
  absl::MutexLock lock(mutex_);
  return impl_->Fitting([&] {
    return ScoreTailsLocked(left_context, right_context, reading, values,
                            [] { return false; });
  });
}

std::vector<double> ZenzModel::ScoreTailsLocked(
    absl::string_view left_context, absl::string_view right_context,
    absl::string_view reading, absl::Span<const std::string> values,
    const Stop& stop) {
  Impl& m = *impl_;
  if (values.empty()) return {};
  const std::vector<llama_token> pt =
      m.Tokenize(m.BuildPrompt(left_context, right_context, reading));
  if (pt.empty()) return {};
  std::vector<std::vector<llama_token>> outs;
  for (const std::string& value : values) {
    std::vector<llama_token> out = m.Tokenize(value, /*add_special=*/false);
    if (out.empty()) return {};
    out.push_back(m.end_token);
    // Within the positions the cache is sized for (zenz_limits.h).
    if (pt.size() + out.size() > static_cast<size_t>(kMaxPositions)) return {};
    outs.push_back(std::move(out));
  }
  // The output tokens all values share, short of the last token of each.
  size_t shared = 0;
  if (outs.size() > 1) {
    shared = outs[0].size() - 1;
    for (const std::vector<llama_token>& out : outs) {
      size_t n = 0;
      while (n < shared && n + 1 < out.size() && out[n] == outs[0][n]) ++n;
      shared = n;
    }
  }
  // The first scored position; the token before it is decoded again for
  // the logits predicting it, so the greedy cache (sequence 0) is reused
  // only up to that token.
  const size_t first = pt.size() + shared;
  auto token_at = [&](size_t pos) {
    return pos < pt.size() ? pt[pos] : outs[0][pos - pt.size()];
  };
  size_t reuse = 0;
  const size_t reuse_limit = std::min(m.cached.size(), first - 1);
  while (reuse < reuse_limit && m.cached[reuse] == token_at(reuse)) ++reuse;

  // One scratch sequence, emptied before each use and removed on every
  // return: the cells it adds are freed, sequence 0 is never changed.
  const llama_seq_id kScratch = m.ScratchSeq();
  auto remove_scratch =
      absl::Cleanup([&] { m.SeqRm(kScratch, -1, -1); });
  constexpr size_t kMaxBatch = 512;  // n_batch / n_ubatch of the context
  std::vector<double> scores;
  for (const std::vector<llama_token>& out : outs) {
    if (stop()) return {};
    const size_t tail = out.size() - shared;  // scored tokens, >= 1
    const size_t n = (first - reuse) + (tail - 1);
    if (n > kMaxBatch) return {};
    m.SeqRm(kScratch, -1, -1);
    if (reuse > 0) m.SeqCp(0, kScratch, 0, reuse);
    llama_batch batch = llama_batch_init(n, 0, 1);
    auto free_batch = absl::Cleanup([&] { llama_batch_free(batch); });
    for (size_t i = 0; i < n; ++i) {
      const size_t pos = reuse + i;
      batch.token[i] = pos < first ? token_at(pos) : out[pos - pt.size()];
      batch.pos[i] = pos;
      batch.n_seq_id[i] = 1;
      batch.seq_id[i][0] = kScratch;
      batch.logits[i] = pos + 1 >= first;
    }
    batch.n_tokens = n;
    if (m.Decode(batch) != 0) {
      // As ConvertGreedy after a failed decode: nothing is trusted.
      m.MemClear();
      m.cached.clear();
      m.cached_prompt_len = 0;
      m.last_output.clear();
      m.last_result = {};
      return {};
    }
    double lp = 0;
    for (size_t k = 0; k < tail; ++k) {
      const float* lg = m.Logits((first - 1 - reuse) + k);
      if (lg == nullptr) return {};
      lp += lg[out[shared + k]] - LogSumExp(lg, m.n_vocab);
    }
    scores.push_back(lp);
  }
  std::move(remove_scratch).Invoke();
  DCHECK_EQ(m.SeqPosMax(kScratch), -1);
  return scores;
}

double ZenzModel::Score(absl::string_view left_context,
                        absl::string_view right_context,
                        absl::string_view reading, absl::string_view value) {
  const std::string values[] = {std::string(value)};
  const std::vector<double> scores =
      ScoreTails(left_context, right_context, reading, values);
  return scores.empty() ? std::numeric_limits<double>::quiet_NaN()
                        : scores.front();
}

bool ZenzModel::WarmUp(const std::atomic<bool>* cancel) {
  const Stop stop = [this, cancel] {
    return called_.load() || (cancel != nullptr && cancel->load());
  };
  if (stop()) return false;
  const auto start = std::chrono::steady_clock::now();
  LOG(INFO) << "zenz: warm-up started";
  bool finished = false;
  {
    absl::MutexLock lock(mutex_);
    Impl& m = *impl_;
    llama_memory_t mem = llama_get_memory(m.ctx);
    // A decode under way stops too, on the CPU (llama.cpp's CPU backend
    // checks between two operations; the GPU backend does not).
    llama_set_abort_callback(
        m.ctx,
        [](void* stop) { return (*static_cast<const Stop*>(stop))(); },
        const_cast<Stop*>(&stop));
    // Leaves the model as after loading, whether it finished or not.
    absl::Cleanup clear = [&m, mem] {
      llama_set_abort_callback(m.ctx, nullptr, nullptr);
      llama_memory_clear(mem, true);
      m.cached.clear();
      m.cached_prompt_len = 0;
      m.last_output.clear();
      m.last_result = {};
      m.spec.reset();
      m.beam_starts = 0;
    };
    finished = [&] {
      // Typing after some text: the prompt with its left context in one
      // batch, greedy steps; a character more, the last output verified as
      // a draft in one batch; the user word comparison.
      constexpr absl::string_view kLeft = "今日はいい天気なので、";
      constexpr absl::string_view kReading = "こうえんにいく";
      ConvertGreedyLocked(kLeft, "", "こうえんに", stop);
      if (stop()) return false;
      ConvertGreedyLocked(kLeft, "", kReading, stop);
      if (stop()) return false;
      const std::string values[] = {"公園に行く", "講演に行く"};
      ScoreTailsLocked(kLeft, "", kReading, values, stop);
      if (stop()) return false;
      PredictReadingLocked(kLeft, "こうえんに", 4, stop);
      // Batches of every size class, with logits for each token: Vulkan
      // has small, medium and large matrix tiles for up to 32, 64 and more
      // tokens (prompts), and a matrix-vector pipeline for each batch size
      // up to 8 (drafts and beams come in all of them). The small ones
      // last: the first call after a large batch is slower.
      const std::vector<llama_token> prompt =
          m.Tokenize(m.BuildPrompt(kLeft, "", kReading));
      if (prompt.empty()) return false;
      std::vector<llama_token> tokens;
      while (tokens.size() < 96) {
        tokens.insert(tokens.end(), prompt.begin(), prompt.end());
      }
      for (const size_t n : {16, 48, 96, 1, 2, 3, 4, 5, 6, 7, 8}) {
        if (stop()) return false;
        llama_memory_clear(mem, true);
        llama_batch batch = llama_batch_init(n, 0, 1);
        for (size_t i = 0; i < n; ++i) {
          batch.token[i] = tokens[i];
          batch.pos[i] = i;
          batch.n_seq_id[i] = 1;
          batch.seq_id[i][0] = 0;
          batch.logits[i] = 1;
        }
        batch.n_tokens = n;
        const int status = llama_decode(m.ctx, batch);
        llama_batch_free(batch);
        if (status != 0) return false;
      }
      return true;
    }();
  }
  const double ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - start)
                        .count();
  if (finished) {
    LOG(INFO) << "zenz: warm-up finished in " << ms << " ms";
  } else {
    const char* why = called_.load() ? "a request came"
                      : cancel != nullptr && cancel->load() ? "cancelled"
                                                            : "a decode failed";
    LOG(INFO) << "zenz: warm-up stopped after " << ms << " ms (" << why << ")";
  }
  return finished;
}

void ZenzModel::SetLearnedBias(std::shared_ptr<const LearnedBias> bias) {
  // Not a call that stops a warm-up (it may come right after loading);
  // a speculation gives way.
  Waiting waiting(waiting_);
  absl::MutexLock lock(mutex_);
  Impl& m = *impl_;
  if (bias != nullptr && bias->empty()) bias = nullptr;
  if (bias == nullptr && m.bias == nullptr) return;
  if (bias != nullptr && m.piece_tokens.empty()) {
    for (llama_token t = 0; t < m.n_vocab; ++t) {
      if (m.IsEnd(t)) continue;
      std::string piece = m.Piece(t);
      if (piece.empty()) continue;
      m.max_piece = std::max(m.max_piece, piece.size());
      m.piece_tokens[std::move(piece)].push_back(t);
    }
  }
  m.bias = std::move(bias);
  // Results decoded with the previous bias: the greedy result kept for the
  // same input and the beam search kept for Space (the cache entries and
  // the draft, the last output, are still right).
  m.last_result = {};
  m.spec.reset();
}

#else  // MOZC_HAVE_LLAMA

struct ZenzModel::Impl {};

absl::StatusOr<std::unique_ptr<ZenzModel>> ZenzModel::Create(
    const std::string& gguf_path, const Options& options) {
  return absl::UnimplementedError("built without llama.cpp (MOZC_HAVE_LLAMA)");
}

std::vector<ZenzModel::Candidate> ZenzModel::Convert(
    absl::string_view left_context, absl::string_view right_context,
    absl::string_view reading, int beam_width,
    absl::Span<const MozcSegment> segments) {
  return {};
}

bool ZenzModel::SpeculateConvert(absl::string_view left_context,
                                 absl::string_view right_context,
                                 absl::string_view reading, int beam_width,
                                 const std::atomic<bool>* cancel,
                                 absl::Span<const MozcSegment> segments) {
  return false;
}

int ZenzModel::BeamSearchesForTest() { return 0; }

std::pair<size_t, size_t> ZenzModel::PromptDecodedForTest() { return {}; }

ZenzModel::GreedyResult ZenzModel::ConvertGreedy(
    absl::string_view left_context, absl::string_view right_context,
    absl::string_view reading, const std::atomic<bool>* cancel,
    absl::Span<const MozcSegment> segments) {
  return {};
}

ZenzModel::Prediction ZenzModel::PredictReading(
    absl::string_view left_context, absl::string_view reading, int max_chars,
    const std::atomic<bool>* cancel) {
  return {};
}

ZenzModel::GreedyResult ZenzModel::ConvertGreedyAside(
    absl::string_view left_context, absl::string_view right_context,
    absl::string_view reading, const std::atomic<bool>* cancel) {
  return {};
}

std::vector<double> ZenzModel::ScoreTails(
    absl::string_view left_context, absl::string_view right_context,
    absl::string_view reading, absl::Span<const std::string> values) {
  return {};
}

double ZenzModel::Score(absl::string_view left_context,
                        absl::string_view right_context,
                        absl::string_view reading, absl::string_view value) {
  return std::numeric_limits<double>::quiet_NaN();
}

bool ZenzModel::WarmUp(const std::atomic<bool>* cancel) {
  return false;
}

void ZenzModel::SetLearnedBias(std::shared_ptr<const LearnedBias> bias) {}

#endif  // MOZC_HAVE_LLAMA

ZenzModel::ZenzModel(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

bool ZenzModel::UsesNpu() {
#ifdef MOZC_ZENZ_NPU
  Waiting waiting(waiting_);
  absl::MutexLock lock(mutex_);
  return impl_->OnNpu();
#else   // MOZC_ZENZ_NPU
  return false;
#endif  // MOZC_ZENZ_NPU
}

bool ZenzModel::ReleaseNpu() {
#ifdef MOZC_ZENZ_NPU
  Waiting waiting(waiting_);
  absl::MutexLock lock(mutex_);
  Impl& m = *impl_;
  if (m.npu == nullptr) return false;
  m.npu.reset();  // zenz_npu_close: the hardware context is freed
  m.SwitchBackend();  // its cache entries were the engine's
  LOG(INFO) << "zenz: NPU released for the next model; this one goes on "
               "on the CPU";
  return true;
#else   // MOZC_ZENZ_NPU
  return false;
#endif  // MOZC_ZENZ_NPU
}
ZenzModel::~ZenzModel() = default;

}  // namespace mozc::zenz

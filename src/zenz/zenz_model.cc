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
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/synchronization/mutex.h"
#include "base/strings/japanese.h"
#include "base/util.h"
#include "zenz/cpu_variant.h"
#include "zenz/gpu_device.h"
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
#include <dlfcn.h>
#define MOZC_ZENZ_NPU 1
#include "zenz/zenz_npu_api.h"
#endif  // __linux__
#endif  // MOZC_HAVE_LLAMA

namespace mozc::zenz {
namespace {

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

  // ConvertGreedy's state: tokens whose key/value entries are in sequence 0
  // (prompt followed by output), the prompt length, and the last output.
  // Invalidated by beam search, which uses the whole memory.
  std::vector<llama_token> cached;
  size_t cached_prompt_len = 0;
  std::vector<llama_token> last_output;
  ZenzModel::GreedyResult last_result;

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
    int n_slots = 0;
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

  // Decoding, on llama.cpp or the NPU engine (the subset of llama.cpp's
  // context and memory calls this file uses, same meanings).
  int Decode(const llama_batch& batch);
  const float* Logits(int i);
  void MemClear();
  bool SeqRm(llama_seq_id seq, llama_pos p0, llama_pos p1);
  void SeqCp(llama_seq_id src, llama_seq_id dst, llama_pos p0, llama_pos p1);
  llama_pos SeqPosMax(llama_seq_id seq);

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

// Loads the Vulkan backend once; its GPU (a discrete one first, else an
// integrated one, never a CPU device such as lavapipe: gpu_device.h), or
// null if there is none or Vulkan is missing.
ggml_backend_dev_t LoadGpu() {
  static ggml_backend_dev_t const gpu = []() -> ggml_backend_dev_t {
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
      return nullptr;
    }
    std::vector<GpuDevice> devices;
    for (size_t i = 0; i < ggml_backend_reg_dev_count(reg); ++i) {
      ggml_backend_dev_t dev = ggml_backend_reg_dev_get(reg, i);
      const enum ggml_backend_dev_type type = ggml_backend_dev_type(dev);
      GpuDevice device{.description = ggml_backend_dev_description(dev),
                       .type = type == GGML_BACKEND_DEVICE_TYPE_GPU
                                   ? GpuDevice::Type::kDiscrete
                               : type == GGML_BACKEND_DEVICE_TYPE_IGPU
                                   ? GpuDevice::Type::kIntegrated
                                   : GpuDevice::Type::kOther};
      LOG(INFO) << "zenz: Vulkan device " << ggml_backend_dev_name(dev) << ": "
                << device.description << " ("
                << (device.type == GpuDevice::Type::kDiscrete ? "GPU"
                    : device.type == GpuDevice::Type::kIntegrated
                        ? "integrated GPU"
                        : "other")
                << ")"
                << (IsUsableGpu(device)
                        ? ""
                        : ": skipped, not a GPU (a CPU or software device)");
      devices.push_back(std::move(device));
    }
    const std::optional<size_t> best = ChooseGpuDevice(devices);
    if (!best.has_value()) {
      LOG(WARNING) << "zenz: GPU: no Vulkan GPU: using the CPU";
      return nullptr;
    }
    return ggml_backend_reg_dev_get(reg, *best);
  }();
  return gpu;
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
    gpu = LoadGpu();
#else   // MOZC_LLAMA_BACKEND_DL
    LOG(WARNING) << "zenz: GPU: llama.cpp without run-time backends: "
                    "using the CPU";
#endif  // MOZC_LLAMA_BACKEND_DL
  }
  auto impl = std::make_unique<Impl>();
  impl->options = options;
  // Enough sequences for two banks of beams plus the prompt.
  constexpr int kMaxBeam = 8;
  impl->n_seq_max = 2 * kMaxBeam + 1;
  // The cache (cells shared by the sequences): every request keeps each of
  // its sequences within kMaxPositions (zenz_limits.h), and at most the
  // prompt (or greedy cache) and one bank of beams have cells of their own
  // (a new bank is a copy of the old one, which goes after the decode; the
  // scoring scratch is used with the greedy cache only), so it never runs
  // out.
  constexpr int kMaxCells = (1 + kMaxBeam) * kMaxPositions;
  static_assert(kMaxCells <= 4096, "the cache of 4096 cells as before");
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
  // MOZC_ZENZ_NPU: the NPU engine's directory for this model, or a
  // directory holding one per model (named as the gguf, without .gguf).
  if (const char* root = std::getenv("MOZC_ZENZ_NPU"); root && *root) {
    std::string dir = root;
    if (std::FILE* f = std::fopen((dir + "/meta.txt").c_str(), "r")) {
      std::fclose(f);
    } else {
      std::string stem = gguf_path.substr(gguf_path.find_last_of('/') + 1);
      if (stem.size() > 5 && stem.substr(stem.size() - 5) == ".gguf") {
        stem.resize(stem.size() - 5);
      }
      dir += "/" + stem;
    }
    auto npu = std::make_unique<Impl::Npu>();
    npu->lib = dlopen((dir + "/libzenz_npu.so").c_str(), RTLD_NOW | RTLD_LOCAL);
    std::string error;
    if (!npu->lib) {
      error = dlerror();
    } else {
      auto sym = [&](const char* name) { return dlsym(npu->lib, name); };
      auto version = reinterpret_cast<decltype(&zenz_npu_api_version)>(sym("zenz_npu_api_version"));
      auto open = reinterpret_cast<decltype(&zenz_npu_open)>(sym("zenz_npu_open"));
      auto n_vocab = reinterpret_cast<decltype(&zenz_npu_n_vocab)>(sym("zenz_npu_n_vocab"));
      auto n_slots = reinterpret_cast<decltype(&zenz_npu_n_slots)>(sym("zenz_npu_n_slots"));
      npu->eval = reinterpret_cast<decltype(&zenz_npu_eval)>(sym("zenz_npu_eval"));
      npu->eval_beams = reinterpret_cast<decltype(&zenz_npu_eval_beams)>(sym("zenz_npu_eval_beams"));
      npu->copy = reinterpret_cast<decltype(&zenz_npu_copy)>(sym("zenz_npu_copy"));
      npu->close = reinterpret_cast<decltype(&zenz_npu_close)>(sym("zenz_npu_close"));
      char err[256] = "";
      if (!version || !open || !n_vocab || !n_slots || !npu->eval || !npu->eval_beams ||
          !npu->copy || !npu->close || version() != ZENZ_NPU_API_VERSION) {
        error = "incompatible libzenz_npu.so";
      } else if (!(npu->npu = open(dir.c_str(), err, sizeof(err)))) {
        error = err;
      } else if (n_vocab(npu->npu) != impl->n_vocab) {
        error = "vocabulary mismatch";
      } else {
        npu->n_slots = n_slots(npu->npu);
        npu->tokens.resize(npu->n_slots);
        npu->len.assign(npu->n_slots, 0);
        LOG(INFO) << "zenz: decoding on the NPU (" << dir << ", " << npu->n_slots << " slots)";
        impl->npu = std::move(npu);
      }
    }
    if (!impl->npu) LOG(WARNING) << "zenz: NPU (" << dir << "): " << error << ": not used";
  }
#endif  // MOZC_ZENZ_NPU
  LOG(INFO) << "zenz model loaded: " << gguf_path << " vocab=" << impl->n_vocab
            << " on "
            << (gpu != nullptr ? absl::StrCat("GPU (Vulkan) ",
                                              ggml_backend_dev_description(gpu))
                               : absl::StrCat("CPU, ", options.n_threads,
                                              " threads"));
  return std::unique_ptr<ZenzModel>(new ZenzModel(std::move(impl)));
}

int ZenzModel::Impl::Decode(const llama_batch& batch) {
#ifdef MOZC_ZENZ_NPU
  if (npu) {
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
      if (n.eval_beams(n.npu, seq_of(0), batch.token, nt, batch.pos[0], lg.data()) != 0) return -1;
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
      if (n.eval(n.npu, s, batch.token + i, m, pos, lg.data(), all_last) != 0) return -1;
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
  return llama_decode(ctx, batch);
}

const float* ZenzModel::Impl::Logits(int i) {
#ifdef MOZC_ZENZ_NPU
  if (npu) {
    const int row = i < 0 ? npu->last_row
                          : i < static_cast<int>(npu->logit_index.size()) ? npu->logit_index[i] : -1;
    return row >= 0 ? npu->logits.data() + static_cast<size_t>(row) * n_vocab : nullptr;
  }
#endif  // MOZC_ZENZ_NPU
  return llama_get_logits_ith(ctx, i);
}

void ZenzModel::Impl::MemClear() {
#ifdef MOZC_ZENZ_NPU
  if (npu) {
    std::fill(npu->len.begin(), npu->len.end(), 0);
    return;
  }
#endif  // MOZC_ZENZ_NPU
  llama_memory_clear(llama_get_memory(ctx), true);
}

bool ZenzModel::Impl::SeqRm(llama_seq_id seq, llama_pos p0, llama_pos p1) {
#ifdef MOZC_ZENZ_NPU
  if (npu) {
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
  if (npu) {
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
  if (npu) {
    if (seq < 0 || seq >= npu->n_slots) return -1;
    return npu->len[seq] - 1;
  }
#endif  // MOZC_ZENZ_NPU
  return llama_memory_seq_pos_max(llama_get_memory(ctx), seq);
}

std::vector<ZenzModel::Candidate> ZenzModel::Convert(
    absl::string_view left_context, absl::string_view right_context,
    absl::string_view reading, int beam_width) {
  called_ = true;
  absl::MutexLock lock(mutex_);
  return ConvertLocked(left_context, right_context, reading, beam_width,
                       [] { return false; });
}

std::vector<ZenzModel::Candidate> ZenzModel::ConvertLocked(
    absl::string_view left_context, absl::string_view right_context,
    absl::string_view reading, int beam_width, const Stop& stop) {
  Impl& m = *impl_;
  const int B = std::clamp(beam_width, 1, (m.n_seq_max - 1) / 2);

  const std::vector<llama_token> pt =
      m.Tokenize(m.BuildPrompt(left_context, right_context, reading));
  // Outputs are rarely longer than the input in characters.
  const int max_len = MaxOutputTokens(Util::CharsLen(reading));
  // Every beam within the positions the cache is sized for (zenz_limits.h).
  if (pt.empty() || static_cast<int>(pt.size()) + max_len > kMaxPositions) {
    return {};
  }

  m.MemClear();
  m.cached.clear();  // the greedy cache is gone
  m.cached_prompt_len = 0;
  m.last_output.clear();
  m.last_result = {};
  llama_batch batch = llama_batch_init(512, 0, 1);
  auto free_batch = absl::Cleanup([&] { llama_batch_free(batch); });

  batch.n_tokens = 0;
  for (size_t i = 0; i < pt.size(); ++i) {
    batch.token[i] = pt[i];
    batch.pos[i] = i;
    batch.n_seq_id[i] = 1;
    batch.seq_id[i][0] = 0;
    batch.logits[i] = (i + 1 == pt.size());
    batch.n_tokens++;
  }
  if (m.Decode(batch) != 0) return {};

  struct Beam {
    std::vector<llama_token> out;
    double lp = 0;
    int seq = 0;
  };
  std::vector<Beam> beams = {Beam{}};
  std::vector<std::vector<float>> logits(1);
  const float* l0 = m.Logits(-1);
  logits[0].assign(l0, l0 + m.n_vocab);
  std::vector<Beam> done;

  int bank = 0;
  // The beams' sequences go when the search ends, however it ends: only
  // the prompt (sequence 0) stays.
  auto remove_beams = absl::Cleanup([&] {
    for (int s = 1; s <= 2 * B; ++s) m.SeqRm(s, -1, -1);
  });
  for (int step = 0; step < max_len && !beams.empty(); ++step) {
    if (stop()) return {};
    struct Expansion {
      double lp;
      int parent;
      llama_token token;
    };
    std::vector<Expansion> exps;
    std::vector<int> idx(m.n_vocab);
    for (size_t bi = 0; bi < beams.size(); ++bi) {
      const float* lg = logits[bi].data();
      const double lse = LogSumExp(lg, m.n_vocab);
      for (int i = 0; i < m.n_vocab; ++i) idx[i] = i;
      std::partial_sort(idx.begin(), idx.begin() + B, idx.end(),
                        [lg](int a, int b) { return lg[a] > lg[b]; });
      for (int k = 0; k < B; ++k) {
        exps.push_back({beams[bi].lp + lg[idx[k]] - lse, static_cast<int>(bi),
                        idx[k]});
      }
    }
    std::sort(exps.begin(), exps.end(),
              [](const Expansion& a, const Expansion& b) { return a.lp > b.lp; });

    std::vector<Beam> next;
    bank ^= 1;
    for (const Expansion& e : exps) {
      if (static_cast<int>(next.size()) >= B) break;
      if (static_cast<int>(done.size()) >= B && e.lp < done[B - 1].lp) break;
      Beam nb = beams[e.parent];
      nb.lp = e.lp;
      if (m.IsEnd(e.token)) {
        done.push_back(std::move(nb));
        std::sort(done.begin(), done.end(),
                  [](const Beam& a, const Beam& b) { return a.lp > b.lp; });
        continue;
      }
      nb.out.push_back(e.token);
      const int seq = 1 + bank * B + static_cast<int>(next.size());
      m.SeqRm(seq, -1, -1);
      m.SeqCp(beams[e.parent].seq, seq, -1, -1);
      nb.seq = seq;
      next.push_back(std::move(nb));
    }
    if (static_cast<int>(done.size()) >= B) {
      bool improvable = false;
      for (const Beam& nb : next) improvable |= nb.lp > done[B - 1].lp;
      if (!improvable) break;
    }
    beams = std::move(next);
    if (beams.empty()) break;
    // The previous bank is no longer referenced (removed before the decode:
    // with the NPU engine, a beam then keeps its parent's cache slot when it
    // is the parent's only continuation, instead of copying it).
    const int prev = bank ^ 1;
    for (int s = 1 + prev * B; s < 1 + prev * B + B; ++s) {
      m.SeqRm(s, -1, -1);
    }

    batch.n_tokens = 0;
    for (size_t bi = 0; bi < beams.size(); ++bi) {
      batch.token[bi] = beams[bi].out.back();
      batch.pos[bi] = pt.size() + beams[bi].out.size() - 1;
      batch.n_seq_id[bi] = 1;
      batch.seq_id[bi][0] = beams[bi].seq;
      batch.logits[bi] = 1;
      batch.n_tokens++;
    }
    if (m.Decode(batch) != 0) break;
    logits.assign(beams.size(), {});
    for (size_t bi = 0; bi < beams.size(); ++bi) {
      const float* lg = m.Logits(bi);
      logits[bi].assign(lg, lg + m.n_vocab);
    }
  }

  std::vector<Candidate> results;
  for (const Beam& b : done) {
    if (static_cast<int>(results.size()) >= B) break;
    std::string value;
    for (llama_token t : b.out) value += m.Piece(t);
    // A byte-level model can stop in the middle of a character.
    if (value.empty() || !Util::IsValidUtf8(value)) continue;
    value = StripTags(value);
    if (value.empty()) continue;
    results.push_back({std::move(value), b.lp});
  }
  return results;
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
    absl::string_view reading, const std::atomic<bool>* cancel) {
  called_ = true;
  absl::MutexLock lock(mutex_);
  return ConvertGreedyLocked(left_context, right_context, reading, [cancel] {
    return cancel != nullptr && cancel->load();
  });
}

ZenzModel::GreedyResult ZenzModel::ConvertGreedyLocked(
    absl::string_view left_context, absl::string_view right_context,
    absl::string_view reading, const Stop& stop) {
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
      !m.last_result.value.empty()) {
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

  // Decode the rest of the prompt followed by the draft in one batch, with
  // logits at the last prompt token and at every draft token (no draft if
  // that does not fit in one batch).
  constexpr size_t kMaxBatch = 512;  // n_batch / n_ubatch of the context
  if (pt.size() - common + draft.size() > kMaxBatch) draft.clear();
  const size_t n_new = pt.size() - common + draft.size();
  llama_batch batch = llama_batch_init(std::max<size_t>(n_new, 1), 0, 1);
  auto free_batch = absl::Cleanup([&] { llama_batch_free(batch); });
  batch.n_tokens = 0;
  auto add = [&](llama_token t, size_t pos, bool logits) {
    const int k = batch.n_tokens++;
    batch.token[k] = t;
    batch.pos[k] = pos;
    batch.n_seq_id[k] = 1;
    batch.seq_id[k][0] = 0;
    batch.logits[k] = logits;
  };
  for (size_t i = common; i < pt.size(); ++i) add(pt[i], i, i + 1 == pt.size());
  for (size_t i = 0; i < draft.size(); ++i) add(draft[i], pt.size() + i, true);
  if (m.Decode(batch) != 0) {
    m.MemClear();
    m.cached.clear();
    m.cached_prompt_len = 0;
    m.last_output.clear();
    m.last_result = {};
    return {};
  }
  m.cached.insert(m.cached.end(), pt.begin() + common, pt.end());
  m.cached_prompt_len = pt.size();

  // Logits predicting output token i: batch index (pt.size() - common - 1) + i
  // for i <= draft.size().
  const int first_logit = static_cast<int>(pt.size() - common) - 1;
  std::vector<llama_token> out;
  std::vector<double> token_probs;
  bool ended = false;
  // The output only goes on while it can still align to the reading (the
  // caller drops a conversion that does not, reading_alignment.h): the model
  // sometimes goes astray. Punctuation or a bracket that was not typed
  // stands for nothing (xsmall writes "正意識" and then "/" sixteen times
  // for "セイイシキ（", "/" at 56% before "（" at 38%): the most probable
  // one that was typed is taken instead, or the end. Anything else that
  // does not fit ends the output, which the caller still uses if it covers
  // the reading (the model runs on past it: "の自社制作のためにの" for
  // "ノジシャセイサク").
  constexpr int kMaxRejected = 32;
  ReadingPrefix aligned(reading);
  std::string partial;  // the bytes of a character not yet complete
  // The text `t` completes (empty if a character is still incomplete).
  auto text_of = [&](llama_token t) {
    const std::string text = partial + m.Piece(t);
    return Util::IsValidUtf8(text) ? StripTags(text) : std::string();
  };
  auto fits = [&](llama_token t) {
    return m.IsEnd(t) || aligned.CanAppend(text_of(t));
  };
  auto is_symbol = [&](llama_token t) {
    const std::string text = text_of(t);
    return !text.empty() && IsPunctuationOrBrackets(text);
  };
  // The token to output (-1: none, the end).
  auto pick = [&](const float* lg) {
    llama_token t =
        static_cast<llama_token>(std::max_element(lg, lg + m.n_vocab) - lg);
    if (!fits(t)) {
      std::vector<llama_token> rejected = {t};
      const bool symbol = is_symbol(t);
      t = -1;
      while (symbol && static_cast<int>(rejected.size()) < kMaxRejected) {
        llama_token next = -1;
        for (int i = 0; i < m.n_vocab; ++i) {
          if ((next < 0 || lg[i] > lg[next]) &&
              std::find(rejected.begin(), rejected.end(), i) ==
                  rejected.end()) {
            next = i;
          }
        }
        if (m.IsEnd(next) || (is_symbol(next) && fits(next))) {
          t = next;
          break;
        }
        rejected.push_back(next);
      }
    }
    const double p = t < 0 ? 0.0 : std::exp(lg[t] - LogSumExp(lg, m.n_vocab));
    return std::make_pair(t, p);
  };
  auto output = [&](llama_token t, double p) {
    out.push_back(t);
    token_probs.push_back(p);
    partial += m.Piece(t);
    if (Util::IsValidUtf8(partial)) {
      aligned.Append(StripTags(partial));
      partial.clear();
    }
  };
  size_t accepted = 0;
  for (; accepted <= draft.size(); ++accepted) {
    const auto [t, p] =
        pick(m.Logits(first_logit + accepted));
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
  m.last_result = result;
  return result;
}

ZenzModel::Prediction ZenzModel::PredictReading(
    absl::string_view left_context, absl::string_view reading, int max_chars,
    const std::atomic<bool>* cancel) {
  called_ = true;
  absl::MutexLock lock(mutex_);
  return PredictReadingLocked(left_context, reading, max_chars, [cancel] {
    return cancel != nullptr && cancel->load();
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

  m.MemClear();
  m.cached.clear();  // the greedy cache is gone
  m.cached_prompt_len = 0;
  m.last_output.clear();
  m.last_result = {};
  llama_batch batch = llama_batch_init(512, 0, 1);
  auto free_batch = absl::Cleanup([&] { llama_batch_free(batch); });
  batch.n_tokens = 0;
  for (size_t i = 0; i < tokens.size(); ++i) {
    batch.token[i] = tokens[i];
    batch.pos[i] = i;
    batch.n_seq_id[i] = 1;
    batch.seq_id[i][0] = 0;
    batch.logits[i] = (i + 1 == tokens.size());
    batch.n_tokens++;
  }
  if (m.Decode(batch) != 0) return {};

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
    llama_token last = t;
    llama_batch one = llama_batch_get_one(&last, 1);
    if (m.Decode(one) != 0) break;
  }
  m.MemClear();
  prediction.reading = japanese::KatakanaToHiragana(prediction.reading);
  return prediction;
}

std::vector<double> ZenzModel::ScoreTails(
    absl::string_view left_context, absl::string_view right_context,
    absl::string_view reading, absl::Span<const std::string> values) {
  called_ = true;
  absl::MutexLock lock(mutex_);
  return ScoreTailsLocked(left_context, right_context, reading, values,
                          [] { return false; });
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
  constexpr llama_seq_id kScratch = 1;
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

bool ZenzModel::WarmUp(int beam_width, const std::atomic<bool>* cancel) {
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
    };
    finished = [&] {
      // Typing after some text: the prompt with its left context in one
      // batch, greedy steps; a character more, the last output verified as
      // a draft in one batch; the user word comparison; Space.
      constexpr absl::string_view kLeft = "今日はいい天気なので、";
      constexpr absl::string_view kReading = "こうえんにいく";
      ConvertGreedyLocked(kLeft, "", "こうえんに", stop);
      if (stop()) return false;
      ConvertGreedyLocked(kLeft, "", kReading, stop);
      if (stop()) return false;
      const std::string values[] = {"公園に行く", "講演に行く"};
      ScoreTailsLocked(kLeft, "", kReading, values, stop);
      if (stop()) return false;
      ConvertLocked(kLeft, "", kReading, beam_width, stop);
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

#else  // MOZC_HAVE_LLAMA

struct ZenzModel::Impl {};

absl::StatusOr<std::unique_ptr<ZenzModel>> ZenzModel::Create(
    const std::string& gguf_path, const Options& options) {
  return absl::UnimplementedError("built without llama.cpp (MOZC_HAVE_LLAMA)");
}

std::vector<ZenzModel::Candidate> ZenzModel::Convert(
    absl::string_view left_context, absl::string_view right_context,
    absl::string_view reading, int beam_width) {
  return {};
}

ZenzModel::GreedyResult ZenzModel::ConvertGreedy(
    absl::string_view left_context, absl::string_view right_context,
    absl::string_view reading, const std::atomic<bool>* cancel) {
  return {};
}

ZenzModel::Prediction ZenzModel::PredictReading(
    absl::string_view left_context, absl::string_view reading, int max_chars,
    const std::atomic<bool>* cancel) {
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

bool ZenzModel::WarmUp(int beam_width, const std::atomic<bool>* cancel) {
  return false;
}

#endif  // MOZC_HAVE_LLAMA

ZenzModel::ZenzModel(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
ZenzModel::~ZenzModel() = default;

}  // namespace mozc::zenz

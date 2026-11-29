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

// Prefix-candidate experiment: beam search with zenz-v3.2.
// stdin lines: left_context \t right_context \t hiragana
// Prompt: [ left][ right]<katakana>  -> output </s>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "llama.h"

using Clock = std::chrono::steady_clock;
static double Ms(Clock::time_point a) {
  return std::chrono::duration<double, std::milli>(Clock::now() - a).count();
}

static std::string ToKatakana(const std::string& s) {
  std::string out;
  for (size_t i = 0; i < s.size();) {
    unsigned char c = s[i];
    size_t n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    if (n == 3) {
      uint32_t cp = ((c & 0x0F) << 12) | ((s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F);
      if (cp >= 0x3041 && cp <= 0x3096) cp += 0x60;
      out += char(0xE0 | (cp >> 12));
      out += char(0x80 | ((cp >> 6) & 0x3F));
      out += char(0x80 | (cp & 0x3F));
    } else {
      out += s.substr(i, n);
    }
    i += n;
  }
  return out;
}

static std::vector<llama_token> Tok(const llama_vocab* v, const std::string& s) {
  std::vector<llama_token> t(s.size() + 8);
  int n = llama_tokenize(v, s.data(), s.size(), t.data(), t.size(), true, false);
  t.resize(std::max(n, 0));
  return t;
}

static std::string Piece(const llama_vocab* v, llama_token t) {
  char buf[64];
  int n = llama_token_to_piece(v, t, buf, sizeof(buf), 0, false);
  return n > 0 ? std::string(buf, n) : "";
}

struct Beam {
  std::vector<llama_token> out;
  double lp = 0;
  int seq = 0;
};

int main(int argc, char** argv) {
  if (argc < 2) { fprintf(stderr, "usage: %s model.gguf [threads]\n", argv[0]); return 1; }
  const int threads = argc > 2 ? atoi(argv[2]) : 4;
  llama_log_set([](ggml_log_level, const char*, void*) {}, nullptr);
  llama_backend_init();
  llama_model* model = llama_model_load_from_file(argv[1], llama_model_default_params());
  llama_context_params cp = llama_context_default_params();
  cp.n_ctx = 2048; cp.n_batch = 512; cp.n_ubatch = 512; cp.n_seq_max = 1;
  cp.n_threads = threads; cp.n_threads_batch = threads;
  llama_context* ctx = llama_init_from_model(model, cp);
  const llama_vocab* vocab = llama_model_get_vocab(model);
  const int n_vocab = llama_vocab_n_tokens(vocab);
  llama_memory_t mem = llama_get_memory(ctx);
  std::string line;
  while (std::getline(std::cin, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::stringstream ss(line);
    std::string left, right, hira;
    std::getline(ss, left, '\t'); std::getline(ss, right, '\t'); std::getline(ss, hira, '\t');
    std::string prompt;
    if (!left.empty()) prompt += "\xEE\xB8\x82" + left;
    if (!right.empty()) prompt += "\xEE\xB8\x87" + right;
    prompt += "\xEE\xB8\x80" + ToKatakana(hira) + "\xEE\xB8\x81";
    std::vector<llama_token> pt = Tok(vocab, prompt);
    auto t0 = Clock::now();
    llama_memory_clear(mem, true);
    llama_batch b = llama_batch_get_one(pt.data(), pt.size());
    llama_decode(ctx, b);
    std::vector<std::pair<std::string, double>> out;
    const int maxlen = 2 * (int)hira.size() / 3 + 8;
    for (int step = 0; step < maxlen; ++step) {
      const float* lg = llama_get_logits_ith(ctx, -1);
      float mx = *std::max_element(lg, lg + n_vocab);
      double sum = 0;
      for (int k = 0; k < n_vocab; ++k) sum += std::exp(lg[k] - mx);
      llama_token tok = std::max_element(lg, lg + n_vocab) - lg;
      double p = std::exp(lg[tok] - mx) / sum;
      if (llama_vocab_is_eog(vocab, tok) || tok == 3) { out.push_back({"</s>", p}); break; }
      out.push_back({Piece(vocab, tok), p});
      llama_batch one = llama_batch_get_one(&tok, 1);
      if (llama_decode(ctx, one)) break;
    }
    printf("== %s\t%.1fms\n", hira.c_str(), Ms(t0));
    for (auto& [piece, p] : out) printf("%s\t%.5f\n", piece.c_str(), p);
  }
  llama_free(ctx);
  llama_model_free(model);
}

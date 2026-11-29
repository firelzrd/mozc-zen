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

// Experiment C: zenz latency for (1) reranking N candidates and (2) greedy
// generation, on CPU via llama.cpp.
// Input (stdin), one query per line:  left_context \t hiragana \t c1|c2|...
// Prompt format (zenz-v3): <context><katakana><output></s>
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
      uint32_t cp = ((c & 0x0F) << 12) | ((s[i + 1] & 0x3F) << 6) |
                    (s[i + 2] & 0x3F);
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

static std::vector<llama_token> Tok(const llama_vocab* v, const std::string& s, bool bos = false) {
  std::vector<llama_token> t(s.size() + 8);
  int n = llama_tokenize(v, s.data(), s.size(), t.data(), t.size(), bos, false);
  if (n < 0) { t.resize(-n); n = llama_tokenize(v, s.data(), s.size(), t.data(), t.size(), bos, false); }
  t.resize(n);
  return t;
}

static std::string Piece(const llama_vocab* v, llama_token t) {
  char buf[64];
  int n = llama_token_to_piece(v, t, buf, sizeof(buf), 0, false);
  return n > 0 ? std::string(buf, n) : "";
}

static float LogSoftmaxAt(const float* logits, int n_vocab, int id) {
  float mx = *std::max_element(logits, logits + n_vocab);
  double sum = 0;
  for (int i = 0; i < n_vocab; ++i) sum += std::exp(logits[i] - mx);
  return logits[id] - mx - std::log(sum);
}

int main(int argc, char** argv) {
  if (argc < 2) { fprintf(stderr, "usage: %s model.gguf [threads]\n", argv[0]); return 1; }
  int threads = argc > 2 ? atoi(argv[2]) : 4;
  llama_log_set([](ggml_log_level, const char*, void*) {}, nullptr);
  llama_backend_init();
  auto t_load = Clock::now();
  llama_model_params mp = llama_model_default_params();
  llama_model* model = llama_model_load_from_file(argv[1], mp);
  if (!model) { fprintf(stderr, "load failed\n"); return 1; }
  llama_context_params cp = llama_context_default_params();
  cp.n_ctx = 2048; cp.n_batch = 1024; cp.n_ubatch = 1024; cp.n_seq_max = 16;
  cp.n_threads = threads; cp.n_threads_batch = threads;
  llama_context* ctx = llama_init_from_model(model, cp);
  const llama_vocab* vocab = llama_model_get_vocab(model);
  const int n_vocab = llama_vocab_n_tokens(vocab);
  const llama_token eos = llama_vocab_eos(vocab);
  printf("load %.1fms threads=%d\n", Ms(t_load), threads);
  llama_memory_t mem = llama_get_memory(ctx);

  std::string line;
  while (std::getline(std::cin, line)) {
    std::stringstream ss(line);
    std::string context, hira, cands_s;
    std::getline(ss, context, '\t'); std::getline(ss, hira, '\t'); std::getline(ss, cands_s, '\t');
    std::vector<std::string> cands;
    { std::stringstream cs(cands_s); std::string c; while (std::getline(cs, c, '|')) if (!c.empty()) cands.push_back(c); }
    if (cands.size() > 15) cands.resize(15);
    std::string prompt = (context.empty() ? std::string() : "\xEE\xB8\x82" + context) + "\xEE\xB8\x80" + ToKatakana(hira) + "\xEE\xB8\x81";
    std::vector<llama_token> pt = Tok(vocab, prompt, true);

    // (1) Rerank: prompt once in seq 0, copy to seq 1..N, score all at once.
    llama_memory_clear(mem, true);
    auto t0 = Clock::now();
    llama_batch b = llama_batch_init(1024, 0, 16);
    b.n_tokens = 0;
    for (size_t i = 0; i < pt.size(); ++i) {
      b.token[b.n_tokens] = pt[i]; b.pos[b.n_tokens] = i; b.n_seq_id[b.n_tokens] = 1;
      b.seq_id[b.n_tokens][0] = 0; b.logits[b.n_tokens] = (i + 1 == pt.size()); b.n_tokens++;
    }
    if (llama_decode(ctx, b)) { fprintf(stderr, "decode prompt failed\n"); return 1; }
    double ms_prompt = Ms(t0);
    std::vector<float> first_logits(llama_get_logits_ith(ctx, -1), llama_get_logits_ith(ctx, -1) + n_vocab);
    for (size_t c = 0; c < cands.size(); ++c) llama_memory_seq_cp(mem, 0, c + 1, -1, -1);
    b.n_tokens = 0;
    std::vector<std::vector<llama_token>> ct(cands.size());
    std::vector<std::vector<int>> idx(cands.size());
    for (size_t c = 0; c < cands.size(); ++c) {
      ct[c] = Tok(vocab, cands[c]); ct[c].push_back(eos);
      for (size_t j = 0; j + 1 < ct[c].size() + 1 && j < ct[c].size(); ++j) {
        // feed tokens 0..n-2, logits at each predict the next one
        if (j + 1 == ct[c].size()) break;
        int k = b.n_tokens;
        b.token[k] = ct[c][j]; b.pos[k] = pt.size() + j; b.n_seq_id[k] = 1;
        b.seq_id[k][0] = c + 1; b.logits[k] = 1; idx[c].push_back(k); b.n_tokens++;
      }
    }
    auto t1 = Clock::now();
    if (b.n_tokens && llama_decode(ctx, b)) { fprintf(stderr, "decode cands failed\n"); return 1; }
    std::vector<std::pair<double, std::string>> scored;
    for (size_t c = 0; c < cands.size(); ++c) {
      double lp = LogSoftmaxAt(first_logits.data(), n_vocab, ct[c][0]);
      for (size_t j = 0; j < idx[c].size(); ++j)
        lp += LogSoftmaxAt(llama_get_logits_ith(ctx, idx[c][j]), n_vocab, ct[c][j + 1]);
      scored.push_back({lp, cands[c]});
    }
    double ms_cands = Ms(t1), ms_rerank = Ms(t0);
    int cand_tokens = b.n_tokens;
    llama_batch_free(b);

    // (2) Greedy generation from the prompt.
    llama_memory_clear(mem, true);
    auto t2 = Clock::now();
    llama_batch g = llama_batch_get_one(pt.data(), pt.size());
    llama_decode(ctx, g);
    std::string gen;
    llama_token tok;
    int steps = 0;
    for (; steps < 64; ++steps) {
      const float* lg = llama_get_logits_ith(ctx, -1);
      tok = std::max_element(lg, lg + n_vocab) - lg;
      if (tok == eos || llama_vocab_is_eog(vocab, tok)) break;
      gen += Piece(vocab, tok);
      llama_batch one = llama_batch_get_one(&tok, 1);
      if (llama_decode(ctx, one)) break;
    }
    double ms_gen = Ms(t2);

    printf("== %s  [ctx: %s]\n", hira.c_str(), context.c_str());
    printf("  prompt_tokens=%zu cand_tokens=%d  rerank: prompt %.1fms + %zu cands %.1fms = %.1fms\n",
           pt.size(), cand_tokens, ms_prompt, cands.size(), ms_cands, ms_rerank);
    printf("  greedy: %s  (%d steps, %.1fms)\n", gen.c_str(), steps, ms_gen);
    std::vector<std::pair<double, std::string>> sorted = scored;
    std::stable_sort(sorted.begin(), sorted.end(), [](auto& a, auto& b) { return a.first > b.first; });
    for (size_t i = 0; i < sorted.size() && i < 5; ++i) {
      size_t orig = std::find(scored.begin(), scored.end(), sorted[i]) - scored.begin();
      printf("  rerank#%zu (mozc#%zu) %.2f %s\n", i, orig, sorted[i].first, sorted[i].second.c_str());
    }
  }
  llama_free(ctx);
  llama_model_free(model);
  return 0;
}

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
  if (argc < 2) { fprintf(stderr, "usage: %s model.gguf [beam] [threads]\n", argv[0]); return 1; }
  const int B = argc > 2 ? atoi(argv[2]) : 5;
  const int threads = argc > 3 ? atoi(argv[3]) : 4;
  llama_log_set([](ggml_log_level, const char*, void*) {}, nullptr);
  llama_backend_init();
  llama_model* model = llama_model_load_from_file(argv[1], llama_model_default_params());
  llama_context_params cp = llama_context_default_params();
  cp.n_ctx = 4096; cp.n_batch = 512; cp.n_ubatch = 512; cp.n_seq_max = 2 * B + 1;
  cp.n_threads = threads; cp.n_threads_batch = threads; cp.kv_unified = true;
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
    if (getenv("ZENZ_V2")) {  // v2/v2.5: \uEE00<input>\uEE02<context>\uEE01
      prompt = "\xEE\xB8\x80" + ToKatakana(hira);
      if (!left.empty()) prompt += "\xEE\xB8\x82" + left;
      prompt += "\xEE\xB8\x81";
    } else {
      if (!left.empty()) prompt += "\xEE\xB8\x82" + left;
      if (!right.empty()) prompt += "\xEE\xB8\x87" + right;
      prompt += "\xEE\xB8\x80" + ToKatakana(hira) + "\xEE\xB8\x81";
    }
    std::vector<llama_token> pt = Tok(vocab, prompt);

    auto t0 = Clock::now();
    llama_memory_clear(mem, true);
    llama_batch b = llama_batch_init(512, 0, 1);
    b.n_tokens = 0;
    for (size_t i = 0; i < pt.size(); ++i) {
      b.token[i] = pt[i]; b.pos[i] = i; b.n_seq_id[i] = 1; b.seq_id[i][0] = 0;
      b.logits[i] = (i + 1 == pt.size()); b.n_tokens++;
    }
    llama_decode(ctx, b);
    std::vector<float> logits0(llama_get_logits_ith(ctx, -1), llama_get_logits_ith(ctx, -1) + n_vocab);

    std::vector<Beam> beams = {Beam{{}, 0, 0}};
    std::vector<Beam> done;
    const int maxlen = 3 * (int)hira.size() / 3 + 8;
    std::vector<std::vector<float>> beam_logits = {logits0};
    int bank = 0;
    for (int step = 0; step < maxlen && !beams.empty(); ++step) {
      // Expand.
      struct Cand { double lp; int parent; llama_token tok; };
      std::vector<Cand> cands;
      for (size_t bi = 0; bi < beams.size(); ++bi) {
        const float* lg = beam_logits[bi].data();
        float mx = *std::max_element(lg, lg + n_vocab);
        double sum = 0;
        for (int i = 0; i < n_vocab; ++i) sum += std::exp(lg[i] - mx);
        double lse = mx + std::log(sum);
        std::vector<int> idx(n_vocab);
        for (int i = 0; i < n_vocab; ++i) idx[i] = i;
        std::partial_sort(idx.begin(), idx.begin() + B, idx.end(), [&](int a, int c) { return lg[a] > lg[c]; });
        for (int k = 0; k < B; ++k) cands.push_back({beams[bi].lp + lg[idx[k]] - lse, (int)bi, idx[k]});
      }
      std::sort(cands.begin(), cands.end(), [](auto& a, auto& c) { return a.lp > c.lp; });
      std::vector<Beam> next;
      bank ^= 1;
      for (const auto& c : cands) {
        if ((int)next.size() >= B) break;
        if (!done.empty() && (int)done.size() >= B && c.lp < done.back().lp) break;
        Beam nb = beams[c.parent];
        nb.lp = c.lp;
        if (llama_vocab_is_eog(vocab, c.tok) || c.tok == 3 /* </s> */) {
          done.push_back(nb);
          std::sort(done.begin(), done.end(), [](auto& a, auto& d) { return a.lp > d.lp; });
          continue;
        }
        nb.out.push_back(c.tok);
        int newseq = 1 + bank * B + next.size();
        llama_memory_seq_rm(mem, newseq, -1, -1);
        llama_memory_seq_cp(mem, beams[c.parent].seq, newseq, -1, -1);
        nb.seq = newseq;
        next.push_back(nb);
      }
      if ((int)done.size() >= B) {
        bool better = false;
        for (auto& nb : next) if (nb.lp > done[B - 1].lp) better = true;
        if (!better) break;
      }
      beams = next;
      if (beams.empty()) break;
      b.n_tokens = 0;
      for (size_t bi = 0; bi < beams.size(); ++bi) {
        b.token[bi] = beams[bi].out.back(); b.pos[bi] = pt.size() + beams[bi].out.size() - 1;
        b.n_seq_id[bi] = 1; b.seq_id[bi][0] = beams[bi].seq; b.logits[bi] = 1; b.n_tokens++;
      }
      if (llama_decode(ctx, b)) { fprintf(stderr, "decode failed\n"); break; }
      beam_logits.assign(beams.size(), {});
      for (size_t bi = 0; bi < beams.size(); ++bi) {
        const float* lg = llama_get_logits_ith(ctx, bi);
        beam_logits[bi].assign(lg, lg + n_vocab);
      }
      // Free seqs of the previous bank.
      for (int s = 1 + (bank ^ 1) * B; s < 1 + (bank ^ 1) * B + B; ++s) llama_memory_seq_rm(mem, s, -1, -1);
    }
    llama_batch_free(b);
    double ms = Ms(t0);
    printf("== %s  [L:%s] [R:%s]  %.0fms\n", hira.c_str(), left.c_str(), right.c_str(), ms);
    for (size_t i = 0; i < done.size() && i < (size_t)B; ++i) {
      std::string s;
      for (auto t : done[i].out) s += Piece(vocab, t);
      printf("  %zu %.2f %s\n", i, done[i].lp, s.c_str());
    }
  }
  llama_free(ctx);
  llama_model_free(model);
}

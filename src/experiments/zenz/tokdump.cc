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

#include <cstdio>
#include <string>
#include <vector>
#include "llama.h"
int main(int argc, char** argv) {
  llama_log_set([](ggml_log_level, const char*, void*) {}, nullptr);
  llama_backend_init();
  auto* m = llama_model_load_from_file(argv[1], llama_model_default_params());
  auto* v = llama_model_get_vocab(m);
  for (int a = 2; a < argc; ++a) {
    std::string s = argv[a];
    std::vector<llama_token> t(256);
    int n = llama_tokenize(v, s.data(), s.size(), t.data(), t.size(), false, true);
    printf("%s ->", s.c_str());
    for (int i = 0; i < n; ++i) {
      char buf[64]; int k = llama_token_to_piece(v, t[i], buf, 64, 0, true);
      printf(" %d[%.*s]", t[i], k, buf);
    }
    printf("\n");
  }
  printf("eos=%d bos=%d n=%d type=%d\n", llama_vocab_eos(v), llama_vocab_bos(v), llama_vocab_n_tokens(v), (int)llama_vocab_type(v));
}

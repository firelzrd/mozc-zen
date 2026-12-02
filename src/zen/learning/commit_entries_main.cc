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

// Learns commits the way the engine does (ZenLearning::RecordCommit: the
// corrections detected, classified with the OSS data set's dictionary and
// stored) and prints the entries learned, in learned_bias_eval's ENTRIES
// format, for the end-to-end evaluation of zenz's learning
// (experiments/zenz/bench/learned_bias/ctxeval.py commits):
//
//   commit_entries_main COMMITS > entries.tsv
//
// COMMITS rows: scope, left2, left, reading, right, original, surface,
// zenz's conversion of reading + right after left2 + left. Each row is a
// commit: what zenz showed (its conversion cut at the reading and the
// right; the reading's part replaced by `original` where zenz wrote
// otherwise, said on stderr), corrected to `surface` for the reading, after
// the commits of left2 and left. The rows of a scope are learned together,
// in order; its entries are printed with the scope.

#include <cstdio>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "base/file/temp_dir.h"
#include "base/system_util.h"
#include "base/util.h"
#include "data_manager/oss/oss_data_manager.h"
#include "engine/commit_record.h"
#include "engine/modules.h"
#include "request/conversion_request.h"
#include "zen/file_change_check.h"
#include "zen/learning/classifier.h"
#include "zen/learning/learned_store.h"
#include "zen/learning/zen_learning.h"
#include "zenz/learned_bias.h"
#include "zenz/reading_alignment.h"

namespace {

using ::mozc::engine::CommitRecord;

std::vector<std::string> Split(const std::string& line) {
  std::vector<std::string> out;
  std::istringstream ss(line);
  std::string f;
  while (std::getline(ss, f, '\t')) out.push_back(f);
  if (!line.empty() && line.back() == '\t') out.push_back("");
  return out;
}

const char* KindName(mozc::zenz::LearnedKind kind) {
  switch (kind) {
    case mozc::zenz::LearnedKind::kName:
      return "name";
    case mozc::zenz::LearnedKind::kDictionary:
      return "dict";
    case mozc::zenz::LearnedKind::kOrthographic:
      return "orth";
    case mozc::zenz::LearnedKind::kHomophone:
      return "homo";
  }
  return "homo";
}

std::vector<mozc::live::Writer> AllByModel(const std::string& surface) {
  return std::vector<mozc::live::Writer>(mozc::Util::CharsLen(surface),
                                         mozc::live::Writer::kModel);
}

// The commit of a row (see the top); nullopt where zenz's conversion does
// not align to the reading and the right.
std::optional<CommitRecord> RecordOf(const std::vector<std::string>& f) {
  const std::string &left2 = f[1], &left = f[2], &reading = f[3],
                    &right = f[4], &original = f[5], &surface = f[6],
                    &zenz = f[7];
  CommitRecord record;
  std::vector<std::string> keys = {reading};
  if (!right.empty()) keys.push_back(right);
  const std::optional<std::vector<mozc::zenz::AlignedSpan>> spans =
      mozc::zenz::AlignToSpans(reading + right, zenz, keys);
  if (!spans.has_value() || spans->size() != keys.size()) return std::nullopt;
  if ((*spans)[0].value != original) {
    std::cerr << f[0] << ": zenz wrote " << (*spans)[0].value << " for "
              << reading << ", shown as " << original << "\n";
  }
  record.shown.push_back({reading, original, AllByModel(original)});
  record.committed.push_back({reading, surface});
  if (!right.empty()) {
    const std::string& rest = (*spans)[1].value;
    record.shown.push_back({right, rest, AllByModel(rest)});
    record.committed.push_back({right, rest});
  }
  if (!left2.empty()) record.history.push_back(left2);
  if (!left.empty()) record.history.push_back(left);
  record.preceding_text = left2 + left;
  return record;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: %s COMMITS\n", argv[0]);
    return 2;
  }
  // The modules may write files in the profile: a temporary one.
  absl::StatusOr<mozc::TempDirectory> profile =
      mozc::TempDirectory::Default().CreateTempDirectory();
  if (!profile.ok()) return 1;
  mozc::SystemUtil::SetUserProfileDirectory(profile->path());
  absl::StatusOr<std::unique_ptr<mozc::engine::Modules>> modules =
      mozc::engine::Modules::Create(
          std::make_unique<mozc::oss::OssDataManager>());
  if (!modules.ok()) {
    std::fprintf(stderr, "no modules\n");
    return 1;
  }

  std::vector<std::vector<std::vector<std::string>>> scopes;
  std::ifstream in(argv[1]);
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::vector<std::string> f = Split(line);
    if (f.size() < 8) continue;
    if (scopes.empty() || scopes.back().front()[0] != f[0]) {
      scopes.emplace_back();
    }
    scopes.back().push_back(std::move(f));
  }

  const mozc::ConversionRequest request;  // learning as by default
  int recorded = 0, unaligned = 0;
  for (const std::vector<std::vector<std::string>>& rows : scopes) {
    mozc::zen::ZenLearning::Options options;  // in memory
    options.dictionary_stamp = [] {
      return mozc::zen::FileChangeCheck::Stamp(1);
    };
    mozc::zen::ZenLearning learning(
        (*modules)->GetDictionary(), (*modules)->GetUserDictionary(),
        (*modules)->GetPosMatcher(),
        mozc::zen::KanjiVariants((*modules)->GetSingleKanjiDictionary()),
        std::move(options),
        [](std::shared_ptr<const mozc::zenz::LearnedBias>) {});
    for (const std::vector<std::string>& f : rows) {
      const std::optional<CommitRecord> record = RecordOf(f);
      if (!record.has_value()) {
        ++unaligned;
        std::cerr << f[0] << ": zenz's " << f[7] << " does not align to "
                  << f[3] << "|" << f[4] << "\n";
        continue;
      }
      recorded += learning.RecordCommit(request, *record);
    }
    for (const mozc::zenz::LearnedEntry& e :
         learning.store().GetSnapshot().entries) {
      std::printf("%s\t%s\t%s\t%s\t%s\t%d", rows.front()[0].c_str(),
                  e.reading.c_str(), e.original.c_str(), e.surface.c_str(),
                  KindName(e.kind), e.triggered ? 1 : 0);
      for (const mozc::zenz::LearnedContext& c : e.contexts) {
        std::printf("\tctx=%s|%s|%s", c.left.c_str(), c.left2.c_str(),
                    c.right.c_str());
      }
      std::printf("\n");
    }
  }
  std::cerr << scopes.size() << " scopes, " << recorded
            << " corrections recorded, " << unaligned << " rows unaligned\n";
  return 0;
}

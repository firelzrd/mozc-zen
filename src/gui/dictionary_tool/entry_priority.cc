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

#include "gui/dictionary_tool/entry_priority.h"

#include "protocol/user_dictionary_storage.pb.h"

namespace mozc {
namespace gui {

using Entry = user_dictionary::UserDictionary::Entry;

EntryPriority NextEntryPriority(const EntryPriority priority) {
  switch (priority) {
    case Entry::MEDIUM:
      return Entry::HIGH;
    case Entry::HIGH:
      return Entry::LOW;
    case Entry::LOW:
      return Entry::MEDIUM;
  }
  return Entry::MEDIUM;
}

int EntryPrioritySortKey(const EntryPriority priority,
                         const bool suppression) {
  if (suppression) return 0;
  switch (priority) {
    case Entry::LOW:
      return 1;
    case Entry::MEDIUM:
      return 2;
    case Entry::HIGH:
      return 3;
  }
  return 2;
}

}  // namespace gui
}  // namespace mozc

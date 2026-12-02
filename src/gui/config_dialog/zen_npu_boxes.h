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

#ifndef MOZC_GUI_CONFIG_DIALOG_ZEN_NPU_BOXES_H_
#define MOZC_GUI_CONFIG_DIALOG_ZEN_NPU_BOXES_H_

#include "protocol/config.pb.h"

namespace mozc::gui {

// The settings tool's two NPU check boxes: NPU acceleration, and Space's
// conversion computed ahead (which needs the NPU).
struct ZenNpuBoxes {
  bool npu_checked = false;
  bool npu_enabled = false;
  bool speculate_checked = false;
  bool speculate_enabled = false;
};

// Where the NPU is supported (Linux), the boxes show the stored values;
// the second is disabled (still showing its value) while the first is off.
// Elsewhere both are disabled and unchecked, whatever is stored.
ZenNpuBoxes ZenNpuBoxesShown(bool supported, bool npu, bool speculate);

// Which settings of the Mozc Zen and AI tabs can be changed, from the boxes
// they depend on (a disabled one keeps showing its value). The AI tab's
// engine switches (the machine's) depend on no user setting, and an
// engine's settings only on its switch (and the NPU on its support). In the
// Mozc Zen tab, neural conversion and what it does (completion, Space
// computed ahead) only while the AI tab's conversion is on, voice input
// while its speech recognition is on; the options of a feature only while
// it is on; Space computed ahead also only with the NPU.
struct ZenTabBoxes {
  bool npu_supported = false;
  bool zenz_available = true;   // the AI tab's conversion switch
  bool voice_available = true;  // the AI tab's speech recognition switch
  bool zenz = false;
  bool completion = false;
  bool auto_commit = false;
  bool voice = false;
  bool npu = false;        // as stored
  bool speculate = false;  // as stored
};
struct ZenTabState {
  bool zenz_enabled = false;
  bool completion_enabled = false;
  bool completion_options_enabled = false;
  bool auto_commit_chars_enabled = false;
  bool voice_enabled = false;
  bool voice_options_enabled = false;
  bool ai_conversion_enabled = false;  // the AI tab's engine settings
  bool ai_voice_enabled = false;
  ZenNpuBoxes npu;  // the NPU boxes (also off and disabled if unsupported)
};
ZenTabState ZenTabStateOf(const ZenTabBoxes& boxes);

// What the settings get from the boxes: their values where the NPU is
// supported (the second's kept while disabled); elsewhere the stored
// values stay as they are.
void ZenNpuBoxesToConfig(bool supported, bool npu_checked,
                         bool speculate_checked,
                         config::Config::ZenConfig* zen);

}  // namespace mozc::gui

#endif  // MOZC_GUI_CONFIG_DIALOG_ZEN_NPU_BOXES_H_

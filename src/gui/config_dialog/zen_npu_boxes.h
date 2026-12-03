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

#include <string>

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

// Where NPU acceleration can be used (zenz::HasSupportedNpu), the
// boxes show the stored values; the second is disabled (still showing its
// value) while the first is off. Elsewhere both are disabled and unchecked,
// whatever is stored.
ZenNpuBoxes ZenNpuBoxesShown(bool supported, bool npu, bool speculate);

// The GPU box and its device menu, in the same way: where a usable GPU is
// found the box shows the stored value and the menu follows the box;
// elsewhere both are disabled and the box unchecked, whatever is stored.
struct ZenGpuBox {
  bool checked = false;
  bool enabled = false;
  bool device_enabled = false;
};
ZenGpuBox ZenGpuBoxShown(bool present, bool gpu);

// Which settings of the Mozc Zen and AI tabs can be changed, from the boxes
// they depend on (a disabled one keeps showing its value). The AI tab
// (how the engines are built) depends on no switch but the NPU's support:
// an engine runs while its use switch of the Mozc Zen tab is on
// (zen/engine_use.h), and its settings apply when it next loads. In the
// Mozc Zen tab, what neural conversion does (completion, Space computed
// ahead) only while it is used, the voice input options while speech
// recognition is; the options of a feature only while it is on; Space
// computed ahead also only with the NPU.
struct ZenTabBoxes {
  bool npu_supported = false;
  bool gpu_present = false;
  bool gpu = false;  // as shown
  bool zenz = false;
  bool completion = false;
  bool auto_commit = false;
  bool voice = false;
  bool npu = false;        // as stored
  bool speculate = false;  // as stored
};
struct ZenTabState {
  bool completion_enabled = false;
  bool completion_options_enabled = false;
  bool auto_commit_chars_enabled = false;
  bool voice_options_enabled = false;
  ZenNpuBoxes npu;  // the NPU boxes (also off and disabled if unsupported)
  ZenGpuBox gpu;    // the GPU box (also off and disabled without a GPU)
};
ZenTabState ZenTabStateOf(const ZenTabBoxes& boxes);

// What the settings get from the boxes: their values where the NPU is
// supported (the second's kept while disabled); elsewhere the stored
// values stay as they are.
void ZenNpuBoxesToConfig(bool supported, bool npu_checked,
                         bool speculate_checked,
                         config::Config::ZenConfig* zen);
// The same for the GPU box: without a GPU the stored value (and device)
// stay as they are; `device` and `pci` are the menu's choice.
void ZenGpuBoxToConfig(bool present, bool checked, const std::string& device,
                       const std::string& pci,
                       config::Config::ZenConfig* zen);

}  // namespace mozc::gui

#endif  // MOZC_GUI_CONFIG_DIALOG_ZEN_NPU_BOXES_H_

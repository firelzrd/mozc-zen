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

#include "gui/config_dialog/zen_npu_boxes.h"

#include <string>

namespace mozc::gui {

ZenNpuBoxes ZenNpuBoxesShown(bool supported, bool npu, bool speculate) {
  if (!supported) return ZenNpuBoxes();
  return {.npu_checked = npu,
          .npu_enabled = true,
          .speculate_checked = speculate,
          .speculate_enabled = npu};
}

ZenGpuBox ZenGpuBoxShown(bool present, bool gpu) {
  if (!present) return ZenGpuBox();
  return {.checked = gpu, .enabled = true, .device_enabled = gpu};
}

ZenTabState ZenTabStateOf(const ZenTabBoxes& b) {
  ZenTabState s;
  s.completion_enabled = b.zenz;
  s.completion_options_enabled = b.zenz && b.completion;
  s.auto_commit_chars_enabled = b.auto_commit;
  s.voice_options_enabled = b.voice;
  s.npu = ZenNpuBoxesShown(b.npu_supported, b.npu, b.speculate);
  s.npu.speculate_enabled = s.npu.speculate_enabled && b.zenz;
  s.gpu = ZenGpuBoxShown(b.gpu_present, b.gpu);
  return s;
}

void ZenNpuBoxesToConfig(bool supported, bool npu_checked,
                         bool speculate_checked,
                         config::Config::ZenConfig* zen) {
  if (!supported) return;
  zen->set_npu(npu_checked);
  zen->set_npu_speculate_space(speculate_checked);
}

void ZenGpuBoxToConfig(bool present, bool checked, const std::string& device,
                       const std::string& pci,
                       config::Config::ZenConfig* zen) {
  if (!present) return;
  zen->set_gpu(checked);
  zen->set_gpu_device(device);
  zen->set_gpu_device_pci(pci);
}

}  // namespace mozc::gui

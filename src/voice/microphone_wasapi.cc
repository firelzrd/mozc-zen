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

// The microphone through WASAPI (see microphone.h): the default capture
// device in shared mode, converted by Windows to 16 kHz mono float.

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <objbase.h>
#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ios>
#include <memory>
#include <vector>

#include "absl/log/log.h"
#include "voice/microphone.h"

namespace mozc {
namespace voice {
namespace {

template <typename T>
void SafeRelease(T*& p) {
  if (p != nullptr) {
    p->Release();
    p = nullptr;
  }
}

// The buffer Windows keeps for us (100-ns units): 200 ms.
constexpr REFERENCE_TIME kBufferDuration = 2000000;

class WasapiMicrophone : public Microphone {
 public:
  ~WasapiMicrophone() override {
    if (client_ != nullptr && started_) client_->Stop();
    SafeRelease(capture_);
    SafeRelease(client_);
    SafeRelease(device_);
    if (com_initialized_) ::CoUninitialize();
  }

  bool Open() {
    const HRESULT init = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    // RPC_E_CHANGED_MODE: COM is already up on this thread in another mode,
    // which serves as well (and is not ours to uninitialize).
    com_initialized_ = SUCCEEDED(init);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE) {
      return Fail("CoInitializeEx", init);
    }
    IMMDeviceEnumerator* enumerator = nullptr;
    HRESULT hr = ::CoCreateInstance(
        __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
    if (FAILED(hr)) return Fail("MMDeviceEnumerator", hr);
    hr = enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, &device_);
    SafeRelease(enumerator);
    if (FAILED(hr)) return Fail("no default microphone", hr);
    hr = device_->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                           reinterpret_cast<void**>(&client_));
    if (FAILED(hr)) return Fail("IAudioClient", hr);
    WAVEFORMATEX format = {};
    format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    format.nChannels = 1;
    format.nSamplesPerSec = kSampleRate;
    format.wBitsPerSample = 32;
    format.nBlockAlign = format.nChannels * format.wBitsPerSample / 8;
    format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
    // Windows converts from the device's own format (rate, channels).
    hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED,
                             AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                 AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                             kBufferDuration, 0, &format, nullptr);
    if (FAILED(hr)) return Fail("IAudioClient::Initialize", hr);
    hr = client_->GetService(__uuidof(IAudioCaptureClient),
                             reinterpret_cast<void**>(&capture_));
    if (FAILED(hr)) return Fail("IAudioCaptureClient", hr);
    hr = client_->Start();
    if (FAILED(hr)) return Fail("IAudioClient::Start", hr);
    started_ = true;
    return true;
  }

  bool Read(float* samples, size_t count) override {
    while (pending_.size() < count) {
      UINT32 packet = 0;
      HRESULT hr = capture_->GetNextPacketSize(&packet);
      if (FAILED(hr)) return Fail("GetNextPacketSize", hr);
      if (packet == 0) {
        ::Sleep(5);  // the device delivers about every 10 ms
        continue;
      }
      BYTE* data = nullptr;
      UINT32 frames = 0;
      DWORD flags = 0;
      hr = capture_->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
      if (FAILED(hr)) return Fail("GetBuffer", hr);
      const size_t old = pending_.size();
      pending_.resize(old + frames);
      if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data == nullptr) {
        std::fill(pending_.begin() + old, pending_.end(), 0.0f);
      } else {
        std::memcpy(pending_.data() + old, data, frames * sizeof(float));
      }
      capture_->ReleaseBuffer(frames);
    }
    std::copy_n(pending_.begin(), count, samples);
    pending_.erase(pending_.begin(), pending_.begin() + count);
    return true;
  }

 private:
  bool Fail(const char* what, HRESULT hr) {
    LOG(WARNING) << "voice input: " << what << " failed: 0x" << std::hex
                 << static_cast<uint32_t>(hr);
    return false;
  }

  bool com_initialized_ = false;
  bool started_ = false;
  IMMDevice* device_ = nullptr;
  IAudioClient* client_ = nullptr;
  IAudioCaptureClient* capture_ = nullptr;
  std::vector<float> pending_;  // read from the device, not given out yet
};

}  // namespace

std::unique_ptr<Microphone> OpenMicrophone() {
  auto microphone = std::make_unique<WasapiMicrophone>();
  if (!microphone->Open()) return nullptr;
  return microphone;
}

}  // namespace voice
}  // namespace mozc

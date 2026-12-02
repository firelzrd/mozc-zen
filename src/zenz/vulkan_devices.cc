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

#include "zenz/vulkan_devices.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else  // _WIN32
#include <dlfcn.h>
#endif  // _WIN32

#include "zenz/gpu_device.h"

namespace mozc::zenz {
namespace {

// The few Vulkan declarations needed (vulkan_core.h, whose ABI is fixed),
// so that no Vulkan SDK is needed to build.
#ifdef _WIN32
#define MOZC_VKAPI __stdcall
#else  // _WIN32
#define MOZC_VKAPI
#endif  // _WIN32

using VkInstance = struct VkInstanceT*;
using VkPhysicalDevice = struct VkPhysicalDeviceT*;
using VkResult = int32_t;
using PFN_vkVoidFunction = void(MOZC_VKAPI*)();
using PFN_vkGetInstanceProcAddr =
    PFN_vkVoidFunction(MOZC_VKAPI*)(VkInstance, const char*);

constexpr int32_t kStructureTypeApplicationInfo = 0;
constexpr int32_t kStructureTypeInstanceCreateInfo = 1;
constexpr int32_t kStructureTypePhysicalDeviceProperties2 = 1000059001;
constexpr int32_t kStructureTypePciBusInfo = 1000212000;
constexpr int32_t kPhysicalDeviceTypeIntegratedGpu = 1;
constexpr int32_t kPhysicalDeviceTypeDiscreteGpu = 2;
constexpr uint32_t kApiVersion10 = 1u << 22;
constexpr uint32_t kApiVersion11 = (1u << 22) | (1u << 12);

struct VkApplicationInfo {
  int32_t sType;
  const void* pNext;
  const char* pApplicationName;
  uint32_t applicationVersion;
  const char* pEngineName;
  uint32_t engineVersion;
  uint32_t apiVersion;
};

struct VkInstanceCreateInfo {
  int32_t sType;
  const void* pNext;
  uint32_t flags;
  const VkApplicationInfo* pApplicationInfo;
  uint32_t enabledLayerCount;
  const char* const* ppEnabledLayerNames;
  uint32_t enabledExtensionCount;
  const char* const* ppEnabledExtensionNames;
};

// VkPhysicalDeviceProperties: its first members, then room for the rest
// (the limits and the sparse properties, 824 bytes in all on 64-bit
// systems).
struct VkPhysicalDeviceProperties {
  uint32_t apiVersion;
  uint32_t driverVersion;
  uint32_t vendorID;
  uint32_t deviceID;
  int32_t deviceType;
  char deviceName[256];
  uint8_t pipelineCacheUUID[16];
  alignas(8) unsigned char rest[1024];
};

struct VkPhysicalDeviceProperties2 {
  int32_t sType;
  void* pNext;
  VkPhysicalDeviceProperties properties;
};

struct VkPhysicalDevicePCIBusInfoPropertiesEXT {
  int32_t sType;
  void* pNext;
  uint32_t pciDomain;
  uint32_t pciBus;
  uint32_t pciDevice;
  uint32_t pciFunction;
};

struct VkExtensionProperties {
  char extensionName[256];
  uint32_t specVersion;
};

using PFN_vkCreateInstance = VkResult(MOZC_VKAPI*)(const VkInstanceCreateInfo*,
                                                   const void*, VkInstance*);
using PFN_vkDestroyInstance = void(MOZC_VKAPI*)(VkInstance, const void*);
using PFN_vkEnumeratePhysicalDevices =
    VkResult(MOZC_VKAPI*)(VkInstance, uint32_t*, VkPhysicalDevice*);
using PFN_vkGetPhysicalDeviceProperties =
    void(MOZC_VKAPI*)(VkPhysicalDevice, VkPhysicalDeviceProperties*);
using PFN_vkGetPhysicalDeviceProperties2 =
    void(MOZC_VKAPI*)(VkPhysicalDevice, VkPhysicalDeviceProperties2*);
using PFN_vkEnumerateDeviceExtensionProperties = VkResult(MOZC_VKAPI*)(
    VkPhysicalDevice, const char*, uint32_t*, VkExtensionProperties*);

// vkGetInstanceProcAddr of the Vulkan loader (loaded once, never
// unloaded); null without one.
PFN_vkGetInstanceProcAddr LoadVulkan() {
  static const PFN_vkGetInstanceProcAddr get = []() -> PFN_vkGetInstanceProcAddr {
#ifdef _WIN32
    HMODULE vulkan = ::LoadLibraryExW(L"vulkan-1.dll", nullptr,
                                      LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (vulkan == nullptr) return nullptr;
    return reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        ::GetProcAddress(vulkan, "vkGetInstanceProcAddr"));
#else   // _WIN32
    void* vulkan = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (vulkan == nullptr) return nullptr;
    return reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        dlsym(vulkan, "vkGetInstanceProcAddr"));
#endif  // _WIN32
  }();
  return get;
}

template <typename F>
F Proc(PFN_vkGetInstanceProcAddr get, VkInstance instance, const char* name) {
  return reinterpret_cast<F>(get(instance, name));
}

bool HasExtension(PFN_vkEnumerateDeviceExtensionProperties enumerate,
                  VkPhysicalDevice device, const char* name) {
  if (enumerate == nullptr) return false;
  uint32_t count = 0;
  if (enumerate(device, nullptr, &count, nullptr) != 0 || count == 0) {
    return false;
  }
  std::vector<VkExtensionProperties> extensions(count);
  if (enumerate(device, nullptr, &count, extensions.data()) < 0) return false;
  for (uint32_t i = 0; i < count; ++i) {
    if (std::strcmp(extensions[i].extensionName, name) == 0) return true;
  }
  return false;
}

}  // namespace

std::vector<GpuDevice> ListVulkanDevices() {
  std::vector<GpuDevice> result;
  const PFN_vkGetInstanceProcAddr get = LoadVulkan();
  if (get == nullptr) return result;
  const auto create =
      Proc<PFN_vkCreateInstance>(get, nullptr, "vkCreateInstance");
  if (create == nullptr) return result;
  // Vulkan 1.1 for the PCI bus ids (vkGetPhysicalDeviceProperties2); a 1.0
  // loader refuses it, then 1.0 without them.
  VkApplicationInfo app = {kStructureTypeApplicationInfo, nullptr, "Mozc Zen",
                           1, nullptr, 0, kApiVersion11};
  const VkInstanceCreateInfo info = {kStructureTypeInstanceCreateInfo,
                                     nullptr, 0, &app, 0, nullptr, 0,
                                     nullptr};
  VkInstance instance = nullptr;
  bool v11 = true;
  if (create(&info, nullptr, &instance) != 0) {
    app.apiVersion = kApiVersion10;
    v11 = false;
    if (create(&info, nullptr, &instance) != 0) return result;
  }
  const auto destroy =
      Proc<PFN_vkDestroyInstance>(get, instance, "vkDestroyInstance");
  const auto enumerate = Proc<PFN_vkEnumeratePhysicalDevices>(
      get, instance, "vkEnumeratePhysicalDevices");
  const auto properties = Proc<PFN_vkGetPhysicalDeviceProperties>(
      get, instance, "vkGetPhysicalDeviceProperties");
  const auto properties2 =
      v11 ? Proc<PFN_vkGetPhysicalDeviceProperties2>(
                get, instance, "vkGetPhysicalDeviceProperties2")
          : nullptr;
  const auto extensions = Proc<PFN_vkEnumerateDeviceExtensionProperties>(
      get, instance, "vkEnumerateDeviceExtensionProperties");
  uint32_t count = 0;
  std::vector<VkPhysicalDevice> devices;
  if (enumerate != nullptr && properties != nullptr &&
      enumerate(instance, &count, nullptr) >= 0 && count > 0) {
    devices.resize(count);
    if (enumerate(instance, &count, devices.data()) < 0) count = 0;
    devices.resize(count);
  }
  for (VkPhysicalDevice device : devices) {
    VkPhysicalDeviceProperties2 props = {};
    props.sType = kStructureTypePhysicalDeviceProperties2;
    properties(device, &props.properties);
    GpuDevice gpu;
    gpu.description.assign(
        props.properties.deviceName,
        strnlen(props.properties.deviceName,
                sizeof(props.properties.deviceName)));
    gpu.type = props.properties.deviceType == kPhysicalDeviceTypeDiscreteGpu
                   ? GpuDevice::Type::kDiscrete
               : props.properties.deviceType == kPhysicalDeviceTypeIntegratedGpu
                   ? GpuDevice::Type::kIntegrated
                   : GpuDevice::Type::kOther;
    // The PCI bus id as ggml formats it (ggml_backend_dev_props.device_id).
    if (properties2 != nullptr && props.properties.apiVersion >= kApiVersion11 &&
        HasExtension(extensions, device, "VK_EXT_pci_bus_info")) {
      VkPhysicalDevicePCIBusInfoPropertiesEXT pci = {};
      pci.sType = kStructureTypePciBusInfo;
      props.pNext = &pci;
      properties2(device, &props);
      char id[32];
      std::snprintf(id, sizeof(id), "%04x:%02x:%02x.%x", pci.pciDomain,
                    pci.pciBus, pci.pciDevice, pci.pciFunction & 0xff);
      gpu.pci_bus_id = id;
    }
    result.push_back(std::move(gpu));
  }
  if (destroy != nullptr) destroy(instance, nullptr);
  return result;
}

}  // namespace mozc::zenz

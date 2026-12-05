// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "GpuTypes.hpp"
#include <vulkan/vulkan.h>
#include <vector>

namespace xdc {

class VulkanDeviceSelector {
public:
    static GpuAdapterInfo inspectPhysicalDevice(VkPhysicalDevice physDev, uint32_t index, VkInstance instance, PFN_vkGetInstanceProcAddr procAddr = nullptr);

    // Enumerates physical devices on an already-created VkInstance (preserves exact QVulkanInstance index order)
    static std::vector<GpuAdapterInfo> enumerateInstanceGpus(VkInstance instance, PFN_vkGetInstanceProcAddr procAddr = nullptr);

    // Standalone headless probe (safe to call from CLI / unit tests even without an X11/Wayland/Win32/Cocoa surface)
    static std::vector<GpuAdapterInfo> probeAvailableGpus();

    // Picks the optimal adapter index according to `pref` (NVIDIA / AMD / Intel / Apple unified memory)
    static int selectOptimalDeviceIndex(const std::vector<GpuAdapterInfo>& adapters, GpuPowerPreference pref);

    static const char* vendorToString(GpuVendor v);
    static const char* strategyToString(GpuMemoryStrategy s);
};

} // namespace xdc

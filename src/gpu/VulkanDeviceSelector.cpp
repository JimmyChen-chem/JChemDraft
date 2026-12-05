// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VulkanDeviceSelector.hpp"
#include <algorithm>
#include <cstring>

namespace xdc {

const char* VulkanDeviceSelector::vendorToString(GpuVendor v) {
    switch (v) {
        case GpuVendor::Intel:  return "Intel";
        case GpuVendor::NVIDIA: return "NVIDIA";
        case GpuVendor::AMD:    return "AMD";
        case GpuVendor::Apple:  return "Apple";
        default:                return "Generic";
    }
}

const char* VulkanDeviceSelector::strategyToString(GpuMemoryStrategy s) {
    switch (s) {
        case GpuMemoryStrategy::UnifiedZeroCopy:       return "Unified Zero-Copy";
        case GpuMemoryStrategy::DiscreteBoundedStream: return "Discrete Bounded-VRAM";
    }
    return "Bounded";
}

GpuAdapterInfo VulkanDeviceSelector::inspectPhysicalDevice(VkPhysicalDevice physDev,
                                                           uint32_t index,
                                                           VkInstance instance,
                                                           PFN_vkGetInstanceProcAddr procAddr) {
    GpuAdapterInfo info;
    info.deviceIndex = index;

    auto getProc = [&](const char* name) {
        return procAddr ? procAddr(instance, name) : vkGetInstanceProcAddr(instance, name);
    };

    auto fpGetProps = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(getProc("vkGetPhysicalDeviceProperties"));
    auto fpGetMemProps = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(getProc("vkGetPhysicalDeviceMemoryProperties"));
    if (!fpGetProps || !fpGetMemProps) return info;

    VkPhysicalDeviceProperties props{};
    fpGetProps(physDev, &props);

    info.vendorId = props.vendorID;
    info.deviceName = props.deviceName;
    if (props.vendorID == 0x8086) info.vendor = GpuVendor::Intel;
    else if (props.vendorID == 0x10DE) info.vendor = GpuVendor::NVIDIA;
    else if (props.vendorID == 0x1002 || props.vendorID == 0x1022) info.vendor = GpuVendor::AMD;
    else if (props.vendorID == 0x106B || std::strstr(props.deviceName, "Apple") != nullptr) info.vendor = GpuVendor::Apple;
    else info.vendor = GpuVendor::Other;

    info.isDiscrete = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU);
    info.isIntegrated = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) ||
                        (info.vendor == GpuVendor::Apple && !info.isDiscrete);
    info.isCpuFallback = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU);

    VkPhysicalDeviceMemoryProperties memProps{};
    fpGetMemProps(physDev, &memProps);

    // Query VK_EXT_memory_budget when supported so budget sizing honors live OS VRAM / Unified Memory headroom
    uint64_t heapBudgets[VK_MAX_MEMORY_HEAPS]{};
    bool haveBudgetExt = false;
    auto fpEnumDevExts = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(getProc("vkEnumerateDeviceExtensionProperties"));
    auto fpGetMemProps2 = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties2>(getProc("vkGetPhysicalDeviceMemoryProperties2"));
    if (!fpGetMemProps2) {
        fpGetMemProps2 = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties2>(getProc("vkGetPhysicalDeviceMemoryProperties2KHR"));
    }
    if (fpEnumDevExts && fpGetMemProps2) {
        uint32_t extCount = 0;
        if (fpEnumDevExts(physDev, nullptr, &extCount, nullptr) == VK_SUCCESS && extCount > 0) {
            std::vector<VkExtensionProperties> exts(extCount);
            if (fpEnumDevExts(physDev, nullptr, &extCount, exts.data()) == VK_SUCCESS) {
                for (const auto& e : exts) {
                    if (std::strcmp(e.extensionName, "VK_EXT_memory_budget") == 0) {
                        haveBudgetExt = true;
                        break;
                    }
                }
            }
        }
        if (haveBudgetExt) {
            VkPhysicalDeviceMemoryBudgetPropertiesEXT budgetProps{};
            budgetProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
            VkPhysicalDeviceMemoryProperties2 memProps2{};
            memProps2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
            memProps2.pNext = &budgetProps;
            fpGetMemProps2(physDev, &memProps2);
            for (uint32_t i = 0; i < memProps.memoryHeapCount; ++i) {
                heapBudgets[i] = budgetProps.heapBudget[i];
            }
        }
    }

    for (uint32_t i = 0; i < memProps.memoryHeapCount; ++i) {
        if (memProps.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
            uint64_t sz = (haveBudgetExt && heapBudgets[i] > 0)
                ? std::min<uint64_t>(memProps.memoryHeaps[i].size, heapBudgets[i])
                : memProps.memoryHeaps[i].size;
            info.deviceLocalBytes += sz;
        }
    }

    constexpr VkMemoryPropertyFlags kUnifiedFlags =
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

    uint64_t maxHostVisibleLocalHeap = 0;
    for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
        if ((memProps.memoryTypes[i].propertyFlags & kUnifiedFlags) == kUnifiedFlags) {
            uint32_t heapIdx = memProps.memoryTypes[i].heapIndex;
            uint64_t heapSize = memProps.memoryHeaps[heapIdx].size;
            maxHostVisibleLocalHeap = std::max(maxHostVisibleLocalHeap, heapSize);
        }
    }

    // Distinguish true Unified Memory (Apple Silicon M-series / Integrated APU) vs Discrete PCIe BAR:
    // Discrete GPUs often expose a small 256 MiB BAR window (`DEVICE_LOCAL | HOST_VISIBLE`) alongside
    // multi-GB dedicated GDDR6 VRAM (`DEVICE_LOCAL` only). Keep UnifiedZeroCopy for Apple Silicon &
    // Integrated GPUs, while routing Discrete GPUs through dedicated VRAM + persistent DMA staging!
    if ((info.vendor == GpuVendor::Apple || info.isIntegrated) &&
        maxHostVisibleLocalHeap >= 128ULL * 1024ULL * 1024ULL) {
        info.hasUnifiedDeviceHostMemory = true;
        info.unifiedHeapBytes = maxHostVisibleLocalHeap;
        info.recommendedStrategy = GpuMemoryStrategy::UnifiedZeroCopy;
    } else {
        info.hasUnifiedDeviceHostMemory = (maxHostVisibleLocalHeap >= 128ULL * 1024ULL * 1024ULL &&
                                           info.deviceLocalBytes > 0 &&
                                           maxHostVisibleLocalHeap * 5ULL >= info.deviceLocalBytes * 4ULL);
        info.unifiedHeapBytes = maxHostVisibleLocalHeap;
        info.recommendedStrategy = info.isDiscrete
            ? GpuMemoryStrategy::DiscreteBoundedStream
            : (info.hasUnifiedDeviceHostMemory ? GpuMemoryStrategy::UnifiedZeroCopy
                                               : GpuMemoryStrategy::DiscreteBoundedStream);
    }

    return info;
}

std::vector<GpuAdapterInfo> VulkanDeviceSelector::enumerateInstanceGpus(VkInstance instance,
                                                                        PFN_vkGetInstanceProcAddr procAddr) {
    std::vector<GpuAdapterInfo> out;
    if (!instance) return out;
    auto getProc = [&](const char* name) {
        return procAddr ? procAddr(instance, name) : vkGetInstanceProcAddr(instance, name);
    };
    auto fpEnumDevs = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(getProc("vkEnumeratePhysicalDevices"));
    if (!fpEnumDevs) return out;

    uint32_t count = 0;
    if (fpEnumDevs(instance, &count, nullptr) == VK_SUCCESS && count > 0) {
        std::vector<VkPhysicalDevice> devs(count);
        if (fpEnumDevs(instance, &count, devs.data()) == VK_SUCCESS) {
            out.reserve(count);
            for (uint32_t i = 0; i < count; ++i) {
                out.push_back(inspectPhysicalDevice(devs[i], i, instance, procAddr));
            }
        }
    }
    return out;
}

std::vector<GpuAdapterInfo> VulkanDeviceSelector::probeAvailableGpus() {
    std::vector<GpuAdapterInfo> out;

    // Query supported instance extensions so MoltenVK (`VK_KHR_portability_enumeration`) on macOS Apple Silicon
    // and memory-budget queries (`VK_KHR_get_physical_device_properties2`) are enabled dynamically when available.
    std::vector<const char*> enabledExts;
    VkInstanceCreateFlags instFlags = 0;
    uint32_t extCount = 0;
    if (vkEnumerateInstanceExtensionProperties(nullptr, &extCount, nullptr) == VK_SUCCESS && extCount > 0) {
        std::vector<VkExtensionProperties> availExts(extCount);
        if (vkEnumerateInstanceExtensionProperties(nullptr, &extCount, availExts.data()) == VK_SUCCESS) {
            for (const auto& ext : availExts) {
                if (std::strcmp(ext.extensionName, "VK_KHR_portability_enumeration") == 0) {
                    enabledExts.push_back("VK_KHR_portability_enumeration");
                    instFlags |= 0x00000001u; // VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR
                } else if (std::strcmp(ext.extensionName, "VK_KHR_get_physical_device_properties2") == 0) {
                    enabledExts.push_back("VK_KHR_get_physical_device_properties2");
                }
            }
        }
    }

    VkApplicationInfo appInfo{};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "JChemDraft GPU Probe";
    appInfo.applicationVersion = VK_MAKE_VERSION(0, 4, 0);
    appInfo.pEngineName = "JChemDraft-SDF";
    appInfo.engineVersion = VK_MAKE_VERSION(0, 4, 0);
    appInfo.apiVersion = VK_API_VERSION_1_2;

    VkInstanceCreateInfo createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    createInfo.flags = instFlags;
    createInfo.pApplicationInfo = &appInfo;
    createInfo.enabledExtensionCount = static_cast<uint32_t>(enabledExts.size());
    createInfo.ppEnabledExtensionNames = enabledExts.empty() ? nullptr : enabledExts.data();

    VkInstance instance = VK_NULL_HANDLE;
    VkResult res = vkCreateInstance(&createInfo, nullptr, &instance);
    if (res == VK_ERROR_INCOMPATIBLE_DRIVER) {
        appInfo.apiVersion = VK_API_VERSION_1_1;
        res = vkCreateInstance(&createInfo, nullptr, &instance);
    }
    if (res != VK_SUCCESS || !instance) {
        return out;
    }

    out = enumerateInstanceGpus(instance);
    vkDestroyInstance(instance, nullptr);
    return out;
}

int VulkanDeviceSelector::selectOptimalDeviceIndex(const std::vector<GpuAdapterInfo>& adapters, GpuPowerPreference pref) {
    if (adapters.empty()) return -1;

    int bestIdx = 0;
    int bestScore = -100000;

    for (size_t i = 0; i < adapters.size(); ++i) {
        const auto& a = adapters[i];
        int score = 0;
        if (a.isCpuFallback) {
            score -= 5000; // Avoid llvmpipe unless no hardware GPU exists
        } else {
            score += 1000;
        }

        if (pref == GpuPowerPreference::PreferDiscreteHighPerf) {
            if (a.isDiscrete) score += 600;
            if (a.isIntegrated) score += 200;
        } else if (pref == GpuPowerPreference::PreferIntegratedLowPower) {
            if (a.isIntegrated) score += 600;
            if (a.isDiscrete) score += 200;
        } else {
            // AutoAdaptive: For 2D SDF vector graphics, both modern Unified-Memory iGPUs (Intel Arc / Apple / AMD APU)
            // and Discrete GPUs run >1000 FPS, while Unified Zero-Copy avoids PCIe wakeups & copy overhead!
            if (a.isDiscrete) score += 450;
            if (a.isIntegrated) score += 420;
            if (a.hasUnifiedDeviceHostMemory) score += 120;
        }

        if (score > bestScore) {
            bestScore = score;
            bestIdx = int(i);
        }
    }
    return bestIdx;
}

} // namespace xdc

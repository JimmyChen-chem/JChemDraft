// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

// IMPORTANT: Do NOT include Qt Vulkan headers here so standard Vulkan prototypes from <vulkan/vulkan.h> are active.
#include "VulkanOrbitalCompute.hpp"
#include "generated_shaders.hpp"

#include <vulkan/vulkan.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace xdc::gpu3d {

using namespace xdc::mol3d;

struct VulkanOrbitalCompute::Impl {
    bool initAttempted = false;
    bool ready = false;
    bool isPhysicalGpu = false;
    bool hasUnifiedHostVisible = false;

    std::string deviceName;
    uint32_t vendorId = 0;
    uint32_t deviceId = 0;
    uint32_t queueFamily = 0;
    VkDeviceSize nonCoherentAtomSize = 64;
    VkDeviceSize maxStorageBufferRange = 128ULL * 1024ULL * 1024ULL;

    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physDev = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool cmdPool = VK_NULL_HANDLE;
    VkDescriptorSetLayout descLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memProps{};

    struct BufferAlloc {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
        VkDeviceSize allocSize = 0;
        bool coherent = false;
        void* mapped = nullptr;
    };

    int findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags reqFlags) const {
        for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
            if ((typeBits & (1u << i)) && ((memProps.memoryTypes[i].propertyFlags & reqFlags) == reqFlags)) {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    bool createHostBuffer(VkDeviceSize byteSize, VkBufferUsageFlags usage, BufferAlloc& out) {
        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = std::max<VkDeviceSize>(16, byteSize);
        bci.usage = usage;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(device, &bci, nullptr, &out.buffer) != VK_SUCCESS) {
            out.buffer = VK_NULL_HANDLE;
            return false;
        }

        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(device, out.buffer, &mr);

        // Prefer DEVICE_LOCAL | HOST_VISIBLE | HOST_COHERENT (Apple Silicon Unified Memory / ReBAR),
        // then HOST_VISIBLE | HOST_COHERENT, then HOST_VISIBLE | HOST_CACHED, then HOST_VISIBLE
        int memIdx = findMemoryType(mr.memoryTypeBits,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        out.coherent = true;
        if (memIdx < 0) {
            memIdx = findMemoryType(mr.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        }
        if (memIdx < 0) {
            memIdx = findMemoryType(mr.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
            out.coherent = false;
        }
        if (memIdx < 0) {
            memIdx = findMemoryType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
            out.coherent = false;
        }
        if (memIdx < 0) {
            vkDestroyBuffer(device, out.buffer, nullptr);
            out.buffer = VK_NULL_HANDLE;
            return false;
        }

        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = static_cast<uint32_t>(memIdx);
        if (vkAllocateMemory(device, &mai, nullptr, &out.memory) != VK_SUCCESS) {
            out.memory = VK_NULL_HANDLE;
            vkDestroyBuffer(device, out.buffer, nullptr);
            out.buffer = VK_NULL_HANDLE;
            return false;
        }
        if (vkBindBufferMemory(device, out.buffer, out.memory, 0) != VK_SUCCESS) {
            vkFreeMemory(device, out.memory, nullptr);
            vkDestroyBuffer(device, out.buffer, nullptr);
            out = {};
            return false;
        }
        if (vkMapMemory(device, out.memory, 0, mr.size, 0, &out.mapped) != VK_SUCCESS) {
            out.mapped = nullptr;
            vkFreeMemory(device, out.memory, nullptr);
            vkDestroyBuffer(device, out.buffer, nullptr);
            out = {};
            return false;
        }
        out.size = bci.size;
        out.allocSize = mr.size;
        return true;
    }

    bool flushBuffer(const BufferAlloc& b) const {
        if (!b.memory || !b.mapped) return false;
        if (b.coherent) return true;
        VkMappedMemoryRange rng{};
        rng.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        rng.memory = b.memory;
        rng.offset = 0;
        VkDeviceSize aligned = ((b.size + nonCoherentAtomSize - 1) / nonCoherentAtomSize) * nonCoherentAtomSize;
        rng.size = std::min(aligned, b.allocSize);
        return vkFlushMappedMemoryRanges(device, 1, &rng) == VK_SUCCESS;
    }

    bool invalidateBuffer(const BufferAlloc& b) const {
        if (!b.memory || !b.mapped) return false;
        if (b.coherent) return true;
        VkMappedMemoryRange rng{};
        rng.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        rng.memory = b.memory;
        rng.offset = 0;
        VkDeviceSize aligned = ((b.size + nonCoherentAtomSize - 1) / nonCoherentAtomSize) * nonCoherentAtomSize;
        rng.size = std::min(aligned, b.allocSize);
        return vkInvalidateMappedMemoryRanges(device, 1, &rng) == VK_SUCCESS;
    }

    void destroyBuffer(BufferAlloc& b) {
        if (!device) return;
        if (b.mapped && b.memory) vkUnmapMemory(device, b.memory);
        if (b.buffer) vkDestroyBuffer(device, b.buffer, nullptr);
        if (b.memory) vkFreeMemory(device, b.memory, nullptr);
        b = {};
    }

    bool dispatchKernel(const std::vector<GpuBasisShell>& shells,
                        const std::vector<GpuPrimitive>& prims,
                        const std::vector<float>& weights,
                        float* outHostFloats,
                        size_t outFloatCount,
                        const GridPushConstants& pc,
                        uint32_t groupX,
                        uint32_t groupY,
                        uint32_t groupZ,
                        ComputeTelemetry& telem) {
        if (!ready || outFloatCount == 0) return false;
        const auto t0 = std::chrono::steady_clock::now();

        BufferAlloc bShells, bPrims, bWeights, bOut;
        auto cleanup = [&]() {
            destroyBuffer(bOut);
            destroyBuffer(bWeights);
            destroyBuffer(bPrims);
            destroyBuffer(bShells);
        };

        const VkDeviceSize szShells = std::max<size_t>(1, shells.size()) * sizeof(GpuBasisShell);
        const VkDeviceSize szPrims = std::max<size_t>(1, prims.size()) * sizeof(GpuPrimitive);
        const VkDeviceSize szWeights = std::max<size_t>(1, weights.size()) * sizeof(float);
        const VkDeviceSize szOut = outFloatCount * sizeof(float);

        if (szShells > maxStorageBufferRange || szPrims > maxStorageBufferRange ||
            szWeights > maxStorageBufferRange || szOut > maxStorageBufferRange) {
            return false;
        }

        if (!createHostBuffer(szShells, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, bShells) ||
            !createHostBuffer(szPrims, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, bPrims) ||
            !createHostBuffer(szWeights, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, bWeights) ||
            !createHostBuffer(szOut, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, bOut)) {
            cleanup();
            return false;
        }

        if (!shells.empty()) std::memcpy(bShells.mapped, shells.data(), shells.size() * sizeof(GpuBasisShell));
        else std::memset(bShells.mapped, 0, szShells);
        if (!prims.empty()) std::memcpy(bPrims.mapped, prims.data(), prims.size() * sizeof(GpuPrimitive));
        else std::memset(bPrims.mapped, 0, szPrims);
        if (!weights.empty()) std::memcpy(bWeights.mapped, weights.data(), weights.size() * sizeof(float));
        else std::memset(bWeights.mapped, 0, szWeights);

        // Fill output buffer with sentinel magic value (-1.234567e9f) BEFORE dispatch to prove hardware overwrite!
        constexpr float kSentinel = -1.234567e9f;
        float* outMapped = static_cast<float*>(bOut.mapped);
        std::fill(outMapped, outMapped + outFloatCount, kSentinel);

        if (!flushBuffer(bShells) || !flushBuffer(bPrims) || !flushBuffer(bWeights) || !flushBuffer(bOut)) {
            cleanup();
            return false;
        }

        VkDescriptorPoolSize poolSz{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4};
        VkDescriptorPoolCreateInfo dpci{};
        dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        dpci.maxSets = 1;
        dpci.poolSizeCount = 1;
        dpci.pPoolSizes = &poolSz;
        VkDescriptorPool descPool = VK_NULL_HANDLE;
        if (vkCreateDescriptorPool(device, &dpci, nullptr, &descPool) != VK_SUCCESS) {
            descPool = VK_NULL_HANDLE;
            cleanup();
            return false;
        }

        VkDescriptorSetAllocateInfo dsai{};
        dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        dsai.descriptorPool = descPool;
        dsai.descriptorSetCount = 1;
        dsai.pSetLayouts = &descLayout;
        VkDescriptorSet descSet = VK_NULL_HANDLE;
        if (vkAllocateDescriptorSets(device, &dsai, &descSet) != VK_SUCCESS) {
            descSet = VK_NULL_HANDLE;
            vkDestroyDescriptorPool(device, descPool, nullptr);
            cleanup();
            return false;
        }

        VkDescriptorBufferInfo dbis[4] = {
            {bShells.buffer,  0, bShells.size},
            {bPrims.buffer,   0, bPrims.size},
            {bWeights.buffer, 0, bWeights.size},
            {bOut.buffer,     0, bOut.size}
        };
        VkWriteDescriptorSet writes[4]{};
        for (uint32_t i = 0; i < 4; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = descSet;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo = &dbis[i];
        }
        vkUpdateDescriptorSets(device, 4, writes, 0, nullptr);

        VkCommandBufferAllocateInfo cbai{};
        cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbai.commandPool = cmdPool;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = 1;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        if (vkAllocateCommandBuffers(device, &cbai, &cmd) != VK_SUCCESS) {
            cmd = VK_NULL_HANDLE;
            vkDestroyDescriptorPool(device, descPool, nullptr);
            cleanup();
            return false;
        }

        const auto t1 = std::chrono::steady_clock::now();

        VkCommandBufferBeginInfo cbbi{};
        cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (vkBeginCommandBuffer(cmd, &cbbi) != VK_SUCCESS) {
            vkFreeCommandBuffers(device, cmdPool, 1, &cmd);
            vkDestroyDescriptorPool(device, descPool, nullptr);
            cleanup();
            return false;
        }

        // Host write -> Compute shader read/write memory barrier
        VkMemoryBarrier mbIn{};
        mbIn.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mbIn.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
        mbIn.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &mbIn, 0, nullptr, 0, nullptr);

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeLayout, 0, 1, &descSet, 0, nullptr);
        vkCmdPushConstants(cmd, pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(GridPushConstants), &pc);
        vkCmdDispatch(cmd, std::max(1u, groupX), std::max(1u, groupY), std::max(1u, groupZ));

        // Compute shader write -> Host read memory barrier (required even on Apple Silicon Unified Memory!)
        VkMemoryBarrier mbOut{};
        mbOut.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mbOut.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        mbOut.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &mbOut, 0, nullptr, 0, nullptr);

        VkResult endRes = vkEndCommandBuffer(cmd);

        VkFenceCreateInfo fci{};
        fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        VkFence fence = VK_NULL_HANDLE;
        VkResult fenceRes = (endRes == VK_SUCCESS)
            ? vkCreateFence(device, &fci, nullptr, &fence)
            : endRes;
        if (fenceRes != VK_SUCCESS) {
            fence = VK_NULL_HANDLE;
        }

        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        VkResult subRes = (fenceRes == VK_SUCCESS) ? vkQueueSubmit(queue, 1, &si, fence) : fenceRes;
        VkResult waitRes = (subRes == VK_SUCCESS)
            ? vkWaitForFences(device, 1, &fence, VK_TRUE, 30000000000ULL) // 30s safety timeout
            : subRes;

        const auto t2 = std::chrono::steady_clock::now();

        if (subRes == VK_ERROR_DEVICE_LOST || waitRes == VK_ERROR_DEVICE_LOST) {
            ready = false;
            return false;
        }
        if (subRes == VK_SUCCESS && waitRes != VK_SUCCESS) {
            // Never destroy Vulkan resources after a successful submit until queue execution is confirmed idle!
            VkResult idleRes = vkQueueWaitIdle(queue);
            if (idleRes == VK_SUCCESS) {
                waitRes = VK_SUCCESS;
            } else {
                ready = false;
                return false;
            }
        }

        bool ok = (subRes == VK_SUCCESS && waitRes == VK_SUCCESS);
        if (ok) {
            if (!invalidateBuffer(bOut)) {
                ok = false;
            } else {
                std::memcpy(outHostFloats, outMapped, szOut);
                bool overwritten = true;
                for (size_t i = 0; i < std::min<size_t>(outFloatCount, 64); ++i) {
                    if (outHostFloats[i] == kSentinel || !std::isfinite(outHostFloats[i])) {
                        overwritten = false;
                        break;
                    }
                }
                telem.sentinelOverwritten = overwritten;
                ok = overwritten;
            }
        }

        const auto t3 = std::chrono::steady_clock::now();
        if (fence) vkDestroyFence(device, fence, nullptr);
        vkFreeCommandBuffers(device, cmdPool, 1, &cmd);
        vkDestroyDescriptorPool(device, descPool, nullptr);

        telem.allocatedGpuBytes += uint64_t(bShells.allocSize + bPrims.allocSize + bWeights.allocSize + bOut.allocSize);
        telem.uploadMs += std::chrono::duration<double, std::milli>(t1 - t0).count();
        telem.computeMs += std::chrono::duration<double, std::milli>(t2 - t1).count();
        telem.readbackMs += std::chrono::duration<double, std::milli>(t3 - t2).count();
        if (ok) {
            telem.completedDispatches += 1;
            telem.processedVoxels += uint64_t(outFloatCount);
        }

        cleanup();
        return ok;
    }
};

VulkanOrbitalCompute& VulkanOrbitalCompute::instance() {
    static VulkanOrbitalCompute inst;
    return inst;
}

VulkanOrbitalCompute::VulkanOrbitalCompute() : impl_(std::make_unique<Impl>()) {}

VulkanOrbitalCompute::~VulkanOrbitalCompute() {
    shutdown();
}

void VulkanOrbitalCompute::shutdown() {
    std::lock_guard<std::mutex> lk(mtx_);
    if (!impl_ || !impl_->instance) return;
    if (impl_->device) {
        vkDeviceWaitIdle(impl_->device);
        if (impl_->pipeline) vkDestroyPipeline(impl_->device, impl_->pipeline, nullptr);
        if (impl_->pipeLayout) vkDestroyPipelineLayout(impl_->device, impl_->pipeLayout, nullptr);
        if (impl_->descLayout) vkDestroyDescriptorSetLayout(impl_->device, impl_->descLayout, nullptr);
        if (impl_->cmdPool) vkDestroyCommandPool(impl_->device, impl_->cmdPool, nullptr);
        vkDestroyDevice(impl_->device, nullptr);
    }
    vkDestroyInstance(impl_->instance, nullptr);
    *impl_ = Impl{};
}

bool VulkanOrbitalCompute::ensureInitializedLocked() {
    if (impl_->ready) return true;
    if (impl_->initAttempted) return false;
    impl_->initAttempted = true;

    // 1. Create standalone surface-free VkInstance with MoltenVK portability enumeration
    std::vector<const char*> instExts;
    VkInstanceCreateFlags instFlags = 0;
    uint32_t extCount = 0;
    if (vkEnumerateInstanceExtensionProperties(nullptr, &extCount, nullptr) == VK_SUCCESS && extCount > 0) {
        std::vector<VkExtensionProperties> exts(extCount);
        if (vkEnumerateInstanceExtensionProperties(nullptr, &extCount, exts.data()) == VK_SUCCESS) {
            for (const auto& e : exts) {
                if (std::strcmp(e.extensionName, "VK_KHR_portability_enumeration") == 0) {
                    instExts.push_back("VK_KHR_portability_enumeration");
                    instFlags |= 0x00000001u; // VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR
                } else if (std::strcmp(e.extensionName, "VK_KHR_get_physical_device_properties2") == 0) {
                    instExts.push_back("VK_KHR_get_physical_device_properties2");
                }
            }
        }
    }

    VkApplicationInfo appInfo{};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "JChemDraft 2.0 Orbital Compute";
    appInfo.applicationVersion = VK_MAKE_VERSION(2, 0, 0);
    appInfo.pEngineName = "JChemDraft-QuantumVulkan";
    appInfo.engineVersion = VK_MAKE_VERSION(2, 0, 0);
    appInfo.apiVersion = VK_API_VERSION_1_2;

    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.flags = instFlags;
    ici.pApplicationInfo = &appInfo;
    ici.enabledExtensionCount = static_cast<uint32_t>(instExts.size());
    ici.ppEnabledExtensionNames = instExts.empty() ? nullptr : instExts.data();

    VkResult res = vkCreateInstance(&ici, nullptr, &impl_->instance);
    if (res == VK_ERROR_INCOMPATIBLE_DRIVER) {
        impl_->instance = VK_NULL_HANDLE;
        appInfo.apiVersion = VK_API_VERSION_1_1;
        res = vkCreateInstance(&ici, nullptr, &impl_->instance);
    }
    if (res != VK_SUCCESS || !impl_->instance) {
        impl_->instance = VK_NULL_HANDLE;
        return false;
    }

    // 2. Pick best compute-capable physical device (prefer physical discrete/integrated GPU over CPU ICD)
    uint32_t devCount = 0;
    if (vkEnumeratePhysicalDevices(impl_->instance, &devCount, nullptr) != VK_SUCCESS || devCount == 0) {
        return false;
    }
    std::vector<VkPhysicalDevice> physDevs(devCount);
    vkEnumeratePhysicalDevices(impl_->instance, &devCount, physDevs.data());

    int bestScore = -100000;
    VkPhysicalDevice chosenPhys = VK_NULL_HANDLE;
    uint32_t chosenQFamily = 0;
    VkPhysicalDeviceProperties chosenProps{};

    for (VkPhysicalDevice pd : physDevs) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(pd, &props);
        uint32_t qfCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qfCount, nullptr);
        if (qfCount == 0) continue;
        std::vector<VkQueueFamilyProperties> qfs(qfCount);
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qfCount, qfs.data());

        int qIdx = -1;
        for (uint32_t qi = 0; qi < qfCount; ++qi) {
            if (qfs[qi].queueFlags & VK_QUEUE_COMPUTE_BIT) {
                qIdx = int(qi);
                break;
            }
        }
        if (qIdx < 0) continue;

        int score = 0;
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score += 2000;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score += 1800;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) score -= 5000;
        else score += 1000;

        if (score > bestScore) {
            bestScore = score;
            chosenPhys = pd;
            chosenQFamily = uint32_t(qIdx);
            chosenProps = props;
        }
    }
    if (!chosenPhys) return false;

    impl_->physDev = chosenPhys;
    impl_->queueFamily = chosenQFamily;
    impl_->deviceName = chosenProps.deviceName;
    impl_->vendorId = chosenProps.vendorID;
    impl_->deviceId = chosenProps.deviceID;
    impl_->isPhysicalGpu = (chosenProps.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU);
    impl_->nonCoherentAtomSize = std::max<VkDeviceSize>(1, chosenProps.limits.nonCoherentAtomSize);
    impl_->maxStorageBufferRange = std::max<VkDeviceSize>(16ULL * 1024ULL * 1024ULL,
                                                          chosenProps.limits.maxStorageBufferRange);
    vkGetPhysicalDeviceMemoryProperties(chosenPhys, &impl_->memProps);

    // 3. Enable VK_KHR_portability_subset when advertised (mandatory on macOS MoltenVK per Vulkan spec!)
    std::vector<const char*> devExts;
    uint32_t dExtCount = 0;
    if (vkEnumerateDeviceExtensionProperties(chosenPhys, nullptr, &dExtCount, nullptr) == VK_SUCCESS && dExtCount > 0) {
        std::vector<VkExtensionProperties> dexts(dExtCount);
        if (vkEnumerateDeviceExtensionProperties(chosenPhys, nullptr, &dExtCount, dexts.data()) == VK_SUCCESS) {
            for (const auto& de : dexts) {
                if (std::strcmp(de.extensionName, "VK_KHR_portability_subset") == 0) {
                    devExts.push_back("VK_KHR_portability_subset");
                    break;
                }
            }
        }
    }

    float qPrio = 1.0f;
    VkDeviceQueueCreateInfo dqci{};
    dqci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    dqci.queueFamilyIndex = chosenQFamily;
    dqci.queueCount = 1;
    dqci.pQueuePriorities = &qPrio;

    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &dqci;
    dci.enabledExtensionCount = static_cast<uint32_t>(devExts.size());
    dci.ppEnabledExtensionNames = devExts.empty() ? nullptr : devExts.data();

    if (vkCreateDevice(chosenPhys, &dci, nullptr, &impl_->device) != VK_SUCCESS || !impl_->device) {
        impl_->device = VK_NULL_HANDLE;
        return false;
    }
    vkGetDeviceQueue(impl_->device, chosenQFamily, 0, &impl_->queue);

    VkCommandPoolCreateInfo cpci{};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.queueFamilyIndex = chosenQFamily;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    if (vkCreateCommandPool(impl_->device, &cpci, nullptr, &impl_->cmdPool) != VK_SUCCESS) {
        impl_->cmdPool = VK_NULL_HANDLE;
        return false;
    }

    // 4. Create Compute Descriptor Layout (bindings 0..3 SSBOs) + Push Constants (96 bytes) + Compute Pipeline
    VkDescriptorSetLayoutBinding bindings[4]{};
    for (uint32_t i = 0; i < 4; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo dslci{};
    dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = 4;
    dslci.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(impl_->device, &dslci, nullptr, &impl_->descLayout) != VK_SUCCESS) {
        impl_->descLayout = VK_NULL_HANDLE;
        return false;
    }

    VkPushConstantRange pcr{};
    pcr.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pcr.offset = 0;
    pcr.size = sizeof(GridPushConstants);

    VkPipelineLayoutCreateInfo plci{};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &impl_->descLayout;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    if (vkCreatePipelineLayout(impl_->device, &plci, nullptr, &impl_->pipeLayout) != VK_SUCCESS) {
        impl_->pipeLayout = VK_NULL_HANDLE;
        return false;
    }

    VkShaderModuleCreateInfo smci{};
    smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smci.codeSize = sizeof(xdc::shaders::kOrbitalGridCompSpv);
    smci.pCode = xdc::shaders::kOrbitalGridCompSpv;
    VkShaderModule compModule = VK_NULL_HANDLE;
    if (vkCreateShaderModule(impl_->device, &smci, nullptr, &compModule) != VK_SUCCESS) {
        compModule = VK_NULL_HANDLE;
        return false;
    }

    VkComputePipelineCreateInfo cpInfo{};
    cpInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpInfo.stage.module = compModule;
    cpInfo.stage.pName = "main";
    cpInfo.layout = impl_->pipeLayout;

    VkResult pipeRes = vkCreateComputePipelines(impl_->device, VK_NULL_HANDLE, 1, &cpInfo, nullptr, &impl_->pipeline);
    vkDestroyShaderModule(impl_->device, compModule, nullptr);
    if (pipeRes != VK_SUCCESS || !impl_->pipeline) {
        impl_->pipeline = VK_NULL_HANDLE;
        return false;
    }

    impl_->ready = true;
    return true;
}

bool VulkanOrbitalCompute::isAvailable() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return const_cast<VulkanOrbitalCompute*>(this)->ensureInitializedLocked();
}

bool VulkanOrbitalCompute::isPhysicalHardwareGpu() const {
    std::lock_guard<std::mutex> lk(mtx_);
    if (!const_cast<VulkanOrbitalCompute*>(this)->ensureInitializedLocked()) return false;
    return impl_->isPhysicalGpu;
}

std::string VulkanOrbitalCompute::adapterName() const {
    std::lock_guard<std::mutex> lk(mtx_);
    if (!const_cast<VulkanOrbitalCompute*>(this)->ensureInitializedLocked()) return {};
    return impl_->deviceName;
}

bool VulkanOrbitalCompute::evaluateMolecularOrbitalGpu(const WavefunctionData& wfn,
                                                       int orbitalIndex,
                                                       VolumetricGrid3D& inoutGrid,
                                                       ComputeTelemetry* outTelemetry) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (!ensureInitializedLocked()) return false;
    if (orbitalIndex < 0 || size_t(orbitalIndex) >= wfn.orbitals.size()) return false;
    const auto& mo = wfn.orbitals[size_t(orbitalIndex)];
    if (int(mo.coefficients.size()) < wfn.totalBasisFunctions) return false;
    const size_t totalVoxels = inoutGrid.voxelCount();
    if (totalVoxels == 0) return false;

    // Pack CanonicalShells -> GpuBasisShell + GpuPrimitive + Cartesian weights
    std::vector<GpuBasisShell> gpuShells;
    std::vector<GpuPrimitive> gpuPrims;
    std::vector<float> gpuWeights;
    gpuShells.reserve(wfn.shells.size());

    for (const auto& sh : wfn.shells) {
        int nCart = BasisConventions::cartesianComponentCount(sh.angularMomentum);
        std::vector<double> wDouble(size_t(nCart), 0.0);
        BasisConventions::expandShellAoToCartesianWeights(
            sh, &mo.coefficients[size_t(sh.firstBasisIndex)], wDouble.data());

        double maxW = 0.0;
        for (double wv : wDouble) maxW = std::max(maxW, std::abs(wv));
        if (maxW < 1e-13) continue;

        double rCut = BasisConventions::computeShellCutoffBohr(
            sh.angularMomentum, sh.exponents, sh.radialCoeffs, maxW, 1e-8);

        uint32_t primOff = static_cast<uint32_t>(gpuPrims.size());
        for (size_t k = 0; k < sh.exponents.size(); ++k) {
            gpuPrims.push_back({{float(sh.exponents[k]), float(sh.radialCoeffs[k]), 0.0f, 0.0f}});
        }
        uint32_t wOff = static_cast<uint32_t>(gpuWeights.size());
        for (double wv : wDouble) gpuWeights.push_back(float(wv));

        GpuBasisShell gs;
        gs.centerCutoff[0] = float(sh.centerBohr.x);
        gs.centerCutoff[1] = float(sh.centerBohr.y);
        gs.centerCutoff[2] = float(sh.centerBohr.z);
        gs.centerCutoff[3] = float(rCut * rCut);
        gs.metadata[0] = static_cast<uint32_t>(sh.angularMomentum);
        gs.metadata[1] = primOff;
        gs.metadata[2] = static_cast<uint32_t>(sh.exponents.size());
        gs.metadata[3] = wOff;
        gpuShells.push_back(gs);
    }

    inoutGrid.kind = VolumetricFieldKind::MolecularOrbital;
    inoutGrid.values.assign(totalVoxels, 0.0f);

    ComputeTelemetry telem;
    telem.backend = impl_->isPhysicalGpu ? ComputeBackendKind::PhysicalVulkanGpu : ComputeBackendKind::SoftwareVulkanIcd;
    telem.adapterName = impl_->deviceName;
    telem.vendorId = impl_->vendorId;
    telem.deviceId = impl_->deviceId;
    telem.queueFamilyIndex = impl_->queueFamily;

    if (gpuShells.empty()) {
        lastTelemetry_ = telem;
        if (outTelemetry) *outTelemetry = telem;
        return false;
    }

    // Slab along X if output grid exceeds 64 MiB so even 512^3 grids run cleanly within Vulkan 1.2 SSBO limits!
    const size_t yzPlaneCount = size_t(inoutGrid.ny) * size_t(inoutGrid.nz);
    const size_t maxFloatsPerSlab = std::min<size_t>(16ULL * 1024ULL * 1024ULL,
                                                     size_t(impl_->maxStorageBufferRange / sizeof(float)));
    const int xPerSlab = std::max(1, int(maxFloatsPerSlab / std::max<size_t>(1, yzPlaneCount)));

    for (int xStart = 0; xStart < inoutGrid.nx; xStart += xPerSlab) {
        int slabNx = std::min(xPerSlab, inoutGrid.nx - xStart);
        Vec3d slabOrigin = inoutGrid.originBohr + inoutGrid.axisXBohr * double(xStart);

        GridPushConstants pc{};
        pc.origin[0] = float(slabOrigin.x);
        pc.origin[1] = float(slabOrigin.y);
        pc.origin[2] = float(slabOrigin.z);
        pc.axisX[0] = float(inoutGrid.axisXBohr.x);
        pc.axisX[1] = float(inoutGrid.axisXBohr.y);
        pc.axisX[2] = float(inoutGrid.axisXBohr.z);
        pc.axisY[0] = float(inoutGrid.axisYBohr.x);
        pc.axisY[1] = float(inoutGrid.axisYBohr.y);
        pc.axisY[2] = float(inoutGrid.axisYBohr.z);
        pc.axisZ[0] = float(inoutGrid.axisZBohr.x);
        pc.axisZ[1] = float(inoutGrid.axisZBohr.y);
        pc.axisZ[2] = float(inoutGrid.axisZBohr.z);
        pc.dimsAndMode[0] = uint32_t(slabNx);
        pc.dimsAndMode[1] = uint32_t(inoutGrid.ny);
        pc.dimsAndMode[2] = uint32_t(inoutGrid.nz);
        pc.dimsAndMode[3] = 0u; // Mode 0 = Single MO
        pc.counts[0] = static_cast<uint32_t>(gpuShells.size());

        // Workgroup size in orbital_grid.comp is 8 x 4 x 4 = 128 invocations
        uint32_t gx = (uint32_t(slabNx) + 7u) / 8u;
        uint32_t gy = (uint32_t(inoutGrid.ny) + 3u) / 4u;
        uint32_t gz = (uint32_t(inoutGrid.nz) + 3u) / 4u;

        size_t slabFloats = size_t(slabNx) * yzPlaneCount;
        float* dstPtr = &inoutGrid.values[size_t(xStart) * yzPlaneCount];
        if (!impl_->dispatchKernel(gpuShells, gpuPrims, gpuWeights, dstPtr, slabFloats, pc, gx, gy, gz, telem)) {
            return false;
        }
    }

    lastTelemetry_ = telem;
    if (outTelemetry) *outTelemetry = telem;
    return true;
}

bool VulkanOrbitalCompute::evaluateElectronDensityGpu(const WavefunctionData& wfn,
                                                      bool spinDensityDifference,
                                                      VolumetricGrid3D& inoutGrid,
                                                      ComputeTelemetry* outTelemetry) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (!ensureInitializedLocked()) return false;
    const size_t totalVoxels = inoutGrid.voxelCount();
    if (totalVoxels == 0 || wfn.shells.empty()) return false;

    std::vector<const MolecularOrbital*> activeMos;
    std::vector<float> signedOcc;
    for (const auto& mo : wfn.orbitals) {
        if (std::abs(mo.occupancy) <= 1e-8 || int(mo.coefficients.size()) < wfn.totalBasisFunctions) continue;
        double occ = mo.occupancy;
        if (spinDensityDifference) {
            if (!wfn.isUnrestricted && occ >= 1.999) continue;
            if (mo.spin == SpinChannel::Beta) occ = -occ;
        }
        activeMos.push_back(&mo);
        signedOcc.push_back(float(occ));
    }

    inoutGrid.kind = spinDensityDifference ? VolumetricFieldKind::SpinDensity : VolumetricFieldKind::TotalElectronDensity;
    inoutGrid.values.assign(totalVoxels, 0.0f);

    ComputeTelemetry telem;
    telem.backend = impl_->isPhysicalGpu ? ComputeBackendKind::PhysicalVulkanGpu : ComputeBackendKind::SoftwareVulkanIcd;
    telem.adapterName = impl_->deviceName;
    telem.vendorId = impl_->vendorId;
    telem.deviceId = impl_->deviceId;
    telem.queueFamilyIndex = impl_->queueFamily;

    if (activeMos.empty()) {
        lastTelemetry_ = telem;
        if (outTelemetry) *outTelemetry = telem;
        return false;
    }

    std::vector<GpuBasisShell> gpuShells;
    std::vector<GpuPrimitive> gpuPrims;
    uint32_t cartStride = 0;
    for (const auto& sh : wfn.shells) {
        int nCart = BasisConventions::cartesianComponentCount(sh.angularMomentum);
        uint32_t primOff = static_cast<uint32_t>(gpuPrims.size());
        for (size_t k = 0; k < sh.exponents.size(); ++k) {
            gpuPrims.push_back({{float(sh.exponents[k]), float(sh.radialCoeffs[k]), 0.0f, 0.0f}});
        }
        GpuBasisShell gs;
        gs.centerCutoff[0] = float(sh.centerBohr.x);
        gs.centerCutoff[1] = float(sh.centerBohr.y);
        gs.centerCutoff[2] = float(sh.centerBohr.z);
        gs.centerCutoff[3] = 0.0f; // Filled below from max MO weight across activeMos!
        gs.metadata[0] = static_cast<uint32_t>(sh.angularMomentum);
        gs.metadata[1] = primOff;
        gs.metadata[2] = static_cast<uint32_t>(sh.exponents.size());
        gs.metadata[3] = cartStride;
        gpuShells.push_back(gs);
        cartStride += uint32_t(nCart);
    }

    const size_t nM = activeMos.size();
    std::vector<float> gpuWeights(nM * size_t(cartStride) + nM, 0.0f);
    for (size_t s = 0; s < wfn.shells.size(); ++s) {
        const auto& sh = wfn.shells[s];
        int nCart = BasisConventions::cartesianComponentCount(sh.angularMomentum);
        std::vector<double> wDouble(size_t(nCart), 0.0);
        double maxW = 0.0;
        for (size_t m = 0; m < nM; ++m) {
            BasisConventions::expandShellAoToCartesianWeights(
                sh, &activeMos[m]->coefficients[size_t(sh.firstBasisIndex)], wDouble.data());
            size_t dstBase = m * size_t(cartStride) + size_t(gpuShells[s].metadata[3]);
            for (int c = 0; c < nCart; ++c) {
                gpuWeights[dstBase + size_t(c)] = float(wDouble[size_t(c)]);
                maxW = std::max(maxW, std::abs(wDouble[size_t(c)]));
            }
        }
        double rCut = BasisConventions::computeShellCutoffBohr(sh.angularMomentum, sh.exponents, sh.radialCoeffs, maxW, 1e-8);
        gpuShells[s].centerCutoff[3] = float(rCut * rCut);
    }
    for (size_t m = 0; m < nM; ++m) {
        gpuWeights[nM * size_t(cartStride) + m] = signedOcc[m];
    }

    const size_t yzPlaneCount = size_t(inoutGrid.ny) * size_t(inoutGrid.nz);
    const size_t maxFloatsPerSlab = std::min<size_t>(16ULL * 1024ULL * 1024ULL,
                                                     size_t(impl_->maxStorageBufferRange / sizeof(float)));
    const int xPerSlab = std::max(1, int(maxFloatsPerSlab / std::max<size_t>(1, yzPlaneCount)));

    for (int xStart = 0; xStart < inoutGrid.nx; xStart += xPerSlab) {
        int slabNx = std::min(xPerSlab, inoutGrid.nx - xStart);
        Vec3d slabOrigin = inoutGrid.originBohr + inoutGrid.axisXBohr * double(xStart);

        GridPushConstants pc{};
        pc.origin[0] = float(slabOrigin.x);
        pc.origin[1] = float(slabOrigin.y);
        pc.origin[2] = float(slabOrigin.z);
        pc.axisX[0] = float(inoutGrid.axisXBohr.x);
        pc.axisX[1] = float(inoutGrid.axisXBohr.y);
        pc.axisX[2] = float(inoutGrid.axisXBohr.z);
        pc.axisY[0] = float(inoutGrid.axisYBohr.x);
        pc.axisY[1] = float(inoutGrid.axisYBohr.y);
        pc.axisY[2] = float(inoutGrid.axisYBohr.z);
        pc.axisZ[0] = float(inoutGrid.axisZBohr.x);
        pc.axisZ[1] = float(inoutGrid.axisZBohr.y);
        pc.axisZ[2] = float(inoutGrid.axisZBohr.z);
        pc.dimsAndMode[0] = uint32_t(slabNx);
        pc.dimsAndMode[1] = uint32_t(inoutGrid.ny);
        pc.dimsAndMode[2] = uint32_t(inoutGrid.nz);
        pc.dimsAndMode[3] = 1u; // Mode 1 = Batched Electron / Spin Density
        pc.counts[0] = static_cast<uint32_t>(gpuShells.size());
        pc.counts[1] = static_cast<uint32_t>(nM);
        pc.counts[2] = cartStride;

        uint32_t gx = (uint32_t(slabNx) + 7u) / 8u;
        uint32_t gy = (uint32_t(inoutGrid.ny) + 3u) / 4u;
        uint32_t gz = (uint32_t(inoutGrid.nz) + 3u) / 4u;

        size_t slabFloats = size_t(slabNx) * yzPlaneCount;
        float* dstPtr = &inoutGrid.values[size_t(xStart) * yzPlaneCount];
        if (!impl_->dispatchKernel(gpuShells, gpuPrims, gpuWeights, dstPtr, slabFloats, pc, gx, gy, gz, telem)) {
            return false;
        }
    }

    lastTelemetry_ = telem;
    if (outTelemetry) *outTelemetry = telem;
    return true;
}

bool VulkanOrbitalCompute::evaluateWavefunctionCoulombEspGpu(
    const WavefunctionData& wfn,
    const VolumetricGrid3D& wfnSpaceDensityGrid,
    const std::vector<SurfaceVertex3D>& displayVertices,
    std::vector<float>& outPotentialsAu,
    ComputeTelemetry* outTelemetry) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (!ensureInitializedLocked()) return false;
    outPotentialsAu.assign(displayVertices.size(), 0.0f);
    if (displayVertices.empty() || wfn.nuclearCoordsBohr.empty()) return false;

    std::vector<GpuBasisShell> gpuAtoms(wfn.nuclearCoordsBohr.size());
    for (size_t a = 0; a < wfn.nuclearCoordsBohr.size(); ++a) {
        double ze = (a < wfn.effectiveNuclearCharges.size() && wfn.effectiveNuclearCharges[a] >= 0.0)
            ? wfn.effectiveNuclearCharges[a]
            : double(wfn.atomicNumbers[a]);
        gpuAtoms[a].centerCutoff[0] = float(wfn.nuclearCoordsBohr[a].x);
        gpuAtoms[a].centerCutoff[1] = float(wfn.nuclearCoordsBohr[a].y);
        gpuAtoms[a].centerCutoff[2] = float(wfn.nuclearCoordsBohr[a].z);
        gpuAtoms[a].centerCutoff[3] = float(ze);
    }

    float rEqBohr = 0.1f;
    std::vector<OrbitalCpuEvaluator::EspChargeSampleBohr> refinedSamples;
    if (!OrbitalCpuEvaluator::buildRefinedEspChargeCloudBohr(wfn, wfnSpaceDensityGrid, refinedSamples, &rEqBohr, nullptr) ||
        refinedSamples.empty()) {
        outPotentialsAu.clear();
        return false;
    }

    std::vector<GpuPrimitive> gpuChargeVoxels;
    gpuChargeVoxels.reserve(refinedSamples.size());
    for (const auto& qs : refinedSamples) {
        gpuChargeVoxels.push_back({{qs.x, qs.y, qs.z, qs.qElec}});
    }

    const bool hasAlign = wfn.attachment.attached && wfn.attachment.alignment.valid;
    const uint32_t rEqOffset = static_cast<uint32_t>(displayVertices.size() * 3u);
    std::vector<float> vertCoordsAndRadiiBohr(size_t(rEqOffset) + refinedSamples.size());
    for (size_t i = 0; i < displayVertices.size(); ++i) {
        const Vec3& vp = displayVertices[i].posAngstrom;
        Vec3d dispAng{double(vp.x), double(vp.y), double(vp.z)};
        Vec3d wfnBohr = (hasAlign ? wfn.attachment.alignment.inverseToSource(dispAng) : dispAng) * kAngstromToBohr;
        vertCoordsAndRadiiBohr[i * 3u + 0u] = float(wfnBohr.x);
        vertCoordsAndRadiiBohr[i * 3u + 1u] = float(wfnBohr.y);
        vertCoordsAndRadiiBohr[i * 3u + 2u] = float(wfnBohr.z);
    }
    for (size_t s = 0; s < refinedSamples.size(); ++s) {
        vertCoordsAndRadiiBohr[size_t(rEqOffset) + s] = refinedSamples[s].rEqBohr;
    }

    ComputeTelemetry telem;
    telem.backend = impl_->isPhysicalGpu ? ComputeBackendKind::PhysicalVulkanGpu : ComputeBackendKind::SoftwareVulkanIcd;
    telem.adapterName = impl_->deviceName;
    telem.vendorId = impl_->vendorId;
    telem.deviceId = impl_->deviceId;
    telem.queueFamilyIndex = impl_->queueFamily;

    GridPushConstants pc{};
    pc.origin[3] = rEqBohr;
    pc.dimsAndMode[0] = static_cast<uint32_t>(displayVertices.size());
    pc.dimsAndMode[3] = 2u; // Mode 2 = Wavefunction Coulomb ESP at surface vertices
    pc.counts[0] = static_cast<uint32_t>(gpuAtoms.size());
    pc.counts[1] = static_cast<uint32_t>(gpuChargeVoxels.size());
    pc.counts[3] = rEqOffset;

    // 2D dispatch grid using all 128 threads (8x4x4) per workgroup
    uint32_t totalGroups = (static_cast<uint32_t>(displayVertices.size()) + 127u) / 128u;
    uint32_t gx = std::min<uint32_t>(32768u, std::max(1u, totalGroups));
    uint32_t gy = (totalGroups + gx - 1u) / gx;

    if (!impl_->dispatchKernel(gpuAtoms, gpuChargeVoxels, vertCoordsAndRadiiBohr,
                               outPotentialsAu.data(), outPotentialsAu.size(), pc, gx, gy, 1u, telem)) {
        return false;
    }

    lastTelemetry_ = telem;
    if (outTelemetry) *outTelemetry = telem;
    return true;
}

} // namespace xdc::gpu3d

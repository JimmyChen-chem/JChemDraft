// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VulkanChemWindow.hpp"
#include "generated_shaders.hpp"

#include <QCoreApplication>
#include <QLineF>
#include <QNativeGestureEvent>
#include <QVulkanDeviceFunctions>
#include <QVulkanFunctions>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace xdc {

namespace {

// Fast exact conversion from 16-bit UNORM [0..65535] -> IEEE-754 binary16 half-float [0.0..1.0]
// Used automatically if a Vulkan driver does not support linear filtering on VK_FORMAT_R16_UNORM.
uint16_t unorm16ToHalfFloat(uint16_t u) noexcept {
    if (u == 0) return 0x0000u;
    if (u == 65535u) return 0x3C00u; // 1.0h
    float f = static_cast<float>(u) * (1.0f / 65535.0f);
    uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(uint32_t));
    uint32_t sign = (bits >> 16) & 0x8000u;
    int32_t exp = static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = bits & 0x007FFFFFu;
    if (exp <= 0) {
        if (exp < -10) return static_cast<uint16_t>(sign);
        mant = (mant | 0x00800000u) >> (1 - exp);
        return static_cast<uint16_t>(sign | ((mant + 0x00001000u) >> 13));
    }
    if (exp >= 31) return static_cast<uint16_t>(sign | 0x7C00u);
    return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10) | ((mant + 0x00001000u) >> 13));
}

const char* defaultCanvasFontFamily() {
#if defined(__APPLE__)
    return "Helvetica Neue";
#elif defined(_WIN32)
    return "Arial";
#else
    return "Arial";
#endif
}

} // namespace

class VulkanChemRenderer : public QVulkanWindowRenderer {
public:
    explicit VulkanChemRenderer(VulkanChemWindow* win) : win_(win) {}

    void initResources() override {
        VkDevice dev = win_->device();
        df_ = win_->vulkanInstance()->deviceFunctions(dev);
        vf_ = win_->vulkanInstance()->functions();

        const VkPhysicalDeviceLimits& limits = win_->physicalDeviceProperties()->limits;
        nonCoherentAtomSize_ = std::max<VkDeviceSize>(1, limits.nonCoherentAtomSize);

        // Inspect active physical device for Apple Silicon Unified Zero-Copy vs Discrete VRAM DMA strategy
        adapterInfo_ = VulkanDeviceSelector::inspectPhysicalDevice(
            win_->physicalDevice(), 0, win_->vulkanInstance()->vkInstance());

        // Automatically scale internal GPU memory pool ceiling to hardware capacity (>= 2 GiB or half of
        // device-local heap on 64-bit, keeping initial per-frame allocation lean at 512 KiB) while staying
        // conservative on 32-bit x86 address space if ever built for 32-bit Win32.
        if (!win_->hasExplicitVramCap_) {
            if constexpr (sizeof(void*) == 4) {
                if (adapterInfo_.deviceLocalBytes > 0) {
                    win_->vramBudgetCapBytes_ = std::clamp<uint64_t>(
                        adapterInfo_.deviceLocalBytes / 4ULL,
                        128ULL * 1024ULL * 1024ULL,
                        256ULL * 1024ULL * 1024ULL);
                }
            } else {
                constexpr uint64_t kMin64Cap = 2048ULL * 1024ULL * 1024ULL; // 2 GiB (> 33.5M 64-byte primitives)
                win_->vramBudgetCapBytes_ = std::max<uint64_t>(kMin64Cap, adapterInfo_.deviceLocalBytes / 2ULL);
            }
        }

#if defined(__APPLE__)
        win_->telemetry_.activeBackendName = "Vulkan SDF (MoltenVK · Unified Memory)";
#else
        win_->telemetry_.activeBackendName = (adapterInfo_.recommendedStrategy == GpuMemoryStrategy::UnifiedZeroCopy)
            ? "Vulkan SDF (Unified Zero-Copy)"
            : "Vulkan SDF (Dedicated VRAM)";
#endif
        win_->telemetry_.adapterName = adapterInfo_.deviceName;
        win_->telemetry_.memoryStrategy = adapterInfo_.recommendedStrategy;
        win_->telemetry_.vramBudgetCapBytes = win_->vramBudgetCapBytes_;

        if (!win_->glyphAtlas_.isBuilt()) {
            win_->glyphAtlas_.build(defaultCanvasFontFamily());
        }

        createUniformBuffers();
        createAtlasTexture();
        uploadFullAtlasImmediate();
        createDescriptors();
        createGraphicsPipeline();

        // Start lean: 512 KB initial instance buffer per concurrent frame (~8,192 instances)
        // Grows dynamically on demand up to `vramBudgetCapBytes_`!
        const int frames = std::max(1, win_->concurrentFrameCount());
        instanceBuffers_.resize(size_t(frames));
        atlasStageSlots_.resize(size_t(frames));
        for (int i = 0; i < frames; ++i) {
            ensureInstanceBufferCapacity(size_t(i), 8192);
        }
        updateAllocatedTelemetry();
    }

    void initSwapChainResources() override {}
    void releaseSwapChainResources() override {}

    void releaseResources() override {
        VkDevice dev = win_->device();
        if (!df_) return;
        df_->vkDeviceWaitIdle(dev);

        for (auto& ib : instanceBuffers_) {
            destroyInstanceBuffer(ib);
        }
        instanceBuffers_.clear();

        for (auto& st : atlasStageSlots_) {
            destroyStagingSlot(st);
        }
        atlasStageSlots_.clear();

        if (pipeline_ != VK_NULL_HANDLE) { df_->vkDestroyPipeline(dev, pipeline_, nullptr); pipeline_ = VK_NULL_HANDLE; }
        if (pipelineLayout_ != VK_NULL_HANDLE) { df_->vkDestroyPipelineLayout(dev, pipelineLayout_, nullptr); pipelineLayout_ = VK_NULL_HANDLE; }
        if (descPool_ != VK_NULL_HANDLE) { df_->vkDestroyDescriptorPool(dev, descPool_, nullptr); descPool_ = VK_NULL_HANDLE; }
        if (descSetLayout_ != VK_NULL_HANDLE) { df_->vkDestroyDescriptorSetLayout(dev, descSetLayout_, nullptr); descSetLayout_ = VK_NULL_HANDLE; }

        if (atlasSampler_ != VK_NULL_HANDLE) { df_->vkDestroySampler(dev, atlasSampler_, nullptr); atlasSampler_ = VK_NULL_HANDLE; }
        if (atlasView_ != VK_NULL_HANDLE) { df_->vkDestroyImageView(dev, atlasView_, nullptr); atlasView_ = VK_NULL_HANDLE; }
        if (atlasImage_ != VK_NULL_HANDLE) { df_->vkDestroyImage(dev, atlasImage_, nullptr); atlasImage_ = VK_NULL_HANDLE; }
        if (atlasMem_ != VK_NULL_HANDLE) { df_->vkFreeMemory(dev, atlasMem_, nullptr); atlasMem_ = VK_NULL_HANDLE; }
        atlasInitializedOnGpu_ = false;

        if (uboBuffer_ != VK_NULL_HANDLE) {
            if (uboMapped_) { df_->vkUnmapMemory(dev, uboMem_); uboMapped_ = nullptr; }
            df_->vkDestroyBuffer(dev, uboBuffer_, nullptr);
            uboBuffer_ = VK_NULL_HANDLE;
        }
        if (uboMem_ != VK_NULL_HANDLE) { df_->vkFreeMemory(dev, uboMem_, nullptr); uboMem_ = VK_NULL_HANDLE; }
    }

    void startNextFrame() override {
        const QSize swapSz = win_->swapChainImageSize();
        // On Windows (Win32), minimizing a window shrinks swapChainImageSize() to 0x0:
        // acknowledge frameReady() and skip 0x0 render passes cleanly.
        if (swapSz.width() <= 0 || swapSz.height() <= 0) {
            win_->frameReady();
            return;
        }

        const int frameIdx = win_->currentFrame();
        const float dpr = std::max(0.5f, float(win_->devicePixelRatio()));
        const size_t perFrameCapBytes = maxInstanceBytesPerFrame();

        CameraUBO ubo{};
        ubo.viewportW = float(swapSz.width());
        ubo.viewportH = float(swapSz.height());
        ubo.yFlip = 1.0f;

        frameInstances_.clear();
        uint32_t culled = 0;
        if (win_->frameBuildCb_) {
            QSize logicalSz(
                std::max(1, int(std::round(float(swapSz.width()) / dpr))),
                std::max(1, int(std::round(float(swapSz.height()) / dpr))));
            win_->frameBuildCb_(logicalSz, dpr, perFrameCapBytes, win_->glyphAtlas_, ubo, frameInstances_, culled);
            ubo.viewportW = float(swapSz.width());
            ubo.viewportH = float(swapSz.height());
            ubo.pixelsPerPt *= dpr;
            ubo.ptPerPixel = 1.0f / std::max(0.001f, ubo.pixelsPerPt);
        }

        // Write per-frame CameraUBO
        if (uboMapped_) {
            VkDeviceSize uboOff = static_cast<VkDeviceSize>(frameIdx) * uboStride_;
            std::memcpy(uboMapped_ + uboOff, &ubo, sizeof(CameraUBO));
            if (!uboCoherent_) {
                flushMappedRange(uboMem_, uboOff, sizeof(CameraUBO), uboAllocSize_);
            }
        }

        VkCommandBuffer cmd = win_->currentCommandBuffer();

        // Incremental dirty-row glyph atlas upload directly on `cmd` BEFORE renderPass (zero deviceWaitIdle hitches!)
        if (win_->atlasUploadDirty_) {
            df_->vkDeviceWaitIdle(win_->device());
            uploadFullAtlasImmediate();
            win_->atlasUploadDirty_ = false;
        } else {
            int dirtyMinY = 0, dirtyHeight = 0;
            if (win_->glyphAtlas_.consumeDirtyRowSpan(dirtyMinY, dirtyHeight)) {
                if (!atlasInitializedOnGpu_) {
                    df_->vkDeviceWaitIdle(win_->device());
                    uploadFullAtlasImmediate();
                } else {
                    recordIncrementalAtlasUpload(cmd, size_t(frameIdx), dirtyMinY, dirtyHeight);
                }
            }
        }

        // Upload SDF instance stream:
        // - UnifiedZeroCopy (Apple Silicon M1/M2/M3/M4, Integrated APU): direct zero-copy write into Unified Memory!
        // - DiscreteBoundedStream (Windows/Linux NVIDIA/AMD dGPU): write into persistent host staging + DMA vkCmdCopyBuffer into GDDR6 VRAM!
        size_t instCount = frameInstances_.size();
        if (instCount > 0) {
            ensureInstanceBufferCapacity(size_t(frameIdx), instCount);
            auto& ib = instanceBuffers_[size_t(frameIdx)];
            size_t maxFit = ib.capacityBytes / sizeof(SdfInstance);
            instCount = std::min(instCount, maxFit);
            const size_t copyBytes = instCount * sizeof(SdfInstance);
            if (ib.mappedPtr && copyBytes > 0 && ib.gpuBuffer != VK_NULL_HANDLE) {
                std::memcpy(ib.mappedPtr, frameInstances_.data(), copyBytes);
                if (!ib.hostCoherent) {
                    VkDeviceMemory flushMem = ib.usesStagingCopy ? ib.uploadMemory : ib.gpuMemory;
                    VkDeviceSize flushCap = ib.usesStagingCopy ? ib.uploadAllocSize : ib.gpuAllocSize;
                    flushMappedRange(flushMem, 0, copyBytes, flushCap);
                }
                if (ib.usesStagingCopy && ib.uploadBuffer != VK_NULL_HANDLE) {
                    VkBufferCopy region{};
                    region.srcOffset = 0;
                    region.dstOffset = 0;
                    region.size = copyBytes;
                    df_->vkCmdCopyBuffer(cmd, ib.uploadBuffer, ib.gpuBuffer, 1, &region);

                    VkBufferMemoryBarrier vbBarrier{};
                    vbBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
                    vbBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                    vbBarrier.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
                    vbBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    vbBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    vbBarrier.buffer = ib.gpuBuffer;
                    vbBarrier.offset = 0;
                    vbBarrier.size = copyBytes;
                    df_->vkCmdPipelineBarrier(cmd,
                                              VK_PIPELINE_STAGE_TRANSFER_BIT,
                                              VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
                                              0, 0, nullptr, 1, &vbBarrier, 0, nullptr);
                }
            } else {
                instCount = 0;
            }
        }

        // Modern cool light desk background (#EEF2F7) matching clean scientific UI chrome
        VkClearColorValue clearCol = {{0.933f, 0.949f, 0.969f, 1.0f}};
        VkClearDepthStencilValue clearDS = {1.0f, 0};
        VkClearValue clearValues[2]{};
        clearValues[0].color = clearCol;
        clearValues[1].depthStencil = clearDS;

        VkRenderPassBeginInfo rpBegin{};
        rpBegin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpBegin.renderPass = win_->defaultRenderPass();
        rpBegin.framebuffer = win_->currentFramebuffer();
        rpBegin.renderArea.extent.width = uint32_t(swapSz.width());
        rpBegin.renderArea.extent.height = uint32_t(swapSz.height());
        rpBegin.clearValueCount = 2;
        rpBegin.pClearValues = clearValues;

        df_->vkCmdBeginRenderPass(cmd, &rpBegin, VK_SUBPASS_CONTENTS_INLINE);

        VkViewport vp{};
        vp.x = 0.0f;
        vp.y = 0.0f;
        vp.width = float(swapSz.width());
        vp.height = float(swapSz.height());
        vp.minDepth = 0.0f;
        vp.maxDepth = 1.0f;
        df_->vkCmdSetViewport(cmd, 0, 1, &vp);

        VkRect2D scissor{};
        scissor.extent.width = uint32_t(swapSz.width());
        scissor.extent.height = uint32_t(swapSz.height());
        df_->vkCmdSetScissor(cmd, 0, 1, &scissor);

        if (instCount > 0 && pipeline_ != VK_NULL_HANDLE) {
            df_->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
            df_->vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                                         0, 1, &descSets_[size_t(frameIdx)], 0, nullptr);
            VkDeviceSize vbOffset = 0;
            df_->vkCmdBindVertexBuffers(cmd, 0, 1, &instanceBuffers_[size_t(frameIdx)].gpuBuffer, &vbOffset);
            df_->vkCmdDraw(cmd, 6, static_cast<uint32_t>(instCount), 0, 0);
        }

        df_->vkCmdEndRenderPass(cmd);
        win_->frameReady();

        win_->telemetry_.vramBudgetCapBytes = win_->vramBudgetCapBytes_;
        win_->telemetry_.visibleInstances = static_cast<uint32_t>(instCount);
        win_->telemetry_.culledInstances = culled;
        updateAllocatedTelemetry();
        emit win_->telemetryUpdated(win_->telemetry_);
    }

private:
    struct InstanceRingSlot {
        VkBuffer gpuBuffer = VK_NULL_HANDLE;
        VkDeviceMemory gpuMemory = VK_NULL_HANDLE;
        VkDeviceSize gpuAllocSize = 0;
        VkBuffer uploadBuffer = VK_NULL_HANDLE;
        VkDeviceMemory uploadMemory = VK_NULL_HANDLE;
        VkDeviceSize uploadAllocSize = 0;
        uint8_t* mappedPtr = nullptr;
        size_t capacityBytes = 0;
        bool usesStagingCopy = false;
        bool hostCoherent = true;
    };

    struct StagingSlot {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize allocSize = 0;
        uint8_t* mappedPtr = nullptr;
        size_t capacityBytes = 0;
        bool hostCoherent = true;
    };

    bool findMemoryType(uint32_t typeBits,
                        VkMemoryPropertyFlags preferred,
                        VkMemoryPropertyFlags fallback,
                        uint32_t& outIndex,
                        VkMemoryPropertyFlags* outFlags = nullptr) {
        VkPhysicalDeviceMemoryProperties mp{};
        vf_->vkGetPhysicalDeviceMemoryProperties(win_->physicalDevice(), &mp);
        for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
            if ((typeBits & (1u << i)) && ((mp.memoryTypes[i].propertyFlags & preferred) == preferred)) {
                outIndex = i;
                if (outFlags) *outFlags = mp.memoryTypes[i].propertyFlags;
                return true;
            }
        }
        for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
            if ((typeBits & (1u << i)) && ((mp.memoryTypes[i].propertyFlags & fallback) == fallback)) {
                outIndex = i;
                if (outFlags) *outFlags = mp.memoryTypes[i].propertyFlags;
                return true;
            }
        }
        for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
            if (typeBits & (1u << i)) {
                outIndex = i;
                if (outFlags) *outFlags = mp.memoryTypes[i].propertyFlags;
                return true;
            }
        }
        return false;
    }

    void flushMappedRange(VkDeviceMemory mem, VkDeviceSize offset, VkDeviceSize size, VkDeviceSize totalAllocSize) {
        if (mem == VK_NULL_HANDLE || size == 0) return;
        VkDeviceSize alignedOffset = (offset / nonCoherentAtomSize_) * nonCoherentAtomSize_;
        VkDeviceSize end = offset + size;
        VkDeviceSize alignedEnd = ((end + nonCoherentAtomSize_ - 1) / nonCoherentAtomSize_) * nonCoherentAtomSize_;
        if (totalAllocSize > 0 && alignedEnd > totalAllocSize) alignedEnd = totalAllocSize;
        if (alignedEnd <= alignedOffset) return;

        VkMappedMemoryRange range{};
        range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        range.memory = mem;
        range.offset = alignedOffset;
        range.size = alignedEnd - alignedOffset;
        df_->vkFlushMappedMemoryRanges(win_->device(), 1, &range);
    }

    size_t maxInstanceBytesPerFrame() const {
        const size_t frames = std::max<size_t>(1, instanceBuffers_.empty() ? size_t(win_->concurrentFrameCount()) : instanceBuffers_.size());
        const uint64_t atlasOverhead = atlasAllocBytes_ + uboTotalBytes_;
        const uint64_t availPool = (win_->vramBudgetCapBytes_ > atlasOverhead + 524288ULL)
            ? (win_->vramBudgetCapBytes_ - atlasOverhead)
            : 524288ULL;
        return static_cast<size_t>(availPool / frames);
    }

    void destroyInstanceBuffer(InstanceRingSlot& slot) {
        VkDevice dev = win_->device();
        if (slot.uploadBuffer != VK_NULL_HANDLE) {
            if (slot.mappedPtr && slot.usesStagingCopy) {
                df_->vkUnmapMemory(dev, slot.uploadMemory);
                slot.mappedPtr = nullptr;
            }
            df_->vkDestroyBuffer(dev, slot.uploadBuffer, nullptr);
            slot.uploadBuffer = VK_NULL_HANDLE;
        }
        if (slot.uploadMemory != VK_NULL_HANDLE) {
            df_->vkFreeMemory(dev, slot.uploadMemory, nullptr);
            slot.uploadMemory = VK_NULL_HANDLE;
        }
        if (slot.gpuBuffer != VK_NULL_HANDLE) {
            if (slot.mappedPtr && !slot.usesStagingCopy) {
                df_->vkUnmapMemory(dev, slot.gpuMemory);
                slot.mappedPtr = nullptr;
            }
            df_->vkDestroyBuffer(dev, slot.gpuBuffer, nullptr);
            slot.gpuBuffer = VK_NULL_HANDLE;
        }
        if (slot.gpuMemory != VK_NULL_HANDLE) {
            df_->vkFreeMemory(dev, slot.gpuMemory, nullptr);
            slot.gpuMemory = VK_NULL_HANDLE;
        }
        slot.gpuAllocSize = 0;
        slot.uploadAllocSize = 0;
        slot.capacityBytes = 0;
        slot.usesStagingCopy = false;
    }

    void destroyStagingSlot(StagingSlot& st) {
        VkDevice dev = win_->device();
        if (st.buffer != VK_NULL_HANDLE) {
            if (st.mappedPtr) { df_->vkUnmapMemory(dev, st.memory); st.mappedPtr = nullptr; }
            df_->vkDestroyBuffer(dev, st.buffer, nullptr);
            st.buffer = VK_NULL_HANDLE;
        }
        if (st.memory != VK_NULL_HANDLE) {
            df_->vkFreeMemory(dev, st.memory, nullptr);
            st.memory = VK_NULL_HANDLE;
        }
        st.allocSize = 0;
        st.capacityBytes = 0;
    }

    bool allocateMappedBuffer(size_t sizeBytes,
                              VkBufferUsageFlags usage,
                              VkMemoryPropertyFlags preferredProps,
                              VkMemoryPropertyFlags fallbackProps,
                              VkBuffer& outBuf,
                              VkDeviceMemory& outMem,
                              VkDeviceSize& outAllocSize,
                              uint8_t*& outPtr,
                              bool& outCoherent) {
        VkDevice dev = win_->device();
        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = sizeBytes;
        bci.usage = usage;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (df_->vkCreateBuffer(dev, &bci, nullptr, &outBuf) != VK_SUCCESS || outBuf == VK_NULL_HANDLE) {
            return false;
        }
        VkMemoryRequirements memReq{};
        df_->vkGetBufferMemoryRequirements(dev, outBuf, &memReq);
        uint32_t memIdx = 0;
        VkMemoryPropertyFlags chosenFlags = 0;
        if (!findMemoryType(memReq.memoryTypeBits, preferredProps, fallbackProps, memIdx, &chosenFlags) ||
            !(chosenFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
            df_->vkDestroyBuffer(dev, outBuf, nullptr);
            outBuf = VK_NULL_HANDLE;
            return false;
        }
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = memReq.size;
        mai.memoryTypeIndex = memIdx;
        if (df_->vkAllocateMemory(dev, &mai, nullptr, &outMem) != VK_SUCCESS || outMem == VK_NULL_HANDLE) {
            df_->vkDestroyBuffer(dev, outBuf, nullptr);
            outBuf = VK_NULL_HANDLE;
            return false;
        }
        if (df_->vkBindBufferMemory(dev, outBuf, outMem, 0) != VK_SUCCESS) {
            df_->vkFreeMemory(dev, outMem, nullptr);
            df_->vkDestroyBuffer(dev, outBuf, nullptr);
            outMem = VK_NULL_HANDLE;
            outBuf = VK_NULL_HANDLE;
            return false;
        }
        void* p = nullptr;
        if (df_->vkMapMemory(dev, outMem, 0, sizeBytes, 0, &p) != VK_SUCCESS || !p) {
            df_->vkFreeMemory(dev, outMem, nullptr);
            df_->vkDestroyBuffer(dev, outBuf, nullptr);
            outMem = VK_NULL_HANDLE;
            outBuf = VK_NULL_HANDLE;
            return false;
        }
        outAllocSize = memReq.size;
        outPtr = static_cast<uint8_t*>(p);
        outCoherent = (chosenFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
        return true;
    }

    void ensureInstanceBufferCapacity(size_t frameIdx, size_t neededInstances) {
        auto& slot = instanceBuffers_[frameIdx];
        const size_t maxBytesPerFrame = maxInstanceBytesPerFrame();

        size_t wantedBytes = std::min(neededInstances * sizeof(SdfInstance), maxBytesPerFrame);
        if (wantedBytes <= slot.capacityBytes && slot.capacityBytes <= maxBytesPerFrame && slot.gpuBuffer != VK_NULL_HANDLE) {
            return;
        }

        size_t targetBytes = std::max<size_t>(512 * 1024, slot.capacityBytes);
        while (targetBytes < wantedBytes) targetBytes *= 2;
        targetBytes = std::min(targetBytes, maxBytesPerFrame);
        if (targetBytes == slot.capacityBytes && slot.gpuBuffer != VK_NULL_HANDLE) return;

        InstanceRingSlot nextSlot{};
        VkDevice dev = win_->device();

        // Strategy 1: Discrete GPU Dedicated VRAM (`DEVICE_LOCAL` vertex buffer + persistent `HOST_VISIBLE` DMA upload buffer)
        if (adapterInfo_.recommendedStrategy == GpuMemoryStrategy::DiscreteBoundedStream) {
            VkBufferCreateInfo bci{};
            bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            bci.size = targetBytes;
            bci.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            if (df_->vkCreateBuffer(dev, &bci, nullptr, &nextSlot.gpuBuffer) == VK_SUCCESS) {
                VkMemoryRequirements memReq{};
                df_->vkGetBufferMemoryRequirements(dev, nextSlot.gpuBuffer, &memReq);
                uint32_t vramIdx = 0;
                VkMemoryPropertyFlags vramFlags = 0;
                if (findMemoryType(memReq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                   VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, vramIdx, &vramFlags)) {
                    VkMemoryAllocateInfo mai{};
                    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
                    mai.allocationSize = memReq.size;
                    mai.memoryTypeIndex = vramIdx;
                    if (df_->vkAllocateMemory(dev, &mai, nullptr, &nextSlot.gpuMemory) == VK_SUCCESS &&
                        df_->vkBindBufferMemory(dev, nextSlot.gpuBuffer, nextSlot.gpuMemory, 0) == VK_SUCCESS) {
                        nextSlot.gpuAllocSize = memReq.size;
                        if (allocateMappedBuffer(
                                targetBytes,
                                VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                                nextSlot.uploadBuffer,
                                nextSlot.uploadMemory,
                                nextSlot.uploadAllocSize,
                                nextSlot.mappedPtr,
                                nextSlot.hostCoherent)) {
                            nextSlot.capacityBytes = targetBytes;
                            nextSlot.usesStagingCopy = true;
                            destroyInstanceBuffer(slot);
                            slot = nextSlot;
                            return;
                        }
                    }
                }
                destroyInstanceBuffer(nextSlot);
            }
        }

        // Strategy 2: Unified Zero-Copy (`DEVICE_LOCAL | HOST_VISIBLE | HOST_COHERENT` on Apple Silicon M-series & APUs,
        // or graceful host-visible fallback if dedicated VRAM staging could not be allocated)
        if (allocateMappedBuffer(
                targetBytes,
                VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                nextSlot.gpuBuffer,
                nextSlot.gpuMemory,
                nextSlot.gpuAllocSize,
                nextSlot.mappedPtr,
                nextSlot.hostCoherent)) {
            nextSlot.capacityBytes = targetBytes;
            nextSlot.usesStagingCopy = false;
            destroyInstanceBuffer(slot);
            slot = nextSlot;
        }
        // Note: if allocation fails under memory pressure, `slot` retains its previous valid buffer!
    }

    void updateAllocatedTelemetry() {
        uint64_t sum = atlasAllocBytes_ + uboTotalBytes_;
        for (const auto& s : instanceBuffers_) sum += s.capacityBytes;
        win_->telemetry_.allocatedVramBytes = sum;
    }

    void createUniformBuffers() {
        const VkPhysicalDeviceLimits& limits = win_->physicalDeviceProperties()->limits;
        VkDeviceSize align = std::max<VkDeviceSize>(limits.minUniformBufferOffsetAlignment, 64);
        uboStride_ = ((sizeof(CameraUBO) + align - 1) / align) * align;
        uboTotalBytes_ = uboStride_ * size_t(std::max(1, win_->concurrentFrameCount()));

        allocateMappedBuffer(
            uboTotalBytes_,
            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
            uboBuffer_,
            uboMem_,
            uboAllocSize_,
            uboMapped_,
            uboCoherent_);
    }

    void createAtlasTexture() {
        VkDevice dev = win_->device();

        // Check mandatory linear-filtering support on R16_UNORM; fall back to R16_SFLOAT (mandatory on all Vulkan 1.0+ GPUs)
        VkFormatProperties fmtProps{};
        vf_->vkGetPhysicalDeviceFormatProperties(win_->physicalDevice(), VK_FORMAT_R16_UNORM, &fmtProps);
        if (fmtProps.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) {
            atlasFormat_ = VK_FORMAT_R16_UNORM;
            atlasUsesHalfFloat_ = false;
        } else {
            atlasFormat_ = VK_FORMAT_R16_SFLOAT;
            atlasUsesHalfFloat_ = true;
        }

        VkImageCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = atlasFormat_;
        ici.extent = {uint32_t(SdfGlyphAtlas::kAtlasWidth), uint32_t(SdfGlyphAtlas::kAtlasHeight), 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (df_->vkCreateImage(dev, &ici, nullptr, &atlasImage_) != VK_SUCCESS || atlasImage_ == VK_NULL_HANDLE) {
            return;
        }

        VkMemoryRequirements memReq{};
        df_->vkGetImageMemoryRequirements(dev, atlasImage_, &memReq);
        atlasAllocBytes_ = memReq.size;

        uint32_t imgMemIdx = 0;
        if (!findMemoryType(memReq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, imgMemIdx)) {
            df_->vkDestroyImage(dev, atlasImage_, nullptr);
            atlasImage_ = VK_NULL_HANDLE;
            return;
        }

        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = memReq.size;
        mai.memoryTypeIndex = imgMemIdx;
        if (df_->vkAllocateMemory(dev, &mai, nullptr, &atlasMem_) != VK_SUCCESS ||
            df_->vkBindImageMemory(dev, atlasImage_, atlasMem_, 0) != VK_SUCCESS) {
            if (atlasMem_ != VK_NULL_HANDLE) { df_->vkFreeMemory(dev, atlasMem_, nullptr); atlasMem_ = VK_NULL_HANDLE; }
            df_->vkDestroyImage(dev, atlasImage_, nullptr);
            atlasImage_ = VK_NULL_HANDLE;
            return;
        }

        VkImageViewCreateInfo ivci{};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = atlasImage_;
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = atlasFormat_;
        ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ivci.subresourceRange.levelCount = 1;
        ivci.subresourceRange.layerCount = 1;
        df_->vkCreateImageView(dev, &ivci, nullptr, &atlasView_);

        VkSamplerCreateInfo sci{};
        sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sci.magFilter = VK_FILTER_LINEAR;
        sci.minFilter = VK_FILTER_LINEAR;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        df_->vkCreateSampler(dev, &sci, nullptr, &atlasSampler_);
    }

    void copyAtlasRowsToStaging(uint8_t* dstBytes, const uint16_t* srcPixels, size_t pixelCount) const {
        if (!atlasUsesHalfFloat_) {
            std::memcpy(dstBytes, srcPixels, pixelCount * sizeof(uint16_t));
        } else {
            auto* dst16 = reinterpret_cast<uint16_t*>(dstBytes);
            for (size_t i = 0; i < pixelCount; ++i) {
                dst16[i] = unorm16ToHalfFloat(srcPixels[i]);
            }
        }
    }

    void recordIncrementalAtlasUpload(VkCommandBuffer cmd, size_t frameIdx, int minY, int rowHeight) {
        const auto& px = win_->glyphAtlas_.pixels16();
        if (px.empty() || atlasImage_ == VK_NULL_HANDLE || rowHeight <= 0) return;

        minY = std::clamp(minY, 0, SdfGlyphAtlas::kAtlasHeight - 1);
        rowHeight = std::min(rowHeight, SdfGlyphAtlas::kAtlasHeight - minY);
        const size_t pixelCount = static_cast<size_t>(rowHeight) * static_cast<size_t>(SdfGlyphAtlas::kAtlasWidth);
        const size_t byteCount = pixelCount * sizeof(uint16_t);

        auto& st = atlasStageSlots_[frameIdx];
        if (st.capacityBytes < byteCount || st.buffer == VK_NULL_HANDLE) {
            size_t newCap = std::max<size_t>(byteCount, 1024 * 1024); // >= 1 MiB reusable staging slot (~144 rows)
            StagingSlot next{};
            if (!allocateMappedBuffer(
                    newCap,
                    VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                    next.buffer,
                    next.memory,
                    next.allocSize,
                    next.mappedPtr,
                    next.hostCoherent)) {
                return;
            }
            next.capacityBytes = newCap;
            destroyStagingSlot(st);
            st = next;
        }

        const uint16_t* srcStart = px.data() + static_cast<size_t>(minY) * static_cast<size_t>(SdfGlyphAtlas::kAtlasWidth);
        copyAtlasRowsToStaging(st.mappedPtr, srcStart, pixelCount);
        if (!st.hostCoherent) {
            flushMappedRange(st.memory, 0, byteCount, st.allocSize);
        }

        VkImageMemoryBarrier toTransfer{};
        toTransfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toTransfer.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.image = atlasImage_;
        toTransfer.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        toTransfer.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        df_->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                  0, 0, nullptr, 0, nullptr, 1, &toTransfer);

        VkBufferImageCopy copyRegion{};
        copyRegion.bufferOffset = 0;
        copyRegion.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copyRegion.imageOffset = {0, minY, 0};
        copyRegion.imageExtent = {uint32_t(SdfGlyphAtlas::kAtlasWidth), uint32_t(rowHeight), 1};
        df_->vkCmdCopyBufferToImage(cmd, st.buffer, atlasImage_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copyRegion);

        VkImageMemoryBarrier toShader{};
        toShader.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toShader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toShader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        toShader.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toShader.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toShader.image = atlasImage_;
        toShader.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        toShader.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toShader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        df_->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                  0, 0, nullptr, 0, nullptr, 1, &toShader);
    }

    void uploadFullAtlasImmediate() {
        const auto& px = win_->glyphAtlas_.pixels16();
        if (px.empty() || atlasImage_ == VK_NULL_HANDLE) return;
        int dummyMinY = 0, dummyH = 0;
        win_->glyphAtlas_.consumeDirtyRowSpan(dummyMinY, dummyH);

        const size_t pixelCount = px.size();
        const size_t byteCount = pixelCount * sizeof(uint16_t);

        VkDevice dev = win_->device();
        StagingSlot tempStage{};
        if (!allocateMappedBuffer(
                byteCount,
                VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                tempStage.buffer,
                tempStage.memory,
                tempStage.allocSize,
                tempStage.mappedPtr,
                tempStage.hostCoherent)) {
            return;
        }
        tempStage.capacityBytes = byteCount;
        copyAtlasRowsToStaging(tempStage.mappedPtr, px.data(), pixelCount);
        if (!tempStage.hostCoherent) {
            flushMappedRange(tempStage.memory, 0, byteCount, tempStage.allocSize);
        }

        VkCommandBufferAllocateInfo cbai{};
        cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbai.commandPool = win_->graphicsCommandPool();
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = 1;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        if (df_->vkAllocateCommandBuffers(dev, &cbai, &cmd) != VK_SUCCESS || cmd == VK_NULL_HANDLE) {
            destroyStagingSlot(tempStage);
            return;
        }

        VkCommandBufferBeginInfo cbbi{};
        cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        df_->vkBeginCommandBuffer(cmd, &cbbi);

        VkImageMemoryBarrier toTransfer{};
        toTransfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toTransfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.image = atlasImage_;
        toTransfer.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        df_->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                  0, 0, nullptr, 0, nullptr, 1, &toTransfer);

        VkBufferImageCopy copyRegion{};
        copyRegion.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copyRegion.imageExtent = {uint32_t(SdfGlyphAtlas::kAtlasWidth), uint32_t(SdfGlyphAtlas::kAtlasHeight), 1};
        df_->vkCmdCopyBufferToImage(cmd, tempStage.buffer, atlasImage_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copyRegion);

        VkImageMemoryBarrier toShader{};
        toShader.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toShader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toShader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        toShader.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toShader.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toShader.image = atlasImage_;
        toShader.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        toShader.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toShader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        df_->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                  0, 0, nullptr, 0, nullptr, 1, &toShader);

        df_->vkEndCommandBuffer(cmd);

        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        df_->vkQueueSubmit(win_->graphicsQueue(), 1, &submit, VK_NULL_HANDLE);
        df_->vkQueueWaitIdle(win_->graphicsQueue());

        df_->vkFreeCommandBuffers(dev, win_->graphicsCommandPool(), 1, &cmd);
        destroyStagingSlot(tempStage);
        atlasInitializedOnGpu_ = true;
        win_->atlasUploadDirty_ = false;
    }

    void createDescriptors() {
        if (uboBuffer_ == VK_NULL_HANDLE || atlasView_ == VK_NULL_HANDLE || atlasSampler_ == VK_NULL_HANDLE) return;
        VkDevice dev = win_->device();
        const int frames = std::max(1, win_->concurrentFrameCount());

        VkDescriptorSetLayoutBinding bindings[2]{};
        bindings[0].binding = 0;
        bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        bindings[0].descriptorCount = 1;
        bindings[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

        bindings[1].binding = 1;
        bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[1].descriptorCount = 1;
        bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

        VkDescriptorSetLayoutCreateInfo dslci{};
        dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        dslci.bindingCount = 2;
        dslci.pBindings = bindings;
        df_->vkCreateDescriptorSetLayout(dev, &dslci, nullptr, &descSetLayout_);

        VkDescriptorPoolSize poolSizes[2]{};
        poolSizes[0] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, uint32_t(frames)};
        poolSizes[1] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, uint32_t(frames)};

        VkDescriptorPoolCreateInfo dpci{};
        dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        dpci.maxSets = uint32_t(frames);
        dpci.poolSizeCount = 2;
        dpci.pPoolSizes = poolSizes;
        df_->vkCreateDescriptorPool(dev, &dpci, nullptr, &descPool_);

        std::vector<VkDescriptorSetLayout> layouts(size_t(frames), descSetLayout_);
        VkDescriptorSetAllocateInfo dsai{};
        dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        dsai.descriptorPool = descPool_;
        dsai.descriptorSetCount = uint32_t(frames);
        dsai.pSetLayouts = layouts.data();
        descSets_.resize(size_t(frames));
        df_->vkAllocateDescriptorSets(dev, &dsai, descSets_.data());

        for (int i = 0; i < frames; ++i) {
            VkDescriptorBufferInfo bInfo{};
            bInfo.buffer = uboBuffer_;
            bInfo.offset = VkDeviceSize(i) * uboStride_;
            bInfo.range = sizeof(CameraUBO);

            VkDescriptorImageInfo iInfo{};
            iInfo.sampler = atlasSampler_;
            iInfo.imageView = atlasView_;
            iInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

            VkWriteDescriptorSet writes[2]{};
            writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[0].dstSet = descSets_[size_t(i)];
            writes[0].dstBinding = 0;
            writes[0].descriptorCount = 1;
            writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            writes[0].pBufferInfo = &bInfo;

            writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[1].dstSet = descSets_[size_t(i)];
            writes[1].dstBinding = 1;
            writes[1].descriptorCount = 1;
            writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[1].pImageInfo = &iInfo;

            df_->vkUpdateDescriptorSets(dev, 2, writes, 0, nullptr);
        }
    }

    VkShaderModule createShaderModule(const uint32_t* code, size_t byteSize) {
        VkShaderModuleCreateInfo smci{};
        smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        smci.codeSize = byteSize;
        smci.pCode = code;
        VkShaderModule mod = VK_NULL_HANDLE;
        df_->vkCreateShaderModule(win_->device(), &smci, nullptr, &mod);
        return mod;
    }

    void createGraphicsPipeline() {
        if (descSetLayout_ == VK_NULL_HANDLE) return;
        VkDevice dev = win_->device();
        VkShaderModule vertMod = createShaderModule(shaders::kSdfVertSpv, sizeof(shaders::kSdfVertSpv));
        VkShaderModule fragMod = createShaderModule(shaders::kSdfFragSpv, sizeof(shaders::kSdfFragSpv));
        if (vertMod == VK_NULL_HANDLE || fragMod == VK_NULL_HANDLE) {
            if (vertMod != VK_NULL_HANDLE) df_->vkDestroyShaderModule(dev, vertMod, nullptr);
            if (fragMod != VK_NULL_HANDLE) df_->vkDestroyShaderModule(dev, fragMod, nullptr);
            return;
        }

        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vertMod;
        stages[0].pName = "main";

        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fragMod;
        stages[1].pName = "main";

        VkVertexInputBindingDescription bindingDesc{};
        bindingDesc.binding = 0;
        bindingDesc.stride = sizeof(SdfInstance);
        bindingDesc.inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;

        VkVertexInputAttributeDescription attrs[4]{};
        attrs[0] = {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(SdfInstance, p0x)};
        attrs[1] = {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(SdfInstance, aux0)};
        attrs[2] = {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(SdfInstance, r)};
        attrs[3] = {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(SdfInstance, kind)};

        VkPipelineVertexInputStateCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        vi.vertexBindingDescriptionCount = 1;
        vi.pVertexBindingDescriptions = &bindingDesc;
        vi.vertexAttributeDescriptionCount = 4;
        vi.pVertexAttributeDescriptions = attrs;

        VkPipelineInputAssemblyStateCreateInfo ia{};
        ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

        VkPipelineViewportStateCreateInfo vp{};
        vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        vp.viewportCount = 1;
        vp.scissorCount = 1;

        VkPipelineRasterizationStateCreateInfo rs{};
        rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.lineWidth = 1.0f;

        VkPipelineMultisampleStateCreateInfo ms{};
        ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms.rasterizationSamples = win_->sampleCountFlagBits();

        VkPipelineDepthStencilStateCreateInfo ds{};
        ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        ds.depthTestEnable = VK_FALSE;
        ds.depthWriteEnable = VK_FALSE;

        VkPipelineColorBlendAttachmentState cbAtt{};
        cbAtt.blendEnable = VK_TRUE;
        cbAtt.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        cbAtt.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        cbAtt.colorBlendOp = VK_BLEND_OP_ADD;
        cbAtt.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        cbAtt.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        cbAtt.alphaBlendOp = VK_BLEND_OP_ADD;
        cbAtt.colorWriteMask = 0xF;

        VkPipelineColorBlendStateCreateInfo cb{};
        cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        cb.attachmentCount = 1;
        cb.pAttachments = &cbAtt;

        VkDynamicState dynStates[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dyn{};
        dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dyn.dynamicStateCount = 2;
        dyn.pDynamicStates = dynStates;

        VkPipelineLayoutCreateInfo plci{};
        plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        plci.setLayoutCount = 1;
        plci.pSetLayouts = &descSetLayout_;
        df_->vkCreatePipelineLayout(dev, &plci, nullptr, &pipelineLayout_);

        VkGraphicsPipelineCreateInfo gpci{};
        gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gpci.stageCount = 2;
        gpci.pStages = stages;
        gpci.pVertexInputState = &vi;
        gpci.pInputAssemblyState = &ia;
        gpci.pViewportState = &vp;
        gpci.pRasterizationState = &rs;
        gpci.pMultisampleState = &ms;
        gpci.pDepthStencilState = &ds;
        gpci.pColorBlendState = &cb;
        gpci.pDynamicState = &dyn;
        gpci.layout = pipelineLayout_;
        gpci.renderPass = win_->defaultRenderPass();

        df_->vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpci, nullptr, &pipeline_);

        df_->vkDestroyShaderModule(dev, vertMod, nullptr);
        df_->vkDestroyShaderModule(dev, fragMod, nullptr);
    }

    VulkanChemWindow* win_ = nullptr;
    QVulkanDeviceFunctions* df_ = nullptr;
    QVulkanFunctions* vf_ = nullptr;
    GpuAdapterInfo adapterInfo_{};
    VkDeviceSize nonCoherentAtomSize_ = 64;

    VkBuffer uboBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory uboMem_ = VK_NULL_HANDLE;
    VkDeviceSize uboAllocSize_ = 0;
    uint8_t* uboMapped_ = nullptr;
    VkDeviceSize uboStride_ = 64;
    uint64_t uboTotalBytes_ = 0;
    bool uboCoherent_ = true;

    VkImage atlasImage_ = VK_NULL_HANDLE;
    VkDeviceMemory atlasMem_ = VK_NULL_HANDLE;
    VkImageView atlasView_ = VK_NULL_HANDLE;
    VkSampler atlasSampler_ = VK_NULL_HANDLE;
    VkFormat atlasFormat_ = VK_FORMAT_R16_UNORM;
    bool atlasUsesHalfFloat_ = false;
    bool atlasInitializedOnGpu_ = false;
    uint64_t atlasAllocBytes_ = 0;

    VkDescriptorSetLayout descSetLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool descPool_ = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> descSets_;

    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;

    std::vector<InstanceRingSlot> instanceBuffers_;
    std::vector<StagingSlot> atlasStageSlots_;
    std::vector<SdfInstance> frameInstances_;
};

// ============================================================================
// VulkanChemWindow Implementation
// ============================================================================
VulkanChemWindow::VulkanChemWindow(QVulkanInstance* vkInst, GpuPowerPreference pref)
    : powerPref_(pref) {
    setPreferredColorFormats({VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM});
    // Automatically enabled on macOS MoltenVK when advertised; safely filtered out by Qt on Windows/Linux
    setDeviceExtensions(QByteArrayList() << QByteArrayLiteral("VK_KHR_portability_subset"));

    if (vkInst) {
        attachAndSelectDevice(vkInst);
    }
}

void VulkanChemWindow::attachAndSelectDevice(QVulkanInstance* vkInst) {
    if (!vkInst) return;
    setVulkanInstance(vkInst);
    // setSampleCount() validates against the physical devices, so it must run AFTER setVulkanInstance()
    // (calling it earlier only printed "unsupported sample count 1" and was ignored).
    setSampleCount(1); // Analytical SDF AA = 0 MB MSAA waste!
    auto adapters = VulkanDeviceSelector::enumerateInstanceGpus(vkInst->vkInstance());
    int bestIdx = VulkanDeviceSelector::selectOptimalDeviceIndex(adapters, powerPref_);
    if (bestIdx >= 0) {
        setPhysicalDeviceIndex(bestIdx);
    }
}

QVulkanWindowRenderer* VulkanChemWindow::createRenderer() {
    return new VulkanChemRenderer(this);
}

void VulkanChemWindow::rebuildFontAtlas(const std::string& fontFamily) {
    if (glyphAtlas_.fontFamily() == fontFamily && glyphAtlas_.isBuilt()) return;
    glyphAtlas_.build(fontFamily);
    atlasUploadDirty_ = true;
    requestUpdate();
}

#if defined(__APPLE__)
namespace {
// Private event used to render a frame from the plain event loop (outside any Core Animation transaction).
const QEvent::Type kMacDeferredFrameEvent = static_cast<QEvent::Type>(QEvent::registerEventType());
} // namespace
#endif

bool VulkanChemWindow::event(QEvent* e) {
#if defined(__APPLE__)
    // macOS + MoltenVK dead-lock guard.
    // Cocoa delivers expose from -[QNSView displayLayer:], i.e. INSIDE a Core Animation transaction
    // commit, and Qt 6 synthesises a QPaintEvent right after it. QVulkanWindow::event() answers both
    // Paint and UpdateRequest by rendering synchronously (beginFrame), and MoltenVK then blocks in
    // -[CAMetalLayer nextDrawable]: drawables are only recycled once that very commit has finished
    // -> main thread hangs (window never appears, freezes on resize / screen change).
    // Swallow those two events here, coalesce them, and render from a posted event instead.
    if (e->type() == QEvent::Paint || e->type() == QEvent::UpdateRequest) {
        if (!macFramePosted_) {
            macFramePosted_ = true;
            QCoreApplication::postEvent(this, new QEvent(kMacDeferredFrameEvent));
        }
        e->accept();
        return true;
    }
    if (e->type() == kMacDeferredFrameEvent) {
        macFramePosted_ = false;
        if (isExposed() && width() > 0 && height() > 0) {
            QEvent frame(QEvent::UpdateRequest);
            QVulkanWindow::event(&frame); // -> QVulkanWindowPrivate::beginFrame(), now outside the CA commit
        }
        return true;
    }
#endif
    if (e->type() == QEvent::NativeGesture) {
        auto* nge = static_cast<QNativeGestureEvent*>(e);
        if (nge->gestureType() == Qt::ZoomNativeGesture) {
            emit canvasPinchZoomed(nge->position(), float(nge->value()));
            e->accept();
            return true;
        }
    }
    return QVulkanWindow::event(e);
}

void VulkanChemWindow::mousePressEvent(QMouseEvent* e) {
    if (e->button() == Qt::RightButton) {
        rightPressPosPx_ = e->position();
        rightDragged_ = false;
    }
    emit canvasMousePressed(e->position(), e->button(), e->modifiers());
}

void VulkanChemWindow::mouseMoveEvent(QMouseEvent* e) {
    if ((e->buttons() & Qt::RightButton) && QLineF(rightPressPosPx_, e->position()).length() >= 5.0) {
        rightDragged_ = true;
    }
    emit canvasMouseMoved(e->position(), e->buttons(), e->modifiers());
}

void VulkanChemWindow::mouseReleaseEvent(QMouseEvent* e) {
    emit canvasMouseReleased(e->position(), e->button(), e->modifiers());
    if (e->button() == Qt::RightButton && !rightDragged_) {
        emit canvasContextMenuRequested(e->position(), e->globalPosition().toPoint());
    }
}

void VulkanChemWindow::mouseDoubleClickEvent(QMouseEvent* e) {
    emit canvasMouseDoubleClicked(e->position(), e->button(), e->modifiers());
}

void VulkanChemWindow::wheelEvent(QWheelEvent* e) {
    emit canvasWheelScrolled(e->position(), e->pixelDelta(), e->angleDelta(), e->modifiers());
    e->accept();
}

void VulkanChemWindow::keyPressEvent(QKeyEvent* e) {
    emit canvasKeyPressed(e->key(), e->text(), e->modifiers());
}

} // namespace xdc

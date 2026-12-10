// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VulkanChemWindow.hpp"
#include "generated_shaders.hpp"
#include "../core/ChemGraph.hpp"
#include "../core/ClipboardCodec.hpp"

#include <QCoreApplication>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QLineF>
#include <QMimeData>
#include <QNativeGestureEvent>
#include <QVulkanDeviceFunctions>
#include <QVulkanFunctions>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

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
        atlasInitializedOnGpu_ = false;
        atlasLayoutInitialized_ = false;
        atlasFullUploadInProgress_ = (atlasImage_ != VK_NULL_HANDLE);
        atlasFullUploadNextRow_ = 0;
        atlasZeroProgressFrames_ = 0;
        win_->atlasUploadDirty_ = false;
        {
            int dm = 0, dh = 0;
            win_->glyphAtlas_.consumeDirtyRowSpan(dm, dh);
        }
        createDescriptors();
        createGraphicsPipeline();
        createImagePipeline();

        // Start lean: 512 KB initial instance buffer per concurrent frame (~8,192 instances)
        // Grows dynamically on demand up to `vramBudgetCapBytes_`!
        const int frames = std::max(1, win_->concurrentFrameCount());
        instanceBuffers_.resize(size_t(frames));
        atlasStageSlots_.resize(size_t(frames));
        inFlightImages_.resize(size_t(frames));
        inFlightStaging_.resize(size_t(frames));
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

        // Drain frame-scoped image staging buffers & textures BEFORE destroying pools/sampler!
        for (auto& slotStages : inFlightStaging_) {
            for (auto& st : slotStages) destroyStagingSlot(st);
            slotStages.clear();
        }
        inFlightStaging_.clear();
        for (auto& slotImgs : inFlightImages_) slotImgs.clear();
        inFlightImages_.clear();
        for (auto& kv : imageCache_) {
            if (kv.second) destroyGpuImageResource(*kv.second);
        }
        imageCache_.clear();
        for (auto& res : retiredImages_) {
            if (res) destroyGpuImageResource(*res);
        }
        retiredImages_.clear();
        failedImageKeys_.clear();
        imageCacheBytes_ = 0;
        retiredImageBytes_ = 0;

        if (imagePipeline_ != VK_NULL_HANDLE) { df_->vkDestroyPipeline(dev, imagePipeline_, nullptr); imagePipeline_ = VK_NULL_HANDLE; }
        if (imagePipelineLayout_ != VK_NULL_HANDLE) { df_->vkDestroyPipelineLayout(dev, imagePipelineLayout_, nullptr); imagePipelineLayout_ = VK_NULL_HANDLE; }
        if (imageDescSetLayout_ != VK_NULL_HANDLE) { df_->vkDestroyDescriptorSetLayout(dev, imageDescSetLayout_, nullptr); imageDescSetLayout_ = VK_NULL_HANDLE; }
        for (auto& ip : imageDescPools_) {
            if (ip.pool != VK_NULL_HANDLE) df_->vkDestroyDescriptorPool(dev, ip.pool, nullptr);
        }
        imageDescPools_.clear();
        if (imageSampler_ != VK_NULL_HANDLE) { df_->vkDestroySampler(dev, imageSampler_, nullptr); imageSampler_ = VK_NULL_HANDLE; }

        if (pipeline_ != VK_NULL_HANDLE) { df_->vkDestroyPipeline(dev, pipeline_, nullptr); pipeline_ = VK_NULL_HANDLE; }
        if (pipelineLayout_ != VK_NULL_HANDLE) { df_->vkDestroyPipelineLayout(dev, pipelineLayout_, nullptr); pipelineLayout_ = VK_NULL_HANDLE; }
        if (descPool_ != VK_NULL_HANDLE) { df_->vkDestroyDescriptorPool(dev, descPool_, nullptr); descPool_ = VK_NULL_HANDLE; }
        if (descSetLayout_ != VK_NULL_HANDLE) { df_->vkDestroyDescriptorSetLayout(dev, descSetLayout_, nullptr); descSetLayout_ = VK_NULL_HANDLE; }

        if (atlasSampler_ != VK_NULL_HANDLE) { df_->vkDestroySampler(dev, atlasSampler_, nullptr); atlasSampler_ = VK_NULL_HANDLE; }
        if (atlasView_ != VK_NULL_HANDLE) { df_->vkDestroyImageView(dev, atlasView_, nullptr); atlasView_ = VK_NULL_HANDLE; }
        if (atlasImage_ != VK_NULL_HANDLE) { df_->vkDestroyImage(dev, atlasImage_, nullptr); atlasImage_ = VK_NULL_HANDLE; }
        if (atlasMem_ != VK_NULL_HANDLE) { df_->vkFreeMemory(dev, atlasMem_, nullptr); atlasMem_ = VK_NULL_HANDLE; }
        atlasAllocBytes_ = 0;
        atlasInitializedOnGpu_ = false;
        atlasLayoutInitialized_ = false;
        atlasFullUploadInProgress_ = false;
        atlasFullUploadNextRow_ = 0;
        atlasZeroProgressFrames_ = 0;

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
        ++frameCounter_;
        reclaimRetiredFrameResources(size_t(frameIdx));
        // Trim this completed frame's atlas staging slot immediately when over cap (or when clean atlas
        // headroom is under 1 MiB so idle multi-MiB staging slots never starve instance buffers after a cap drop!).
        if (size_t(frameIdx) < atlasStageSlots_.size() &&
            atlasStageSlots_[size_t(frameIdx)].buffer != VK_NULL_HANDLE) {
            const uint64_t resNow = currentTotalResidentBytes();
            const bool overCap = resNow > win_->vramBudgetCapBytes_;
            const bool cleanTight = atlasInitializedOnGpu_ && !atlasFullUploadInProgress_ &&
                                    !win_->glyphAtlas_.hasPendingUpload() &&
                                    (resNow + 1024ULL * 1024ULL > win_->vramBudgetCapBytes_);
            if (overCap || cleanTight) {
                destroyStagingSlot(atlasStageSlots_[size_t(frameIdx)]);
            }
        }

        const float dpr = std::max(0.5f, float(win_->devicePixelRatio()));
        const size_t perFrameCapBytes = maxInstanceBytesPerFrame();

        CameraUBO ubo{};
        ubo.viewportW = float(swapSz.width());
        ubo.viewportH = float(swapSz.height());
        ubo.yFlip = 1.0f;

        frameInstances_.clear();
        frameImages_.clear();
        size_t bgCount = 0;
        size_t overlayStart = 0;
        uint32_t culled = 0;
        if (win_->frameBuildCb_) {
            QSize logicalSz(
                std::max(1, int(std::round(float(swapSz.width()) / dpr))),
                std::max(1, int(std::round(float(swapSz.height()) / dpr))));
            win_->frameBuildCb_(logicalSz, dpr, perFrameCapBytes, win_->glyphAtlas_, ubo,
                                frameInstances_, bgCount, overlayStart, frameImages_, culled);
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

        // Stream full and incremental glyph-atlas updates directly on the per-frame command buffer `cmd`
        // (synchronized by QVulkanWindow's frame fences: zero manual vkQueueSubmit, zero deviceWaitIdle hitches!).
        const size_t atlasRowBytes = static_cast<size_t>(SdfGlyphAtlas::kAtlasWidth) * sizeof(uint16_t);
        auto canRetryAtlasUpload = [&]() -> bool {
            if (liveStagingBytes() > 0 || retiredImageBytes_ > 0) return true;
            const size_t perFrameCap = maxInstanceBytesPerFrame();
            for (const auto& ib : instanceBuffers_) {
                if (ib.gpuBuffer != VK_NULL_HANDLE && (ib.gpuAllocSize + ib.uploadAllocSize) > perFrameCap) return true;
            }
            if (atlasZeroProgressFrames_ < atlasStageSlots_.size()) {
                for (size_t k = 0; k < atlasStageSlots_.size(); ++k) {
                    if (k == size_t(frameIdx)) continue;
                    // Another concurrent slot holds a reusable staging buffer (or can be trimmed under a cap drop).
                    if (atlasStageSlots_[k].buffer != VK_NULL_HANDLE &&
                        atlasStageSlots_[k].capacityBytes >= atlasRowBytes) {
                        return true;
                    }
                }
            }
            return false;
        };
        if (win_->atlasUploadDirty_) {
            win_->atlasUploadDirty_ = false;
            atlasFullUploadInProgress_ = (atlasImage_ != VK_NULL_HANDLE);
            atlasFullUploadNextRow_ = 0;
            atlasZeroProgressFrames_ = 0;
            atlasInitializedOnGpu_ = false;
            int dm = 0, dh = 0;
            win_->glyphAtlas_.consumeDirtyRowSpan(dm, dh);
        }
        if (atlasImage_ != VK_NULL_HANDLE && atlasFullUploadInProgress_) {
            const int remRows = SdfGlyphAtlas::kAtlasHeight - atlasFullUploadNextRow_;
            int uploadedRows = 0;
            if (remRows > 0 &&
                recordAtlasStripUpload(cmd, size_t(frameIdx), atlasFullUploadNextRow_, remRows,
                                       uploadedRows, !atlasLayoutInitialized_) &&
                uploadedRows > 0) {
                atlasLayoutInitialized_ = true;
                atlasFullUploadNextRow_ += uploadedRows;
                atlasZeroProgressFrames_ = 0;
            } else {
                ++atlasZeroProgressFrames_;
            }
            if (atlasFullUploadNextRow_ >= SdfGlyphAtlas::kAtlasHeight) {
                atlasFullUploadInProgress_ = false;
                atlasZeroProgressFrames_ = 0;
                if (win_->glyphAtlas_.hasPendingUpload()) {
                    // Glyphs were baked into already-copied rows mid-stream; schedule another frame to flush
                    // those dirty rows before enabling SDF draws so idle canvases never display missing glyphs!
                    win_->requestUpdate();
                } else {
                    atlasInitializedOnGpu_ = true;
                }
            } else if (uploadedRows > 0 || canRetryAtlasUpload()) {
                win_->requestUpdate();
            }
        } else if (atlasImage_ != VK_NULL_HANDLE) {
            int dirtyMinY = 0, dirtyHeight = 0;
            if (win_->glyphAtlas_.consumeDirtyRowSpan(dirtyMinY, dirtyHeight)) {
                int uploadedRows = 0;
                if (!recordAtlasStripUpload(cmd, size_t(frameIdx), dirtyMinY, dirtyHeight,
                                            uploadedRows, !atlasLayoutInitialized_) ||
                    uploadedRows < dirtyHeight) {
                    if (uploadedRows > 0) {
                        atlasLayoutInitialized_ = true;
                        atlasZeroProgressFrames_ = 0;
                    } else {
                        ++atlasZeroProgressFrames_;
                    }
                    const int remStart = dirtyMinY + std::max(0, uploadedRows);
                    const int remHeight = dirtyHeight - std::max(0, uploadedRows);
                    if (remHeight > 0) win_->glyphAtlas_.markDirtyRowSpan(remStart, remHeight);
                    if (uploadedRows > 0 || canRetryAtlasUpload()) {
                        win_->requestUpdate();
                    }
                } else {
                    atlasLayoutInitialized_ = true;
                    atlasZeroProgressFrames_ = 0;
                    if (!atlasInitializedOnGpu_ && atlasFullUploadNextRow_ >= SdfGlyphAtlas::kAtlasHeight) {
                        if (win_->glyphAtlas_.hasPendingUpload()) win_->requestUpdate();
                        else atlasInitializedOnGpu_ = true;
                    }
                }
            } else if (!atlasInitializedOnGpu_ && atlasFullUploadNextRow_ >= SdfGlyphAtlas::kAtlasHeight) {
                atlasInitializedOnGpu_ = true;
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
        } else {
            // Even on an empty frame, release this completed slot if a runtime VRAM cap reduction made it oversized.
            auto& curIb = instanceBuffers_[size_t(frameIdx)];
            if (curIb.gpuBuffer != VK_NULL_HANDLE &&
                (curIb.gpuAllocSize + curIb.uploadAllocSize) > maxInstanceBytesPerFrame()) {
                destroyInstanceBuffer(curIb);
            }
        }
        {
            // If any peer frame slot still exceeds the current per-frame budget (or retains an atlas staging
            // slot while total resident memory is over cap), schedule another frame so peer slots trim too.
            const size_t perFrameCapNow = maxInstanceBytesPerFrame();
            const bool overCapNow = currentTotalResidentBytes() > win_->vramBudgetCapBytes_;
            bool needPeerTrim = false;
            for (size_t k = 0; k < instanceBuffers_.size(); ++k) {
                if (k == size_t(frameIdx)) continue;
                if (instanceBuffers_[k].gpuBuffer != VK_NULL_HANDLE &&
                    (instanceBuffers_[k].gpuAllocSize + instanceBuffers_[k].uploadAllocSize) > perFrameCapNow) {
                    needPeerTrim = true;
                    break;
                }
            }
            if (!needPeerTrim) {
                const uint64_t resEnd = currentTotalResidentBytes();
                const bool peerAtlasTight = overCapNow ||
                    (atlasInitializedOnGpu_ && !atlasFullUploadInProgress_ &&
                     !win_->glyphAtlas_.hasPendingUpload() &&
                     (resEnd + 1024ULL * 1024ULL > win_->vramBudgetCapBytes_));
                if (peerAtlasTight) {
                    for (size_t k = 0; k < atlasStageSlots_.size(); ++k) {
                        // Include current frameIdx too: if the final atlas strip just finished on this slot
                        // under a tight cap, request follow-up frames so this slot trims once its fence completes!
                        if (atlasStageSlots_[k].buffer != VK_NULL_HANDLE) {
                            needPeerTrim = true;
                            break;
                        }
                    }
                }
            }
            if (needPeerTrim) win_->requestUpdate();
        }

        // Upload any uncached visible images on `cmd` BEFORE entering the render pass (zero deviceWaitIdle!).
        struct ResolvedImageDraw {
            GpuImageDrawItem item;
            std::shared_ptr<GpuImageResource> res;
        };
        std::vector<ResolvedImageDraw> backImages;
        std::vector<ResolvedImageDraw> frontImages;
        bool deferredForStaging = false;
        uint64_t minDeferredGpuBytes = UINT64_MAX;
        if (!frameImages_.empty() && imagePipeline_ != VK_NULL_HANDLE) {
            // Protect the entire visible texture set BEFORE any eviction/upload attempt so trying
            // to admit one visible texture can never evict another texture visible in the same frame.
            for (const auto& item : frameImages_) {
                if (!item.blob || item.blob->encodedBytes.empty()) continue;
                const std::string key = !item.blob->sha256Hex.empty()
                    ? item.blob->sha256Hex
                    : (std::to_string(item.blob->contentHash) + ":" + std::to_string(item.blob->encodedBytes.size()));
                if (auto it = imageCache_.find(key); it != imageCache_.end() && it->second) {
                    it->second->lastUsedFrame = frameCounter_;
                }
            }
            uint64_t frameStagingBytes = 0;
            for (const auto& item : frameImages_) {
                auto res = acquireOrUploadImage(cmd, size_t(frameIdx), item.blob,
                                                frameStagingBytes, deferredForStaging, minDeferredGpuBytes);
                if (!res || res->descSet == VK_NULL_HANDLE) continue;
                res->lastUsedFrame = frameCounter_;
                inFlightImages_[size_t(frameIdx)].push_back(res);
                if (item.zOrder > 0) frontImages.push_back({item, std::move(res)});
                else backImages.push_back({item, std::move(res)});
            }
            auto byZ = [](const ResolvedImageDraw& a, const ResolvedImageDraw& b) {
                return a.item.zOrder < b.item.zOrder;
            };
            if (backImages.size() > 1) std::stable_sort(backImages.begin(), backImages.end(), byZ);
            if (frontImages.size() > 1) std::stable_sort(frontImages.begin(), frontImages.end(), byZ);
            evictImageCacheIfNeeded(0);
            const bool canRetryStaging = deferredForStaging && (frameStagingBytes > 0 || liveStagingBytes() > 0);
            const bool canRetryAfterReclaim = (minDeferredGpuBytes != UINT64_MAX) && (retiredImageBytes_ > 0);
            if (canRetryStaging || canRetryAfterReclaim) {
                win_->requestUpdate();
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

        if (backImages.empty() && frontImages.empty()) {
            // Fast path when no raster images are visible: single SDF instanced draw call.
            if (instCount > 0 && pipeline_ != VK_NULL_HANDLE && atlasInitializedOnGpu_) {
                df_->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
                df_->vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                                             0, 1, &descSets_[size_t(frameIdx)], 0, nullptr);
                VkDeviceSize vbOffset = 0;
                df_->vkCmdBindVertexBuffers(cmd, 0, 1, &instanceBuffers_[size_t(frameIdx)].gpuBuffer, &vbOffset);
                df_->vkCmdDraw(cmd, 6, static_cast<uint32_t>(instCount), 0, 0);
            }
        } else {
            const size_t clampedBg = std::min(bgCount, instCount);
            const size_t clampedOverlay = std::clamp(overlayStart, clampedBg, instCount);

            auto bindSdf = [&]() {
                df_->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
                df_->vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                                             0, 1, &descSets_[size_t(frameIdx)], 0, nullptr);
                VkDeviceSize vbOffset = 0;
                df_->vkCmdBindVertexBuffers(cmd, 0, 1, &instanceBuffers_[size_t(frameIdx)].gpuBuffer, &vbOffset);
            };
            auto drawImages = [&](const std::vector<ResolvedImageDraw>& list) {
                if (list.empty() || imagePipeline_ == VK_NULL_HANDLE) return;
                df_->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, imagePipeline_);
                df_->vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, imagePipelineLayout_,
                                             0, 1, &descSets_[size_t(frameIdx)], 0, nullptr);
                for (const auto& entry : list) {
                    df_->vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, imagePipelineLayout_,
                                                 1, 1, &entry.res->descSet, 0, nullptr);
                    ImagePushConstants pc{};
                    pc.minX = entry.item.rect.minX;
                    pc.minY = entry.item.rect.minY;
                    pc.maxX = entry.item.rect.maxX;
                    pc.maxY = entry.item.rect.maxY;
                    pc.rotationRad = entry.item.rotationRad;
                    pc.opacity = entry.item.opacity;
                    df_->vkCmdPushConstants(cmd, imagePipelineLayout_, VK_SHADER_STAGE_VERTEX_BIT,
                                            0, sizeof(ImagePushConstants), &pc);
                    df_->vkCmdDraw(cmd, 6, 1, 0, 0);
                }
            };

            if (clampedBg > 0 && pipeline_ != VK_NULL_HANDLE && atlasInitializedOnGpu_) {
                bindSdf();
                df_->vkCmdDraw(cmd, 6, static_cast<uint32_t>(clampedBg), 0, 0);
            }
            drawImages(backImages);
            if (clampedOverlay > clampedBg && pipeline_ != VK_NULL_HANDLE && atlasInitializedOnGpu_) {
                bindSdf();
                df_->vkCmdDraw(cmd, 6, static_cast<uint32_t>(clampedOverlay - clampedBg),
                               0, static_cast<uint32_t>(clampedBg));
            }
            drawImages(frontImages);
            if (instCount > clampedOverlay && pipeline_ != VK_NULL_HANDLE && atlasInitializedOnGpu_) {
                bindSdf();
                df_->vkCmdDraw(cmd, 6, static_cast<uint32_t>(instCount - clampedOverlay),
                               0, static_cast<uint32_t>(clampedOverlay));
            }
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

    struct ImageDescPool {
        VkDescriptorPool pool = VK_NULL_HANDLE;
        uint32_t allocated = 0;
        uint32_t capacity = 64;
    };

    struct GpuImageResource {
        std::string key;
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkDescriptorPool descPool = VK_NULL_HANDLE;
        VkDescriptorSet descSet = VK_NULL_HANDLE;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t mipLevels = 1;
        uint64_t allocBytes = 0;
        uint64_t lastUsedFrame = 0;
        bool downscaledForStaging = false;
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
        bool reachesEnd = false;
        if (totalAllocSize > 0 && alignedEnd >= totalAllocSize) {
            alignedEnd = totalAllocSize;
            reachesEnd = true;
        }
        if (alignedEnd <= alignedOffset) return;

        VkMappedMemoryRange range{};
        range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        range.memory = mem;
        range.offset = alignedOffset;
        range.size = reachesEnd ? VK_WHOLE_SIZE : (alignedEnd - alignedOffset);
        df_->vkFlushMappedMemoryRanges(win_->device(), 1, &range);
    }

    uint64_t liveStagingBytes() const {
        uint64_t s = 0;
        for (const auto& vec : inFlightStaging_) {
            for (const auto& st : vec) s += st.allocSize;
        }
        return s;
    }

    uint64_t liveAtlasStagingBytes() const {
        uint64_t s = 0;
        for (const auto& st : atlasStageSlots_) s += st.allocSize;
        return s;
    }

    uint64_t steadyNonImageBytes() const {
        uint64_t s = atlasAllocBytes_ + uboAllocSize_ + liveAtlasStagingBytes();
        for (const auto& b : instanceBuffers_) s += b.gpuAllocSize + b.uploadAllocSize;
        return s;
    }

    size_t maxInstanceBytesPerFrame() const {
        const size_t frames = std::max<size_t>(1, instanceBuffers_.empty() ? size_t(win_->concurrentFrameCount()) : instanceBuffers_.size());
        // Always reserve at least 64 KiB (8 atlas rows) for glyph-atlas staging so tight startup caps
        // can never starve the first atlas upload behind pre-allocated instance buffers.
        const uint64_t atlasStageReserve = std::max<uint64_t>(liveAtlasStagingBytes(), 65536ULL);
        const uint64_t fixedOverhead = atlasAllocBytes_ + uboAllocSize_ + atlasStageReserve +
                                       imageCacheBytes_ + retiredImageBytes_ + liveStagingBytes();
        const uint64_t availPool = (win_->vramBudgetCapBytes_ > fixedOverhead)
            ? (win_->vramBudgetCapBytes_ - fixedOverhead)
            : 0ULL;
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
                              bool& outCoherent,
                              VkDeviceSize maxAllocSizeBytes = 0,
                              VkDeviceSize* outRequiredSize = nullptr) {
        if (outRequiredSize) *outRequiredSize = 0;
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
        if (outRequiredSize) *outRequiredSize = memReq.size;
        if (maxAllocSizeBytes > 0 && memReq.size > maxAllocSizeBytes) {
            df_->vkDestroyBuffer(dev, outBuf, nullptr);
            outBuf = VK_NULL_HANDLE;
            return false;
        }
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
        // Map the full allocation so aligned noncoherent flushes bounded by memReq.size never exceed mapped range.
        if (df_->vkMapMemory(dev, outMem, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS || !p) {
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
        const uint64_t slotAllocTotal = slot.gpuAllocSize + slot.uploadAllocSize;
        const bool discrete = (adapterInfo_.recommendedStrategy == GpuMemoryStrategy::DiscreteBoundedStream);
        const size_t effectivePayloadMax = discrete ? (maxBytesPerFrame / 2) : maxBytesPerFrame;

        if (maxBytesPerFrame < sizeof(SdfInstance)) {
            if (slot.gpuBuffer != VK_NULL_HANDLE) destroyInstanceBuffer(slot);
            return;
        }

        size_t wantedBytes = std::min(neededInstances * sizeof(SdfInstance), effectivePayloadMax);
        if (wantedBytes <= slot.capacityBytes && slotAllocTotal <= maxBytesPerFrame && slot.gpuBuffer != VK_NULL_HANDLE) {
            return;
        }

        size_t targetBytes = (slotAllocTotal > maxBytesPerFrame)
            ? std::max<size_t>(512 * 1024, wantedBytes)
            : std::max<size_t>(512 * 1024, slot.capacityBytes);
        while (targetBytes < wantedBytes) targetBytes *= 2;
        targetBytes = std::min(targetBytes, maxBytesPerFrame);
        if (targetBytes < sizeof(SdfInstance)) {
            if (slot.gpuBuffer != VK_NULL_HANDLE) destroyInstanceBuffer(slot);
            return;
        }
        if (targetBytes == slot.capacityBytes && slotAllocTotal <= maxBytesPerFrame && slot.gpuBuffer != VK_NULL_HANDLE) return;

        // If this frame slot already exceeds its per-frame allowance (e.g. after a runtime VRAM cap reduction
        // or new image upload), release it immediately (its fence has completed) so peer slots are never stranded!
        if (slotAllocTotal > maxBytesPerFrame && slot.gpuBuffer != VK_NULL_HANDLE) {
            destroyInstanceBuffer(slot);
        }

        InstanceRingSlot nextSlot{};
        VkDevice dev = win_->device();

        // Strategy 1: Discrete GPU Dedicated VRAM (`DEVICE_LOCAL` vertex buffer + persistent `HOST_VISIBLE` DMA upload buffer)
        // Because discrete mode allocates BOTH a device-local vertex buffer and a host-visible upload buffer,
        // cap each half at maxBytesPerFrame / 2 and enforce the global VRAM cap against combined allocations.
        // Because frameIdx's fence has already completed in startNextFrame(), release slot first when its old
        // buffers are the only obstacle preventing symmetric growth across alternating frame slots!
        if (discrete) {
            size_t discreteTargetBytes = std::min(targetBytes, effectivePayloadMax);
            const uint64_t oldSlotBytes = slot.gpuAllocSize + slot.uploadAllocSize;
            const uint64_t estDiscreteTotal = uint64_t(discreteTargetBytes) * 2ULL;
            if (oldSlotBytes > 0) {
                const uint64_t resNow = currentTotalResidentBytes();
                const uint64_t resWithoutOld = (resNow >= oldSlotBytes) ? (resNow - oldSlotBytes) : 0ULL;
                if (resNow + estDiscreteTotal > win_->vramBudgetCapBytes_ &&
                    resWithoutOld + estDiscreteTotal <= win_->vramBudgetCapBytes_) {
                    destroyInstanceBuffer(slot);
                }
            }
            const uint64_t preCreateRes = currentTotalResidentBytes();
            const uint64_t preCreateRem = (preCreateRes < win_->vramBudgetCapBytes_)
                ? (win_->vramBudgetCapBytes_ - preCreateRes)
                : 0ULL;
            if (estDiscreteTotal > preCreateRem && preCreateRem >= uint64_t(wantedBytes) * 2ULL) {
                discreteTargetBytes = std::max<size_t>(wantedBytes, static_cast<size_t>(preCreateRem / 2ULL));
            }
            VkBufferCreateInfo bci{};
            bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            bci.size = discreteTargetBytes;
            bci.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            if (df_->vkCreateBuffer(dev, &bci, nullptr, &nextSlot.gpuBuffer) == VK_SUCCESS) {
                VkMemoryRequirements memReq{};
                df_->vkGetBufferMemoryRequirements(dev, nextSlot.gpuBuffer, &memReq);
                if (slot.gpuBuffer != VK_NULL_HANDLE) {
                    const uint64_t curOld = slot.gpuAllocSize + slot.uploadAllocSize;
                    const uint64_t resNow = currentTotalResidentBytes();
                    const uint64_t resWithoutOld = (resNow >= curOld) ? (resNow - curOld) : 0ULL;
                    if (resNow + memReq.size * 2ULL > win_->vramBudgetCapBytes_ &&
                        resWithoutOld + memReq.size * 2ULL <= win_->vramBudgetCapBytes_) {
                        destroyInstanceBuffer(slot);
                    }
                }
                const uint64_t residentNow = currentTotalResidentBytes();
                const uint64_t remainingTotal = (residentNow < win_->vramBudgetCapBytes_)
                    ? (win_->vramBudgetCapBytes_ - residentNow)
                    : 0ULL;
                uint32_t vramIdx = 0;
                VkMemoryPropertyFlags vramFlags = 0;
                if (memReq.size < maxBytesPerFrame &&
                    memReq.size < remainingTotal &&
                    findMemoryType(memReq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                   VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, vramIdx, &vramFlags)) {
                    VkMemoryAllocateInfo mai{};
                    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
                    mai.allocationSize = memReq.size;
                    mai.memoryTypeIndex = vramIdx;
                    if (df_->vkAllocateMemory(dev, &mai, nullptr, &nextSlot.gpuMemory) == VK_SUCCESS &&
                        df_->vkBindBufferMemory(dev, nextSlot.gpuBuffer, nextSlot.gpuMemory, 0) == VK_SUCCESS) {
                        nextSlot.gpuAllocSize = memReq.size;
                        const VkDeviceSize uploadCap = VkDeviceSize(std::min<uint64_t>(
                            maxBytesPerFrame - memReq.size,
                            remainingTotal - memReq.size));
                        if (uploadCap > 0 &&
                            allocateMappedBuffer(
                                discreteTargetBytes,
                                VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                                nextSlot.uploadBuffer,
                                nextSlot.uploadMemory,
                                nextSlot.uploadAllocSize,
                                nextSlot.mappedPtr,
                                nextSlot.hostCoherent,
                                uploadCap)) {
                            nextSlot.capacityBytes = discreteTargetBytes;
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
        if (slot.gpuBuffer != VK_NULL_HANDLE) {
            const uint64_t curOld = slot.gpuAllocSize + slot.uploadAllocSize;
            const uint64_t resNow = currentTotalResidentBytes();
            const uint64_t resWithoutOld = (resNow >= curOld) ? (resNow - curOld) : 0ULL;
            const size_t minNeeded = std::min(targetBytes, wantedBytes);
            if (resNow + minNeeded > win_->vramBudgetCapBytes_ &&
                resWithoutOld + minNeeded <= win_->vramBudgetCapBytes_) {
                destroyInstanceBuffer(slot);
            }
        }
        const uint64_t residentPreUnified = currentTotalResidentBytes();
        const uint64_t remainingUnified = (residentPreUnified < win_->vramBudgetCapBytes_)
            ? (win_->vramBudgetCapBytes_ - residentPreUnified)
            : 0ULL;
        const VkDeviceSize unifiedCap = VkDeviceSize(std::min<uint64_t>(maxBytesPerFrame, remainingUnified));
        // Clamp unified fallback target directly to unifiedCap (do not fail just because power-of-2 rounded slightly above remaining!)
        const size_t unifiedTarget = std::min<size_t>(targetBytes, static_cast<size_t>(unifiedCap));
        if (unifiedTarget >= sizeof(SdfInstance) &&
            allocateMappedBuffer(
                unifiedTarget,
                VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                nextSlot.gpuBuffer,
                nextSlot.gpuMemory,
                nextSlot.gpuAllocSize,
                nextSlot.mappedPtr,
                nextSlot.hostCoherent,
                unifiedCap)) {
            nextSlot.capacityBytes = unifiedTarget;
            nextSlot.usesStagingCopy = false;
            destroyInstanceBuffer(slot);
            slot = nextSlot;
        }
        // If freeing slot before reallocation failed to secure targetBytes, recover a minimal fallback slot within maxBytesPerFrame.
        if (slot.gpuBuffer == VK_NULL_HANDLE) {
            const uint64_t resFallback = currentTotalResidentBytes();
            const uint64_t remFallback = (resFallback < win_->vramBudgetCapBytes_)
                ? (win_->vramBudgetCapBytes_ - resFallback)
                : 0ULL;
            const VkDeviceSize fallbackCap = VkDeviceSize(std::min<uint64_t>(maxBytesPerFrame, remFallback));
            const size_t minBytes = std::min<size_t>(512 * 1024, static_cast<size_t>(fallbackCap));
            if (minBytes >= sizeof(SdfInstance) &&
                allocateMappedBuffer(
                    minBytes,
                    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                    nextSlot.gpuBuffer,
                    nextSlot.gpuMemory,
                    nextSlot.gpuAllocSize,
                    nextSlot.mappedPtr,
                    nextSlot.hostCoherent,
                    fallbackCap)) {
                nextSlot.capacityBytes = minBytes;
                nextSlot.usesStagingCopy = false;
                slot = nextSlot;
            }
        }
    }

    void updateAllocatedTelemetry() {
        win_->telemetry_.allocatedVramBytes = currentTotalResidentBytes();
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

    bool recordAtlasStripUpload(VkCommandBuffer cmd,
                                size_t frameIdx,
                                int minY,
                                int rowHeight,
                                int& outUploadedRows,
                                bool firstEverTransition) {
        outUploadedRows = 0;
        const auto& px = win_->glyphAtlas_.pixels16();
        if (px.empty() || atlasImage_ == VK_NULL_HANDLE || rowHeight <= 0) {
            outUploadedRows = std::max(0, rowHeight);
            return true;
        }

        minY = std::clamp(minY, 0, SdfGlyphAtlas::kAtlasHeight - 1);
        rowHeight = std::min(rowHeight, SdfGlyphAtlas::kAtlasHeight - minY);
        const size_t rowBytes = static_cast<size_t>(SdfGlyphAtlas::kAtlasWidth) * sizeof(uint16_t);

        // Stream atlas spans in bounded chunks (<= 4 MiB or remaining VRAM cap) so both startup/font rebuilds
        // and incremental glyph updates stay strictly within vramBudgetCapBytes_ and always make forward progress!
        auto& st = atlasStageSlots_[frameIdx];
        int chunkRows = rowHeight;
        const uint64_t residentBase = currentTotalResidentBytes();
        const uint64_t availIfReused = (residentBase >= st.allocSize && residentBase - st.allocSize < win_->vramBudgetCapBytes_)
            ? (win_->vramBudgetCapBytes_ - (residentBase - st.allocSize))
            : 0ULL;
        // If a runtime cap reduction made this completed staging slot exceed the remaining budget, shrink it!
        if (st.buffer != VK_NULL_HANDLE && st.allocSize > availIfReused) {
            destroyStagingSlot(st);
        }
        const uint64_t maxChunkBytes = std::min<uint64_t>(4ULL * 1024ULL * 1024ULL, availIfReused);
        if (st.buffer == VK_NULL_HANDLE || st.capacityBytes < static_cast<size_t>(chunkRows) * rowBytes) {
            const int maxRowsByCap = int(maxChunkBytes / std::max<size_t>(1, rowBytes));
            if (maxRowsByCap <= 0 && (st.buffer == VK_NULL_HANDLE || st.capacityBytes < rowBytes)) {
                return false;
            }
            if (maxRowsByCap > 0) {
                chunkRows = std::min(chunkRows, maxRowsByCap);
            } else {
                chunkRows = std::min(chunkRows, int(st.capacityBytes / std::max<size_t>(1, rowBytes)));
            }
        }
        if (chunkRows <= 0) return false;

        size_t byteCount = static_cast<size_t>(chunkRows) * rowBytes;
        if (st.capacityBytes < byteCount || st.buffer == VK_NULL_HANDLE) {
            if (st.buffer != VK_NULL_HANDLE &&
                currentTotalResidentBytes() + byteCount > win_->vramBudgetCapBytes_) {
                destroyStagingSlot(st);
            }
            const uint64_t residentNow = currentTotalResidentBytes();
            const VkDeviceSize atlasStageCap = (residentNow < win_->vramBudgetCapBytes_)
                ? VkDeviceSize(win_->vramBudgetCapBytes_ - residentNow)
                : VkDeviceSize(0);
            StagingSlot next{};
            bool ok = false;
            bool firstAttempt = true;
            while (atlasStageCap >= rowBytes && chunkRows >= 1) {
                byteCount = static_cast<size_t>(chunkRows) * rowBytes;
                // Only apply the 1 MiB reusable floor on the initial attempt when cap comfortably exceeds 1 MiB;
                // retries strictly shrink with the reduced row count so alignment rounding can never pin desiredCap!
                const size_t desiredCap = (firstAttempt && atlasStageCap >= 1024ULL * 1024ULL)
                    ? std::min<size_t>(static_cast<size_t>(atlasStageCap), std::max<size_t>(byteCount, 1024 * 1024))
                    : byteCount;
                firstAttempt = false;
                if (allocateMappedBuffer(
                        desiredCap,
                        VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                        next.buffer,
                        next.memory,
                        next.allocSize,
                        next.mappedPtr,
                        next.hostCoherent,
                        atlasStageCap)) {
                    next.capacityBytes = desiredCap;
                    ok = true;
                    break;
                }
                if (desiredCap > byteCount) continue; // Retry exact byteCount before shrinking chunkRows!
                if (chunkRows == 1) break;
                chunkRows = std::max(1, chunkRows / 2);
            }
            if (!ok) {
                // Fall back to existing smaller staging slot if still available
                if (st.buffer != VK_NULL_HANDLE && st.capacityBytes >= rowBytes) {
                    chunkRows = std::min(rowHeight, int(st.capacityBytes / rowBytes));
                    byteCount = static_cast<size_t>(chunkRows) * rowBytes;
                } else {
                    return false;
                }
            } else {
                destroyStagingSlot(st);
                st = next;
            }
        }

        const size_t pixelCount = static_cast<size_t>(chunkRows) * static_cast<size_t>(SdfGlyphAtlas::kAtlasWidth);
        const uint16_t* srcStart = px.data() + static_cast<size_t>(minY) * static_cast<size_t>(SdfGlyphAtlas::kAtlasWidth);
        copyAtlasRowsToStaging(st.mappedPtr, srcStart, pixelCount);
        if (!st.hostCoherent) {
            flushMappedRange(st.memory, 0, byteCount, st.allocSize);
        }

        VkImageMemoryBarrier toTransfer{};
        toTransfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toTransfer.oldLayout = firstEverTransition ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.image = atlasImage_;
        toTransfer.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        toTransfer.srcAccessMask = firstEverTransition ? 0 : VK_ACCESS_SHADER_READ_BIT;
        toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        df_->vkCmdPipelineBarrier(
            cmd,
            firstEverTransition ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &toTransfer);

        VkBufferImageCopy copyRegion{};
        copyRegion.bufferOffset = 0;
        copyRegion.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copyRegion.imageOffset = {0, minY, 0};
        copyRegion.imageExtent = {uint32_t(SdfGlyphAtlas::kAtlasWidth), uint32_t(chunkRows), 1};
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
        outUploadedRows = chunkRows;
        return true;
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

    void createImagePipeline() {
        if (descSetLayout_ == VK_NULL_HANDLE) return;
        VkDevice dev = win_->device();

        const VkPhysicalDeviceLimits& limits = win_->physicalDeviceProperties()->limits;
        maxTexDim_ = std::clamp<uint32_t>(limits.maxImageDimension2D, 256u, 4096u);

        VkFormatProperties rgbaProps{};
        vf_->vkGetPhysicalDeviceFormatProperties(win_->physicalDevice(), VK_FORMAT_R8G8B8A8_UNORM, &rgbaProps);
        const VkFormatFeatureFlags kMipBits =
            VK_FORMAT_FEATURE_BLIT_SRC_BIT |
            VK_FORMAT_FEATURE_BLIT_DST_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        rgbaLinearBlitSupported_ = (rgbaProps.optimalTilingFeatures & kMipBits) == kMipBits;

        VkSamplerCreateInfo sci{};
        sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sci.magFilter = VK_FILTER_LINEAR;
        sci.minFilter = VK_FILTER_LINEAR;
        sci.mipmapMode = rgbaLinearBlitSupported_ ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.minLod = 0.0f;
        sci.maxLod = rgbaLinearBlitSupported_ ? 16.0f : 0.0f;
        if (df_->vkCreateSampler(dev, &sci, nullptr, &imageSampler_) != VK_SUCCESS || imageSampler_ == VK_NULL_HANDLE) {
            return;
        }

        VkDescriptorSetLayoutBinding imgBinding{};
        imgBinding.binding = 0;
        imgBinding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        imgBinding.descriptorCount = 1;
        imgBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

        VkDescriptorSetLayoutCreateInfo dslci{};
        dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        dslci.bindingCount = 1;
        dslci.pBindings = &imgBinding;
        if (df_->vkCreateDescriptorSetLayout(dev, &dslci, nullptr, &imageDescSetLayout_) != VK_SUCCESS ||
            imageDescSetLayout_ == VK_NULL_HANDLE) {
            return;
        }

        VkDescriptorSetLayout setLayouts[2] = {descSetLayout_, imageDescSetLayout_};
        VkPushConstantRange pushRange{};
        pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
        pushRange.offset = 0;
        pushRange.size = sizeof(ImagePushConstants);

        VkPipelineLayoutCreateInfo plci{};
        plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        plci.setLayoutCount = 2;
        plci.pSetLayouts = setLayouts;
        plci.pushConstantRangeCount = 1;
        plci.pPushConstantRanges = &pushRange;
        if (df_->vkCreatePipelineLayout(dev, &plci, nullptr, &imagePipelineLayout_) != VK_SUCCESS ||
            imagePipelineLayout_ == VK_NULL_HANDLE) {
            return;
        }

        VkShaderModule vertMod = createShaderModule(shaders::kImageVertSpv, sizeof(shaders::kImageVertSpv));
        VkShaderModule fragMod = createShaderModule(shaders::kImageFragSpv, sizeof(shaders::kImageFragSpv));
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

        VkPipelineVertexInputStateCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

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

        // Premultiplied alpha blending matching premultiplied RGBA8 upload & shader opacity scaling
        VkPipelineColorBlendAttachmentState cbAtt{};
        cbAtt.blendEnable = VK_TRUE;
        cbAtt.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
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
        gpci.layout = imagePipelineLayout_;
        gpci.renderPass = win_->defaultRenderPass();

        df_->vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpci, nullptr, &imagePipeline_);

        df_->vkDestroyShaderModule(dev, vertMod, nullptr);
        df_->vkDestroyShaderModule(dev, fragMod, nullptr);
    }

    bool allocateImageDescriptorSet(VkDescriptorPool& outPool, VkDescriptorSet& outSet) {
        outPool = VK_NULL_HANDLE;
        outSet = VK_NULL_HANDLE;
        if (imageDescSetLayout_ == VK_NULL_HANDLE) return false;
        VkDevice dev = win_->device();

        for (auto& p : imageDescPools_) {
            if (p.pool != VK_NULL_HANDLE && p.allocated < p.capacity) {
                VkDescriptorSetAllocateInfo dsai{};
                dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
                dsai.descriptorPool = p.pool;
                dsai.descriptorSetCount = 1;
                dsai.pSetLayouts = &imageDescSetLayout_;
                if (df_->vkAllocateDescriptorSets(dev, &dsai, &outSet) == VK_SUCCESS && outSet != VK_NULL_HANDLE) {
                    ++p.allocated;
                    outPool = p.pool;
                    return true;
                }
            }
        }

        // Grow a new descriptor pool supporting individual descriptor freeing
        constexpr uint32_t kSetsPerPool = 64;
        VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSetsPerPool};
        VkDescriptorPoolCreateInfo dpci{};
        dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        dpci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        dpci.maxSets = kSetsPerPool;
        dpci.poolSizeCount = 1;
        dpci.pPoolSizes = &poolSize;
        VkDescriptorPool newPool = VK_NULL_HANDLE;
        if (df_->vkCreateDescriptorPool(dev, &dpci, nullptr, &newPool) != VK_SUCCESS || newPool == VK_NULL_HANDLE) {
            return false;
        }
        imageDescPools_.push_back({newPool, 0, kSetsPerPool});

        VkDescriptorSetAllocateInfo dsai{};
        dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        dsai.descriptorPool = newPool;
        dsai.descriptorSetCount = 1;
        dsai.pSetLayouts = &imageDescSetLayout_;
        if (df_->vkAllocateDescriptorSets(dev, &dsai, &outSet) == VK_SUCCESS && outSet != VK_NULL_HANDLE) {
            imageDescPools_.back().allocated = 1;
            outPool = newPool;
            return true;
        }
        // Roll back newly created descriptor pool when initial allocation fails.
        df_->vkDestroyDescriptorPool(dev, newPool, nullptr);
        imageDescPools_.pop_back();
        return false;
    }

    uint64_t imageBudgetBytes() const {
        // Steady-state image cache ceiling (independent of transient in-flight staging buffers).
        const uint64_t nonImageAlloc = steadyNonImageBytes();
        const uint64_t cap = win_->vramBudgetCapBytes_;
        const uint64_t remaining = (cap > nonImageAlloc) ? (cap - nonImageAlloc) : 0ULL;
        const uint64_t quarterCap = std::min<uint64_t>(256ULL * 1024ULL * 1024ULL, cap / 4ULL);
        return std::min<uint64_t>(quarterCap, remaining);
    }

    void destroyGpuImageResource(GpuImageResource& res) {
        VkDevice dev = win_->device();
        if (res.descSet != VK_NULL_HANDLE && res.descPool != VK_NULL_HANDLE) {
            df_->vkFreeDescriptorSets(dev, res.descPool, 1, &res.descSet);
            for (auto& p : imageDescPools_) {
                if (p.pool == res.descPool && p.allocated > 0) {
                    --p.allocated;
                    break;
                }
            }
            res.descSet = VK_NULL_HANDLE;
            res.descPool = VK_NULL_HANDLE;
        }
        if (res.view != VK_NULL_HANDLE) { df_->vkDestroyImageView(dev, res.view, nullptr); res.view = VK_NULL_HANDLE; }
        if (res.image != VK_NULL_HANDLE) { df_->vkDestroyImage(dev, res.image, nullptr); res.image = VK_NULL_HANDLE; }
        if (res.memory != VK_NULL_HANDLE) { df_->vkFreeMemory(dev, res.memory, nullptr); res.memory = VK_NULL_HANDLE; }
        res.allocBytes = 0;
    }

    void reclaimRetiredFrameResources(size_t frameIdx) {
        if (frameIdx < inFlightStaging_.size()) {
            for (auto& st : inFlightStaging_[frameIdx]) destroyStagingSlot(st);
            inFlightStaging_[frameIdx].clear();
        }
        if (frameIdx < inFlightImages_.size()) {
            inFlightImages_[frameIdx].clear();
        }
        for (size_t i = 0; i < retiredImages_.size();) {
            if (!retiredImages_[i] || retiredImages_[i].use_count() <= 1) {
                if (retiredImages_[i]) {
                    const uint64_t freedBytes = retiredImages_[i]->allocBytes;
                    destroyGpuImageResource(*retiredImages_[i]);
                    retiredImageBytes_ = (retiredImageBytes_ >= freedBytes) ? (retiredImageBytes_ - freedBytes) : 0;
                }
                retiredImages_[i] = std::move(retiredImages_.back());
                retiredImages_.pop_back();
            } else {
                ++i;
            }
        }
    }

    uint64_t currentTotalResidentBytes() const {
        return steadyNonImageBytes() + imageCacheBytes_ + retiredImageBytes_ + liveStagingBytes();
    }

    void evictImageCacheIfNeeded(uint64_t reserveGpuBytes, uint64_t reserveTotalBytes = 0) {
        const uint64_t budget = imageBudgetBytes();
        // Compare against active imageCacheBytes_ (excluding retiredImageBytes_), because moving an entry from
        // cached to retired cannot reduce their sum and would otherwise evict every offscreen texture on a small shortage.
        auto needsEvict = [&]() -> bool {
            if (imageCacheBytes_ + reserveGpuBytes > budget) return true;
            if (reserveTotalBytes > 0) {
                const uint64_t activeTotal = currentTotalResidentBytes() - retiredImageBytes_;
                if (activeTotal + reserveTotalBytes > win_->vramBudgetCapBytes_) return true;
            }
            return false;
        };
        while (needsEvict() && !imageCache_.empty()) {
            auto victim = imageCache_.end();
            uint64_t oldestFrame = UINT64_MAX;
            for (auto it = imageCache_.begin(); it != imageCache_.end(); ++it) {
                if (!it->second) continue;
                if (it->second->lastUsedFrame >= frameCounter_) continue;
                if (it->second->lastUsedFrame < oldestFrame) {
                    oldestFrame = it->second->lastUsedFrame;
                    victim = it;
                }
            }
            if (victim == imageCache_.end()) break;
            const uint64_t bytes = victim->second->allocBytes;
            imageCacheBytes_ = (imageCacheBytes_ >= bytes) ? (imageCacheBytes_ - bytes) : 0;
            retiredImageBytes_ += bytes;
            retiredImages_.push_back(std::move(victim->second));
            imageCache_.erase(victim);
        }
    }

    std::shared_ptr<GpuImageResource> acquireOrUploadImage(VkCommandBuffer cmd,
                                                           size_t frameIdx,
                                                           const std::shared_ptr<const CanvasImageBlob>& blob,
                                                           uint64_t& frameStagingBytes,
                                                           bool& deferredForStagingOut,
                                                           uint64_t& minDeferredGpuBytesOut) {
        if (!blob || blob->encodedBytes.empty() || imageSampler_ == VK_NULL_HANDLE) return nullptr;
        const std::string key = !blob->sha256Hex.empty()
            ? blob->sha256Hex
            : (std::to_string(blob->contentHash) + ":" + std::to_string(blob->encodedBytes.size()));

        std::shared_ptr<GpuImageResource> existingRes;
        if (auto it = imageCache_.find(key); it != imageCache_.end() && it->second) {
            const bool canAttemptUpgrade =
                it->second->downscaledForStaging &&
                frameStagingBytes == 0 && liveStagingBytes() == 0 && retiredImageBytes_ == 0 &&
                std::max(blob->pixelWidth, blob->pixelHeight) > std::max(it->second->width, it->second->height);
            if (!canAttemptUpgrade) {
                it->second->lastUsedFrame = frameCounter_;
                return it->second;
            }
            // Keep existingRes alive in cache until a strictly higher-resolution replacement succeeds!
            existingRes = it->second;
        }
        auto fallbackExisting = [&]() -> std::shared_ptr<GpuImageResource> {
            if (existingRes) {
                existingRes->downscaledForStaging = false;
                existingRes->lastUsedFrame = frameCounter_;
                return existingRes;
            }
            return nullptr;
        };
        if (!existingRes && failedImageKeys_.count(key)) return nullptr;

        constexpr uint64_t kMaxStagingBytesPerFrame = 64ULL * 1024ULL * 1024ULL;
        const uint64_t budget = imageBudgetBytes();
        const uint32_t existingLongest = existingRes ? std::max(existingRes->width, existingRes->height) : 0u;

        // Estimate upload + mipmapped GPU footprint before allocating and downscale/defer when over budget.
        uint32_t targetMaxDim = maxTexDim_;
        auto estimateFootprint = [&](uint32_t dimCap, uint64_t& outStageBytes, uint64_t& outGpuBytes) {
            uint32_t ew = blob->pixelWidth > 0 ? blob->pixelWidth : dimCap;
            uint32_t eh = blob->pixelHeight > 0 ? blob->pixelHeight : dimCap;
            const uint32_t longest = std::max(ew, eh);
            if (longest > dimCap && dimCap > 0) {
                const double s = double(dimCap) / double(longest);
                ew = std::max<uint32_t>(1, uint32_t(std::round(ew * s)));
                eh = std::max<uint32_t>(1, uint32_t(std::round(eh * s)));
            }
            outStageBytes = uint64_t(ew) * uint64_t(eh) * 4ULL;
            outGpuBytes = (rgbaLinearBlitSupported_ ? ((outStageBytes * 4ULL + 2ULL) / 3ULL) : outStageBytes) + 65536ULL;
        };

        VkDevice dev = win_->device();
        StagingSlot stage{};
        std::shared_ptr<GpuImageResource> res;
        uint32_t w = 0, h = 0, mipLevels = 1;
        size_t totalBytes = 0;

        while (true) {
            if (existingRes && targetMaxDim <= existingLongest) {
                return fallbackExisting();
            }
            uint64_t estStage = 0, estGpu = 0;
            estimateFootprint(targetMaxDim, estStage, estGpu);
            evictImageCacheIfNeeded(estGpu, estStage + estGpu);

            const uint64_t residentNow = currentTotalResidentBytes();
            const uint64_t liveStage = liveStagingBytes();
            const uint64_t transientBytes = liveStage + retiredImageBytes_;
            const bool overTotalCap = (residentNow + estStage + estGpu > win_->vramBudgetCapBytes_);
            const bool overImageBudget = (imageCacheBytes_ + retiredImageBytes_ + estGpu > budget);
            const bool overVram = overImageBudget || overTotalCap;
            const bool overStage = (frameStagingBytes + estStage > kMaxStagingBytesPerFrame);
            if (overVram || overStage) {
                // If pressure is purely transient (from earlier per-frame staging, in-flight staging, or retired
                // offscreen textures awaiting next-frame reclamation), defer at full resolution instead of baking a
                // downscaled placeholder!
                const bool hasTransient = (frameStagingBytes > 0) || (liveStage > 0) || (retiredImageBytes_ > 0);
                const bool fitsAfterReclaim =
                    (estStage <= kMaxStagingBytesPerFrame) &&
                    (imageCacheBytes_ + estGpu <= budget) &&
                    ((residentNow - transientBytes) + estStage + estGpu <= win_->vramBudgetCapBytes_);
                if (!existingRes && hasTransient && fitsAfterReclaim) {
                    if (frameStagingBytes > 0 || liveStage > 0) deferredForStagingOut = true;
                    if (retiredImageBytes_ > 0) minDeferredGpuBytesOut = std::min(minDeferredGpuBytesOut, estGpu);
                    return nullptr;
                }
                if (targetMaxDim > 128) {
                    targetMaxDim = std::max<uint32_t>(128, targetMaxDim / 2);
                    continue;
                }
                if (!existingRes && overStage && frameStagingBytes > 0 && estStage <= kMaxStagingBytesPerFrame) {
                    deferredForStagingOut = true;
                }
                if (!existingRes && overVram && estGpu <= budget) {
                    minDeferredGpuBytesOut = std::min(minDeferredGpuBytesOut, estGpu);
                }
                return fallbackExisting();
            }

            QImage rgba = ClipboardCodec::decodeImageBlobPremultiplied(blob, int(targetMaxDim));
            if (rgba.isNull() || rgba.width() <= 0 || rgba.height() <= 0) {
                if (!existingRes && failedImageKeys_.size() < 256) failedImageKeys_.insert(key);
                return fallbackExisting();
            }
            if (rgba.format() != QImage::Format_RGBA8888_Premultiplied) {
                rgba = rgba.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
            }
            w = uint32_t(rgba.width());
            h = uint32_t(rgba.height());
            if (existingRes && std::max(w, h) <= existingLongest) {
                return fallbackExisting();
            }
            const size_t rowBytes = size_t(w) * 4u;
            totalBytes = rowBytes * size_t(h);
            mipLevels = rgbaLinearBlitSupported_
                ? (uint32_t(std::floor(std::log2(double(std::max(w, h))))) + 1u)
                : 1u;

            stage = StagingSlot{};
            const uint64_t remainingStageCap =
                (frameStagingBytes < kMaxStagingBytesPerFrame)
                    ? (kMaxStagingBytesPerFrame - frameStagingBytes)
                    : 0ULL;
            const uint64_t residentPreStage = currentTotalResidentBytes();
            const uint64_t remainingTotalCap =
                (residentPreStage < win_->vramBudgetCapBytes_)
                    ? (win_->vramBudgetCapBytes_ - residentPreStage)
                    : 0ULL;
            const VkDeviceSize effectiveStageCap = VkDeviceSize(std::min(remainingStageCap, remainingTotalCap));
            VkDeviceSize reqStageAlloc = 0;
            if (effectiveStageCap == 0 ||
                !allocateMappedBuffer(
                    totalBytes,
                    VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                    stage.buffer, stage.memory, stage.allocSize, stage.mappedPtr, stage.hostCoherent,
                    effectiveStageCap, &reqStageAlloc)) {
                if (reqStageAlloc > effectiveStageCap) {
                    const uint64_t liveStgNow = liveStagingBytes();
                    const uint64_t transNow = liveStgNow + retiredImageBytes_;
                    const bool hasTransNow = (frameStagingBytes > 0) || (liveStgNow > 0) || (retiredImageBytes_ > 0);
                    if (!existingRes && hasTransNow && uint64_t(reqStageAlloc) <= kMaxStagingBytesPerFrame &&
                        (residentPreStage - transNow) + uint64_t(reqStageAlloc) + estGpu <= win_->vramBudgetCapBytes_) {
                        if (frameStagingBytes > 0 || liveStgNow > 0) deferredForStagingOut = true;
                        if (retiredImageBytes_ > 0) minDeferredGpuBytesOut = std::min(minDeferredGpuBytesOut, estGpu);
                        return nullptr;
                    }
                    if (targetMaxDim > 128) {
                        targetMaxDim = std::max<uint32_t>(128, targetMaxDim / 2);
                        continue;
                    }
                }
                return fallbackExisting();
            }
            stage.capacityBytes = totalBytes;

            res = std::make_shared<GpuImageResource>();
            res->key = key;
            res->width = w;
            res->height = h;
            res->mipLevels = mipLevels;
            res->lastUsedFrame = frameCounter_;

            VkImageCreateInfo ici{};
            ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
            ici.imageType = VK_IMAGE_TYPE_2D;
            ici.format = VK_FORMAT_R8G8B8A8_UNORM;
            ici.extent = {w, h, 1};
            ici.mipLevels = mipLevels;
            ici.arrayLayers = 1;
            ici.samples = VK_SAMPLE_COUNT_1_BIT;
            ici.tiling = VK_IMAGE_TILING_OPTIMAL;
            ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                        (mipLevels > 1 ? static_cast<VkImageUsageFlags>(VK_IMAGE_USAGE_TRANSFER_SRC_BIT)
                                       : static_cast<VkImageUsageFlags>(0));
            ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

            if (df_->vkCreateImage(dev, &ici, nullptr, &res->image) != VK_SUCCESS || res->image == VK_NULL_HANDLE) {
                destroyStagingSlot(stage);
                return fallbackExisting();
            }

            VkMemoryRequirements memReq{};
            df_->vkGetImageMemoryRequirements(dev, res->image, &memReq);
            if (imageCacheBytes_ + retiredImageBytes_ + memReq.size > budget ||
                currentTotalResidentBytes() + stage.allocSize + memReq.size > win_->vramBudgetCapBytes_) {
                evictImageCacheIfNeeded(memReq.size, stage.allocSize + memReq.size);
            }
            const uint64_t residentAtImg = currentTotalResidentBytes();
            const uint64_t liveStageAtImg = liveStagingBytes();
            const uint64_t transAtImg = liveStageAtImg + retiredImageBytes_;
            const bool imgOverBudget = (imageCacheBytes_ + retiredImageBytes_ + memReq.size > budget);
            const bool imgOverTotal = (residentAtImg + stage.allocSize + memReq.size > win_->vramBudgetCapBytes_);
            if (imgOverBudget || imgOverTotal) {
                const uint64_t actualGpu = uint64_t(memReq.size);
                const uint64_t actualStage = uint64_t(stage.allocSize);
                destroyGpuImageResource(*res);
                destroyStagingSlot(stage);
                const bool hasTransImg = (frameStagingBytes > 0) || (liveStageAtImg > 0) || (retiredImageBytes_ > 0);
                if (!existingRes && hasTransImg &&
                    actualStage <= kMaxStagingBytesPerFrame &&
                    imageCacheBytes_ + actualGpu <= budget &&
                    (residentAtImg - transAtImg) + actualStage + actualGpu <= win_->vramBudgetCapBytes_) {
                    if (frameStagingBytes > 0 || liveStageAtImg > 0) deferredForStagingOut = true;
                    if (retiredImageBytes_ > 0) minDeferredGpuBytesOut = std::min(minDeferredGpuBytesOut, actualGpu);
                    return nullptr;
                }
                if (targetMaxDim > 128) {
                    targetMaxDim = std::max<uint32_t>(128, targetMaxDim / 2);
                    continue;
                }
                if (!existingRes && actualGpu <= budget) {
                    minDeferredGpuBytesOut = std::min(minDeferredGpuBytesOut, actualGpu);
                }
                return fallbackExisting();
            }

            uint32_t imgMemIdx = 0;
            if (!findMemoryType(memReq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, imgMemIdx)) {
                destroyGpuImageResource(*res);
                destroyStagingSlot(stage);
                return fallbackExisting();
            }

            VkMemoryAllocateInfo mai{};
            mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            mai.allocationSize = memReq.size;
            mai.memoryTypeIndex = imgMemIdx;
            if (df_->vkAllocateMemory(dev, &mai, nullptr, &res->memory) != VK_SUCCESS ||
                df_->vkBindImageMemory(dev, res->image, res->memory, 0) != VK_SUCCESS) {
                destroyGpuImageResource(*res);
                destroyStagingSlot(stage);
                if (targetMaxDim > 128) {
                    targetMaxDim = std::max<uint32_t>(128, targetMaxDim / 2);
                    continue;
                }
                return fallbackExisting();
            }
            res->allocBytes = memReq.size;
            res->downscaledForStaging = false;

            for (uint32_t y = 0; y < h; ++y) {
                std::memcpy(stage.mappedPtr + size_t(y) * rowBytes, rgba.constScanLine(int(y)), rowBytes);
            }
            if (!stage.hostCoherent) {
                flushMappedRange(stage.memory, 0, totalBytes, stage.allocSize);
            }
            break;
        }

        VkImageViewCreateInfo ivci{};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = res->image;
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = VK_FORMAT_R8G8B8A8_UNORM;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mipLevels, 0, 1};
        if (df_->vkCreateImageView(dev, &ivci, nullptr, &res->view) != VK_SUCCESS || res->view == VK_NULL_HANDLE) {
            destroyGpuImageResource(*res);
            destroyStagingSlot(stage);
            return fallbackExisting();
        }

        if (!allocateImageDescriptorSet(res->descPool, res->descSet)) {
            destroyGpuImageResource(*res);
            destroyStagingSlot(stage);
            return fallbackExisting();
        }

        VkDescriptorImageInfo dii{};
        dii.sampler = imageSampler_;
        dii.imageView = res->view;
        dii.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        VkWriteDescriptorSet wds{};
        wds.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        wds.dstSet = res->descSet;
        wds.dstBinding = 0;
        wds.descriptorCount = 1;
        wds.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        wds.pImageInfo = &dii;
        df_->vkUpdateDescriptorSets(dev, 1, &wds, 0, nullptr);

        // Transition all mip levels UNDEFINED -> TRANSFER_DST_OPTIMAL
        VkImageMemoryBarrier toTransfer{};
        toTransfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toTransfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.image = res->image;
        toTransfer.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mipLevels, 0, 1};
        toTransfer.srcAccessMask = 0;
        toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        df_->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                  0, 0, nullptr, 0, nullptr, 1, &toTransfer);

        VkBufferImageCopy copyRegion{};
        copyRegion.bufferOffset = 0;
        copyRegion.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copyRegion.imageExtent = {w, h, 1};
        df_->vkCmdCopyBufferToImage(cmd, stage.buffer, res->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copyRegion);

        if (mipLevels > 1) {
            int32_t mipW = int32_t(w);
            int32_t mipH = int32_t(h);
            for (uint32_t m = 1; m < mipLevels; ++m) {
                VkImageMemoryBarrier toSrc{};
                toSrc.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                toSrc.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                toSrc.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                toSrc.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                toSrc.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                toSrc.image = res->image;
                toSrc.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, m - 1, 1, 0, 1};
                toSrc.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                toSrc.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                df_->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                          0, 0, nullptr, 0, nullptr, 1, &toSrc);

                const int32_t nextW = std::max(1, mipW / 2);
                const int32_t nextH = std::max(1, mipH / 2);
                VkImageBlit blit{};
                blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m - 1, 0, 1};
                blit.srcOffsets[0] = {0, 0, 0};
                blit.srcOffsets[1] = {mipW, mipH, 1};
                blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1};
                blit.dstOffsets[0] = {0, 0, 0};
                blit.dstOffsets[1] = {nextW, nextH, 1};
                df_->vkCmdBlitImage(cmd,
                                    res->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                    res->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                    1, &blit, VK_FILTER_LINEAR);

                VkImageMemoryBarrier toShader{};
                toShader.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                toShader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                toShader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                toShader.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                toShader.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                toShader.image = res->image;
                toShader.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, m - 1, 1, 0, 1};
                toShader.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                toShader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                df_->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                          0, 0, nullptr, 0, nullptr, 1, &toShader);

                mipW = nextW;
                mipH = nextH;
            }
            // Transition final mip level TRANSFER_DST -> SHADER_READ_ONLY
            VkImageMemoryBarrier lastToShader{};
            lastToShader.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            lastToShader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            lastToShader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            lastToShader.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            lastToShader.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            lastToShader.image = res->image;
            lastToShader.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, mipLevels - 1, 1, 0, 1};
            lastToShader.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            lastToShader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            df_->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                      0, 0, nullptr, 0, nullptr, 1, &lastToShader);
        } else {
            VkImageMemoryBarrier toShader{};
            toShader.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            toShader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            toShader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            toShader.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toShader.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toShader.image = res->image;
            toShader.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            toShader.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            toShader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            df_->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                      0, 0, nullptr, 0, nullptr, 1, &toShader);
        }

        if (existingRes) {
            const uint64_t oldBytes = existingRes->allocBytes;
            imageCacheBytes_ = (imageCacheBytes_ >= oldBytes) ? (imageCacheBytes_ - oldBytes) : 0;
            retiredImageBytes_ += oldBytes;
            retiredImages_.push_back(std::move(existingRes));
        }
        inFlightStaging_[frameIdx].push_back(stage);
        inFlightImages_[frameIdx].push_back(res);
        imageCache_[key] = res;
        imageCacheBytes_ += res->allocBytes;
        frameStagingBytes += uint64_t(stage.allocSize);
        return res;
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
    bool atlasLayoutInitialized_ = false;
    bool atlasFullUploadInProgress_ = false;
    int atlasFullUploadNextRow_ = 0;
    size_t atlasZeroProgressFrames_ = 0;
    uint64_t atlasAllocBytes_ = 0;

    VkDescriptorSetLayout descSetLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool descPool_ = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> descSets_;

    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;

    VkDescriptorSetLayout imageDescSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout imagePipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline imagePipeline_ = VK_NULL_HANDLE;
    VkSampler imageSampler_ = VK_NULL_HANDLE;
    std::vector<ImageDescPool> imageDescPools_;
    bool rgbaLinearBlitSupported_ = false;
    uint32_t maxTexDim_ = 4096;
    uint64_t frameCounter_ = 0;
    uint64_t imageCacheBytes_ = 0;
    uint64_t retiredImageBytes_ = 0;
    std::unordered_map<std::string, std::shared_ptr<GpuImageResource>> imageCache_;
    std::unordered_set<std::string> failedImageKeys_;
    std::vector<std::vector<std::shared_ptr<GpuImageResource>>> inFlightImages_;
    std::vector<std::vector<StagingSlot>> inFlightStaging_;
    std::vector<std::shared_ptr<GpuImageResource>> retiredImages_;

    std::vector<InstanceRingSlot> instanceBuffers_;
    std::vector<StagingSlot> atlasStageSlots_;
    std::vector<SdfInstance> frameInstances_;
    std::vector<GpuImageDrawItem> frameImages_;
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
    auto canAcceptDrop = [](const QMimeData* md) -> bool {
        if (!md) return false;
        if (md->hasImage() ||
            md->hasFormat(QStringLiteral("image/png")) ||
            md->hasFormat(QStringLiteral("image/jpeg")) ||
            md->hasFormat(QStringLiteral("image/webp")) ||
            md->hasFormat(QStringLiteral("image/bmp")) ||
            md->hasFormat(QStringLiteral("image/gif"))) {
            return true;
        }
        if (md->hasUrls()) {
            for (const QUrl& u : md->urls()) {
                if (!u.isLocalFile()) continue;
                const QString ext = QFileInfo(u.toLocalFile()).suffix().toLower();
                if (ext == QLatin1String("cdxml") || ext == QLatin1String("mol") || ext == QLatin1String("sdf") ||
                    ext == QLatin1String("png") || ext == QLatin1String("jpg") || ext == QLatin1String("jpeg") ||
                    ext == QLatin1String("webp") || ext == QLatin1String("bmp") || ext == QLatin1String("gif") ||
                    ext == QLatin1String("svg")) {
                    return true;
                }
            }
        }
        return false;
    };
    if (e->type() == QEvent::DragEnter) {
        auto* de = static_cast<QDragEnterEvent*>(e);
        if (canAcceptDrop(de->mimeData())) {
            de->setDropAction(Qt::CopyAction);
            de->accept();
            return true;
        }
    } else if (e->type() == QEvent::DragMove) {
        auto* dm = static_cast<QDragMoveEvent*>(e);
        if (canAcceptDrop(dm->mimeData())) {
            dm->setDropAction(Qt::CopyAction);
            dm->accept();
            return true;
        }
    } else if (e->type() == QEvent::Drop) {
        auto* dr = static_cast<QDropEvent*>(e);
        const QMimeData* md = dr->mimeData();
        if (canAcceptDrop(md)) {
            // Qt 6 QDropEvent::position() is already in window-local logical pixels.
            const QPointF posPx = dr->position();
            if (md->hasUrls()) {
                QList<QUrl> localUrls;
                for (const QUrl& u : md->urls()) {
                    if (u.isLocalFile()) localUrls.push_back(u);
                }
                if (!localUrls.isEmpty()) {
                    dr->setDropAction(Qt::CopyAction);
                    dr->accept();
                    emit canvasUrlsDropped(localUrls, posPx);
                    return true;
                }
            }
            QByteArray rawImg;
            for (const char* mime : {"image/png", "image/jpeg", "image/webp", "image/bmp", "image/gif"}) {
                if (md->hasFormat(QLatin1String(mime))) {
                    rawImg = md->data(QLatin1String(mime));
                    if (!rawImg.isEmpty()) break;
                }
            }
            QImage qimg;
            if (rawImg.isEmpty() && md->hasImage()) {
                qimg = qvariant_cast<QImage>(md->imageData());
            }
            if (!rawImg.isEmpty() || !qimg.isNull()) {
                dr->setDropAction(Qt::CopyAction);
                dr->accept();
                emit canvasImageDataDropped(rawImg, qimg, posPx);
                return true;
            }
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

// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VulkanMol3DWindow.hpp"
#include "VulkanOffscreen3D.hpp"
#include "generated_shaders.hpp"
static_assert(JCHEMDRAFT_GENERATED_SHADERS_SCHEMA == 210,
              "Stale generated_shaders.hpp ABI detected (expected schema 210 for 304-byte UBO & 6-vertex cylinder quad)");

#include <QCoreApplication>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QLineF>
#include <QMimeData>
#include <QNativeGestureEvent>
#include <QPainter>
#include <QVulkanDeviceFunctions>
#include <QVulkanFunctions>
#include <algorithm>
#include <cstring>

namespace xdc::gpu3d {

class VulkanMol3DRenderer : public QVulkanWindowRenderer {
public:
    explicit VulkanMol3DRenderer(VulkanMol3DWindow* win) : win_(win) {}

    void initResources() override {
        VkDevice dev = win_->device();
        df_ = win_->vulkanInstance()->deviceFunctions(dev);
        vf_ = win_->vulkanInstance()->functions();

        adapterInfo_ = VulkanDeviceSelector::inspectPhysicalDevice(
            win_->physicalDevice(), 0, win_->vulkanInstance()->vkInstance());
#if defined(__APPLE__)
        win_->telemetry_.activeBackendName = "Vulkan 3D Ray-Cast + Compute (MoltenVK)";
#else
        win_->telemetry_.activeBackendName = "Vulkan 3D Ray-Cast + Compute";
#endif
        win_->telemetry_.adapterName = adapterInfo_.deviceName;
        win_->telemetry_.memoryStrategy = adapterInfo_.recommendedStrategy;

        const int frames = std::max(1, win_->concurrentFrameCount());
        frameSlots_.resize(size_t(frames));

        // Descriptor set layout (binding 0 = Mol3DSceneUBO)
        VkDescriptorSetLayoutBinding uboBind{};
        uboBind.binding = 0;
        uboBind.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        uboBind.descriptorCount = 1;
        uboBind.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

        VkDescriptorSetLayoutCreateInfo dslci{};
        dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        dslci.bindingCount = 1;
        dslci.pBindings = &uboBind;
        if (df_->vkCreateDescriptorSetLayout(dev, &dslci, nullptr, &descSetLayout_) != VK_SUCCESS) {
            descSetLayout_ = VK_NULL_HANDLE;
            return;
        }

        VkPipelineLayoutCreateInfo plci{};
        plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        plci.setLayoutCount = 1;
        plci.pSetLayouts = &descSetLayout_;
        if (df_->vkCreatePipelineLayout(dev, &plci, nullptr, &pipeLayout_) != VK_SUCCESS) {
            pipeLayout_ = VK_NULL_HANDLE;
            df_->vkDestroyDescriptorSetLayout(dev, descSetLayout_, nullptr);
            descSetLayout_ = VK_NULL_HANDLE;
            return;
        }

        // 2D HUD Overlay descriptor layout (set 1, binding 0 = combined image sampler for `image_quad.frag`)
        VkDescriptorSetLayoutBinding texBind{};
        texBind.binding = 0;
        texBind.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        texBind.descriptorCount = 1;
        texBind.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutCreateInfo texDslci{};
        texDslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        texDslci.bindingCount = 1;
        texDslci.pBindings = &texBind;
        if (df_->vkCreateDescriptorSetLayout(dev, &texDslci, nullptr, &hudTexLayout_) != VK_SUCCESS) {
            hudTexLayout_ = VK_NULL_HANDLE;
        }

        if (hudTexLayout_ != VK_NULL_HANDLE) {
            VkSamplerCreateInfo sci{};
            sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
            sci.magFilter = VK_FILTER_LINEAR;
            sci.minFilter = VK_FILTER_LINEAR;
            sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
            sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            if (df_->vkCreateSampler(dev, &sci, nullptr, &hudSampler_) != VK_SUCCESS) {
                hudSampler_ = VK_NULL_HANDLE;
            }

            VkDescriptorSetLayout hudSetLayouts[2] = {descSetLayout_, hudTexLayout_};
            VkPushConstantRange hudPushRange{};
            hudPushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
            hudPushRange.offset = 0;
            hudPushRange.size = sizeof(HudPushConstants);

            VkPipelineLayoutCreateInfo hplci{};
            hplci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
            hplci.setLayoutCount = 2;
            hplci.pSetLayouts = hudSetLayouts;
            hplci.pushConstantRangeCount = 1;
            hplci.pPushConstantRanges = &hudPushRange;
            if (df_->vkCreatePipelineLayout(dev, &hplci, nullptr, &hudPipeLayout_) != VK_SUCCESS) {
                hudPipeLayout_ = VK_NULL_HANDLE;
            }
        }

        VkDescriptorPoolSize poolSz[2] = {
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, uint32_t(frames * 2)},
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, uint32_t(frames)}
        };
        VkDescriptorPoolCreateInfo dpci{};
        dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        dpci.maxSets = uint32_t(frames * 3);
        dpci.poolSizeCount = 2;
        dpci.pPoolSizes = poolSz;
        if (df_->vkCreateDescriptorPool(dev, &dpci, nullptr, &descPool_) != VK_SUCCESS) {
            descPool_ = VK_NULL_HANDLE;
            return;
        }

        for (int i = 0; i < frames; ++i) {
            auto& slot = frameSlots_[size_t(i)];
            ensureHostBuffer(slot.ubo, sizeof(Mol3DSceneUBO), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
            ensureHostBuffer(slot.hudUbo, sizeof(HudCameraUBO), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
            ensureHostBuffer(slot.spheres, 256 * sizeof(SphereImpostorInstance), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
            ensureHostBuffer(slot.cylinders, 256 * sizeof(CylinderImpostorInstance), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
            if (!slot.ubo.buf) continue;

            VkDescriptorSetAllocateInfo dsai{};
            dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            dsai.descriptorPool = descPool_;
            dsai.descriptorSetCount = 1;
            dsai.pSetLayouts = &descSetLayout_;
            if (df_->vkAllocateDescriptorSets(dev, &dsai, &slot.descSet) != VK_SUCCESS) {
                slot.descSet = VK_NULL_HANDLE;
                continue;
            }

            VkDescriptorBufferInfo dbi{slot.ubo.buf, 0, sizeof(Mol3DSceneUBO)};
            VkWriteDescriptorSet wds{};
            wds.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            wds.dstSet = slot.descSet;
            wds.dstBinding = 0;
            wds.descriptorCount = 1;
            wds.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            wds.pBufferInfo = &dbi;
            df_->vkUpdateDescriptorSets(dev, 1, &wds, 0, nullptr);

            if (slot.hudUbo.buf && hudTexLayout_ != VK_NULL_HANDLE) {
                if (df_->vkAllocateDescriptorSets(dev, &dsai, &slot.hudCamSet) == VK_SUCCESS) {
                    VkDescriptorBufferInfo hdbi{slot.hudUbo.buf, 0, sizeof(HudCameraUBO)};
                    VkWriteDescriptorSet hwds{};
                    hwds.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                    hwds.dstSet = slot.hudCamSet;
                    hwds.dstBinding = 0;
                    hwds.descriptorCount = 1;
                    hwds.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
                    hwds.pBufferInfo = &hdbi;
                    df_->vkUpdateDescriptorSets(dev, 1, &hwds, 0, nullptr);
                }
                VkDescriptorSetAllocateInfo tdsai{};
                tdsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
                tdsai.descriptorPool = descPool_;
                tdsai.descriptorSetCount = 1;
                tdsai.pSetLayouts = &hudTexLayout_;
                if (df_->vkAllocateDescriptorSets(dev, &tdsai, &slot.hudTexSet) != VK_SUCCESS) {
                    slot.hudTexSet = VK_NULL_HANDLE;
                }
            }
        }

        createPipelines();
        emit win_->telemetryUpdated(win_->telemetry_);
    }

    void initSwapChainResources() override {}
    void releaseSwapChainResources() override {}

    void releaseResources() override {
        VkDevice dev = win_->device();
        if (!df_) return;
        df_->vkDeviceWaitIdle(dev);

        for (VkPipeline* p : {&pipeSphere_, &pipeSphereTranslucent_, &pipeCylinder_, &pipeCylinderTranslucent_,
                              &pipeMeshOpaque_, &pipeMeshBack_, &pipeMeshFront_, &pipeHudQuad_}) {
            if (*p) { df_->vkDestroyPipeline(dev, *p, nullptr); *p = VK_NULL_HANDLE; }
        }
        for (auto& slot : frameSlots_) {
            if (slot.submittedNonEmpty) {
                win_->completedFrameCount_ += 1;
                slot.submittedNonEmpty = false;
            }
            destroyHudTexture(slot);
            destroyHostBuffer(slot.hudStaging);
            destroyHostBuffer(slot.hudUbo);
            destroyHostBuffer(slot.ubo);
            destroyHostBuffer(slot.spheres);
            destroyHostBuffer(slot.cylinders);
            destroyHostBuffer(slot.meshVerts);
            destroyHostBuffer(slot.meshIdx);
        }
        frameSlots_.clear();

        if (hudSampler_) { df_->vkDestroySampler(dev, hudSampler_, nullptr); hudSampler_ = VK_NULL_HANDLE; }
        if (descPool_) { df_->vkDestroyDescriptorPool(dev, descPool_, nullptr); descPool_ = VK_NULL_HANDLE; }
        if (hudPipeLayout_) { df_->vkDestroyPipelineLayout(dev, hudPipeLayout_, nullptr); hudPipeLayout_ = VK_NULL_HANDLE; }
        if (hudTexLayout_) { df_->vkDestroyDescriptorSetLayout(dev, hudTexLayout_, nullptr); hudTexLayout_ = VK_NULL_HANDLE; }
        if (pipeLayout_) { df_->vkDestroyPipelineLayout(dev, pipeLayout_, nullptr); pipeLayout_ = VK_NULL_HANDLE; }
        if (descSetLayout_) { df_->vkDestroyDescriptorSetLayout(dev, descSetLayout_, nullptr); descSetLayout_ = VK_NULL_HANDLE; }
    }

    void startNextFrame() override {
        const int frameIdx = win_->currentFrame();
        auto& slot = frameSlots_[size_t(frameIdx)];
        // QVulkanWindow waits on `slot`'s previous command-buffer VkFence before entering startNextFrame() for `frameIdx`,
        // so any prior non-empty submission on this slot is now fence-confirmed completed on the GPU!
        if (slot.submittedNonEmpty) {
            win_->completedFrameCount_ += 1;
            slot.submittedNonEmpty = false;
        }
        const QSize swapSz = win_->swapChainImageSize();
        if (swapSz.width() <= 0 || swapSz.height() <= 0) {
            win_->frameReady();
            return;
        }
        const float dpr = std::max(0.5f, float(win_->devicePixelRatio()));

        batch_.spheres.clear();
        batch_.cylinders.clear();
        batch_.meshVertices.clear();
        batch_.meshIndices.clear();
        batch_.meshShellRanges.clear();
        batch_.hudOverlayImage = QImage();
        if (win_->frameBuildCb_) {
            win_->frameBuildCb_(swapSz, dpr, batch_);
        }

        bool uboReady = false;
        if (slot.ubo.mapped) {
            std::memcpy(slot.ubo.mapped, &batch_.ubo, sizeof(Mol3DSceneUBO));
            uboReady = flushHostBuffer(slot.ubo, sizeof(Mol3DSceneUBO));
        }

        bool spheresReady = false;
        if (!batch_.spheres.empty()) {
            VkDeviceSize bytes = batch_.spheres.size() * sizeof(SphereImpostorInstance);
            ensureHostBuffer(slot.spheres, bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
            if (slot.spheres.mapped) {
                std::memcpy(slot.spheres.mapped, batch_.spheres.data(), bytes);
                spheresReady = flushHostBuffer(slot.spheres, bytes);
            }
        }
        bool cylindersReady = false;
        if (!batch_.cylinders.empty()) {
            VkDeviceSize bytes = batch_.cylinders.size() * sizeof(CylinderImpostorInstance);
            ensureHostBuffer(slot.cylinders, bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
            if (slot.cylinders.mapped) {
                std::memcpy(slot.cylinders.mapped, batch_.cylinders.data(), bytes);
                cylindersReady = flushHostBuffer(slot.cylinders, bytes);
            }
        }
        bool meshReady = false;
        if (!batch_.meshVertices.empty() && !batch_.meshIndices.empty()) {
            VkDeviceSize vBytes = batch_.meshVertices.size() * sizeof(MeshVertex3D);
            VkDeviceSize iBytes = batch_.meshIndices.size() * sizeof(uint32_t);
            ensureHostBuffer(slot.meshVerts, vBytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
            ensureHostBuffer(slot.meshIdx, iBytes, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
            bool vOk = false, iOk = false;
            if (slot.meshVerts.mapped) {
                std::memcpy(slot.meshVerts.mapped, batch_.meshVertices.data(), vBytes);
                vOk = flushHostBuffer(slot.meshVerts, vBytes);
            }
            if (slot.meshIdx.mapped) {
                std::memcpy(slot.meshIdx.mapped, batch_.meshIndices.data(), iBytes);
                iOk = flushHostBuffer(slot.meshIdx, iBytes);
            }
            meshReady = vOk && iOk;
        }

        VkCommandBuffer cmd = win_->currentCommandBuffer();

        bool hudReady = false;
        if (!batch_.hudOverlayImage.isNull() && pipeHudQuad_ && hudPipeLayout_ && hudSampler_ &&
            slot.hudCamSet != VK_NULL_HANDLE && slot.hudTexSet != VK_NULL_HANDLE && slot.hudUbo.mapped) {
            QImage hudImg = (batch_.hudOverlayImage.format() == QImage::Format_RGBA8888_Premultiplied)
                ? batch_.hudOverlayImage
                : batch_.hudOverlayImage.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
            const int hw = hudImg.width();
            const int hh = hudImg.height();
            if (hw > 0 && hh > 0 && ensureHudTexture(slot, QSize(hw, hh))) {
                const VkDeviceSize rowBytes = VkDeviceSize(hw) * 4ULL;
                const VkDeviceSize totalBytes = rowBytes * VkDeviceSize(hh);
                ensureHostBuffer(slot.hudStaging, totalBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
                if (slot.hudStaging.mapped && slot.hudStaging.buf) {
                    uint8_t* dst = static_cast<uint8_t*>(slot.hudStaging.mapped);
                    for (int y = 0; y < hh; ++y) {
                        std::memcpy(dst + size_t(y) * size_t(rowBytes), hudImg.constScanLine(y), size_t(rowBytes));
                    }
                    const bool stageOk = flushHostBuffer(slot.hudStaging, totalBytes);

                    HudCameraUBO hubo{};
                    hubo.camTopLeftX = 0.0f;
                    hubo.camTopLeftY = 0.0f;
                    hubo.viewportW = float(swapSz.width());
                    hubo.viewportH = float(swapSz.height());
                    hubo.pixelsPerPt = 1.0f;
                    hubo.ptPerPixel = 1.0f;
                    hubo.yFlip = 1.0f;
                    std::memcpy(slot.hudUbo.mapped, &hubo, sizeof(HudCameraUBO));
                    const bool huboOk = flushHostBuffer(slot.hudUbo, sizeof(HudCameraUBO));

                    if (stageOk && huboOk) {
                        VkImageMemoryBarrier toTransfer{};
                        toTransfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                        toTransfer.srcAccessMask = 0;
                        toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                        toTransfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                        toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                        toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                        toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                        toTransfer.image = slot.hudImage;
                        toTransfer.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                        df_->vkCmdPipelineBarrier(cmd,
                                                  VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                                  VK_PIPELINE_STAGE_TRANSFER_BIT,
                                                  0, 0, nullptr, 0, nullptr, 1, &toTransfer);

                        VkBufferImageCopy bic{};
                        bic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                        bic.imageExtent = {uint32_t(hw), uint32_t(hh), 1};
                        df_->vkCmdCopyBufferToImage(cmd, slot.hudStaging.buf, slot.hudImage,
                                                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);

                        VkImageMemoryBarrier toRead{};
                        toRead.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                        toRead.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                        toRead.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                        toRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                        toRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                        toRead.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                        toRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                        toRead.image = slot.hudImage;
                        toRead.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                        df_->vkCmdPipelineBarrier(cmd,
                                                  VK_PIPELINE_STAGE_TRANSFER_BIT,
                                                  VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                                  0, 0, nullptr, 0, nullptr, 1, &toRead);
                        hudReady = true;
                    }
                }
            }
        }
        VkClearValue clears[3]{};
        clears[0].color.float32[0] = batch_.clearColor.r;
        clears[0].color.float32[1] = batch_.clearColor.g;
        clears[0].color.float32[2] = batch_.clearColor.b;
        clears[0].color.float32[3] = batch_.clearColor.a;
        clears[1].depthStencil = {1.0f, 0};
        clears[2].color = clears[0].color;

        VkRenderPassBeginInfo rpbi{};
        rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpbi.renderPass = win_->defaultRenderPass();
        rpbi.framebuffer = win_->currentFramebuffer();
        rpbi.renderArea.extent = {uint32_t(swapSz.width()), uint32_t(swapSz.height())};
        rpbi.clearValueCount = (win_->sampleCountFlagBits() > VK_SAMPLE_COUNT_1_BIT) ? 3u : 2u;
        rpbi.pClearValues = clears;

        df_->vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

        VkViewport vp{0.0f, 0.0f, float(swapSz.width()), float(swapSz.height()), 0.0f, 1.0f};
        VkRect2D sc{{0, 0}, {uint32_t(swapSz.width()), uint32_t(swapSz.height())}};
        df_->vkCmdSetViewport(cmd, 0, 1, &vp);
        df_->vkCmdSetScissor(cmd, 0, 1, &sc);

        const bool canBindSceneSet = (pipeLayout_ != VK_NULL_HANDLE && slot.descSet != VK_NULL_HANDLE && uboReady);
        const bool translucentMol = isMoleculeBatchTranslucent(batch_.ubo);
        VkPipeline activeSphPipe = (translucentMol && pipeSphereTranslucent_) ? pipeSphereTranslucent_ : pipeSphere_;
        VkPipeline activeCylPipe = (translucentMol && pipeCylinderTranslucent_) ? pipeCylinderTranslucent_ : pipeCylinder_;
        VkDeviceSize zeroOff = 0;

        // Pass 1: All opaque geometry FIRST (depthWrite = true) so opaque surfaces properly occlude translucent passes
        if (!translucentMol) {
            if (canBindSceneSet && spheresReady && activeSphPipe && slot.spheres.buf) {
                df_->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, activeSphPipe);
                df_->vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeLayout_, 0, 1, &slot.descSet, 0, nullptr);
                df_->vkCmdBindVertexBuffers(cmd, 0, 1, &slot.spheres.buf, &zeroOff);
                df_->vkCmdDraw(cmd, 6, static_cast<uint32_t>(batch_.spheres.size()), 0, 0);
            }
            if (canBindSceneSet && cylindersReady && activeCylPipe && slot.cylinders.buf) {
                df_->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, activeCylPipe);
                df_->vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeLayout_, 0, 1, &slot.descSet, 0, nullptr);
                df_->vkCmdBindVertexBuffers(cmd, 0, 1, &slot.cylinders.buf, &zeroOff);
                df_->vkCmdDraw(cmd, 6, static_cast<uint32_t>(batch_.cylinders.size()), 0, 0);
            }
        }
        if (canBindSceneSet && meshReady && !batch_.meshIsTranslucent && pipeMeshOpaque_ &&
            slot.meshVerts.buf && slot.meshIdx.buf) {
            df_->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeMeshOpaque_);
            df_->vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeLayout_, 0, 1, &slot.descSet, 0, nullptr);
            df_->vkCmdBindVertexBuffers(cmd, 0, 1, &slot.meshVerts.buf, &zeroOff);
            df_->vkCmdBindIndexBuffer(cmd, slot.meshIdx.buf, 0, VK_INDEX_TYPE_UINT32);
            df_->vkCmdDrawIndexed(cmd, static_cast<uint32_t>(batch_.meshIndices.size()), 1, 0, 0, 0);
        }

        // Helper for drawing translucent orbital/ESP shells (back-face pass or front-face pass)
        auto drawTranslucentMeshFaces = [&](bool drawBack, bool drawFront) {
            if (!canBindSceneSet || !meshReady || !batch_.meshIsTranslucent || !slot.meshVerts.buf || !slot.meshIdx.buf) return;
            df_->vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeLayout_, 0, 1, &slot.descSet, 0, nullptr);
            df_->vkCmdBindVertexBuffers(cmd, 0, 1, &slot.meshVerts.buf, &zeroOff);
            df_->vkCmdBindIndexBuffer(cmd, slot.meshIdx.buf, 0, VK_INDEX_TYPE_UINT32);
            uint32_t nIdx = static_cast<uint32_t>(batch_.meshIndices.size());
            if (drawBack && pipeMeshBack_) {
                df_->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeMeshBack_);
                if (batch_.meshShellRanges.size() > 1) {
                    for (size_t si = 0; si < batch_.meshShellRanges.size(); ++si) {
                        const auto& rng = batch_.meshShellRanges[si];
                        df_->vkCmdDrawIndexed(cmd, rng.indexCount, 1, rng.firstIndex, 0, 0);
                    }
                } else {
                    df_->vkCmdDrawIndexed(cmd, nIdx, 1, 0, 0, 0);
                }
            }
            if (drawFront && pipeMeshFront_) {
                df_->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeMeshFront_);
                if (batch_.meshShellRanges.size() > 1) {
                    for (int si = int(batch_.meshShellRanges.size()) - 1; si >= 0; --si) {
                        const auto& rng = batch_.meshShellRanges[size_t(si)];
                        df_->vkCmdDrawIndexed(cmd, rng.indexCount, 1, rng.firstIndex, 0, 0);
                    }
                } else {
                    df_->vkCmdDrawIndexed(cmd, nIdx, 1, 0, 0, 0);
                }
            }
        };

        // Pass 2a: When both molecule and orbital mesh are translucent, draw rear mesh hemisphere (or entire rear mesh) BEFORE Glass atoms!
        if (translucentMol && batch_.meshIsTranslucent) {
            drawTranslucentMeshFaces(true, batch_.translucentMeshBehindMolecule);
        }

        // Pass 2b: Unified interleaved back-to-front translucent spheres & cylinders (single-pass 6-vert quads, depthWrite = false)
        if (translucentMol && canBindSceneSet) {
            df_->vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeLayout_, 0, 1, &slot.descSet, 0, nullptr);
            if (!batch_.translucentMoleculeRuns.empty()) {
                VkPipeline boundPipe = VK_NULL_HANDLE;
                for (const auto& run : batch_.translucentMoleculeRuns) {
                    if (run.instanceCount == 0) continue;
                    if (run.isSphere) {
                        if (!spheresReady || !activeSphPipe || !slot.spheres.buf) continue;
                        if (boundPipe != activeSphPipe) {
                            df_->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, activeSphPipe);
                            df_->vkCmdBindVertexBuffers(cmd, 0, 1, &slot.spheres.buf, &zeroOff);
                            boundPipe = activeSphPipe;
                        }
                        df_->vkCmdDraw(cmd, 6, run.instanceCount, 0, run.firstInstance);
                    } else {
                        if (!cylindersReady || !activeCylPipe || !slot.cylinders.buf) continue;
                        if (boundPipe != activeCylPipe) {
                            df_->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, activeCylPipe);
                            df_->vkCmdBindVertexBuffers(cmd, 0, 1, &slot.cylinders.buf, &zeroOff);
                            boundPipe = activeCylPipe;
                        }
                        df_->vkCmdDraw(cmd, 6, run.instanceCount, 0, run.firstInstance);
                    }
                }
            } else {
                if (cylindersReady && activeCylPipe && slot.cylinders.buf) {
                    df_->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, activeCylPipe);
                    df_->vkCmdBindVertexBuffers(cmd, 0, 1, &slot.cylinders.buf, &zeroOff);
                    df_->vkCmdDraw(cmd, 6, static_cast<uint32_t>(batch_.cylinders.size()), 0, 0);
                }
                if (spheresReady && activeSphPipe && slot.spheres.buf) {
                    df_->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, activeSphPipe);
                    df_->vkCmdBindVertexBuffers(cmd, 0, 1, &slot.spheres.buf, &zeroOff);
                    df_->vkCmdDraw(cmd, 6, static_cast<uint32_t>(batch_.spheres.size()), 0, 0);
                }
            }
        }

        // Pass 3: Remaining translucent volumetric / orbital / ESP isosurface faces
        if (translucentMol && batch_.meshIsTranslucent) {
            if (!batch_.translucentMeshBehindMolecule) {
                drawTranslucentMeshFaces(false, true);
            }
        } else {
            drawTranslucentMeshFaces(true, true);
        }

        if (hudReady && pipeHudQuad_ && hudPipeLayout_) {
            df_->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeHudQuad_);
            VkDescriptorSet hudSets[2] = {slot.hudCamSet, slot.hudTexSet};
            df_->vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, hudPipeLayout_, 0, 2, hudSets, 0, nullptr);
            HudPushConstants hpc{};
            hpc.rectMinMax[0] = 0.0f;
            hpc.rectMinMax[1] = 0.0f;
            hpc.rectMinMax[2] = float(swapSz.width());
            hpc.rectMinMax[3] = float(swapSz.height());
            hpc.params[0] = 0.0f;
            hpc.params[1] = 1.0f;
            df_->vkCmdPushConstants(cmd, hudPipeLayout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(HudPushConstants), &hpc);
            df_->vkCmdDraw(cmd, 6, 1, 0, 0);
        }

        df_->vkCmdEndRenderPass(cmd);

        uint32_t renderedPrims = 0;
        if (canBindSceneSet && spheresReady && pipeSphere_ && slot.spheres.buf)
            renderedPrims += static_cast<uint32_t>(batch_.spheres.size());
        if (canBindSceneSet && cylindersReady && pipeCylinder_ && slot.cylinders.buf)
            renderedPrims += static_cast<uint32_t>(batch_.cylinders.size());
        if (canBindSceneSet && meshReady && slot.meshVerts.buf && slot.meshIdx.buf &&
            ((!batch_.meshIsTranslucent && pipeMeshOpaque_) || (batch_.meshIsTranslucent && pipeMeshBack_ && pipeMeshFront_)))
            renderedPrims += static_cast<uint32_t>(batch_.meshIndices.size() / 3);
        win_->telemetry_.visibleInstances = renderedPrims;
        slot.submittedNonEmpty = (canBindSceneSet && renderedPrims > 0);
        win_->frameReady();
    }

private:
    struct alignas(16) HudCameraUBO {
        float camTopLeftX = 0.0f, camTopLeftY = 0.0f;
        float viewportW = 1280.0f, viewportH = 800.0f;
        float pixelsPerPt = 1.0f;
        float ptPerPixel = 1.0f;
        float yFlip = 1.0f;
        float reserved0 = 0.0f;
    };
    static_assert(sizeof(HudCameraUBO) == 32, "HudCameraUBO must match 32-byte std140 CameraUBO");

    struct alignas(16) HudPushConstants {
        float rectMinMax[4]{};
        float params[4]{0.0f, 1.0f, 0.0f, 0.0f};
    };
    static_assert(sizeof(HudPushConstants) == 32, "HudPushConstants must match 32-byte ImagePush");

    struct HostBuf {
        VkBuffer buf = VK_NULL_HANDLE;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        VkDeviceSize capacity = 0;
        VkDeviceSize allocSize = 0;
        bool coherent = true;
        void* mapped = nullptr;
    };

    struct FrameSlot {
        HostBuf ubo;
        HostBuf hudUbo;
        HostBuf hudStaging;
        HostBuf spheres;
        HostBuf cylinders;
        HostBuf meshVerts;
        HostBuf meshIdx;
        VkImage hudImage = VK_NULL_HANDLE;
        VkDeviceMemory hudMem = VK_NULL_HANDLE;
        VkImageView hudView = VK_NULL_HANDLE;
        QSize hudSize{};
        VkDescriptorSet descSet = VK_NULL_HANDLE;
        VkDescriptorSet hudCamSet = VK_NULL_HANDLE;
        VkDescriptorSet hudTexSet = VK_NULL_HANDLE;
        bool submittedNonEmpty = false;
    };

    void destroyHudTexture(FrameSlot& slot) {
        VkDevice dev = win_->device();
        if (!df_ || !dev) return;
        if (slot.hudView) { df_->vkDestroyImageView(dev, slot.hudView, nullptr); slot.hudView = VK_NULL_HANDLE; }
        if (slot.hudImage) { df_->vkDestroyImage(dev, slot.hudImage, nullptr); slot.hudImage = VK_NULL_HANDLE; }
        if (slot.hudMem) { df_->vkFreeMemory(dev, slot.hudMem, nullptr); slot.hudMem = VK_NULL_HANDLE; }
        slot.hudSize = {};
    }

    bool ensureHudTexture(FrameSlot& slot, QSize sz) {
        if (slot.hudImage && slot.hudView && slot.hudSize == sz) return true;
        destroyHudTexture(slot);
        VkDevice dev = win_->device();
        if (!df_ || !dev || !hudSampler_ || slot.hudTexSet == VK_NULL_HANDLE) return false;

        VkImageCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = VK_FORMAT_R8G8B8A8_UNORM;
        ici.extent = {uint32_t(sz.width()), uint32_t(sz.height()), 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (df_->vkCreateImage(dev, &ici, nullptr, &slot.hudImage) != VK_SUCCESS) {
            slot.hudImage = VK_NULL_HANDLE;
            return false;
        }

        VkMemoryRequirements mr{};
        df_->vkGetImageMemoryRequirements(dev, slot.hudImage, &mr);
        VkPhysicalDeviceMemoryProperties mp{};
        vf_->vkGetPhysicalDeviceMemoryProperties(win_->physicalDevice(), &mp);
        int chosenIdx = -1;
        for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
            if ((mr.memoryTypeBits & (1u << i)) &&
                (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
                chosenIdx = int(i);
                break;
            }
        }
        if (chosenIdx < 0) {
            for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
                if (mr.memoryTypeBits & (1u << i)) { chosenIdx = int(i); break; }
            }
        }
        if (chosenIdx < 0) {
            destroyHudTexture(slot);
            return false;
        }

        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size, uint32_t(chosenIdx)};
        if (df_->vkAllocateMemory(dev, &mai, nullptr, &slot.hudMem) != VK_SUCCESS ||
            df_->vkBindImageMemory(dev, slot.hudImage, slot.hudMem, 0) != VK_SUCCESS) {
            destroyHudTexture(slot);
            return false;
        }

        VkImageViewCreateInfo ivci{};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = slot.hudImage;
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = VK_FORMAT_R8G8B8A8_UNORM;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (df_->vkCreateImageView(dev, &ivci, nullptr, &slot.hudView) != VK_SUCCESS) {
            destroyHudTexture(slot);
            return false;
        }

        VkDescriptorImageInfo dii{hudSampler_, slot.hudView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet wds{};
        wds.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        wds.dstSet = slot.hudTexSet;
        wds.dstBinding = 0;
        wds.descriptorCount = 1;
        wds.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        wds.pImageInfo = &dii;
        df_->vkUpdateDescriptorSets(dev, 1, &wds, 0, nullptr);
        slot.hudSize = sz;
        return true;
    }

    void ensureHostBuffer(HostBuf& hb, VkDeviceSize neededBytes, VkBufferUsageFlags usage) {
        if (hb.buf && hb.capacity >= neededBytes) return;
        destroyHostBuffer(hb);
        VkDevice dev = win_->device();
        VkDeviceSize allocCap = std::max<VkDeviceSize>(1024, neededBytes + neededBytes / 2);

        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = allocCap;
        bci.usage = usage;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (df_->vkCreateBuffer(dev, &bci, nullptr, &hb.buf) != VK_SUCCESS) {
            hb.buf = VK_NULL_HANDLE;
            return;
        }

        VkMemoryRequirements mr{};
        df_->vkGetBufferMemoryRequirements(dev, hb.buf, &mr);

        VkPhysicalDeviceMemoryProperties mp{};
        vf_->vkGetPhysicalDeviceMemoryProperties(win_->physicalDevice(), &mp);
        int chosenIdx = -1;
        bool isCoh = false;
        for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
            constexpr VkMemoryPropertyFlags kWant = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            if ((mr.memoryTypeBits & (1u << i)) && ((mp.memoryTypes[i].propertyFlags & kWant) == kWant)) {
                chosenIdx = int(i);
                isCoh = true;
                break;
            }
        }
        if (chosenIdx < 0) {
            uint32_t defIdx = win_->hostVisibleMemoryIndex();
            if (defIdx < mp.memoryTypeCount && (mr.memoryTypeBits & (1u << defIdx))) {
                chosenIdx = int(defIdx);
                isCoh = (mp.memoryTypes[defIdx].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
            } else {
                for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
                    if ((mr.memoryTypeBits & (1u << i)) &&
                        (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
                        chosenIdx = int(i);
                        isCoh = false;
                        break;
                    }
                }
            }
        }
        if (chosenIdx < 0) {
            df_->vkDestroyBuffer(dev, hb.buf, nullptr);
            hb.buf = VK_NULL_HANDLE;
            return;
        }

        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = uint32_t(chosenIdx);
        if (df_->vkAllocateMemory(dev, &mai, nullptr, &hb.mem) != VK_SUCCESS) {
            hb.mem = VK_NULL_HANDLE;
            df_->vkDestroyBuffer(dev, hb.buf, nullptr);
            hb.buf = VK_NULL_HANDLE;
            return;
        }
        if (df_->vkBindBufferMemory(dev, hb.buf, hb.mem, 0) != VK_SUCCESS) {
            df_->vkFreeMemory(dev, hb.mem, nullptr);
            df_->vkDestroyBuffer(dev, hb.buf, nullptr);
            hb = {};
            return;
        }
        if (df_->vkMapMemory(dev, hb.mem, 0, mr.size, 0, &hb.mapped) != VK_SUCCESS) {
            hb.mapped = nullptr;
            df_->vkFreeMemory(dev, hb.mem, nullptr);
            df_->vkDestroyBuffer(dev, hb.buf, nullptr);
            hb = {};
            return;
        }
        hb.capacity = allocCap;
        hb.allocSize = mr.size;
        hb.coherent = isCoh;
    }

    bool flushHostBuffer(const HostBuf& hb, VkDeviceSize writtenBytes) {
        if (!hb.mem || !hb.mapped || !df_) return false;
        if (hb.coherent) return true;
        VkDeviceSize atom = 64;
        if (const auto* props = win_->physicalDeviceProperties()) {
            atom = std::max<VkDeviceSize>(1, props->limits.nonCoherentAtomSize);
        }
        VkDeviceSize aligned = std::min(hb.allocSize, ((writtenBytes + atom - 1) / atom) * atom);
        VkMappedMemoryRange rng{};
        rng.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        rng.memory = hb.mem;
        rng.offset = 0;
        rng.size = (aligned >= hb.allocSize) ? VK_WHOLE_SIZE : aligned;
        return df_->vkFlushMappedMemoryRanges(win_->device(), 1, &rng) == VK_SUCCESS;
    }

    void destroyHostBuffer(HostBuf& hb) {
        VkDevice dev = win_->device();
        if (!df_ || !dev) return;
        if (hb.mapped && hb.mem) df_->vkUnmapMemory(dev, hb.mem);
        if (hb.buf) df_->vkDestroyBuffer(dev, hb.buf, nullptr);
        if (hb.mem) df_->vkFreeMemory(dev, hb.mem, nullptr);
        hb = {};
    }

    VkShaderModule makeShader(const uint32_t* spv, size_t byteLen) {
        VkShaderModuleCreateInfo smci{};
        smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        smci.codeSize = byteLen;
        smci.pCode = spv;
        VkShaderModule m = VK_NULL_HANDLE;
        if (df_->vkCreateShaderModule(win_->device(), &smci, nullptr, &m) != VK_SUCCESS) {
            return VK_NULL_HANDLE;
        }
        return m;
    }

    VkPipeline buildDynamicPipeline(VkShaderModule vs, VkShaderModule fs,
                                    const VkVertexInputBindingDescription* vBind, uint32_t nBind,
                                    const VkVertexInputAttributeDescription* vAttr, uint32_t nAttr,
                                    VkCullModeFlags cullMode, bool depthWrite, bool alphaBlend) {
        if (!vs || !fs || !pipeLayout_ || !win_->defaultRenderPass()) return VK_NULL_HANDLE;
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr};
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr};

        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, nullptr, 0,
                                                nBind, vBind, nAttr, vAttr};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, nullptr, 0,
                                                  VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE};
        VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, nullptr, 0, 1, nullptr, 1, nullptr};

        VkPipelineRasterizationStateCreateInfo rs{};
        rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = cullMode;
        rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.lineWidth = 1.0f;

        VkPipelineMultisampleStateCreateInfo ms{};
        ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms.rasterizationSamples = win_->sampleCountFlagBits();

        VkPipelineDepthStencilStateCreateInfo ds{};
        ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        ds.depthTestEnable = VK_TRUE;
        ds.depthWriteEnable = depthWrite ? VK_TRUE : VK_FALSE;
        ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;

        VkPipelineColorBlendAttachmentState cba{};
        cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                             VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        if (alphaBlend) {
            cba.blendEnable = VK_TRUE;
            cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            cba.colorBlendOp = VK_BLEND_OP_ADD;
            cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            cba.alphaBlendOp = VK_BLEND_OP_ADD;
        }
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, nullptr, 0,
                                               VK_FALSE, VK_LOGIC_OP_COPY, 1, &cba, {0, 0, 0, 0}};

        VkDynamicState dynStates[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0, 2, dynStates};

        VkGraphicsPipelineCreateInfo gpci{};
        gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gpci.stageCount = 2;
        gpci.pStages = stages;
        gpci.pVertexInputState = &vi;
        gpci.pInputAssemblyState = &ia;
        gpci.pViewportState = &vps;
        gpci.pRasterizationState = &rs;
        gpci.pMultisampleState = &ms;
        gpci.pDepthStencilState = &ds;
        gpci.pColorBlendState = &cb;
        gpci.pDynamicState = &dyn;
        gpci.layout = pipeLayout_;
        gpci.renderPass = win_->defaultRenderPass();

        VkPipeline p = VK_NULL_HANDLE;
        if (df_->vkCreateGraphicsPipelines(win_->device(), VK_NULL_HANDLE, 1, &gpci, nullptr, &p) != VK_SUCCESS) {
            return VK_NULL_HANDLE;
        }
        return p;
    }

    void createPipelines() {
        VkShaderModule sphVs = makeShader(shaders::kMol3DSphereVertSpv, sizeof(shaders::kMol3DSphereVertSpv));
        VkShaderModule sphFs = makeShader(shaders::kMol3DSphereFragSpv, sizeof(shaders::kMol3DSphereFragSpv));
        VkShaderModule cylVs = makeShader(shaders::kMol3DCylinderVertSpv, sizeof(shaders::kMol3DCylinderVertSpv));
        VkShaderModule cylFs = makeShader(shaders::kMol3DCylinderFragSpv, sizeof(shaders::kMol3DCylinderFragSpv));
        VkShaderModule mshVs = makeShader(shaders::kMol3DMeshVertSpv, sizeof(shaders::kMol3DMeshVertSpv));
        VkShaderModule mshFs = makeShader(shaders::kMol3DMeshFragSpv, sizeof(shaders::kMol3DMeshFragSpv));

        VkVertexInputBindingDescription sphBind{0, sizeof(SphereImpostorInstance), VK_VERTEX_INPUT_RATE_INSTANCE};
        VkVertexInputAttributeDescription sphAttrs[3] = {
            {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
            {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 16},
            {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 32}
        };
        pipeSphere_            = buildDynamicPipeline(sphVs, sphFs, &sphBind, 1, sphAttrs, 3, VK_CULL_MODE_NONE, true, true);
        pipeSphereTranslucent_ = buildDynamicPipeline(sphVs, sphFs, &sphBind, 1, sphAttrs, 3, VK_CULL_MODE_NONE, false, true);

        VkVertexInputBindingDescription cylBind{0, sizeof(CylinderImpostorInstance), VK_VERTEX_INPUT_RATE_INSTANCE};
        VkVertexInputAttributeDescription cylAttrs[5] = {
            {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
            {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 16},
            {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 32},
            {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 48},
            {4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 64}
        };
        pipeCylinder_            = buildDynamicPipeline(cylVs, cylFs, &cylBind, 1, cylAttrs, 5, VK_CULL_MODE_NONE, true, true);
        pipeCylinderTranslucent_ = buildDynamicPipeline(cylVs, cylFs, &cylBind, 1, cylAttrs, 5, VK_CULL_MODE_NONE, false, true);

        VkVertexInputBindingDescription mshBind{0, sizeof(MeshVertex3D), VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription mshAttrs[3] = {
            {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
            {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12},
            {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 24}
        };
        pipeMeshOpaque_ = buildDynamicPipeline(mshVs, mshFs, &mshBind, 1, mshAttrs, 3, VK_CULL_MODE_NONE, true, false);
        pipeMeshBack_   = buildDynamicPipeline(mshVs, mshFs, &mshBind, 1, mshAttrs, 3, VK_CULL_MODE_FRONT_BIT, false, true);
        pipeMeshFront_  = buildDynamicPipeline(mshVs, mshFs, &mshBind, 1, mshAttrs, 3, VK_CULL_MODE_BACK_BIT, false, true);

        VkShaderModule imgVs = makeShader(shaders::kImageVertSpv, sizeof(shaders::kImageVertSpv));
        VkShaderModule imgFs = makeShader(shaders::kImageFragSpv, sizeof(shaders::kImageFragSpv));
        if (imgVs && imgFs && hudPipeLayout_ && win_->defaultRenderPass()) {
            VkPipelineShaderStageCreateInfo stages[2]{};
            stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, imgVs, "main", nullptr};
            stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, imgFs, "main", nullptr};
            VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, nullptr, 0, 0, nullptr, 0, nullptr};
            VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, nullptr, 0,
                                                      VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE};
            VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, nullptr, 0, 1, nullptr, 1, nullptr};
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
            VkPipelineColorBlendAttachmentState cba{};
            cba.blendEnable = VK_TRUE;
            cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            cba.colorBlendOp = VK_BLEND_OP_ADD;
            cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            cba.alphaBlendOp = VK_BLEND_OP_ADD;
            cba.colorWriteMask = 0xF;
            VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, nullptr, 0,
                                                   VK_FALSE, VK_LOGIC_OP_COPY, 1, &cba, {0, 0, 0, 0}};
            VkDynamicState dynStates[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0, 2, dynStates};
            VkGraphicsPipelineCreateInfo gpci{};
            gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
            gpci.stageCount = 2;
            gpci.pStages = stages;
            gpci.pVertexInputState = &vi;
            gpci.pInputAssemblyState = &ia;
            gpci.pViewportState = &vps;
            gpci.pRasterizationState = &rs;
            gpci.pMultisampleState = &ms;
            gpci.pDepthStencilState = &ds;
            gpci.pColorBlendState = &cb;
            gpci.pDynamicState = &dyn;
            gpci.layout = hudPipeLayout_;
            gpci.renderPass = win_->defaultRenderPass();
            if (df_->vkCreateGraphicsPipelines(win_->device(), VK_NULL_HANDLE, 1, &gpci, nullptr, &pipeHudQuad_) != VK_SUCCESS) {
                pipeHudQuad_ = VK_NULL_HANDLE;
            }
        }

        VkDevice dev = win_->device();
        for (VkShaderModule m : {sphVs, sphFs, cylVs, cylFs, mshVs, mshFs, imgVs, imgFs}) {
            if (m) df_->vkDestroyShaderModule(dev, m, nullptr);
        }
    }

    VulkanMol3DWindow* win_ = nullptr;
    QVulkanDeviceFunctions* df_ = nullptr;
    QVulkanFunctions* vf_ = nullptr;
    GpuAdapterInfo adapterInfo_{};

    VkDescriptorSetLayout descSetLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout hudTexLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout pipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout hudPipeLayout_ = VK_NULL_HANDLE;
    VkSampler hudSampler_ = VK_NULL_HANDLE;
    VkDescriptorPool descPool_ = VK_NULL_HANDLE;
    VkPipeline pipeSphere_ = VK_NULL_HANDLE;
    VkPipeline pipeSphereTranslucent_ = VK_NULL_HANDLE;
    VkPipeline pipeCylinder_ = VK_NULL_HANDLE;
    VkPipeline pipeCylinderTranslucent_ = VK_NULL_HANDLE;
    VkPipeline pipeMeshOpaque_ = VK_NULL_HANDLE;
    VkPipeline pipeMeshBack_ = VK_NULL_HANDLE;
    VkPipeline pipeMeshFront_ = VK_NULL_HANDLE;
    VkPipeline pipeHudQuad_ = VK_NULL_HANDLE;

    std::vector<FrameSlot> frameSlots_;
    Mol3DRenderBatch batch_;
};

VulkanMol3DWindow::VulkanMol3DWindow(QVulkanInstance* vkInst, GpuPowerPreference pref)
    : powerPref_(pref) {
    setPreferredColorFormats({VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM});
    // Automatically enabled on macOS MoltenVK when advertised; safely filtered out by Qt on Windows/Linux
    setDeviceExtensions(QByteArrayList() << QByteArrayLiteral("VK_KHR_portability_subset"));
    if (vkInst) attachAndSelectDevice(vkInst);
}

void VulkanMol3DWindow::attachAndSelectDevice(QVulkanInstance* vkInst) {
    if (!vkInst) return;
    setVulkanInstance(vkInst);
    // setSampleCount() validates against physical devices, so it must run AFTER setVulkanInstance().
    setSampleCount(1);

    auto gpus = VulkanDeviceSelector::enumerateInstanceGpus(vkInst->vkInstance());
    int best = VulkanDeviceSelector::selectOptimalDeviceIndex(gpus, powerPref_);
    if (best >= 0) setPhysicalDeviceIndex(best);
}

QVulkanWindowRenderer* VulkanMol3DWindow::createRenderer() {
    return new VulkanMol3DRenderer(this);
}

#if defined(__APPLE__)
namespace {
// Private event used to render a 3D frame from the plain event loop (outside any Core Animation transaction).
const QEvent::Type kMacDeferred3DFrameEvent = static_cast<QEvent::Type>(QEvent::registerEventType());
} // namespace
#endif

bool VulkanMol3DWindow::event(QEvent* e) {
#if defined(__APPLE__)
    // macOS + MoltenVK dead-lock guard:
    // Cocoa delivers expose from -[QNSView displayLayer:], i.e. INSIDE a Core Animation transaction
    // commit, and Qt 6 synthesises a QPaintEvent (0x0c) right after it. QVulkanWindow::event() answers
    // BOTH Paint and UpdateRequest by rendering synchronously (beginFrame), causing MoltenVK to block
    // in -[CAMetalLayer nextDrawable] waiting for the enclosing CA::Transaction::commit() on the main
    // thread to recycle drawables. Unconditionally swallow both events here, coalesce them, and render
    // from a posted event on the plain event loop outside CA::Transaction::commit().
    if (e->type() == QEvent::Paint || e->type() == QEvent::UpdateRequest) {
        if (!macFramePosted_) {
            macFramePosted_ = true;
            QCoreApplication::postEvent(this, new QEvent(kMacDeferred3DFrameEvent));
        }
        e->accept();
        return true;
    }
    if (e->type() == kMacDeferred3DFrameEvent) {
        macFramePosted_ = false;
        if (isExposed() && width() > 0 && height() > 0) {
            QEvent upd(QEvent::UpdateRequest);
            QVulkanWindow::event(&upd);
        }
        return true;
    }
#endif
    if (e->type() == QEvent::NativeGesture) {
        auto* ng = static_cast<QNativeGestureEvent*>(e);
        if (ng->gestureType() == Qt::ZoomNativeGesture) {
            emit viewportPinchZoomed(ng->position(), float(ng->value()));
            return true;
        }
        if (ng->gestureType() == Qt::RotateNativeGesture) {
            emit viewportTwoFingerRotated(ng->position(), float(ng->value()));
            return true;
        }
    }
    if (e->type() == QEvent::FocusOut || e->type() == QEvent::WindowDeactivate) {
        emit viewportFocusLost();
    }
    if (e->type() == QEvent::DragEnter) {
        auto* de = static_cast<QDragEnterEvent*>(e);
        if (de->mimeData() && de->mimeData()->hasUrls()) {
            de->acceptProposedAction();
            return true;
        }
    } else if (e->type() == QEvent::DragMove) {
        auto* dm = static_cast<QDragMoveEvent*>(e);
        if (dm->mimeData() && dm->mimeData()->hasUrls()) {
            dm->acceptProposedAction();
            return true;
        }
    }
    if (e->type() == QEvent::Drop) {
        auto* de = static_cast<QDropEvent*>(e);
        if (de->mimeData() && de->mimeData()->hasUrls()) {
            de->acceptProposedAction();
            emit viewportUrlsDropped(de->mimeData()->urls());
            return true;
        }
    }
    return QVulkanWindow::event(e);
}

void VulkanMol3DWindow::mousePressEvent(QMouseEvent* e) {
    Qt::MouseButton btn = e->button();
    Qt::KeyboardModifiers mods = e->modifiers();
#if defined(__APPLE__)
    if (btn == Qt::LeftButton && (mods & Qt::MetaModifier)) {
        btn = Qt::RightButton;
        mods &= ~Qt::MetaModifier;
        macCtrlRightLatched_ = true;
    } else if (btn == Qt::LeftButton) {
        macCtrlRightLatched_ = false;
    }
#endif
    if (btn == Qt::RightButton) {
        rightPressPos_ = e->position();
        rightDragged_ = false;
    }
    emit viewportMousePressed(e->position(), btn, mods);
    requestUpdate();
}

void VulkanMol3DWindow::mouseMoveEvent(QMouseEvent* e) {
    Qt::MouseButtons btns = e->buttons();
    Qt::KeyboardModifiers mods = e->modifiers();
#if defined(__APPLE__)
    if ((btns & Qt::LeftButton) && (macCtrlRightLatched_ || (mods & Qt::MetaModifier))) {
        btns = (btns & ~Qt::MouseButtons(Qt::LeftButton)) | Qt::RightButton;
        mods &= ~Qt::MetaModifier;
    }
#endif
    if ((btns & Qt::RightButton) && QLineF(rightPressPos_, e->position()).length() >= 4.0) {
        rightDragged_ = true;
    }
    emit viewportMouseMoved(e->position(), btns, mods);
    requestUpdate();
}

void VulkanMol3DWindow::mouseReleaseEvent(QMouseEvent* e) {
    Qt::MouseButton btn = e->button();
    Qt::KeyboardModifiers mods = e->modifiers();
#if defined(__APPLE__)
    if (btn == Qt::LeftButton && (macCtrlRightLatched_ || (mods & Qt::MetaModifier))) {
        btn = Qt::RightButton;
        mods &= ~Qt::MetaModifier;
        macCtrlRightLatched_ = false;
    }
#endif
    emit viewportMouseReleased(e->position(), btn, mods);
    if (btn == Qt::RightButton && !rightDragged_) {
        emit viewportContextMenuRequested(e->position(), e->globalPosition().toPoint());
    }
    requestUpdate();
}

void VulkanMol3DWindow::mouseDoubleClickEvent(QMouseEvent* e) {
    emit viewportMouseDoubleClicked(e->position(), e->button(), e->modifiers());
    requestUpdate();
}

void VulkanMol3DWindow::wheelEvent(QWheelEvent* e) {
    emit viewportWheelScrolled(e->position(), e->pixelDelta(), e->angleDelta(), e->modifiers());
    e->accept();
    requestUpdate();
}

void VulkanMol3DWindow::keyPressEvent(QKeyEvent* e) {
    if (!e->isAutoRepeat()) {
        emit viewportKeyPressed(e->key(), e->text(), e->modifiers());
        requestUpdate();
    }
}

void VulkanMol3DWindow::keyReleaseEvent(QKeyEvent* e) {
    if (!e->isAutoRepeat()) {
        emit viewportKeyReleased(e->key(), e->modifiers());
        requestUpdate();
    }
}

// ============================================================================
// SoftwareMol3DWidget (used only when --software-canvas is active)
// ============================================================================
SoftwareMol3DWidget::SoftwareMol3DWidget(Mol3DFrameBuildCallback cb, QWidget* parent)
    : QWidget(parent), frameBuildCb_(std::move(cb)) {
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setAcceptDrops(true);
}

void SoftwareMol3DWidget::paintEvent(QPaintEvent*) {
    Mol3DRenderBatch batch;
    const float dpr = std::max(1.0f, float(devicePixelRatioF()));
    QSize phys(int(std::round(width() * dpr)), int(std::round(height() * dpr)));
    if (frameBuildCb_) frameBuildCb_(phys, dpr, batch);
    QImage img = VulkanOffscreen3D::renderBatchSoftwareFallback(batch, size());
    QPainter p(this);
    p.drawImage(0, 0, img);
}

void SoftwareMol3DWidget::mousePressEvent(QMouseEvent* e) {
    if (e->button() == Qt::RightButton) { rightPressPos_ = e->position(); rightDragged_ = false; }
    emit viewportMousePressed(e->position(), e->button(), e->modifiers());
    update();
}

void SoftwareMol3DWidget::mouseMoveEvent(QMouseEvent* e) {
    if ((e->buttons() & Qt::RightButton) && QLineF(rightPressPos_, e->position()).length() >= 4.0) rightDragged_ = true;
    emit viewportMouseMoved(e->position(), e->buttons(), e->modifiers());
    update();
}

void SoftwareMol3DWidget::mouseReleaseEvent(QMouseEvent* e) {
    emit viewportMouseReleased(e->position(), e->button(), e->modifiers());
    if (e->button() == Qt::RightButton && !rightDragged_) {
        emit viewportContextMenuRequested(e->position(), e->globalPosition().toPoint());
    }
    update();
}

void SoftwareMol3DWidget::mouseDoubleClickEvent(QMouseEvent* e) {
    emit viewportMouseDoubleClicked(e->position(), e->button(), e->modifiers());
    update();
}

void SoftwareMol3DWidget::wheelEvent(QWheelEvent* e) {
    emit viewportWheelScrolled(e->position(), e->pixelDelta(), e->angleDelta(), e->modifiers());
    e->accept();
    update();
}

void SoftwareMol3DWidget::keyPressEvent(QKeyEvent* e) {
    if (!e->isAutoRepeat()) { emit viewportKeyPressed(e->key(), e->text(), e->modifiers()); update(); }
}

void SoftwareMol3DWidget::keyReleaseEvent(QKeyEvent* e) {
    if (!e->isAutoRepeat()) { emit viewportKeyReleased(e->key(), e->modifiers()); update(); }
}

void SoftwareMol3DWidget::dragEnterEvent(QDragEnterEvent* e) {
    if (e->mimeData() && e->mimeData()->hasUrls()) e->acceptProposedAction();
}

void SoftwareMol3DWidget::dropEvent(QDropEvent* e) {
    if (e->mimeData() && e->mimeData()->hasUrls()) {
        e->acceptProposedAction();
        emit viewportUrlsDropped(e->mimeData()->urls());
    }
}

} // namespace xdc::gpu3d

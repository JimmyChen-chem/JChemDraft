// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

// IMPORTANT: Do NOT include Qt Vulkan headers here so standard <vulkan/vulkan.h> function prototypes are active.
#include "VulkanOffscreen3D.hpp"
#include "generated_shaders.hpp"
static_assert(JCHEMDRAFT_GENERATED_SHADERS_SCHEMA == 210,
              "Stale generated_shaders.hpp ABI detected (expected schema 210 for 304-byte UBO & 6-vertex cylinder quad)");

#include <vulkan/vulkan.h>
#include <QLinearGradient>
#include <QPainter>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <vector>

namespace xdc::gpu3d {

namespace {

int findMemType(const VkPhysicalDeviceMemoryProperties& mp, uint32_t bits, VkMemoryPropertyFlags flags) {
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) && ((mp.memoryTypes[i].propertyFlags & flags) == flags)) {
            return int(i);
        }
    }
    return -1;
}

VkShaderModule makeModule(VkDevice dev, const uint32_t* code, size_t byteSize) {
    VkShaderModuleCreateInfo smci{};
    smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smci.codeSize = byteSize;
    smci.pCode = code;
    VkShaderModule mod = VK_NULL_HANDLE;
    if (vkCreateShaderModule(dev, &smci, nullptr, &mod) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return mod;
}

} // namespace

QImage VulkanOffscreen3D::renderBatchToImage(const Mol3DRenderBatch& batch,
                                             QSize pixelSize,
                                             OffscreenRender3DTelemetry* outTelemetry) {
    OffscreenRender3DTelemetry telem;
    const int w = std::clamp(pixelSize.width(), 16, 8192);
    const int h = std::clamp(pixelSize.height(), 16, 8192);
    const auto tStart = std::chrono::steady_clock::now();

    // 1. Standalone VkInstance with MoltenVK portability enumeration
    std::vector<const char*> instExts;
    VkInstanceCreateFlags instFlags = 0;
    uint32_t extCount = 0;
    if (vkEnumerateInstanceExtensionProperties(nullptr, &extCount, nullptr) == VK_SUCCESS && extCount > 0) {
        std::vector<VkExtensionProperties> exts(extCount);
        if (vkEnumerateInstanceExtensionProperties(nullptr, &extCount, exts.data()) == VK_SUCCESS) {
            for (const auto& e : exts) {
                if (std::strcmp(e.extensionName, "VK_KHR_portability_enumeration") == 0) {
                    instExts.push_back("VK_KHR_portability_enumeration");
                    instFlags |= 0x00000001u;
                }
            }
        }
    }

    VkApplicationInfo appInfo{};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "JChemDraft Offscreen 3D";
    appInfo.apiVersion = VK_API_VERSION_1_2;

    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.flags = instFlags;
    ici.pApplicationInfo = &appInfo;
    ici.enabledExtensionCount = static_cast<uint32_t>(instExts.size());
    ici.ppEnabledExtensionNames = instExts.empty() ? nullptr : instExts.data();

    VkInstance instance = VK_NULL_HANDLE;
    if (vkCreateInstance(&ici, nullptr, &instance) != VK_SUCCESS) {
        appInfo.apiVersion = VK_API_VERSION_1_1;
        if (vkCreateInstance(&ici, nullptr, &instance) != VK_SUCCESS) {
            if (outTelemetry) *outTelemetry = telem;
            return renderBatchSoftwareFallback(batch, QSize(w, h));
        }
    }

    uint32_t pdCount = 0;
    vkEnumeratePhysicalDevices(instance, &pdCount, nullptr);
    if (pdCount == 0) {
        vkDestroyInstance(instance, nullptr);
        if (outTelemetry) *outTelemetry = telem;
        return renderBatchSoftwareFallback(batch, QSize(w, h));
    }
    std::vector<VkPhysicalDevice> pds(pdCount);
    vkEnumeratePhysicalDevices(instance, &pdCount, pds.data());

    VkPhysicalDevice chosenPd = VK_NULL_HANDLE;
    uint32_t chosenQf = 0;
    VkPhysicalDeviceProperties chosenProps{};
    int bestScore = -100000;
    for (VkPhysicalDevice pd : pds) {
        VkPhysicalDeviceProperties pr{};
        vkGetPhysicalDeviceProperties(pd, &pr);
        uint32_t qCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qCount, nullptr);
        std::vector<VkQueueFamilyProperties> qfs(qCount);
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qCount, qfs.data());
        int gq = -1;
        for (uint32_t i = 0; i < qCount; ++i) {
            if (qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { gq = int(i); break; }
        }
        if (gq < 0) continue;
        int sc = (pr.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) ? 2000
               : (pr.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) ? 1800
               : (pr.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) ? -5000 : 1000;
        if (sc > bestScore) {
            bestScore = sc;
            chosenPd = pd;
            chosenQf = uint32_t(gq);
            chosenProps = pr;
        }
    }
    if (!chosenPd) {
        vkDestroyInstance(instance, nullptr);
        if (outTelemetry) *outTelemetry = telem;
        return renderBatchSoftwareFallback(batch, QSize(w, h));
    }

    // Check supported depth format (D32_SFLOAT or D24_UNORM_S8_UINT)
    VkFormat depthFormat = VK_FORMAT_D32_SFLOAT;
    {
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(chosenPd, depthFormat, &fp);
        if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) {
            depthFormat = VK_FORMAT_D24_UNORM_S8_UINT;
        }
    }

    std::vector<const char*> devExts;
    uint32_t deCount = 0;
    vkEnumerateDeviceExtensionProperties(chosenPd, nullptr, &deCount, nullptr);
    if (deCount > 0) {
        std::vector<VkExtensionProperties> dexts(deCount);
        vkEnumerateDeviceExtensionProperties(chosenPd, nullptr, &deCount, dexts.data());
        for (const auto& de : dexts) {
            if (std::strcmp(de.extensionName, "VK_KHR_portability_subset") == 0) {
                devExts.push_back("VK_KHR_portability_subset");
                break;
            }
        }
    }

    float prio = 1.0f;
    VkDeviceQueueCreateInfo dqci{};
    dqci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    dqci.queueFamilyIndex = chosenQf;
    dqci.queueCount = 1;
    dqci.pQueuePriorities = &prio;

    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &dqci;
    dci.enabledExtensionCount = static_cast<uint32_t>(devExts.size());
    dci.ppEnabledExtensionNames = devExts.empty() ? nullptr : devExts.data();

    VkDevice dev = VK_NULL_HANDLE;
    if (vkCreateDevice(chosenPd, &dci, nullptr, &dev) != VK_SUCCESS) {
        vkDestroyInstance(instance, nullptr);
        if (outTelemetry) *outTelemetry = telem;
        return renderBatchSoftwareFallback(batch, QSize(w, h));
    }

    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(dev, chosenQf, 0, &queue);
    VkPhysicalDeviceMemoryProperties memProps{};
    vkGetPhysicalDeviceMemoryProperties(chosenPd, &memProps);
    const VkDeviceSize nonCohAtom = std::max<VkDeviceSize>(1, chosenProps.limits.nonCoherentAtomSize);

    auto makeHostBuffer = [&](const void* srcData, VkDeviceSize byteLen, VkBufferUsageFlags usage,
                              VkBuffer& outBuf, VkDeviceMemory& outMem,
                              VkDeviceSize* outAllocSz = nullptr, bool* outCoh = nullptr, void** outMapped = nullptr) -> bool {
        outBuf = VK_NULL_HANDLE;
        outMem = VK_NULL_HANDLE;
        if (outMapped) *outMapped = nullptr;
        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = std::max<VkDeviceSize>(16, byteLen);
        bci.usage = usage;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(dev, &bci, nullptr, &outBuf) != VK_SUCCESS) {
            outBuf = VK_NULL_HANDLE;
            return false;
        }
        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(dev, outBuf, &mr);
        bool isCoh = true;
        int mt = findMemType(memProps, mr.memoryTypeBits,
                             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (mt < 0) {
            mt = findMemType(memProps, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
            isCoh = false;
        }
        if (mt < 0) return false;
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size, uint32_t(mt)};
        if (vkAllocateMemory(dev, &mai, nullptr, &outMem) != VK_SUCCESS) {
            outMem = VK_NULL_HANDLE;
            return false;
        }
        if (vkBindBufferMemory(dev, outBuf, outMem, 0) != VK_SUCCESS) return false;
        void* ptr = nullptr;
        if (vkMapMemory(dev, outMem, 0, mr.size, 0, &ptr) != VK_SUCCESS) return false;
        if (srcData && byteLen > 0) std::memcpy(ptr, srcData, byteLen);
        else std::memset(ptr, 0, bci.size);
        if (!isCoh) {
            VkDeviceSize aligned = std::min(mr.size, ((bci.size + nonCohAtom - 1) / nonCohAtom) * nonCohAtom);
            VkMappedMemoryRange rng{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, outMem, 0,
                                    (aligned >= mr.size) ? VK_WHOLE_SIZE : aligned};
            if (vkFlushMappedMemoryRanges(dev, 1, &rng) != VK_SUCCESS) {
                vkUnmapMemory(dev, outMem);
                return false;
            }
        }
        if (outAllocSz) *outAllocSz = mr.size;
        if (outCoh) *outCoh = isCoh;
        if (outMapped) *outMapped = ptr;
        else vkUnmapMemory(dev, outMem);
        return true;
    };

    auto makeImage = [&](VkFormat fmt, VkImageUsageFlags usage, VkImageAspectFlags aspect,
                         VkImage& outImg, VkDeviceMemory& outMem, VkImageView& outView) -> bool {
        outImg = VK_NULL_HANDLE;
        outMem = VK_NULL_HANDLE;
        outView = VK_NULL_HANDLE;
        VkImageCreateInfo imgCi{};
        imgCi.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        imgCi.imageType = VK_IMAGE_TYPE_2D;
        imgCi.format = fmt;
        imgCi.extent = {uint32_t(w), uint32_t(h), 1};
        imgCi.mipLevels = 1;
        imgCi.arrayLayers = 1;
        imgCi.samples = VK_SAMPLE_COUNT_1_BIT;
        imgCi.tiling = VK_IMAGE_TILING_OPTIMAL;
        imgCi.usage = usage;
        imgCi.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage(dev, &imgCi, nullptr, &outImg) != VK_SUCCESS) {
            outImg = VK_NULL_HANDLE;
            return false;
        }
        VkMemoryRequirements mr{};
        vkGetImageMemoryRequirements(dev, outImg, &mr);
        int mt = findMemType(memProps, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (mt < 0) mt = findMemType(memProps, mr.memoryTypeBits, 0);
        if (mt < 0) return false;
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size, uint32_t(mt)};
        if (vkAllocateMemory(dev, &mai, nullptr, &outMem) != VK_SUCCESS) {
            outMem = VK_NULL_HANDLE;
            return false;
        }
        if (vkBindImageMemory(dev, outImg, outMem, 0) != VK_SUCCESS) return false;

        VkImageViewCreateInfo ivci{};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = outImg;
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = fmt;
        ivci.subresourceRange = {aspect, 0, 1, 0, 1};
        if (vkCreateImageView(dev, &ivci, nullptr, &outView) != VK_SUCCESS) {
            outView = VK_NULL_HANDLE;
            return false;
        }
        return true;
    };

    VkImage colorImg = VK_NULL_HANDLE, depthImg = VK_NULL_HANDLE;
    VkDeviceMemory colorMem = VK_NULL_HANDLE, depthMem = VK_NULL_HANDLE;
    VkImageView colorView = VK_NULL_HANDLE, depthView = VK_NULL_HANDLE;
    bool resOk = makeImage(VK_FORMAT_R8G8B8A8_UNORM,
                           VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                           VK_IMAGE_ASPECT_COLOR_BIT, colorImg, colorMem, colorView) &&
                 makeImage(depthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                           VK_IMAGE_ASPECT_DEPTH_BIT, depthImg, depthMem, depthView);

    // RenderPass with Color + Depth
    VkAttachmentDescription atts[2]{};
    atts[0].format = VK_FORMAT_R8G8B8A8_UNORM;
    atts[0].samples = VK_SAMPLE_COUNT_1_BIT;
    atts[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    atts[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    atts[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    atts[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    atts[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    atts[0].finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

    atts[1].format = depthFormat;
    atts[1].samples = VK_SAMPLE_COUNT_1_BIT;
    atts[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    atts[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    atts[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    atts[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    atts[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    atts[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkAttachmentReference colRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference depRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colRef;
    subpass.pDepthStencilAttachment = &depRef;

    VkSubpassDependency dep{};
    dep.srcSubpass = 0;
    dep.dstSubpass = VK_SUBPASS_EXTERNAL;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    dep.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;

    VkRenderPassCreateInfo rpci{};
    rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 2;
    rpci.pAttachments = atts;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &subpass;
    rpci.dependencyCount = 1;
    rpci.pDependencies = &dep;
    VkRenderPass renderPass = VK_NULL_HANDLE;
    if (!resOk || vkCreateRenderPass(dev, &rpci, nullptr, &renderPass) != VK_SUCCESS) {
        renderPass = VK_NULL_HANDLE;
        resOk = false;
    }

    VkImageView fbViews[2] = {colorView, depthView};
    VkFramebufferCreateInfo fbci{};
    fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fbci.renderPass = renderPass;
    fbci.attachmentCount = 2;
    fbci.pAttachments = fbViews;
    fbci.width = uint32_t(w);
    fbci.height = uint32_t(h);
    fbci.layers = 1;
    VkFramebuffer fb = VK_NULL_HANDLE;
    if (!resOk || vkCreateFramebuffer(dev, &fbci, nullptr, &fb) != VK_SUCCESS) {
        fb = VK_NULL_HANDLE;
        resOk = false;
    }

    // UBO Descriptor
    VkDescriptorSetLayoutBinding uboBind{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
                                         VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dslci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1, &uboBind};
    VkDescriptorSetLayout descLayout = VK_NULL_HANDLE;
    if (!resOk || vkCreateDescriptorSetLayout(dev, &dslci, nullptr, &descLayout) != VK_SUCCESS) {
        descLayout = VK_NULL_HANDLE;
        resOk = false;
    }

    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &descLayout, 0, nullptr};
    VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
    if (!resOk || vkCreatePipelineLayout(dev, &plci, nullptr, &pipeLayout) != VK_SUCCESS) {
        pipeLayout = VK_NULL_HANDLE;
        resOk = false;
    }

    Mol3DSceneUBO uboCopy = batch.ubo;
    uboCopy.viewportAndNearFar[0] = float(w);
    uboCopy.viewportAndNearFar[1] = float(h);

    VkBuffer uboBuf = VK_NULL_HANDLE, sphBuf = VK_NULL_HANDLE, cylBuf = VK_NULL_HANDLE;
    VkBuffer mshVBuf = VK_NULL_HANDLE, mshIBuf = VK_NULL_HANDLE, readBuf = VK_NULL_HANDLE;
    VkDeviceMemory uboMem = VK_NULL_HANDLE, sphMem = VK_NULL_HANDLE, cylMem = VK_NULL_HANDLE;
    VkDeviceMemory mshVMem = VK_NULL_HANDLE, mshIMem = VK_NULL_HANDLE, readMem = VK_NULL_HANDLE;
    void* readMapped = nullptr;

    VkDeviceSize readAllocSz = 0;
    bool readCoh = true;
    resOk = resOk &&
            makeHostBuffer(&uboCopy, sizeof(Mol3DSceneUBO), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, uboBuf, uboMem) &&
            makeHostBuffer(batch.spheres.data(), batch.spheres.size() * sizeof(SphereImpostorInstance),
                           VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, sphBuf, sphMem) &&
            makeHostBuffer(batch.cylinders.data(), batch.cylinders.size() * sizeof(CylinderImpostorInstance),
                           VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, cylBuf, cylMem) &&
            makeHostBuffer(batch.meshVertices.data(), batch.meshVertices.size() * sizeof(MeshVertex3D),
                           VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, mshVBuf, mshVMem) &&
            makeHostBuffer(batch.meshIndices.data(), batch.meshIndices.size() * sizeof(uint32_t),
                           VK_BUFFER_USAGE_INDEX_BUFFER_BIT, mshIBuf, mshIMem) &&
            makeHostBuffer(nullptr, VkDeviceSize(w) * VkDeviceSize(h) * 4ULL,
                           VK_BUFFER_USAGE_TRANSFER_DST_BIT, readBuf, readMem, &readAllocSz, &readCoh, &readMapped);

    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1};
    VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 1, 1, &ps};
    VkDescriptorPool descPool = VK_NULL_HANDLE;
    if (!resOk || vkCreateDescriptorPool(dev, &dpci, nullptr, &descPool) != VK_SUCCESS) {
        descPool = VK_NULL_HANDLE;
        resOk = false;
    }
    VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, descPool, 1, &descLayout};
    VkDescriptorSet descSet = VK_NULL_HANDLE;
    if (resOk) {
        if (vkAllocateDescriptorSets(dev, &dsai, &descSet) != VK_SUCCESS) {
            descSet = VK_NULL_HANDLE;
            resOk = false;
        }
    }
    if (resOk) {
        VkDescriptorBufferInfo dbi{uboBuf, 0, sizeof(Mol3DSceneUBO)};
        VkWriteDescriptorSet wds{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, descSet, 0, 0, 1,
                                 VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &dbi, nullptr};
        vkUpdateDescriptorSets(dev, 1, &wds, 0, nullptr);
    }

    // Helper to build each 3D graphics pipeline
    auto buildPipe = [&](VkShaderModule vs, VkShaderModule fs,
                         const VkVertexInputBindingDescription* vBind, uint32_t nBind,
                         const VkVertexInputAttributeDescription* vAttr, uint32_t nAttr,
                         VkCullModeFlags cullMode, bool depthWrite, bool alphaBlend) -> VkPipeline {
        if (!resOk || !vs || !fs || !pipeLayout || !renderPass) return VK_NULL_HANDLE;
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr};
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr};

        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, nullptr, 0,
                                                nBind, vBind, nAttr, vAttr};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, nullptr, 0,
                                                  VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE};
        VkViewport vp{0.0f, 0.0f, float(w), float(h), 0.0f, 1.0f};
        VkRect2D sc{{0, 0}, {uint32_t(w), uint32_t(h)}};
        VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, nullptr, 0, 1, &vp, 1, &sc};

        VkPipelineRasterizationStateCreateInfo rs{};
        rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = cullMode;
        rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.lineWidth = 1.0f;

        VkPipelineMultisampleStateCreateInfo ms{};
        ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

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
        gpci.layout = pipeLayout;
        gpci.renderPass = renderPass;
        gpci.subpass = 0;

        VkPipeline p = VK_NULL_HANDLE;
        if (vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpci, nullptr, &p) != VK_SUCCESS) {
            return VK_NULL_HANDLE;
        }
        return p;
    };

    VkShaderModule sphVs = makeModule(dev, shaders::kMol3DSphereVertSpv, sizeof(shaders::kMol3DSphereVertSpv));
    VkShaderModule sphFs = makeModule(dev, shaders::kMol3DSphereFragSpv, sizeof(shaders::kMol3DSphereFragSpv));
    VkShaderModule cylVs = makeModule(dev, shaders::kMol3DCylinderVertSpv, sizeof(shaders::kMol3DCylinderVertSpv));
    VkShaderModule cylFs = makeModule(dev, shaders::kMol3DCylinderFragSpv, sizeof(shaders::kMol3DCylinderFragSpv));
    VkShaderModule mshVs = makeModule(dev, shaders::kMol3DMeshVertSpv, sizeof(shaders::kMol3DMeshVertSpv));
    VkShaderModule mshFs = makeModule(dev, shaders::kMol3DMeshFragSpv, sizeof(shaders::kMol3DMeshFragSpv));

    VkVertexInputBindingDescription sphBind{0, sizeof(SphereImpostorInstance), VK_VERTEX_INPUT_RATE_INSTANCE};
    VkVertexInputAttributeDescription sphAttrs[3] = {
        {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
        {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 16},
        {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 32}
    };
    VkPipeline pipeSphere            = buildPipe(sphVs, sphFs, &sphBind, 1, sphAttrs, 3, VK_CULL_MODE_NONE, true, true);
    VkPipeline pipeSphereTranslucent = buildPipe(sphVs, sphFs, &sphBind, 1, sphAttrs, 3, VK_CULL_MODE_NONE, false, true);

    VkVertexInputBindingDescription cylBind{0, sizeof(CylinderImpostorInstance), VK_VERTEX_INPUT_RATE_INSTANCE};
    VkVertexInputAttributeDescription cylAttrs[5] = {
        {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
        {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 16},
        {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 32},
        {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 48},
        {4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 64}
    };
    VkPipeline pipeCylinder            = buildPipe(cylVs, cylFs, &cylBind, 1, cylAttrs, 5, VK_CULL_MODE_NONE, true, true);
    VkPipeline pipeCylinderTranslucent = buildPipe(cylVs, cylFs, &cylBind, 1, cylAttrs, 5, VK_CULL_MODE_NONE, false, true);

    VkVertexInputBindingDescription mshBind{0, sizeof(MeshVertex3D), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription mshAttrs[3] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
        {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12},
        {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 24}
    };
    VkPipeline pipeMeshOpaque = buildPipe(mshVs, mshFs, &mshBind, 1, mshAttrs, 3, VK_CULL_MODE_NONE, true, false);
    VkPipeline pipeMeshBack   = buildPipe(mshVs, mshFs, &mshBind, 1, mshAttrs, 3, VK_CULL_MODE_FRONT_BIT, false, true);
    VkPipeline pipeMeshFront  = buildPipe(mshVs, mshFs, &mshBind, 1, mshAttrs, 3, VK_CULL_MODE_BACK_BIT, false, true);
    resOk = resOk && (pipeSphere != VK_NULL_HANDLE) && (pipeCylinder != VK_NULL_HANDLE) &&
            (pipeMeshOpaque != VK_NULL_HANDLE) && (pipeMeshBack != VK_NULL_HANDLE) &&
            (pipeMeshFront != VK_NULL_HANDLE);

    VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, chosenQf};
    VkCommandPool cmdPool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkResult poolRes = resOk ? vkCreateCommandPool(dev, &cpci, nullptr, &cmdPool) : VK_ERROR_INITIALIZATION_FAILED;
    if (poolRes != VK_SUCCESS) cmdPool = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, cmdPool,
                                     VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkResult allocCmdRes = (poolRes == VK_SUCCESS) ? vkAllocateCommandBuffers(dev, &cbai, &cmd) : poolRes;
    if (allocCmdRes != VK_SUCCESS) cmd = VK_NULL_HANDLE;

    VkCommandBufferBeginInfo cbbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                  VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    VkResult beginCmdRes = (allocCmdRes == VK_SUCCESS) ? vkBeginCommandBuffer(cmd, &cbbi) : allocCmdRes;
    VkResult endCmdRes = beginCmdRes;

    if (beginCmdRes == VK_SUCCESS) {
        VkClearValue clears[2]{};
        clears[0].color.float32[0] = batch.clearColor.r;
        clears[0].color.float32[1] = batch.clearColor.g;
        clears[0].color.float32[2] = batch.clearColor.b;
        clears[0].color.float32[3] = batch.clearColor.a;
        clears[1].depthStencil = {1.0f, 0};

        VkRenderPassBeginInfo rpbi{};
        rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpbi.renderPass = renderPass;
        rpbi.framebuffer = fb;
        rpbi.renderArea = {{0, 0}, {uint32_t(w), uint32_t(h)}};
        rpbi.clearValueCount = 2;
        rpbi.pClearValues = clears;
        vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

        VkDeviceSize zeroOff = 0;
        const bool translucentMol = isMoleculeBatchTranslucent(batch.ubo);
        VkPipeline activeSphPipe = (translucentMol && pipeSphereTranslucent) ? pipeSphereTranslucent : pipeSphere;
        VkPipeline activeCylPipe = (translucentMol && pipeCylinderTranslucent) ? pipeCylinderTranslucent : pipeCylinder;

        // Pass 1: All opaque geometry first (depthWrite = true)
        if (!translucentMol) {
            if (!batch.spheres.empty() && activeSphPipe) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, activeSphPipe);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeLayout, 0, 1, &descSet, 0, nullptr);
                vkCmdBindVertexBuffers(cmd, 0, 1, &sphBuf, &zeroOff);
                vkCmdDraw(cmd, 6, static_cast<uint32_t>(batch.spheres.size()), 0, 0);
            }
            if (!batch.cylinders.empty() && activeCylPipe) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, activeCylPipe);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeLayout, 0, 1, &descSet, 0, nullptr);
                vkCmdBindVertexBuffers(cmd, 0, 1, &cylBuf, &zeroOff);
                vkCmdDraw(cmd, 6, static_cast<uint32_t>(batch.cylinders.size()), 0, 0);
            }
        }
        if (!batch.meshIndices.empty() && !batch.meshVertices.empty() && !batch.meshIsTranslucent && pipeMeshOpaque) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeMeshOpaque);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeLayout, 0, 1, &descSet, 0, nullptr);
            vkCmdBindVertexBuffers(cmd, 0, 1, &mshVBuf, &zeroOff);
            vkCmdBindIndexBuffer(cmd, mshIBuf, 0, VK_INDEX_TYPE_UINT32);
            vkCmdDrawIndexed(cmd, static_cast<uint32_t>(batch.meshIndices.size()), 1, 0, 0, 0);
        }

        auto drawTranslucentMeshFaces = [&](bool drawBack, bool drawFront) {
            if (batch.meshIndices.empty() || batch.meshVertices.empty() || !batch.meshIsTranslucent) return;
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeLayout, 0, 1, &descSet, 0, nullptr);
            vkCmdBindVertexBuffers(cmd, 0, 1, &mshVBuf, &zeroOff);
            vkCmdBindIndexBuffer(cmd, mshIBuf, 0, VK_INDEX_TYPE_UINT32);
            uint32_t nIdx = static_cast<uint32_t>(batch.meshIndices.size());
            if (drawBack && pipeMeshBack) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeMeshBack);
                if (batch.meshShellRanges.size() > 1) {
                    for (size_t si = 0; si < batch.meshShellRanges.size(); ++si) {
                        vkCmdDrawIndexed(cmd, batch.meshShellRanges[si].indexCount, 1, batch.meshShellRanges[si].firstIndex, 0, 0);
                    }
                } else {
                    vkCmdDrawIndexed(cmd, nIdx, 1, 0, 0, 0);
                }
            }
            if (drawFront && pipeMeshFront) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeMeshFront);
                if (batch.meshShellRanges.size() > 1) {
                    for (int si = int(batch.meshShellRanges.size()) - 1; si >= 0; --si) {
                        const auto& rng = batch.meshShellRanges[size_t(si)];
                        vkCmdDrawIndexed(cmd, rng.indexCount, 1, rng.firstIndex, 0, 0);
                    }
                } else {
                    vkCmdDrawIndexed(cmd, nIdx, 1, 0, 0, 0);
                }
            }
        };

        // Pass 2a: Rear translucent mesh faces (or entire rear mesh) before translucent Glass atoms
        if (translucentMol && batch.meshIsTranslucent) {
            drawTranslucentMeshFaces(true, batch.translucentMeshBehindMolecule);
        }

        // Pass 2b: Unified interleaved back-to-front translucent spheres & cylinders
        if (translucentMol) {
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeLayout, 0, 1, &descSet, 0, nullptr);
            if (!batch.translucentMoleculeRuns.empty()) {
                VkPipeline boundPipe = VK_NULL_HANDLE;
                for (const auto& run : batch.translucentMoleculeRuns) {
                    if (run.instanceCount == 0) continue;
                    if (run.isSphere) {
                        if (batch.spheres.empty() || !activeSphPipe) continue;
                        if (boundPipe != activeSphPipe) {
                            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, activeSphPipe);
                            vkCmdBindVertexBuffers(cmd, 0, 1, &sphBuf, &zeroOff);
                            boundPipe = activeSphPipe;
                        }
                        vkCmdDraw(cmd, 6, run.instanceCount, 0, run.firstInstance);
                    } else {
                        if (batch.cylinders.empty() || !activeCylPipe) continue;
                        if (boundPipe != activeCylPipe) {
                            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, activeCylPipe);
                            vkCmdBindVertexBuffers(cmd, 0, 1, &cylBuf, &zeroOff);
                            boundPipe = activeCylPipe;
                        }
                        vkCmdDraw(cmd, 6, run.instanceCount, 0, run.firstInstance);
                    }
                }
            } else {
                if (!batch.cylinders.empty() && activeCylPipe) {
                    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, activeCylPipe);
                    vkCmdBindVertexBuffers(cmd, 0, 1, &cylBuf, &zeroOff);
                    vkCmdDraw(cmd, 6, static_cast<uint32_t>(batch.cylinders.size()), 0, 0);
                }
                if (!batch.spheres.empty() && activeSphPipe) {
                    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, activeSphPipe);
                    vkCmdBindVertexBuffers(cmd, 0, 1, &sphBuf, &zeroOff);
                    vkCmdDraw(cmd, 6, static_cast<uint32_t>(batch.spheres.size()), 0, 0);
                }
            }
        }

        // Pass 3: Remaining translucent volumetric / orbital / ESP isosurface faces
        if (translucentMol && batch.meshIsTranslucent) {
            if (!batch.translucentMeshBehindMolecule) {
                drawTranslucentMeshFaces(false, true);
            }
        } else {
            drawTranslucentMeshFaces(true, true);
        }

        vkCmdEndRenderPass(cmd);

        VkBufferImageCopy bic{};
        bic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        bic.imageExtent = {uint32_t(w), uint32_t(h), 1};
        vkCmdCopyImageToBuffer(cmd, colorImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readBuf, 1, &bic);

        VkBufferMemoryBarrier bmb{};
        bmb.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        bmb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        bmb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        bmb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bmb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bmb.buffer = readBuf;
        bmb.offset = 0;
        bmb.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 0, nullptr, 1, &bmb, 0, nullptr);

        endCmdRes = vkEndCommandBuffer(cmd);
    }

    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
    VkFence fence = VK_NULL_HANDLE;
    VkResult fenceRes = resOk && (beginCmdRes == VK_SUCCESS) && (endCmdRes == VK_SUCCESS)
        ? vkCreateFence(dev, &fci, nullptr, &fence)
        : VK_ERROR_INITIALIZATION_FAILED;
    if (fenceRes != VK_SUCCESS) fence = VK_NULL_HANDLE;
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cmd, 0, nullptr};
    VkResult submitRes = (fenceRes == VK_SUCCESS) ? vkQueueSubmit(queue, 1, &si, fence) : fenceRes;
    VkResult waitRes = (submitRes == VK_SUCCESS)
        ? vkWaitForFences(dev, 1, &fence, VK_TRUE, 30000000000ULL)
        : submitRes;

    bool gpuCompleted = (submitRes == VK_SUCCESS && waitRes == VK_SUCCESS);
    bool deviceLost = (submitRes == VK_ERROR_DEVICE_LOST || waitRes == VK_ERROR_DEVICE_LOST);
    if (submitRes == VK_SUCCESS && waitRes != VK_SUCCESS && !deviceLost) {
        // Never destroy Vulkan resources after a successful submit until queue execution is confirmed idle!
        VkResult idleRes = vkQueueWaitIdle(queue);
        if (idleRes == VK_SUCCESS) {
            gpuCompleted = true;
        } else {
            deviceLost = true;
        }
    }

    QImage img;
    if (gpuCompleted && readMapped) {
        bool invOk = true;
        if (!readCoh) {
            VkMappedMemoryRange rng{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, readMem, 0, VK_WHOLE_SIZE};
            invOk = (vkInvalidateMappedMemoryRanges(dev, 1, &rng) == VK_SUCCESS);
        }
        if (!invOk) gpuCompleted = false;
    }
    if (gpuCompleted && readMapped) {
        const bool isTransparentClear = (batch.clearColor.a <= 1e-4f);
        img = QImage(w, h, QImage::Format_RGBA8888);
        const uint8_t* srcBytes = static_cast<const uint8_t*>(readMapped);
        for (int y = 0; y < h; ++y) {
            uint8_t* dstRow = img.scanLine(y);
            const uint8_t* srcRow = srcBytes + size_t(y) * size_t(w) * 4u;
            if (!isTransparentClear) {
                std::memcpy(dstRow, srcRow, size_t(w) * 4u);
            } else {
                // Un-premultiply color blended onto transparent black clear attachment
                for (int x = 0; x < w; ++x) {
                    uint8_t r = srcRow[x * 4 + 0];
                    uint8_t g = srcRow[x * 4 + 1];
                    uint8_t b = srcRow[x * 4 + 2];
                    uint8_t a = srcRow[x * 4 + 3];
                    if (a == 0) {
                        dstRow[x * 4 + 0] = 0; dstRow[x * 4 + 1] = 0;
                        dstRow[x * 4 + 2] = 0; dstRow[x * 4 + 3] = 0;
                    } else if (a == 255) {
                        dstRow[x * 4 + 0] = r; dstRow[x * 4 + 1] = g;
                        dstRow[x * 4 + 2] = b; dstRow[x * 4 + 3] = 255;
                    } else {
                        dstRow[x * 4 + 0] = uint8_t(std::min(255, (int(r) * 255 + int(a) / 2) / int(a)));
                        dstRow[x * 4 + 1] = uint8_t(std::min(255, (int(g) * 255 + int(a) / 2) / int(a)));
                        dstRow[x * 4 + 2] = uint8_t(std::min(255, (int(b) * 255 + int(a) / 2) / int(a)));
                        dstRow[x * 4 + 3] = a;
                    }
                }
            }
        }
    }

    // Teardown (safe only when queue is idle and not hung in flight)
    if (!deviceLost) {
        vkDeviceWaitIdle(dev);
        if (fence) vkDestroyFence(dev, fence, nullptr);
        if (readMapped) vkUnmapMemory(dev, readMem);
        if (cmdPool) vkDestroyCommandPool(dev, cmdPool, nullptr);
        for (VkPipeline p : {pipeSphere, pipeSphereTranslucent, pipeCylinder, pipeCylinderTranslucent,
                             pipeMeshOpaque, pipeMeshBack, pipeMeshFront}) {
            if (p) vkDestroyPipeline(dev, p, nullptr);
        }
        for (VkShaderModule m : {sphVs, sphFs, cylVs, cylFs, mshVs, mshFs}) {
            if (m) vkDestroyShaderModule(dev, m, nullptr);
        }
        if (descPool) vkDestroyDescriptorPool(dev, descPool, nullptr);
        for (auto pr : {std::pair{uboBuf, uboMem}, {sphBuf, sphMem}, {cylBuf, cylMem},
                        {mshVBuf, mshVMem}, {mshIBuf, mshIMem}, {readBuf, readMem}}) {
            if (pr.first) vkDestroyBuffer(dev, pr.first, nullptr);
            if (pr.second) vkFreeMemory(dev, pr.second, nullptr);
        }
        if (pipeLayout) vkDestroyPipelineLayout(dev, pipeLayout, nullptr);
        if (descLayout) vkDestroyDescriptorSetLayout(dev, descLayout, nullptr);
        if (fb) vkDestroyFramebuffer(dev, fb, nullptr);
        if (renderPass) vkDestroyRenderPass(dev, renderPass, nullptr);
        if (colorView) vkDestroyImageView(dev, colorView, nullptr);
        if (depthView) vkDestroyImageView(dev, depthView, nullptr);
        if (colorImg) vkDestroyImage(dev, colorImg, nullptr);
        if (depthImg) vkDestroyImage(dev, depthImg, nullptr);
        if (colorMem) vkFreeMemory(dev, colorMem, nullptr);
        if (depthMem) vkFreeMemory(dev, depthMem, nullptr);
        vkDestroyDevice(dev, nullptr);
        vkDestroyInstance(instance, nullptr);
    }

    if (!gpuCompleted || img.isNull()) {
        if (outTelemetry) *outTelemetry = telem;
        return renderBatchSoftwareFallback(batch, QSize(w, h));
    }

    if (!batch.hudOverlayImage.isNull()) {
        QPainter hp(&img);
        hp.setRenderHint(QPainter::SmoothPixmapTransform, true);
        hp.drawImage(QRect(0, 0, img.width(), img.height()), batch.hudOverlayImage);
    }

    const auto tEnd = std::chrono::steady_clock::now();
    telem.renderedOnVulkanGpu = true;
    telem.isPhysicalHardwareGpu = (chosenProps.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ||
                                   chosenProps.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU);
    telem.adapterName = chosenProps.deviceName;
    telem.sphereInstances = static_cast<uint32_t>(batch.spheres.size());
    telem.cylinderInstances = static_cast<uint32_t>(batch.cylinders.size());
    telem.meshTriangles = static_cast<uint32_t>(batch.meshIndices.size() / 3);
    telem.renderMs = std::chrono::duration<double, std::milli>(tEnd - tStart).count();
    if (outTelemetry) *outTelemetry = telem;
    return img;
}

QImage VulkanOffscreen3D::renderBatchSoftwareFallback(const Mol3DRenderBatch& batch, QSize pixelSize) {
    const int w = std::max(16, pixelSize.width());
    const int h = std::max(16, pixelSize.height());
    QImage img(w, h, QImage::Format_RGBA8888);
    img.fill(QColor::fromRgbF(batch.clearColor.r, batch.clearColor.g, batch.clearColor.b, batch.clearColor.a));

    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing, true);

    QMatrix4x4 viewM(batch.ubo.viewMatrix);
    viewM = viewM.transposed(); // QMatrix4x4 constructor from float[16] is row-major, constData() is col-major
    std::memcpy(viewM.data(), batch.ubo.viewMatrix, 16 * sizeof(float));
    QMatrix4x4 projM;
    std::memcpy(projM.data(), batch.ubo.projMatrix, 16 * sizeof(float));

    auto projPt = [&](float wx, float wy, float wz, QPointF& outPx, float& outZ) -> bool {
        QVector4D v = viewM * QVector4D(wx, wy, wz, 1.0f);
        QVector4D c = projM * v;
        if (c.w() <= 1e-5f) return false;
        float nz = c.z() / c.w();
        if (nz < 0.0f || nz > 1.0f) return false;
        outPx = QPointF((c.x() / c.w() * 0.5f + 0.5f) * float(w),
                        (c.y() / c.w() * 0.5f + 0.5f) * float(h));
        outZ = nz;
        return true;
    };

    struct DrawCmd {
        float depth = 0.0f;
        int kind = 0; // 0=cyl, 1=sphere, 2=tri
        size_t idx = 0;
    };
    std::vector<DrawCmd> cmds;
    for (size_t i = 0; i < batch.cylinders.size(); ++i) {
        const auto& c = batch.cylinders[i];
        QPointF p0, p1; float z0 = 0, z1 = 0;
        if (projPt(c.p0x, c.p0y, c.p0z, p0, z0) && projPt(c.p1x, c.p1y, c.p1z, p1, z1)) {
            cmds.push_back({0.5f * (z0 + z1), 0, i});
        }
    }
    for (size_t i = 0; i < batch.spheres.size(); ++i) {
        const auto& s = batch.spheres[i];
        QPointF ps; float zs = 0;
        if (projPt(s.cx, s.cy, s.cz, ps, zs)) cmds.push_back({zs, 1, i});
    }
    for (size_t i = 0; i + 2 < batch.meshIndices.size(); i += 3) {
        const auto& v0 = batch.meshVertices[batch.meshIndices[i]];
        const auto& v1 = batch.meshVertices[batch.meshIndices[i + 1]];
        const auto& v2 = batch.meshVertices[batch.meshIndices[i + 2]];
        QPointF q0, q1, q2; float z0 = 0, z1 = 0, z2 = 0;
        if (projPt(v0.px, v0.py, v0.pz, q0, z0) &&
            projPt(v1.px, v1.py, v1.pz, q1, z1) &&
            projPt(v2.px, v2.py, v2.pz, q2, z2)) {
            cmds.push_back({(z0 + z1 + z2) / 3.0f, 2, i});
        }
    }
    std::sort(cmds.begin(), cmds.end(), [](const DrawCmd& a, const DrawCmd& b) { return a.depth > b.depth; });

    const float ambientStr = std::clamp(batch.ubo.lightDirAndAmbient[3], 0.0f, 1.0f);
    const float diffuseStr = std::clamp(batch.ubo.vmdMatParams0[0], 0.0f, 1.5f);
    const float matOpacity = std::clamp(batch.ubo.vmdMatParams0[2], 0.05f, 1.0f);
    const float metallicTint = std::clamp(batch.ubo.vmdMatParams0[1], 0.0f, 1.0f);
    const float aoStrength = std::clamp(batch.ubo.vmdMatParams1[1], 0.0f, 1.0f);
    const bool fresnelGlass = (batch.ubo.vmdMatParams1[2] > 0.5f);
    const int shadingMode = int(std::floor(batch.ubo.vmdMatParams1[3] + 0.5f));
    const float specBoost = std::clamp(batch.ubo.materialParams[0], 0.0f, 1.2f);
    const float shininessVal = std::clamp(batch.ubo.materialParams[1], 2.0f, 180.0f);
    const float fogStr = std::clamp(batch.ubo.materialParams[3], 0.0f, 1.0f);
    const float pivotZ = std::max(2.0f, batch.ubo.cameraParams[2]);
    const QVector3D lightDir = QVector3D(batch.ubo.lightDirAndAmbient[0],
                                         batch.ubo.lightDirAndAmbient[1],
                                         batch.ubo.lightDirAndAmbient[2]).normalized();
    const float fogR = batch.ubo.bgAndFogColor[0];
    const float fogG = batch.ubo.bgAndFogColor[1];
    const float fogB = batch.ubo.bgAndFogColor[2];
    const float shadeBrightMul = std::clamp(ambientStr + diffuseStr * 0.72f, 0.15f, 1.40f);
    const float hiRadiusScale = std::clamp(1.65f - 0.85f * (std::log2(shininessVal) / 7.5f), 0.45f, 1.45f);

    auto applyAoAndFog = [&](float r, float g, float b, float aoVal, float distZ, float alpha) -> QColor {
        const float aoMul = 1.0f + (std::clamp(aoVal, 0.25f, 1.0f) - 1.0f) * aoStrength;
        float cr = std::clamp(r * shadeBrightMul * aoMul, 0.0f, 1.0f);
        float cg = std::clamp(g * shadeBrightMul * aoMul, 0.0f, 1.0f);
        float cb = std::clamp(b * shadeBrightMul * aoMul, 0.0f, 1.0f);
        if (fogStr > 0.001f) {
            const float fogT = std::clamp((distZ - pivotZ * 0.72f) / std::max(3.5f, pivotZ * 1.15f), 0.0f, 1.0f);
            const float f = fogT * fogStr * 0.85f;
            cr = cr * (1.0f - f) + fogR * f;
            cg = cg * (1.0f - f) + fogG * f;
            cb = cb * (1.0f - f) + fogB * f;
        }
        return QColor::fromRgbF(std::clamp(cr, 0.0f, 1.0f),
                                std::clamp(cg, 0.0f, 1.0f),
                                std::clamp(cb, 0.0f, 1.0f),
                                std::clamp(alpha, 0.02f, 1.0f));
    };

    for (const auto& dc : cmds) {
        if (dc.kind == 0) {
            const auto& c = batch.cylinders[dc.idx];
            QPointF p0, p1; float z0 = 0, z1 = 0;
            projPt(c.p0x, c.p0y, c.p0z, p0, z0);
            projPt(c.p1x, c.p1y, c.p1z, p1, z1);
            const QVector4D midV = viewM * QVector4D(0.5f * (c.p0x + c.p1x), 0.5f * (c.p0y + c.p1y), 0.5f * (c.p0z + c.p1z), 1.0f);
            const float distZ = -midV.z();
            const float bondAo = (c.reserved > 0.05f) ? c.reserved : 1.0f;
            const float effAlphaA = fresnelGlass ? std::clamp(c.aA * matOpacity * 1.15f, 0.04f, 0.96f) : (c.aA * matOpacity);
            const float effAlphaB = fresnelGlass ? std::clamp(c.aB * matOpacity * 1.15f, 0.04f, 0.96f) : (c.aB * matOpacity);
            const QColor colA = applyAoAndFog(c.rA, c.gA, c.bA, bondAo, distZ, effAlphaA);
            const QColor colB = applyAoAndFog(c.rB, c.gB, c.bB, bondAo, distZ, effAlphaB);
            const float thick = std::max(1.5f, c.r0 * float(h) * 0.08f);
            // Draw the entire bond in ONE continuous stroke via a crisp midpoint gradient so translucent bonds never double-blend at the midpoint!
            QLinearGradient bg(p0, p1);
            bg.setColorAt(0.0, colA);
            bg.setColorAt(0.499, colA);
            bg.setColorAt(0.501, colB);
            bg.setColorAt(1.0, colB);
            QPen bPen(QBrush(bg), thick,
                      c.dashCount > 0.5f ? Qt::DashLine : Qt::SolidLine,
                      (c.kind > 0.5f && c.kind < 1.5f) ? Qt::RoundCap : Qt::FlatCap);
            p.setPen(bPen);
            p.drawLine(p0, p1);
        } else if (dc.kind == 1) {
            const auto& s = batch.spheres[dc.idx];
            QPointF ps; float zs = 0;
            projPt(s.cx, s.cy, s.cz, ps, zs);
            QVector4D cv = viewM * QVector4D(s.cx, s.cy, s.cz, 1.0f);
            QVector4D ce = projM * QVector4D(cv.x() + s.radius, cv.y(), cv.z(), 1.0f);
            float radPx = std::max(3.0f, std::abs((ce.x() / std::max(1e-4f, ce.w()) * 0.5f + 0.5f) * float(w) - float(ps.x())));
            const float distZ = -cv.z();
            const float atomAo = (s.outlineScale > 0.05f) ? s.outlineScale : 1.0f;
            const QColor base = applyAoAndFog(s.r, s.g, s.b, atomAo, distZ, s.a * matOpacity);
            if (shadingMode == 1) {
                p.setPen(s.selected > 0.5f ? QPen(QColor(35, 180, 250), 2.4) : QPen(QColor(18, 22, 28), std::max(1.5, double(radPx) * 0.14)));
                p.setBrush(base);
                p.drawEllipse(ps, radPx, radPx);
            } else {
                const QPointF lightOff(double(lightDir.x()) * radPx * 0.42, -double(lightDir.y()) * radPx * 0.42);
                const float baseAlphaF = fresnelGlass ? std::clamp(float(base.alphaF()) * 0.76f, 0.04f, 0.92f) : float(base.alphaF());
                QColor coreBase = base;
                coreBase.setAlphaF(baseAlphaF);
                QColor hi = coreBase.lighter(115 + int(specBoost * 58.0f));
                if (metallicTint > 0.05f) {
                    hi = QColor::fromRgbF(
                        std::clamp(hi.redF() * (1.0f - metallicTint) + std::min(1.0f, coreBase.redF() * 1.35f) * metallicTint, 0.0f, 1.0f),
                        std::clamp(hi.greenF() * (1.0f - metallicTint) + std::min(1.0f, coreBase.greenF() * 1.35f) * metallicTint, 0.0f, 1.0f),
                        std::clamp(hi.blueF() * (1.0f - metallicTint) + std::min(1.0f, coreBase.blueF() * 1.35f) * metallicTint, 0.0f, 1.0f),
                        baseAlphaF);
                }
                hi.setAlphaF(baseAlphaF);
                QColor rim = coreBase.darker(142);
                rim.setAlphaF(baseAlphaF);
                QRadialGradient rg(ps, radPx, ps + lightOff);
                rg.setColorAt(0.0, hi);
                rg.setColorAt(std::clamp(double(0.55f * hiRadiusScale), 0.22, 0.78), coreBase);
                rg.setColorAt(1.0, rim);
                p.setPen(Qt::NoPen);
                p.setBrush(rg);
                p.drawEllipse(ps, radPx, radPx);

                if (fresnelGlass) {
                    // Symmetric sphere-centered Fresnel rim opacity independent of key-light azimuth!
                    QRadialGradient fg(ps, radPx);
                    QColor centerClear = base;
                    centerClear.setAlphaF(0.0);
                    QColor rimGlass = base;
                    rimGlass.setAlphaF(std::clamp((1.0 - double(baseAlphaF)) * 0.76, 0.04, 0.90));
                    fg.setColorAt(0.0, centerClear);
                    fg.setColorAt(0.55, centerClear);
                    fg.setColorAt(1.0, rimGlass);
                    p.setBrush(fg);
                    p.drawEllipse(ps, radPx, radPx);
                }
                p.setBrush(Qt::NoBrush);
                p.setPen(s.selected > 0.5f ? QPen(QColor(35, 180, 250), 2.2) : QPen(rim.darker(130), 0.9));
                p.drawEllipse(ps, radPx, radPx);
            }
        } else {
            const auto& v0 = batch.meshVertices[batch.meshIndices[dc.idx]];
            const auto& v1 = batch.meshVertices[batch.meshIndices[dc.idx + 1]];
            const auto& v2 = batch.meshVertices[batch.meshIndices[dc.idx + 2]];
            QPointF q0, q1, q2; float z0 = 0, z1 = 0, z2 = 0;
            projPt(v0.px, v0.py, v0.pz, q0, z0);
            projPt(v1.px, v1.py, v1.pz, q1, z1);
            projPt(v2.px, v2.py, v2.pz, q2, z2);
            const QVector4D mv = viewM * QVector4D((v0.px + v1.px + v2.px) / 3.0f,
                                                   (v0.py + v1.py + v2.py) / 3.0f,
                                                   (v0.pz + v1.pz + v2.pz) / 3.0f, 1.0f);
            QColor mc = applyAoAndFog(v0.r, v0.g, v0.b, 1.0f, -mv.z(), v0.a);
            p.setPen(Qt::NoPen);
            p.setBrush(mc);
            p.drawPolygon(QPolygonF({q0, q1, q2}));
        }
    }
    if (!batch.hudOverlayImage.isNull()) {
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        p.drawImage(QRect(0, 0, img.width(), img.height()), batch.hudOverlayImage);
    }
    return img;
}

} // namespace xdc::gpu3d

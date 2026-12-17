// Stereoscopic 3D on the Vulkan side (stereo/stereo.h, docs/STEREO3D.md).
//
// The game draws each frame twice (games/supertreasure/game.cpp). The left eye's present comes here first
// (gpu_stereo_capture -> stereo_capture_record): its window texture is copied to the left picture. The right eye's
// present (gpu_present with stereo kind 1) copies its own texture to the right picture and composites both:
//   - side by side / over-under (half: each eye squeezed into its half, as 3D TVs expect; full: each eye fit with
//     bars, keeping its shape), straight into the swapchain image (or the HDR pass's source);
//   - LeiaSR: side by side at full resolution per view into a texture shared with Direct3D 11, which the SR weaver
//     (stereo/leiasr_win.cpp, the installed SR runtime) weaves into a second shared texture for the window.
// The overlay (F1 menu, metrics, notifications) is drawn once into a transparent image of the window's size and put
// into both eyes at the chosen depth, or flat over everything while the F1 menu is open (readable and clickable).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <utility>
#include <vector>

#include "vk_bridge.h"  // the platform's Vulkan defines (Win32 types) before vk_gen.h

#include "nvn_vk.h"
#include "nvn_ultrawide.h"
#include "overlay/overlay.h"
#include "platform.h"
#include "stereo/stereo.h"
#ifdef _WIN32
#include "stereo/leiasr_win.h"
#endif

#ifdef _WIN32
#include <windows.h>
#endif

namespace nx::nvn {

using namespace nx::vk;

namespace {

const uint32_t kVertex[] = {
#include "hdr_present.vert.inc"
};
const uint32_t kFragment[] = {
#include "stereo.frag.inc"
};

struct Push {
    float box[4], crop[4], ui[4];
};

struct Target {
    VkImageView view = VK_NULL_HANDLE;
    VkFramebuffer fb = VK_NULL_HANDLE;
};

struct State {
    VkSampler sampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    std::map<std::pair<VkFormat, VkImageLayout>, VkRenderPass> passes;
    std::map<VkFormat, VkPipeline> pipelines;
    std::map<std::pair<VkImage, VkRenderPass>, Target> targets;  // views and framebuffers of the output images
    VkExtent2D target_extent{};
    GpuImage eye[2];  // the left and right pictures (copies of the window textures)
    bool left_valid = false;
    uint64_t left_serial = 0, right_serial = 0;
    GpuImage ui;      // the overlay, transparent black where it draws nothing
    VkFormat ui_format = VK_FORMAT_UNDEFINED;
    bool failed = false;
} g;

void destroy_image(GpuImage& img) {
    VkDevice d = vk_device();
    if (img.view) p_vkDestroyImageView(d, img.view, nullptr);
    if (img.image) p_vkDestroyImage(d, img.image, nullptr);
    if (img.memory) p_vkFreeMemory(d, img.memory, nullptr);
    img = GpuImage{};
}

bool make_image(GpuImage& img, VkFormat format, uint32_t w, uint32_t h, VkImageUsageFlags usage) {
    VkDevice d = vk_device();
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D, ci.format = format, ci.extent = {w, h, 1};
    ci.mipLevels = 1, ci.arrayLayers = 1, ci.samples = VK_SAMPLE_COUNT_1_BIT, ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    if (p_vkCreateImage(d, &ci, nullptr, &img.image) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    p_vkGetImageMemoryRequirements(d, img.image, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (p_vkAllocateMemory(d, &ai, nullptr, &img.memory) != VK_SUCCESS) return false;
    p_vkBindImageMemory(d, img.image, img.memory, 0);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = img.image, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (p_vkCreateImageView(d, &vi, nullptr, &img.view) != VK_SUCCESS) return false;
    img.format = format, img.width = w, img.height = h, img.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return true;
}

// Everything written before (the game's passes into the window texture, another API's writes) visible to what follows.
void full_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0,
                           nullptr, 0, nullptr);
}

VkShaderModule shader(const uint32_t* code, size_t bytes) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes, ci.pCode = code;
    VkShaderModule m = VK_NULL_HANDLE;
    p_vkCreateShaderModule(vk_device(), &ci, nullptr, &m);
    return m;
}

bool make_common() {
    if (g.layout) return true;
    if (g.failed) return false;
    VkDevice d = vk_device();
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (p_vkCreateSampler(d, &si, nullptr, &g.sampler) != VK_SUCCESS) return g.failed = true, false;
    VkDescriptorSetLayoutBinding b[2] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, &g.sampler},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, &g.sampler}};
    VkDescriptorSetLayoutCreateInfo dli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dli.bindingCount = 2, dli.pBindings = b;
    if (p_vkCreateDescriptorSetLayout(d, &dli, nullptr, &g.set_layout) != VK_SUCCESS) return g.failed = true, false;
    VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1, pli.pSetLayouts = &g.set_layout;
    pli.pushConstantRangeCount = 1, pli.pPushConstantRanges = &push;
    if (p_vkCreatePipelineLayout(d, &pli, nullptr, &g.layout) != VK_SUCCESS) return g.failed = true, false;
    return true;
}

VkRenderPass render_pass(VkFormat format, VkImageLayout final_layout) {
    auto key = std::make_pair(format, final_layout);
    if (auto it = g.passes.find(key); it != g.passes.end()) return it->second;
    VkAttachmentDescription color{};
    color.format = format;
    color.samples = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;  // the bars of the "full" layouts are black
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    color.finalLayout = final_layout;
    VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1, sub.pColorAttachments = &ref;
    VkSubpassDependency deps[2]{};
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL, deps[0].dstSubpass = 0;
    deps[0].srcStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    deps[0].srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
    deps[1].srcSubpass = 0, deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].dstStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    deps[1].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    VkRenderPassCreateInfo rpi{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rpi.attachmentCount = 1, rpi.pAttachments = &color;
    rpi.subpassCount = 1, rpi.pSubpasses = &sub;
    rpi.dependencyCount = 2, rpi.pDependencies = deps;
    VkRenderPass rp = VK_NULL_HANDLE;
    if (p_vkCreateRenderPass(vk_device(), &rpi, nullptr, &rp) != VK_SUCCESS) return VK_NULL_HANDLE;
    g.passes[key] = rp;
    return rp;
}

VkPipeline pipeline(VkFormat format, VkRenderPass rp) {
    if (auto it = g.pipelines.find(format); it != g.pipelines.end()) return it->second;  // passes of one format match
    VkShaderModule vs = shader(kVertex, sizeof kVertex), fs = shader(kFragment, sizeof kFragment);
    VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                                 {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT, stages[0].module = vs, stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT, stages[1].module = fs, stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vin{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL, rs.cullMode = VK_CULL_MODE_NONE, rs.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend{};
    blend.blendEnable = VK_TRUE;  // premultiplied: the eyes write alpha 1, the flat overlay its own coverage
    blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE, blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.colorBlendOp = VK_BLEND_OP_ADD;
    blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE, blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.alphaBlendOp = VK_BLEND_OP_ADD;
    blend.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1, cb.pAttachments = &blend;
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2, ds.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gp.stageCount = 2, gp.pStages = stages;
    gp.pVertexInputState = &vin, gp.pInputAssemblyState = &ia, gp.pViewportState = &vp;
    gp.pRasterizationState = &rs, gp.pMultisampleState = &ms, gp.pColorBlendState = &cb, gp.pDynamicState = &ds;
    gp.layout = g.layout, gp.renderPass = rp;
    VkPipeline p = VK_NULL_HANDLE;
    VkResult r = p_vkCreateGraphicsPipelines(vk_device(), VK_NULL_HANDLE, 1, &gp, nullptr, &p);
    p_vkDestroyShaderModule(vk_device(), vs, nullptr);
    p_vkDestroyShaderModule(vk_device(), fs, nullptr);
    if (r != VK_SUCCESS) return VK_NULL_HANDLE;
    g.pipelines[format] = p;
    return p;
}

const Target* target(VkImage image, VkFormat format, VkRenderPass rp, VkExtent2D extent) {
    if (extent.width != g.target_extent.width || extent.height != g.target_extent.height) {
        // A new size: the views and framebuffers of the old images go (the swapchain was re-made, stereo_release ran)
        for (auto& [k, t] : g.targets) {
            p_vkDestroyFramebuffer(vk_device(), t.fb, nullptr);
            p_vkDestroyImageView(vk_device(), t.view, nullptr);
        }
        g.targets.clear();
        g.target_extent = extent;
    }
    auto key = std::make_pair(image, rp);
    if (auto it = g.targets.find(key); it != g.targets.end()) return &it->second;
    Target t;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = image, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (p_vkCreateImageView(vk_device(), &vi, nullptr, &t.view) != VK_SUCCESS) return nullptr;
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass = rp, fi.attachmentCount = 1, fi.pAttachments = &t.view;
    fi.width = extent.width, fi.height = extent.height, fi.layers = 1;
    if (p_vkCreateFramebuffer(vk_device(), &fi, nullptr, &t.fb) != VK_SUCCESS) {
        p_vkDestroyImageView(vk_device(), t.view, nullptr);
        return nullptr;
    }
    return &(g.targets[key] = t);
}

// The window texture (its cropped part, in host pixels) copied into picture `eye`, made or re-made at its size.
bool copy_eye(VkCommandBuffer cb, GpuImage& src, const int32_t* crop, int eye) {
    if (!src.image || src.layout == VK_IMAGE_LAYOUT_UNDEFINED || !(src.aspect & VK_IMAGE_ASPECT_COLOR_BIT))
        return false;
    const uint32_t lw = src.logical_width ? src.logical_width : src.width;
    const uint32_t lh = src.logical_height ? src.logical_height : src.height;
    int32_t x0 = 0, y0 = 0, x1 = int32_t(src.width), y1 = int32_t(src.height);
    if (crop && crop[2] > 0 && crop[3] > 0 && crop[0] + crop[2] <= int32_t(lw) && crop[1] + crop[3] <= int32_t(lh)) {
        const float sx = float(src.width) / float(lw), sy = float(src.height) / float(lh);
        x0 = int32_t(std::lround(crop[0] * sx)), y0 = int32_t(std::lround(crop[1] * sy));
        x1 = int32_t(std::lround((crop[0] + crop[2]) * sx)), y1 = int32_t(std::lround((crop[1] + crop[3]) * sy));
    }
    const uint32_t w = uint32_t(std::max(1, x1 - x0)), h = uint32_t(std::max(1, y1 - y0));
    GpuImage& dst = g.eye[eye];
    if (!dst.image || dst.width != w || dst.height != h || dst.format != src.format) {
        if (dst.image) {  // a new size (resolution change): the old picture may still be read by a frame in flight
            if (async_gpu()) frame_wait_all();
            p_vkDeviceWaitIdle(vk_device());
            destroy_image(dst);
        }
        if (!make_image(dst, src.format, w, h,
                        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) {
            destroy_image(dst);
            return false;
        }
        log("stereo: %s eye picture %ux%u (format %d)", eye ? "right" : "left", w, h, int(src.format));
    }
    dst.uw = src.uw;
    full_barrier(cb);
    transition(cb, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    transition(cb, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit blit{};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[0] = {x0, y0, 0}, blit.srcOffsets[1] = {x1, y1, 1};
    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.dstOffsets[1] = {int32_t(w), int32_t(h), 1};
    p_vkCmdBlitImage(cb, src.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     1, &blit, VK_FILTER_NEAREST);
    transition(cb, dst, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    return true;
}

// The overlay drawn into g.ui (the window's size, the swapchain's format): false when it could not be.
bool record_ui(VkCommandBuffer cb, VkFormat format, VkExtent2D extent) {
    if (!g.ui.image || g.ui.width != extent.width || g.ui.height != extent.height || g.ui_format != format) {
        if (g.ui.image) {
            if (async_gpu()) frame_wait_all();
            p_vkDeviceWaitIdle(vk_device());
            overlay::release();  // its framebuffer of the old image
            destroy_image(g.ui);
        }
        if (!make_image(g.ui, format, extent.width, extent.height,
                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                            VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
            destroy_image(g.ui);
            return false;
        }
        g.ui_format = format;
    }
    transition(cb, g.ui, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkClearColorValue clear{{0, 0, 0, 0}};
    VkImageSubresourceRange rr{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    p_vkCmdClearColorImage(cb, g.ui.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &rr);
    // The overlay's render pass loads and keeps PRESENT_SRC (it is made for swapchain images)
    transition(cb, g.ui, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    static thread_local std::vector<VkImage> images(1);
    images[0] = g.ui.image;
    overlay::record(cb, 0, images, format, extent);
    transition(cb, g.ui, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    return true;
}

// The picture `img` fit into a viewport of vw x vh: the box (uv of the viewport) it covers.
void fit_box(const GpuImage& img, float vw, float vh, bool keep_shape, float box[4]) {
    box[0] = 0, box[1] = 0, box[2] = 1, box[3] = 1;
    if (!keep_shape || !img.width || !img.height || vw <= 0 || vh <= 0) return;
    const float iw = float(img.width) * (img.uw ? uw_factor() : 1.0f), ih = float(img.height);
    const float s = std::min(vw / iw, vh / ih), bw = iw * s / vw, bh = ih * s / vh;
    box[0] = (1 - bw) / 2, box[1] = (1 - bh) / 2, box[2] = bw, box[3] = bh;
}

struct Layout {
    VkViewport vp[2];
    bool keep_shape;
};

Layout layout_for(int mode, VkExtent2D e) {
    const float w = float(e.width), h = float(e.height);
    Layout l{};
    switch (mode) {
        case stereo::kOverUnder:
        case stereo::kOverUnderFull:
            l.vp[0] = {0, 0, w, std::floor(h / 2), 0, 1};
            l.vp[1] = {0, std::floor(h / 2), w, h - std::floor(h / 2), 0, 1};
            l.keep_shape = mode == stereo::kOverUnderFull;
            break;
        default:  // side by side (and LeiaSR's input: twice the window's width, each view full size)
            l.vp[0] = {0, 0, std::floor(w / 2), h, 0, 1};
            l.vp[1] = {std::floor(w / 2), 0, w - std::floor(w / 2), h, 0, 1};
            l.keep_shape = mode == stereo::kSideBySideFull || mode == stereo::kLeiaSR;
            break;
    }
    return l;
}

// Both eyes (and the overlay) into `dst` (an image of `format`, `extent`), left in `final_layout`.
bool composite(VkCommandBuffer cb, VkImage dst, VkFormat format, VkExtent2D extent, VkImageLayout final_layout,
               int mode, GpuImage& left, GpuImage& right, bool ui, bool flat_ui, float ui_shift, bool keep_shape) {
    if (!make_common()) return false;
    VkRenderPass rp = render_pass(format, final_layout);
    VkPipeline pipe = rp ? pipeline(format, rp) : VK_NULL_HANDLE;
    const Target* t = pipe ? target(dst, format, rp, extent) : nullptr;
    if (!t) return false;
    VkClearValue clear{};
    clear.color = {{0, 0, 0, 1}};
    VkRenderPassBeginInfo rb{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rb.renderPass = rp, rb.framebuffer = t->fb, rb.renderArea = {{0, 0}, extent};
    rb.clearValueCount = 1, rb.pClearValues = &clear;
    p_vkCmdBeginRenderPass(cb, &rb, VK_SUBPASS_CONTENTS_INLINE);
    p_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    Layout l = layout_for(mode, extent);
    GpuImage* ui_img = ui && g.ui.image ? &g.ui : nullptr;
    for (int eye = 0; eye < 2; eye++) {
        GpuImage& pic = eye == 0 ? left : right;
        const int slot = stereo::output_slot(eye);
        VkDescriptorSet set = descriptor_set(g.set_layout);
        VkDescriptorImageInfo ii[2] = {{g.sampler, pic.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                       {g.sampler, ui_img ? ui_img->view : pic.view,
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
        VkWriteDescriptorSet w[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
        for (int k = 0; k < 2; k++) {
            w[k].dstSet = set, w[k].dstBinding = uint32_t(k), w[k].descriptorCount = 1;
            w[k].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[k].pImageInfo = &ii[k];
        }
        p_vkUpdateDescriptorSets(vk_device(), 2, w, 0, nullptr);
        p_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g.layout, 0, 1, &set, 0, nullptr);
        Push p{};
        fit_box(pic, l.vp[slot].width, l.vp[slot].height, keep_shape, p.box);
        p.crop[0] = 0, p.crop[1] = 0, p.crop[2] = 1, p.crop[3] = 1;
        p.ui[0] = ui_img && !flat_ui ? 1.0f : 0.0f;
        p.ui[1] = eye == 0 ? ui_shift : -ui_shift;  // positive: the overlay behind the screen
        p.ui[2] = 0;
        VkRect2D sc{{int32_t(l.vp[slot].x), int32_t(l.vp[slot].y)},
                    {uint32_t(l.vp[slot].width), uint32_t(l.vp[slot].height)}};
        p_vkCmdSetViewport(cb, 0, 1, &l.vp[slot]);
        p_vkCmdSetScissor(cb, 0, 1, &sc);
        p_vkCmdPushConstants(cb, g.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
        p_vkCmdDraw(cb, 3, 1, 0, 0);
    }
    if (ui_img && flat_ui) {  // the F1 menu, flat over the whole output
        VkDescriptorSet set = descriptor_set(g.set_layout);
        VkDescriptorImageInfo ii{g.sampler, ui_img->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet w[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
        for (int k = 0; k < 2; k++) {
            w[k].dstSet = set, w[k].dstBinding = uint32_t(k), w[k].descriptorCount = 1;
            w[k].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[k].pImageInfo = &ii;
        }
        p_vkUpdateDescriptorSets(vk_device(), 2, w, 0, nullptr);
        p_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g.layout, 0, 1, &set, 0, nullptr);
        Push p{};
        p.box[2] = p.box[3] = 1, p.crop[2] = p.crop[3] = 1;
        p.ui[2] = 1;
        VkViewport v{0, 0, float(extent.width), float(extent.height), 0, 1};
        VkRect2D sc{{0, 0}, extent};
        p_vkCmdSetViewport(cb, 0, 1, &v);
        p_vkCmdSetScissor(cb, 0, 1, &sc);
        p_vkCmdPushConstants(cb, g.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
        p_vkCmdDraw(cb, 3, 1, 0, 0);
    }
    p_vkCmdEndRenderPass(cb);
    return true;
}

// The pictures for this present: the right eye's (or the mono frame's) window texture copied; the left is the one
// captured from the left eye's present, or the same picture when there is none.
bool prepare_eyes(VkCommandBuffer cb, GpuImage& src, const int32_t* crop, int kind, GpuImage*& left,
                  GpuImage*& right) {
    if (!copy_eye(cb, src, crop, 1)) return false;
    right = &g.eye[1];
    left = kind == 1 && g.left_valid && g.eye[0].image ? &g.eye[0] : &g.eye[1];
    g.left_valid = false;  // used once: a mono frame after it must not pair with an old left picture
    return true;
}

}  // namespace

bool stereo_capture_record(VkCommandBuffer cb, GpuImage& src, const int32_t* crop) {
    g.left_valid = copy_eye(cb, src, crop, 0);
    return g.left_valid;
}

bool stereo_present_record(VkCommandBuffer cb, GpuImage& src, const int32_t* crop, int kind, GpuImage& dst,
                           VkFormat format, VkExtent2D extent, bool hdr, bool* overlay_done) {
    *overlay_done = false;
    GpuImage *left = nullptr, *right = nullptr;
    if (!prepare_eyes(cb, src, crop, kind, left, right)) return false;
    const stereo::Settings s = stereo::get();
    // HDR: the HDR pass draws the overlay itself (flat), in its own format
    const bool ui = !hdr && record_ui(cb, format, extent);
    *overlay_done = ui;
    const bool flat = ui && s.flat_menu && overlay::is_open();
    int mode = s.mode == stereo::kLeiaSR ? stereo::kSideBySideFull : s.mode;  // LeiaSR without its weaver
    const bool keep = mode == stereo::kSideBySideFull || mode == stereo::kOverUnderFull;
    const VkImageLayout final_layout = hdr ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    if (!composite(cb, dst.image, format, extent, final_layout, mode, *left, *right, ui, flat,
                   float(s.ui_depth) / 1000.0f, keep))
        return false;
    dst.layout = final_layout;
    return true;
}

void stereo_release() {
    VkDevice d = vk_device();
    if (!d) return;
    for (auto& [k, t] : g.targets) {
        p_vkDestroyFramebuffer(d, t.fb, nullptr);
        p_vkDestroyImageView(d, t.view, nullptr);
    }
    g.targets.clear();
    g.target_extent = {};
}

// ---- LeiaSR -------------------------------------------------------------------------------------------------------

#ifdef _WIN32
namespace {

struct Leia {
    bool tried = false, ok = false;
    VkExtent2D extent{};
    GpuImage in, out;  // imported from Direct3D 11: the side-by-side views (2w x h), the woven picture (w x h)
    char err[512] = {};
} L;

bool import_d3d11(GpuImage& img, void* handle, uint32_t w, uint32_t h, VkImageUsageFlags usage) {
    VkDevice d = vk_device();
    VkExternalMemoryImageCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
    ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.pNext = &ext;
    ci.imageType = VK_IMAGE_TYPE_2D, ci.format = VK_FORMAT_R8G8B8A8_UNORM, ci.extent = {w, h, 1};
    ci.mipLevels = 1, ci.arrayLayers = 1, ci.samples = VK_SAMPLE_COUNT_1_BIT, ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    if (p_vkCreateImage(d, &ci, nullptr, &img.image) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    p_vkGetImageMemoryRequirements(d, img.image, &req);
    uint32_t bits = req.memoryTypeBits;
    if (p_vkGetMemoryWin32HandlePropertiesKHR) {
        VkMemoryWin32HandlePropertiesKHR hp{VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
        if (p_vkGetMemoryWin32HandlePropertiesKHR(d, VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, HANDLE(handle),
                                                  &hp) == VK_SUCCESS &&
            (hp.memoryTypeBits & bits))
            bits &= hp.memoryTypeBits;
    }
    VkMemoryDedicatedAllocateInfo ded{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    ded.image = img.image;
    VkImportMemoryWin32HandleInfoKHR imp{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR};
    imp.pNext = &ded;
    imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
    imp.handle = HANDLE(handle);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.pNext = &imp;
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = memory_type(bits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (p_vkAllocateMemory(d, &ai, nullptr, &img.memory) != VK_SUCCESS) return false;
    if (p_vkBindImageMemory(d, img.image, img.memory, 0) != VK_SUCCESS) return false;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = img.image, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = VK_FORMAT_R8G8B8A8_UNORM;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (p_vkCreateImageView(d, &vi, nullptr, &img.view) != VK_SUCCESS) return false;
    img.format = VK_FORMAT_R8G8B8A8_UNORM, img.width = w, img.height = h, img.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return true;
}

void leia_fail(const char* what) {
    std::snprintf(L.err, sizeof L.err, "%s", what);
    L.ok = false;
    stereo::set_leia_status(false, L.err);
    log("stereo: LeiaSR unavailable: %s (showing side by side instead)", L.err);
}

bool leia_start(void* hwnd) {
    L.tried = true;
    if (!vk_external_memory_win32()) return leia_fail("the Vulkan driver cannot import Direct3D 11 textures"), false;
    // The adapter the game renders on: the weaver's Direct3D 11 device must be on the same one to share textures
    VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    p2.pNext = &id;
    p_vkGetPhysicalDeviceProperties2(vk_physical(), &p2);
    char err[512] = {};
    if (!stereo::leiasr::init(id.deviceLUIDValid ? id.deviceLUID : nullptr, hwnd, err, sizeof err)) return leia_fail(err), false;
    L.ok = true;
    stereo::set_leia_status(true, "weaving");
    log("stereo: LeiaSR weaver started (runtime: %s)", stereo::leiasr::runtime_dir());
    return true;
}

bool leia_size(VkExtent2D e) {
    if (L.in.image && e.width == L.extent.width && e.height == L.extent.height) return true;
    if (async_gpu()) frame_wait_all();
    p_vkDeviceWaitIdle(vk_device());
    stereo_release();  // views of the old imported images
    destroy_image(L.in);
    destroy_image(L.out);
    void *hin = nullptr, *hout = nullptr;
    char err[512] = {};
    if (!stereo::leiasr::resize(e.width, e.height, &hin, &hout, err, sizeof err)) return leia_fail(err), false;
    const bool ok = import_d3d11(L.in, hin, e.width * 2, e.height, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) &&
                    import_d3d11(L.out, hout, e.width, e.height,
                                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    CloseHandle(HANDLE(hin));
    CloseHandle(HANDLE(hout));
    if (!ok) {
        destroy_image(L.in);
        destroy_image(L.out);
        return leia_fail("could not import the weaver's textures into Vulkan"), false;
    }
    L.extent = e;
    log("stereo: LeiaSR views %ux%u, woven %ux%u", e.width * 2, e.height, e.width, e.height);
    return true;
}

// Ownership of an imported image to (release) or from (acquire) the Direct3D 11 side.
void external_barrier(VkCommandBuffer cb, GpuImage& img, bool release, VkImageLayout layout) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = release ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : 0;
    b.dstAccessMask = release ? 0 : VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
    b.oldLayout = release ? layout : VK_IMAGE_LAYOUT_GENERAL;
    b.newLayout = release ? VK_IMAGE_LAYOUT_GENERAL : layout;
    b.srcQueueFamilyIndex = release ? vk_queue_family() : VK_QUEUE_FAMILY_EXTERNAL;
    b.dstQueueFamilyIndex = release ? VK_QUEUE_FAMILY_EXTERNAL : vk_queue_family();
    b.image = img.image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                           nullptr, 1, &b);
    img.layout = release ? VK_IMAGE_LAYOUT_GENERAL : layout;
}

}  // namespace

bool stereo_leia_wanted() { return stereo::get().mode == stereo::kLeiaSR && !(L.tried && !L.ok); }

bool stereo_leia_ready(void* hwnd, VkExtent2D extent) {
    if (!L.tried) leia_start(hwnd);
    if (!L.ok) return false;
    return leia_size(extent);
}

bool stereo_leia_record(VkCommandBuffer cb, GpuImage& src, const int32_t* crop, int kind, VkFormat ui_format,
                        bool* overlay_done) {
    *overlay_done = false;
    GpuImage *left = nullptr, *right = nullptr;
    if (!prepare_eyes(cb, src, crop, kind, left, right)) return false;
    const stereo::Settings s = stereo::get();
    // The overlay at the window's size, in each view at full size: the SR display shows it at screen depth, and
    // where the mouse points is where it is drawn. The overlay's own pipeline is in the swapchain's format.
    const bool ui = record_ui(cb, ui_format, L.extent);
    *overlay_done = ui;
    const VkExtent2D e{L.extent.width * 2, L.extent.height};
    if (!composite(cb, L.in.image, VK_FORMAT_R8G8B8A8_UNORM, e, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                   stereo::kLeiaSR, *left, *right, ui, false, float(s.ui_depth) / 1000.0f, false))
        return false;
    L.in.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    external_barrier(cb, L.in, true, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    return true;
}

bool stereo_leia_weave() {
    char err[512] = {};
    if (!stereo::leiasr::weave(err, sizeof err)) {
        static int logged = 0;
        if (logged++ < 5) log("stereo: LeiaSR weave failed: %s", err);
        return false;
    }
    return true;
}

// The woven picture, back on the Vulkan side (to be blitted to the swapchain image like a window texture).
GpuImage* stereo_leia_output(VkCommandBuffer cb) {
    external_barrier(cb, L.out, false, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    return &L.out;
}

void stereo_leia_shutdown() {
    if (L.ok) stereo::leiasr::shutdown();
    destroy_image(L.in);
    destroy_image(L.out);
    L = Leia{};
}
#else
bool stereo_leia_wanted() { return false; }
bool stereo_leia_ready(void*, VkExtent2D) { return false; }
bool stereo_leia_record(VkCommandBuffer, GpuImage&, const int32_t*, int, VkFormat, bool*) { return false; }
bool stereo_leia_weave() { return false; }
GpuImage* stereo_leia_output(VkCommandBuffer) { return nullptr; }
void stereo_leia_shutdown() {}
#endif

}  // namespace nx::nvn

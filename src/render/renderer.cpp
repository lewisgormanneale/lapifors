#include "render/renderer.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "render/shaders/generated/world_frag.h"
#include "render/shaders/generated/world_vert.h"

namespace lapifors::render {

// ---- Renderer ----

struct Renderer::Impl {
    SDL_GPUDevice* device = nullptr;
    SDL_Window* window = nullptr;
    SDL_GPUGraphicsPipeline* pipeline = nullptr;
    SDL_GPUSampler* sampler = nullptr;
    SDL_GPUTextureFormat colour_format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    SDL_GPUTextureFormat depth_format = SDL_GPU_TEXTUREFORMAT_D16_UNORM;
    SDL_GPUTexture* target = nullptr;  // offscreen colour target
    SDL_GPUTexture* depth = nullptr;
    Uint32 width = 0, height = 0;
    bool owns_video = false;

    std::vector<SDL_GPUTexture*> textures;
    struct Mesh {
        SDL_GPUBuffer* vertices = nullptr;
        SDL_GPUBuffer* indices = nullptr;
        Uint32 index_count = 0;
    };
    std::vector<Mesh> meshes;
    struct Draw {
        MeshId mesh;
        TextureId texture;
        Mat4 model;
    };
    std::vector<Draw> queue;

    ~Impl() {
        release();
        if (owns_video) SDL_QuitSubSystem(SDL_INIT_VIDEO);
    }

    void release() {
        if (!device) return;
        SDL_WaitForGPUIdle(device);
        for (auto* t : textures) SDL_ReleaseGPUTexture(device, t);
        for (auto& m : meshes) {
            SDL_ReleaseGPUBuffer(device, m.vertices);
            SDL_ReleaseGPUBuffer(device, m.indices);
        }
        if (target) SDL_ReleaseGPUTexture(device, target);
        if (depth) SDL_ReleaseGPUTexture(device, depth);
        if (sampler) SDL_ReleaseGPUSampler(device, sampler);
        if (pipeline) SDL_ReleaseGPUGraphicsPipeline(device, pipeline);
        if (window) SDL_ReleaseWindowFromGPUDevice(device, window);
        SDL_DestroyGPUDevice(device);
    }

    bool create_device(std::string& error) {
        device = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_MSL, false, nullptr);
        if (!device) {
            error = std::string("no usable GPU (Metal or Vulkan): ") + SDL_GetError();
            return false;
        }
        if (SDL_GPUTextureSupportsFormat(device, SDL_GPU_TEXTUREFORMAT_D32_FLOAT, SDL_GPU_TEXTURETYPE_2D,
                                         SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET))
            depth_format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
        return true;
    }

    SDL_GPUShader* shader(bool vertex) {
        SDL_GPUShaderCreateInfo info{};
        const bool msl = (SDL_GetGPUShaderFormats(device) & SDL_GPU_SHADERFORMAT_MSL) != 0;
        if (msl) {
            const char* src = vertex ? shaders::world_vert_msl : shaders::world_frag_msl;
            info.code = reinterpret_cast<const Uint8*>(src);
            info.code_size = std::strlen(src);
            info.format = SDL_GPU_SHADERFORMAT_MSL;
            info.entrypoint = "main0";
        } else {
            info.code = vertex ? shaders::world_vert_spirv : shaders::world_frag_spirv;
            info.code_size = vertex ? sizeof(shaders::world_vert_spirv) : sizeof(shaders::world_frag_spirv);
            info.format = SDL_GPU_SHADERFORMAT_SPIRV;
            info.entrypoint = "main";
        }
        info.stage = vertex ? SDL_GPU_SHADERSTAGE_VERTEX : SDL_GPU_SHADERSTAGE_FRAGMENT;
        info.num_uniform_buffers = vertex ? 1 : 0;
        info.num_samplers = vertex ? 0 : 1;
        return SDL_CreateGPUShader(device, &info);
    }

    bool create_pipeline(std::string& error) {
        SDL_GPUShader* vs = shader(true);
        SDL_GPUShader* fs = shader(false);
        if (!vs || !fs) {
            error = std::string("cannot create shaders: ") + SDL_GetError();
            return false;
        }
        SDL_GPUVertexBufferDescription buffer{};
        buffer.slot = 0;
        buffer.pitch = sizeof(Vertex);
        buffer.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
        SDL_GPUVertexAttribute attrs[3]{};
        attrs[0] = {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, static_cast<Uint32>(offsetof(Vertex, position))};
        attrs[1] = {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, static_cast<Uint32>(offsetof(Vertex, uv))};
        attrs[2] = {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, static_cast<Uint32>(offsetof(Vertex, colour))};

        SDL_GPUColorTargetDescription colour{};
        colour.format = colour_format;

        SDL_GPUGraphicsPipelineCreateInfo info{};
        info.vertex_shader = vs;
        info.fragment_shader = fs;
        info.vertex_input_state.vertex_buffer_descriptions = &buffer;
        info.vertex_input_state.num_vertex_buffers = 1;
        info.vertex_input_state.vertex_attributes = attrs;
        info.vertex_input_state.num_vertex_attributes = 3;
        info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        info.depth_stencil_state.enable_depth_test = true;
        info.depth_stencil_state.enable_depth_write = true;
        info.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS_OR_EQUAL;  // terrain layers are drawn coplanar
        info.target_info.color_target_descriptions = &colour;
        info.target_info.num_color_targets = 1;
        info.target_info.depth_stencil_format = depth_format;
        info.target_info.has_depth_stencil_target = true;
        pipeline = SDL_CreateGPUGraphicsPipeline(device, &info);
        SDL_ReleaseGPUShader(device, vs);
        SDL_ReleaseGPUShader(device, fs);
        if (!pipeline) {
            error = std::string("cannot create the pipeline: ") + SDL_GetError();
            return false;
        }

        SDL_GPUSamplerCreateInfo s{};
        s.min_filter = SDL_GPU_FILTER_LINEAR;
        s.mag_filter = SDL_GPU_FILTER_LINEAR;
        s.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
        s.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        s.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        s.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        s.max_lod = 1000;
        sampler = SDL_CreateGPUSampler(device, &s);
        if (!sampler) {
            error = std::string("cannot create a sampler: ") + SDL_GetError();
            return false;
        }
        return true;
    }

    SDL_GPUTexture* make_texture(SDL_GPUTextureFormat format, SDL_GPUTextureUsageFlags usage, Uint32 w, Uint32 h,
                                 Uint32 levels) {
        SDL_GPUTextureCreateInfo info{};
        info.type = SDL_GPU_TEXTURETYPE_2D;
        info.format = format;
        info.usage = usage;
        info.width = w;
        info.height = h;
        info.layer_count_or_depth = 1;
        info.num_levels = levels;
        return SDL_CreateGPUTexture(device, &info);
    }

    bool ensure_depth(Uint32 w, Uint32 h) {
        if (depth && w == width && h == height) return true;
        if (depth) SDL_ReleaseGPUTexture(device, depth);
        depth = make_texture(depth_format, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET, w, h, 1);
        width = w;
        height = h;
        return depth != nullptr;
    }

    // Copies bytes into a new transfer buffer.
    SDL_GPUTransferBuffer* staging(const void* data, Uint32 size) {
        SDL_GPUTransferBufferCreateInfo info{};
        info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        info.size = size;
        SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(device, &info);
        if (!tb) return nullptr;
        void* p = SDL_MapGPUTransferBuffer(device, tb, false);
        std::memcpy(p, data, size);
        SDL_UnmapGPUTransferBuffer(device, tb);
        return tb;
    }
};

Renderer::Renderer(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {
    const std::uint8_t white[4] = {255, 255, 255, 255};
    white_ = add_texture(white, 1, 1);
}

Renderer::~Renderer() = default;

std::unique_ptr<Renderer> Renderer::create_for_window(SDL_Window* window, std::string& error) {
    auto impl = std::make_unique<Impl>();
    if (!impl->create_device(error)) return nullptr;
    if (!SDL_ClaimWindowForGPUDevice(impl->device, window)) {
        error = std::string("cannot use the window: ") + SDL_GetError();
        return nullptr;
    }
    impl->window = window;
    impl->colour_format = SDL_GetGPUSwapchainTextureFormat(impl->device, window);
    if (!impl->create_pipeline(error)) return nullptr;
    return std::unique_ptr<Renderer>(new Renderer(std::move(impl)));
}

std::unique_ptr<Renderer> Renderer::create_offscreen(int width, int height, std::string& error) {
    auto impl = std::make_unique<Impl>();
    // The GPU backends load through the video subsystem. With no display (a
    // build server, say), SDL's offscreen video driver still provides Vulkan.
    if (!SDL_WasInit(SDL_INIT_VIDEO)) {
        if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
            SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
            if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
                error = std::string("cannot start video: ") + SDL_GetError();
                return nullptr;
            }
        }
        impl->owns_video = true;
    }
    if (!impl->create_device(error)) return nullptr;
    impl->colour_format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    impl->target = impl->make_texture(impl->colour_format,
                                      SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER,
                                      static_cast<Uint32>(width), static_cast<Uint32>(height), 1);
    if (!impl->target || !impl->ensure_depth(static_cast<Uint32>(width), static_cast<Uint32>(height))) {
        error = std::string("cannot create the render target: ") + SDL_GetError();
        return nullptr;
    }
    if (!impl->create_pipeline(error)) return nullptr;
    return std::unique_ptr<Renderer>(new Renderer(std::move(impl)));
}

std::string Renderer::driver() const { return SDL_GetGPUDeviceDriver(impl_->device); }

TextureId Renderer::add_texture(std::span<const std::uint8_t> rgba, int width, int height) {
    auto& d = *impl_;
    Uint32 levels = 1;
    while ((std::max(width, height) >> levels) > 0) ++levels;
    SDL_GPUTexture* tex = d.make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                         SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET,
                                         static_cast<Uint32>(width), static_cast<Uint32>(height), levels);
    SDL_GPUTransferBuffer* tb = tex ? d.staging(rgba.data(), static_cast<Uint32>(rgba.size())) : nullptr;
    if (!tex || !tb) {
        if (tex) SDL_ReleaseGPUTexture(d.device, tex);
        return white_;
    }
    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(d.device);
    SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTextureTransferInfo src{};
    src.transfer_buffer = tb;
    SDL_GPUTextureRegion dst{};
    dst.texture = tex;
    dst.w = static_cast<Uint32>(width);
    dst.h = static_cast<Uint32>(height);
    dst.d = 1;
    SDL_UploadToGPUTexture(copy, &src, &dst, false);
    SDL_EndGPUCopyPass(copy);
    if (levels > 1) SDL_GenerateMipmapsForGPUTexture(cmd, tex);
    SDL_SubmitGPUCommandBuffer(cmd);
    SDL_ReleaseGPUTransferBuffer(d.device, tb);
    d.textures.push_back(tex);
    return static_cast<TextureId>(d.textures.size() - 1);
}

MeshId Renderer::add_mesh(std::span<const Vertex> vertices, std::span<const std::uint32_t> indices) {
    auto& d = *impl_;
    Impl::Mesh m;
    const Uint32 vsize = static_cast<Uint32>(vertices.size_bytes());
    const Uint32 isize = static_cast<Uint32>(indices.size_bytes());
    SDL_GPUBufferCreateInfo vinfo{SDL_GPU_BUFFERUSAGE_VERTEX, vsize, 0};
    SDL_GPUBufferCreateInfo iinfo{SDL_GPU_BUFFERUSAGE_INDEX, isize, 0};
    m.vertices = SDL_CreateGPUBuffer(d.device, &vinfo);
    m.indices = SDL_CreateGPUBuffer(d.device, &iinfo);
    m.index_count = static_cast<Uint32>(indices.size());
    std::vector<std::uint8_t> both(vsize + isize);
    std::memcpy(both.data(), vertices.data(), vsize);
    std::memcpy(both.data() + vsize, indices.data(), isize);
    SDL_GPUTransferBuffer* tb = d.staging(both.data(), static_cast<Uint32>(both.size()));
    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(d.device);
    SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTransferBufferLocation src{tb, 0};
    SDL_GPUBufferRegion dst{m.vertices, 0, vsize};
    SDL_UploadToGPUBuffer(copy, &src, &dst, false);
    src.offset = vsize;
    dst = {m.indices, 0, isize};
    SDL_UploadToGPUBuffer(copy, &src, &dst, false);
    SDL_EndGPUCopyPass(copy);
    SDL_SubmitGPUCommandBuffer(cmd);
    SDL_ReleaseGPUTransferBuffer(d.device, tb);
    d.meshes.push_back(m);
    return static_cast<MeshId>(d.meshes.size() - 1);
}

void Renderer::draw(MeshId mesh, TextureId texture, const Mat4& model) { impl_->queue.push_back({mesh, texture, model}); }

bool Renderer::render_frame(const Mat4& view_projection, const std::array<float, 4>& clear, std::string& error) {
    auto& d = *impl_;
    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(d.device);
    SDL_GPUTexture* target = d.target;
    if (d.window) {
        Uint32 w = 0, h = 0;
        if (!SDL_WaitAndAcquireGPUSwapchainTexture(cmd, d.window, &target, &w, &h)) {
            error = SDL_GetError();
            SDL_CancelGPUCommandBuffer(cmd);
            return false;
        }
        if (!target) {  // minimised
            SDL_SubmitGPUCommandBuffer(cmd);
            d.queue.clear();
            return true;
        }
        d.ensure_depth(w, h);
    }
    SDL_GPUColorTargetInfo colour{};
    colour.texture = target;
    colour.clear_color = {clear[0], clear[1], clear[2], clear[3]};
    colour.load_op = SDL_GPU_LOADOP_CLEAR;
    colour.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPUDepthStencilTargetInfo depth{};
    depth.texture = d.depth;
    depth.clear_depth = 1.0f;
    depth.load_op = SDL_GPU_LOADOP_CLEAR;
    depth.store_op = SDL_GPU_STOREOP_DONT_CARE;
    depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
    depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
    SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &colour, 1, &depth);
    SDL_BindGPUGraphicsPipeline(pass, d.pipeline);
    for (const auto& draw : d.queue) {
        if (draw.mesh >= d.meshes.size()) continue;
        const auto& m = d.meshes[draw.mesh];
        struct {
            Mat4 view_projection, model;
        } uniforms{view_projection, draw.model};
        SDL_PushGPUVertexUniformData(cmd, 0, &uniforms, sizeof uniforms);
        SDL_GPUBufferBinding vb{m.vertices, 0};
        SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
        SDL_GPUBufferBinding ib{m.indices, 0};
        SDL_BindGPUIndexBuffer(pass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
        SDL_GPUTexture* tex = draw.texture < d.textures.size() ? d.textures[draw.texture] : d.textures[white_];
        SDL_GPUTextureSamplerBinding tsb{tex, d.sampler};
        SDL_BindGPUFragmentSamplers(pass, 0, &tsb, 1);
        SDL_DrawGPUIndexedPrimitives(pass, m.index_count, 1, 0, 0, 0);
    }
    SDL_EndGPURenderPass(pass);
    d.queue.clear();
    if (!SDL_SubmitGPUCommandBuffer(cmd)) {
        error = SDL_GetError();
        return false;
    }
    return true;
}

std::vector<std::uint8_t> Renderer::read_pixels(int& width, int& height, std::string& error) {
    auto& d = *impl_;
    std::vector<std::uint8_t> out;
    if (!d.target) {
        error = "only an offscreen renderer can read back pixels";
        return out;
    }
    const Uint32 size = d.width * d.height * 4;
    SDL_GPUTransferBufferCreateInfo info{SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, size, 0};
    SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(d.device, &info);
    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(d.device);
    SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTextureRegion src{};
    src.texture = d.target;
    src.w = d.width;
    src.h = d.height;
    src.d = 1;
    SDL_GPUTextureTransferInfo dst{};
    dst.transfer_buffer = tb;
    SDL_DownloadFromGPUTexture(copy, &src, &dst);
    SDL_EndGPUCopyPass(copy);
    SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
    if (!fence) {
        error = SDL_GetError();
        SDL_ReleaseGPUTransferBuffer(d.device, tb);
        return out;
    }
    SDL_WaitForGPUFences(d.device, true, &fence, 1);
    SDL_ReleaseGPUFence(d.device, fence);
    const auto* p = static_cast<const std::uint8_t*>(SDL_MapGPUTransferBuffer(d.device, tb, false));
    out.assign(p, p + size);
    SDL_UnmapGPUTransferBuffer(d.device, tb);
    SDL_ReleaseGPUTransferBuffer(d.device, tb);
    width = static_cast<int>(d.width);
    height = static_cast<int>(d.height);
    return out;
}

}  // namespace lapifors::render

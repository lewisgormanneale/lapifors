#include "render/renderer.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "render/shaders/generated/ui_frag.h"
#include "render/shaders/generated/ui_vert.h"
#include "render/shaders/generated/world_frag.h"
#include "render/shaders/generated/world_vert.h"

#ifdef LAPIFORS_HAVE_DXIL
// Compiled from the generated HLSL by dxc at build time (cmake/Dxil.cmake).
#include <lapifors/dxil/ui_frag.h>
#include <lapifors/dxil/ui_vert.h>
#include <lapifors/dxil/world_frag.h>
#include <lapifors/dxil/world_vert.h>
#define LAPIFORS_DXIL(name) name##_dxil, sizeof name##_dxil
#else
#define LAPIFORS_DXIL(name) nullptr, 0
#endif

namespace lapifors::render {

// ---- Renderer ----

struct Renderer::Impl {
    SDL_GPUDevice* device = nullptr;
    SDL_Window* window = nullptr;
    // The world's pipelines, one per blend (blended ones test depth but do not write it).
    static constexpr int kBlends = 7;
    SDL_GPUGraphicsPipeline* pipelines[kBlends] = {};
    SDL_GPUSampler* sampler = nullptr;
    SDL_GPUSamplerCreateInfo sampler_info{};  // how `sampler` was made
    SDL_GPUTextureFormat colour_format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    SDL_GPUTextureFormat depth_format = SDL_GPU_TEXTUREFORMAT_D16_UNORM;
    SDL_GPUTexture* target = nullptr;  // offscreen colour target
    SDL_GPUTexture* depth = nullptr;
    // Anti-aliasing: with more than one sample the frame is drawn into
    // `msaa_colour` (and a depth buffer with as many samples) and resolved
    // into the window or `target` at the end.
    SDL_GPUSampleCount samples = SDL_GPU_SAMPLECOUNT_1;
    SDL_GPUSampleCount made_samples = SDL_GPU_SAMPLECOUNT_1;  // what `depth` and `msaa_colour` were made with
    SDL_GPUTexture* msaa_colour = nullptr;
    Uint32 width = 0, height = 0;
    bool owns_video = false;

    std::vector<SDL_GPUTexture*> textures;
    std::vector<SDL_GPUTexture*> mipmapped;  // made with mip levels
    TextureId white = 0;
    struct Mesh {
        SDL_GPUBuffer* vertices = nullptr;
        SDL_GPUBuffer* indices = nullptr;
        Uint32 index_count = 0;
    };
    std::vector<Mesh> meshes;
    std::array<float, 3> eye{};
    Renderer::Fog fog;
    struct Draw {
        MeshId mesh;
        TextureId texture;
        Mat4 model;
        Blend blend;
    };
    std::vector<Draw> queue;
    // The sky: drawn first, from the sky zone's point of view, behind everything.
    std::vector<Draw> sky_queue;
    bool sky_on = false;
    Mat4 sky_view_projection;
    std::array<float, 3> sky_eye{};
    Renderer::Fog sky_fog;

    // The 2D layer: one pipeline per blend, a vertex buffer refilled each frame.
    SDL_GPUGraphicsPipeline* ui_pipelines[kBlends] = {};
    SDL_GPUSampler* ui_sampler = nullptr;
    SDL_GPUBuffer* ui_buffer = nullptr;
    Uint32 ui_capacity = 0;  // vertices
    float ui_width = 640, ui_height = 480;
    std::vector<Vertex2D> ui_vertices;
    struct Batch {
        Uint32 first, count;
        TextureId texture;
        Blend blend;
    };
    std::vector<Batch> ui_batches;
    // Vertex updates (posed characters, particles) wait here and go up
    // together at the start of the next frame: one staging buffer and one
    // copy pass, not a transfer buffer and a submitted command buffer each.
    struct PendingUpload {
        SDL_GPUBuffer* buffer;
        Uint32 offset, size;
    };
    std::vector<PendingUpload> pending;
    std::vector<std::uint8_t> pending_bytes;
    SDL_GPUTransferBuffer* upload_buffer = nullptr;
    Uint32 upload_capacity = 0;  // bytes

    void flush_uploads(SDL_GPUCommandBuffer* cmd) {
        if (pending.empty()) return;
        const auto total = static_cast<Uint32>(pending_bytes.size());
        if (total > upload_capacity) {
            if (upload_buffer) SDL_ReleaseGPUTransferBuffer(device, upload_buffer);
            upload_capacity = std::max<Uint32>(total + total / 2, 1u << 20);
            SDL_GPUTransferBufferCreateInfo info{};
            info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
            info.size = upload_capacity;
            upload_buffer = SDL_CreateGPUTransferBuffer(device, &info);
            if (!upload_buffer) upload_capacity = 0;
        }
        void* p = upload_buffer ? SDL_MapGPUTransferBuffer(device, upload_buffer, true) : nullptr;
        if (p) {
            std::memcpy(p, pending_bytes.data(), total);
            SDL_UnmapGPUTransferBuffer(device, upload_buffer);
            SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
            for (const PendingUpload& u : pending) {
                SDL_GPUTransferBufferLocation src{upload_buffer, u.offset};
                SDL_GPUBufferRegion dst{u.buffer, 0, u.size};
                SDL_UploadToGPUBuffer(copy, &src, &dst, true);
            }
            SDL_EndGPUCopyPass(copy);
        }
        pending.clear();
        pending_bytes.clear();
    }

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
        if (msaa_colour) SDL_ReleaseGPUTexture(device, msaa_colour);
        if (sampler) SDL_ReleaseGPUSampler(device, sampler);
        release_pipelines();
        if (ui_sampler) SDL_ReleaseGPUSampler(device, ui_sampler);
        if (ui_buffer) SDL_ReleaseGPUBuffer(device, ui_buffer);
        if (upload_buffer) SDL_ReleaseGPUTransferBuffer(device, upload_buffer);
        if (window) SDL_ReleaseWindowFromGPUDevice(device, window);
        SDL_DestroyGPUDevice(device);
    }

    void release_pipelines() {
        for (auto*& p : pipelines) {
            if (p) SDL_ReleaseGPUGraphicsPipeline(device, p);
            p = nullptr;
        }
        for (auto*& p : ui_pipelines) {
            if (p) SDL_ReleaseGPUGraphicsPipeline(device, p);
            p = nullptr;
        }
    }

    bool create_device(std::string& error) {
        // SDL tries Metal, then Direct3D 12 (when the build has DXIL shaders), then
        // Vulkan; SDL_GPU_DRIVER=vulkan (or direct3d12) in the environment picks one.
        SDL_GPUShaderFormat formats = SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_MSL;
#ifdef LAPIFORS_HAVE_DXIL
        formats |= SDL_GPU_SHADERFORMAT_DXIL;
#endif
        device = SDL_CreateGPUDevice(formats, false, nullptr);
        if (!device) {
            error = std::string("no usable GPU (Metal, Direct3D 12 or Vulkan): ") + SDL_GetError();
            return false;
        }
        if (SDL_GPUTextureSupportsFormat(device, SDL_GPU_TEXTUREFORMAT_D32_FLOAT, SDL_GPU_TEXTURETYPE_2D,
                                         SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET))
            depth_format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
        return true;
    }

    SDL_GPUShader* shader(bool vertex) {
        return vertex ? shader(true, shaders::world_vert_msl, shaders::world_vert_spirv, sizeof shaders::world_vert_spirv,
                               LAPIFORS_DXIL(world_vert), 1, 0)
                      : shader(false, shaders::world_frag_msl, shaders::world_frag_spirv, sizeof shaders::world_frag_spirv,
                               LAPIFORS_DXIL(world_frag), 1, 1);
    }

    SDL_GPUShader* shader(bool vertex, const char* msl_src, const std::uint8_t* spirv, std::size_t spirv_size,
                          const unsigned char* dxil, std::size_t dxil_size, Uint32 uniforms, Uint32 samplers) {
        SDL_GPUShaderCreateInfo info{};
        const SDL_GPUShaderFormat formats = SDL_GetGPUShaderFormats(device);
        if (dxil && (formats & SDL_GPU_SHADERFORMAT_DXIL)) {
            info.code = dxil;
            info.code_size = dxil_size;
            info.format = SDL_GPU_SHADERFORMAT_DXIL;
            info.entrypoint = "main";
        } else if (formats & SDL_GPU_SHADERFORMAT_MSL) {
            info.code = reinterpret_cast<const Uint8*>(msl_src);
            info.code_size = std::strlen(msl_src);
            info.format = SDL_GPU_SHADERFORMAT_MSL;
            info.entrypoint = "main0";
        } else {
            info.code = spirv;
            info.code_size = spirv_size;
            info.format = SDL_GPU_SHADERFORMAT_SPIRV;
            info.entrypoint = "main";
        }
        info.stage = vertex ? SDL_GPU_SHADERSTAGE_VERTEX : SDL_GPU_SHADERSTAGE_FRAGMENT;
        info.num_uniform_buffers = uniforms;
        info.num_samplers = samplers;
        return SDL_CreateGPUShader(device, &info);
    }

    // Queued world draws: those that hide what is behind them first, then
    // the blended ones in the order queued.
    void draw_world(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass, const std::vector<Draw>& draws,
                    const Mat4& view_projection, const std::array<float, 3>& at, const Renderer::Fog& f) {
        int bound = -1;
        for (int round = 0; round < 2; ++round) {
            for (const auto& draw : draws) {
                const bool blended = draw.blend != Blend::Opaque && draw.blend != Blend::Masked;
                if (blended != (round == 1) || draw.mesh >= meshes.size()) continue;
                const int b = static_cast<int>(draw.blend);
                if (b != bound) {
                    SDL_BindGPUGraphicsPipeline(pass, pipelines[b]);
                    // Additive and translucent styles fade to nothing in fog, the rest to its colour.
                    const bool fade_out = draw.blend == Blend::Additive || draw.blend == Blend::Translucent ||
                                          draw.blend == Blend::Darken;
                    const float cutoff = draw.blend == Blend::Opaque || draw.blend == Blend::Masked ? 0.5f : 0.004f;
                    const float fog[8] = {f.colour[0], f.colour[1], f.colour[2], fade_out ? 0.0f : 1.0f,
                                          f.start,     f.end,       f.enabled ? 1.0f : 0.0f, cutoff};
                    SDL_PushGPUFragmentUniformData(cmd, 0, fog, sizeof fog);
                    bound = b;
                }
                const auto& m = meshes[draw.mesh];
                struct {
                    Mat4 view_projection, model;
                    float eye[4];
                } uniforms{view_projection, draw.model, {at[0], at[1], at[2], 1}};
                SDL_PushGPUVertexUniformData(cmd, 0, &uniforms, sizeof uniforms);
                SDL_GPUBufferBinding vb{m.vertices, 0};
                SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
                SDL_GPUBufferBinding ib{m.indices, 0};
                SDL_BindGPUIndexBuffer(pass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
                SDL_GPUTexture* tex = draw.texture < textures.size() ? textures[draw.texture] : textures[white];
                SDL_GPUTextureSamplerBinding tsb{tex, sampler};
                SDL_BindGPUFragmentSamplers(pass, 0, &tsb, 1);
                SDL_DrawGPUIndexedPrimitives(pass, m.index_count, 1, 0, 0, 0);
            }
        }
    }

    // Unreal's render styles as GPU blending.
    static void set_blend(SDL_GPUColorTargetBlendState& bs, Blend blend) {
        bs.color_blend_op = SDL_GPU_BLENDOP_ADD;
        bs.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        bs.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        bs.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        switch (blend) {
            case Blend::Opaque: case Blend::Masked:
                bs.enable_blend = false;
                break;
            case Blend::Translucent:
                bs.enable_blend = true;
                bs.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
                bs.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR;
                break;
            case Blend::Darken:
                bs.enable_blend = true;
                bs.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
                bs.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR;
                break;
            case Blend::Modulated:
                bs.enable_blend = true;
                bs.src_color_blendfactor = SDL_GPU_BLENDFACTOR_DST_COLOR;
                bs.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_COLOR;
                break;
            case Blend::Alpha:
                bs.enable_blend = true;
                bs.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
                bs.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
                break;
            case Blend::Additive:
                bs.enable_blend = true;
                bs.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
                bs.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
                break;
        }
    }

    bool create_ui_pipelines(std::string& error) {
        SDL_GPUShader* vs = shader(true, shaders::ui_vert_msl, shaders::ui_vert_spirv, sizeof shaders::ui_vert_spirv,
                                   LAPIFORS_DXIL(ui_vert), 1, 0);
        SDL_GPUShader* fs = shader(false, shaders::ui_frag_msl, shaders::ui_frag_spirv, sizeof shaders::ui_frag_spirv,
                                   LAPIFORS_DXIL(ui_frag), 1, 1);
        if (!vs || !fs) {
            error = std::string("cannot create 2D shaders: ") + SDL_GetError();
            if (vs) SDL_ReleaseGPUShader(device, vs);
            if (fs) SDL_ReleaseGPUShader(device, fs);
            return false;
        }
        SDL_GPUVertexBufferDescription buffer{};
        buffer.slot = 0;
        buffer.pitch = sizeof(Vertex2D);
        buffer.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
        SDL_GPUVertexAttribute attrs[3]{};
        attrs[0] = {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, static_cast<Uint32>(offsetof(Vertex2D, position))};
        attrs[1] = {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, static_cast<Uint32>(offsetof(Vertex2D, uv))};
        attrs[2] = {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, static_cast<Uint32>(offsetof(Vertex2D, colour))};
        bool ok = true;
        for (int b = 0; b < kBlends && ok; ++b) {
            SDL_GPUColorTargetDescription colour{};
            colour.format = colour_format;
            set_blend(colour.blend_state, static_cast<Blend>(b));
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
            info.target_info.color_target_descriptions = &colour;
            info.target_info.num_color_targets = 1;
            info.target_info.depth_stencil_format = depth_format;
            info.target_info.has_depth_stencil_target = true;  // shares the 3D pass; no depth test
            info.multisample_state.sample_count = samples;
            ui_pipelines[b] = SDL_CreateGPUGraphicsPipeline(device, &info);
            ok = ui_pipelines[b] != nullptr;
        }
        SDL_ReleaseGPUShader(device, vs);
        SDL_ReleaseGPUShader(device, fs);
        if (!ok) {
            error = std::string("cannot create the 2D pipelines: ") + SDL_GetError();
            return false;
        }
        if (ui_sampler) return true;  // remade pipelines keep the sampler
        SDL_GPUSamplerCreateInfo s{};
        s.min_filter = SDL_GPU_FILTER_LINEAR;
        s.mag_filter = SDL_GPU_FILTER_LINEAR;
        s.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
        s.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        s.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        s.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        s.max_lod = 1000;
        ui_sampler = SDL_CreateGPUSampler(device, &s);
        if (!ui_sampler) {
            error = std::string("cannot create a sampler: ") + SDL_GetError();
            return false;
        }
        return true;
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

        bool ok = true;
        for (int b = 0; b < kBlends && ok; ++b) {
            SDL_GPUColorTargetDescription colour{};
            colour.format = colour_format;
            set_blend(colour.blend_state, static_cast<Blend>(b));
            const bool blended = colour.blend_state.enable_blend;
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
            info.depth_stencil_state.enable_depth_write = !blended;
            info.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS_OR_EQUAL;  // terrain layers are drawn coplanar
            info.target_info.color_target_descriptions = &colour;
            info.target_info.num_color_targets = 1;
            info.target_info.depth_stencil_format = depth_format;
            info.target_info.has_depth_stencil_target = true;
            info.multisample_state.sample_count = samples;
            pipelines[b] = SDL_CreateGPUGraphicsPipeline(device, &info);
            ok = pipelines[b] != nullptr;
        }
        SDL_ReleaseGPUShader(device, vs);
        SDL_ReleaseGPUShader(device, fs);
        if (!ok) {
            error = std::string("cannot create the pipeline: ") + SDL_GetError();
            return false;
        }
        if (sampler) return create_ui_pipelines(error);  // remade pipelines keep the sampler

        SDL_GPUSamplerCreateInfo s{};
        s.min_filter = SDL_GPU_FILTER_LINEAR;
        s.mag_filter = SDL_GPU_FILTER_LINEAR;
        s.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
        s.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        s.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        s.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        s.max_lod = 1000;
        sampler_info = s;
        sampler = SDL_CreateGPUSampler(device, &s);
        if (!sampler) {
            error = std::string("cannot create a sampler: ") + SDL_GetError();
            return false;
        }
        return create_ui_pipelines(error);
    }

    SDL_GPUTexture* make_texture(SDL_GPUTextureFormat format, SDL_GPUTextureUsageFlags usage, Uint32 w, Uint32 h,
                                 Uint32 levels, SDL_GPUSampleCount sample_count = SDL_GPU_SAMPLECOUNT_1) {
        SDL_GPUTextureCreateInfo info{};
        info.sample_count = sample_count;
        info.type = SDL_GPU_TEXTURETYPE_2D;
        info.format = format;
        info.usage = usage;
        info.width = w;
        info.height = h;
        info.layer_count_or_depth = 1;
        info.num_levels = levels;
        return SDL_CreateGPUTexture(device, &info);
    }

    // The depth buffer (and, with anti-aliasing, the colour buffer drawn into)
    // for a frame of this size.
    bool ensure_depth(Uint32 w, Uint32 h) {
        if (depth && w == width && h == height && made_samples == samples) return true;
        if (depth) SDL_ReleaseGPUTexture(device, depth);
        if (msaa_colour) SDL_ReleaseGPUTexture(device, msaa_colour);
        msaa_colour = nullptr;
        depth = make_texture(depth_format, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET, w, h, 1, samples);
        if (samples != SDL_GPU_SAMPLECOUNT_1)
            msaa_colour = make_texture(colour_format, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, w, h, 1, samples);
        width = w;
        height = h;
        made_samples = samples;
        return depth != nullptr && (samples == SDL_GPU_SAMPLECOUNT_1 || msaa_colour != nullptr);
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
    impl_->white = white_;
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

bool Renderer::set_anisotropy(int level) {
    Impl& d = *impl_;
    level = std::clamp(level, 1, 16);
    SDL_GPUSamplerCreateInfo s = d.sampler_info;
    s.enable_anisotropy = level > 1;
    s.max_anisotropy = static_cast<float>(level);
    SDL_GPUSampler* made = SDL_CreateGPUSampler(d.device, &s);
    if (!made) return false;
    if (d.sampler) SDL_ReleaseGPUSampler(d.device, d.sampler);  // freed once frames using it are done
    d.sampler = made;
    d.sampler_info = s;
    return true;
}

int Renderer::set_msaa(int wanted) {
    Impl& d = *impl_;
    // The most samples up to `wanted` that the GPU can draw both buffers with.
    struct Option { int n; SDL_GPUSampleCount count; };
    static constexpr Option kOptions[] = {{8, SDL_GPU_SAMPLECOUNT_8}, {4, SDL_GPU_SAMPLECOUNT_4},
                                          {2, SDL_GPU_SAMPLECOUNT_2}, {1, SDL_GPU_SAMPLECOUNT_1}};
    Option chosen = kOptions[3];
    for (const Option& o : kOptions) {
        if (o.n > wanted) continue;
        if (o.n == 1 || (SDL_GPUTextureSupportsSampleCount(d.device, d.colour_format, o.count) &&
                         SDL_GPUTextureSupportsSampleCount(d.device, d.depth_format, o.count))) {
            chosen = o;
            break;
        }
    }
    if (chosen.count == d.samples) return chosen.n;
    SDL_WaitForGPUIdle(d.device);
    const SDL_GPUSampleCount before = d.samples;
    d.samples = chosen.count;
    d.release_pipelines();
    std::string error;
    if (!d.create_pipeline(error)) {
        SDL_Log("anti-aliasing: %s", error.c_str());
        d.samples = before;
        d.release_pipelines();
        if (!d.create_pipeline(error)) SDL_Log("cannot restore the pipelines: %s", error.c_str());
        return 1;
    }
    if (d.width && d.height) d.ensure_depth(d.width, d.height);
    return chosen.n;
}

bool Renderer::set_vsync(bool on) {
    Impl& d = *impl_;
    if (!d.window) return false;
    SDL_GPUPresentMode mode = SDL_GPU_PRESENTMODE_VSYNC;
    if (!on) {
        if (SDL_WindowSupportsGPUPresentMode(d.device, d.window, SDL_GPU_PRESENTMODE_IMMEDIATE)) mode = SDL_GPU_PRESENTMODE_IMMEDIATE;
        else if (SDL_WindowSupportsGPUPresentMode(d.device, d.window, SDL_GPU_PRESENTMODE_MAILBOX)) mode = SDL_GPU_PRESENTMODE_MAILBOX;
        else return false;
    }
    return SDL_SetGPUSwapchainParameters(d.device, d.window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, mode);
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

TextureId Renderer::add_texture(std::span<const std::uint8_t> rgba, int width, int height, bool mipmaps) {
    auto& d = *impl_;
    Uint32 levels = 1;
    while (mipmaps && (std::max(width, height) >> levels) > 0) ++levels;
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
    if (levels > 1) d.mipmapped.push_back(tex);
    return static_cast<TextureId>(d.textures.size() - 1);
}

bool Renderer::update_texture(TextureId texture, std::span<const std::uint8_t> rgba, int width, int height) {
    auto& d = *impl_;
    if (texture >= d.textures.size() || texture == white_ ||
        rgba.size() < static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4)
        return false;
    SDL_GPUTransferBuffer* tb = d.staging(rgba.data(), static_cast<Uint32>(rgba.size()));
    if (!tb) return false;
    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(d.device);
    SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTextureTransferInfo src{};
    src.transfer_buffer = tb;
    SDL_GPUTextureRegion dst{};
    dst.texture = d.textures[texture];
    dst.w = static_cast<Uint32>(width);
    dst.h = static_cast<Uint32>(height);
    dst.d = 1;
    SDL_UploadToGPUTexture(copy, &src, &dst, true);
    SDL_EndGPUCopyPass(copy);
    // A mipmapped texture's smaller levels follow its new pixels.
    if (std::find(d.mipmapped.begin(), d.mipmapped.end(), d.textures[texture]) != d.mipmapped.end())
        SDL_GenerateMipmapsForGPUTexture(cmd, d.textures[texture]);
    SDL_SubmitGPUCommandBuffer(cmd);
    SDL_ReleaseGPUTransferBuffer(d.device, tb);
    return true;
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

bool Renderer::update_mesh(MeshId mesh, std::span<const Vertex> vertices) {
    auto& d = *impl_;
    if (mesh >= d.meshes.size()) return false;
    const Uint32 vsize = static_cast<Uint32>(vertices.size_bytes());
    if (vsize == 0) return true;
    const auto offset = static_cast<Uint32>(d.pending_bytes.size());
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(vertices.data());
    d.pending_bytes.insert(d.pending_bytes.end(), bytes, bytes + vsize);
    d.pending.push_back({d.meshes[mesh].vertices, offset, vsize});
    return true;
}

void Renderer::draw(MeshId mesh, TextureId texture, const Mat4& model, Blend blend) {
    impl_->queue.push_back({mesh, texture, model, blend});
}

void Renderer::set_sky(const Mat4& view_projection, const std::array<float, 3>& eye, const Fog& fog) {
    impl_->sky_on = true;
    impl_->sky_view_projection = view_projection;
    impl_->sky_eye = eye;
    impl_->sky_fog = fog;
}

void Renderer::draw_sky(MeshId mesh, TextureId texture, const Mat4& model, Blend blend) {
    impl_->sky_queue.push_back({mesh, texture, model, blend});
}

void Renderer::set_fog(const std::array<float, 3>& eye, const Fog& fog) {
    impl_->eye = eye;
    impl_->fog = fog;
}

void Renderer::set_2d_size(float width, float height) {
    impl_->ui_width = std::max(1.0f, width);
    impl_->ui_height = std::max(1.0f, height);
}

void Renderer::draw_2d(std::span<const Vertex2D> triangles, TextureId texture, Blend blend) {
    auto& d = *impl_;
    if (triangles.empty()) return;
    const auto first = static_cast<Uint32>(d.ui_vertices.size());
    d.ui_vertices.insert(d.ui_vertices.end(), triangles.begin(), triangles.end());
    if (!d.ui_batches.empty() && d.ui_batches.back().texture == texture && d.ui_batches.back().blend == blend &&
        d.ui_batches.back().first + d.ui_batches.back().count == first)
        d.ui_batches.back().count += static_cast<Uint32>(triangles.size());
    else
        d.ui_batches.push_back({first, static_cast<Uint32>(triangles.size()), texture, blend});
}

bool Renderer::render_frame(const Mat4& view_projection, const std::array<float, 4>& clear, std::string& error) {
    auto& d = *impl_;
    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(d.device);
    d.flush_uploads(cmd);
    SDL_GPUTexture* target = d.target;
    if (d.window) {
        Uint32 w = 0, h = 0;
        if (!SDL_WaitAndAcquireGPUSwapchainTexture(cmd, d.window, &target, &w, &h)) {
            error = SDL_GetError();
            SDL_SubmitGPUCommandBuffer(cmd);  // the vertex updates it carries still go up
            return false;
        }
        if (!target) {  // minimised
            SDL_SubmitGPUCommandBuffer(cmd);
            d.queue.clear();
            d.sky_queue.clear();
            d.sky_on = false;
            d.ui_vertices.clear();
            d.ui_batches.clear();
            return true;
        }
        d.ensure_depth(w, h);
    }
    // The 2D layer's vertices go up before the render pass.
    if (!d.ui_vertices.empty()) {
        const auto count = static_cast<Uint32>(d.ui_vertices.size());
        if (count > d.ui_capacity) {
            if (d.ui_buffer) SDL_ReleaseGPUBuffer(d.device, d.ui_buffer);
            d.ui_capacity = std::max<Uint32>(count, 4096);
            SDL_GPUBufferCreateInfo info{SDL_GPU_BUFFERUSAGE_VERTEX, d.ui_capacity * static_cast<Uint32>(sizeof(Vertex2D)), 0};
            d.ui_buffer = SDL_CreateGPUBuffer(d.device, &info);
        }
        const Uint32 bytes = count * static_cast<Uint32>(sizeof(Vertex2D));
        SDL_GPUTransferBuffer* tb = d.ui_buffer ? d.staging(d.ui_vertices.data(), bytes) : nullptr;
        if (tb) {
            SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
            SDL_GPUTransferBufferLocation src{tb, 0};
            SDL_GPUBufferRegion dst{d.ui_buffer, 0, bytes};
            SDL_UploadToGPUBuffer(copy, &src, &dst, true);
            SDL_EndGPUCopyPass(copy);
            SDL_ReleaseGPUTransferBuffer(d.device, tb);
        } else {
            d.ui_batches.clear();
        }
    }
    if (!d.window) d.ensure_depth(d.width, d.height);
    const bool resolve = d.msaa_colour != nullptr;
    SDL_GPUColorTargetInfo colour{};
    colour.texture = resolve ? d.msaa_colour : target;
    colour.clear_color = {clear[0], clear[1], clear[2], clear[3]};
    colour.load_op = SDL_GPU_LOADOP_CLEAR;
    colour.store_op = SDL_GPU_STOREOP_STORE;
    // The pass that ends the frame resolves the samples into the target.
    const auto last_pass = [&] {
        if (!resolve) return;
        colour.store_op = SDL_GPU_STOREOP_RESOLVE;
        colour.resolve_texture = target;
    };
    SDL_GPUDepthStencilTargetInfo depth{};
    depth.texture = d.depth;
    depth.clear_depth = 1.0f;
    depth.load_op = SDL_GPU_LOADOP_CLEAR;
    depth.store_op = SDL_GPU_STOREOP_DONT_CARE;
    depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
    depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
    // The sky first, if there is one, then the world over it on a fresh depth buffer.
    if (!(d.sky_on && !d.sky_queue.empty())) last_pass();
    SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &colour, 1, &depth);
    if (d.sky_on && !d.sky_queue.empty()) {
        d.draw_world(cmd, pass, d.sky_queue, d.sky_view_projection, d.sky_eye, d.sky_fog);
        SDL_EndGPURenderPass(pass);
        colour.load_op = SDL_GPU_LOADOP_LOAD;
        last_pass();
        pass = SDL_BeginGPURenderPass(cmd, &colour, 1, &depth);
    }
    d.draw_world(cmd, pass, d.queue, view_projection, d.eye, d.fog);
    if (!d.ui_batches.empty()) {
        const float screen[4] = {d.ui_width, d.ui_height, 0, 0};
        SDL_PushGPUVertexUniformData(cmd, 0, screen, sizeof screen);
        SDL_GPUBufferBinding vb{d.ui_buffer, 0};
        SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
        int bound = -1;
        for (const auto& b : d.ui_batches) {
            const int blend = static_cast<int>(b.blend);
            if (blend != bound) {
                SDL_BindGPUGraphicsPipeline(pass, d.ui_pipelines[blend]);
                const float style[4] = {b.blend == Blend::Masked ? 0.5f : 0.0f, 0, 0, 0};
                SDL_PushGPUFragmentUniformData(cmd, 0, style, sizeof style);
                bound = blend;
            }
            SDL_GPUTexture* tex = b.texture < d.textures.size() ? d.textures[b.texture] : d.textures[white_];
            SDL_GPUTextureSamplerBinding tsb{tex, d.ui_sampler};
            SDL_BindGPUFragmentSamplers(pass, 0, &tsb, 1);
            SDL_DrawGPUPrimitives(pass, b.count, 1, b.first, 0);
        }
    }
    SDL_EndGPURenderPass(pass);
    d.queue.clear();
    d.sky_queue.clear();
    d.sky_on = false;
    d.ui_vertices.clear();
    d.ui_batches.clear();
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

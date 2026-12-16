#include "webgl2_backend.hpp"
#include "moonlite/core/log.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>

#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

namespace moonlite::rhi {

#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)

namespace {

std::string to_lower_ascii(std::string_view s) noexcept {
    std::string out;
    out.reserve(s.size());
    for (char c : s) out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    return out;
}

bool parse_bg_binding(const char* name, uint32_t& out_group, uint32_t& out_binding) noexcept {
    unsigned g = 0, b = 0;
    if (std::sscanf(name, "bg%u_b%u", &g, &b) == 2 && g < 4u && b < 4u) {
        out_group = g;
        out_binding = b;
        return true;
    }
    return false;
}

bool parse_tex_binding(const char* name, uint32_t& out_group, uint32_t& out_binding) noexcept {
    unsigned g = 0, b = 0;
    if (std::sscanf(name, "tex_g%u_b%u", &g, &b) == 2 && g < 4u && b < 16u) {
        out_group = g;
        out_binding = b;
        return true;
    }
    return false;
}

GLuint compile_gl_shader(GLenum stage, const std::string& src, std::string& out_log) noexcept {
    GLuint sh = glCreateShader(stage);
    if (!sh) return 0;
    const char* ptr = src.c_str();
    const GLint len = static_cast<GLint>(src.size());
    glShaderSource(sh, 1, &ptr, &len);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        GLint log_len = 0;
        glGetShaderiv(sh, GL_INFO_LOG_LENGTH, &log_len);
        if (log_len > 1) {
            out_log.resize(static_cast<size_t>(log_len));
            glGetShaderInfoLog(sh, log_len, nullptr, out_log.data());
        }
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

GLenum to_gl_buffer_target(uint32_t usage) noexcept {
    if (usage & static_cast<uint32_t>(BufferUsage::Index)) return GL_ELEMENT_ARRAY_BUFFER;
    if (usage & static_cast<uint32_t>(BufferUsage::Uniform)) return GL_UNIFORM_BUFFER;
    return GL_ARRAY_BUFFER;
}

void map_gl_tex_format(TextureFormat fmt, bool render_attachment, bool color_buffer_float,
                       GLenum& internal_fmt, GLenum& gl_fmt, GLenum& gl_type,
                       bool& is_compressed, bool& is_depth, bool& is_integer,
                       bool& is_float_unfilterable) noexcept {
    is_compressed = false;
    is_depth = false;
    is_integer = false;
    is_float_unfilterable = false;
    switch (fmt) {
    case TextureFormat::RGBA8Unorm:
    case TextureFormat::BGRA8Unorm:
        internal_fmt = GL_RGBA8;
        gl_fmt = GL_RGBA;
        gl_type = GL_UNSIGNED_BYTE;
        break;
    case TextureFormat::RGBA16Float:
        if (render_attachment && !color_buffer_float) {
            internal_fmt = GL_RGBA8;
            gl_fmt = GL_RGBA;
            gl_type = GL_UNSIGNED_BYTE;
        } else {
            internal_fmt = GL_RGBA16F;
            gl_fmt = GL_RGBA;
            gl_type = GL_HALF_FLOAT;
        }
        break;
    case TextureFormat::Depth32Float:
        internal_fmt = GL_DEPTH_COMPONENT32F;
        gl_fmt = GL_DEPTH_COMPONENT;
        gl_type = GL_FLOAT;
        is_depth = true;
        break;
    case TextureFormat::R32Uint:
        internal_fmt = GL_R32UI;
        gl_fmt = GL_RED_INTEGER;
        gl_type = GL_UNSIGNED_INT;
        is_integer = true;
        break;
    case TextureFormat::R32Float:
        internal_fmt = GL_R32F;
        gl_fmt = GL_RED;
        gl_type = GL_FLOAT;
        is_float_unfilterable = true;
        break;
    case TextureFormat::RGBA32Float:
        internal_fmt = GL_RGBA32F;
        gl_fmt = GL_RGBA;
        gl_type = GL_FLOAT;
        is_float_unfilterable = true;
        break;
    case TextureFormat::BC7RGBAUnorm:
        internal_fmt = 0x8E8C; // GL_COMPRESSED_RGBA_BPTC_UNORM_EXT
        gl_fmt = GL_RGBA;
        gl_type = GL_UNSIGNED_BYTE;
        is_compressed = true;
        break;
    case TextureFormat::ETC2RGBA8Unorm:
        internal_fmt = 0x9278; // GL_COMPRESSED_RGBA8_ETC2_EAC
        gl_fmt = GL_RGBA;
        gl_type = GL_UNSIGNED_BYTE;
        is_compressed = true;
        break;
    case TextureFormat::ASTC4x4Unorm:
        internal_fmt = 0x93B0; // GL_COMPRESSED_RGBA_ASTC_4x4_KHR
        gl_fmt = GL_RGBA;
        gl_type = GL_UNSIGNED_BYTE;
        is_compressed = true;
        break;
    }
}

EM_BOOL on_webgl_context_lost(int /*event_type*/, const void* /*reserved*/, void* user_data) noexcept {
    auto* gl2 = static_cast<RhiDevice::WebGl2Backend*>(user_data);
    if (gl2) {
        gl2->context_lost = true;
    }
    log_message(LogLevel::Warn, "WebGL2", "WebGL2 context lost");
    return EM_TRUE;
}

EM_BOOL on_webgl_context_restored(int /*event_type*/, const void* /*reserved*/, void* user_data) noexcept {
    auto* gl2 = static_cast<RhiDevice::WebGl2Backend*>(user_data);
    if (gl2 && gl2->owner) {
        gl2->context_lost = false;
        log_message(LogLevel::Info, "WebGL2", "WebGL2 context restored; rebuilding resources");
        (void)gl2->owner->handle_device_lost();
    }
    return EM_TRUE;
}

} // namespace

void RhiDevice::WebGl2Backend::release_device_objects() noexcept {
    if (ctx != 0 && !context_lost) {
        emscripten_webgl_make_context_current(ctx);
        for (auto& kv : vao_cache) {
            if (kv.second) glDeleteVertexArrays(1, &kv.second);
        }
        for (auto& kv : fbo_cache) {
            if (kv.second) glDeleteFramebuffers(1, &kv.second);
        }
        if (empty_vao) glDeleteVertexArrays(1, &empty_vao);
        if (copy_fbo) glDeleteFramebuffers(1, &copy_fbo);
        if (read_fbo) glDeleteFramebuffers(1, &read_fbo);
        for (auto& p : pipes) {
            if (p.program) glDeleteProgram(p.program);
        }
        for (auto& s : samplers) {
            if (s.id) glDeleteSamplers(1, &s.id);
        }
        for (auto& t : textures) {
            if (t.id) glDeleteTextures(1, &t.id);
        }
        for (auto& b : buffers) {
            if (b.id) glDeleteBuffers(1, &b.id);
        }
    }
    vao_cache.clear();
    fbo_cache.clear();
    empty_vao = 0;
    copy_fbo = 0;
    read_fbo = 0;
    std::fill(pipes.begin(), pipes.end(), GlPipeline{});
    std::fill(samplers.begin(), samplers.end(), GlSampler{});
    std::fill(textures.begin(), textures.end(), GlTexture{});
    std::fill(buffers.begin(), buffers.end(), GlBuffer{});
    surface_configured = false;
}

RhiDevice::WebGl2Backend::~WebGl2Backend() noexcept {
    release_device_objects();
    if (ctx != 0) {
        emscripten_webgl_destroy_context(ctx);
        ctx = 0;
    }
}

VoidResult RhiDevice::WebGl2Backend::configure_surface(const AdapterCapabilities& caps,
                                                       uint32_t width, uint32_t height) noexcept {
    if (ctx == 0 || width == 0 || height == 0) {
        return make_error(ErrorCode::InvalidArgument, "WebGL2 context or dimensions invalid");
    }
    emscripten_webgl_make_context_current(ctx);
    uint32_t sw = width;
    uint32_t sh = height;
    if (caps.is_software_adapter()) {
        sw = std::max(1u, (width + 1u) / 2u);
        sh = std::max(1u, (height + 1u) / 2u);
    }
    surface_width = sw;
    surface_height = sh;
    emscripten_set_canvas_element_size(canvas_selector.c_str(), static_cast<int>(sw), static_cast<int>(sh));
    surface_configured = true;
    return {};
}

void RhiDevice::WebGl2Backend::create_buffer(uint32_t idx, BufferDesc& desc) noexcept {
    if (ctx == 0 || context_lost) return;
    emscripten_webgl_make_context_current(ctx);
    if (buffers.size() <= idx) buffers.resize(idx + 1);
    if (buffers[idx].id != 0) {
        glDeleteBuffers(1, &buffers[idx].id);
        buffers[idx].id = 0;
    }
    const uint64_t aligned_size = std::max<uint64_t>(16, (desc.size + 15ULL) & ~15ULL);
    const GLenum target = to_gl_buffer_target(desc.usage);
    GLuint buf = 0;
    glGenBuffers(1, &buf);
    if (target == GL_ELEMENT_ARRAY_BUFFER) {
        glBindVertexArray(0);
    }
    glBindBuffer(target, buf);
    const GLenum usage_hint = (desc.usage & static_cast<uint32_t>(BufferUsage::Uniform))
                                  ? GL_DYNAMIC_DRAW
                                  : GL_STATIC_DRAW;
    glBufferData(target, static_cast<GLsizeiptr>(aligned_size), nullptr, usage_hint);
    if (!desc.initial_data.empty()) {
        const size_t n = std::min<size_t>(desc.initial_data.size(), static_cast<size_t>(aligned_size));
        glBufferSubData(target, 0, static_cast<GLsizeiptr>(n), desc.initial_data.data());
        if (!desc.retain_cpu_copy) {
            desc.initial_data.clear();
            desc.initial_data.shrink_to_fit();
        }
    }
    glBindBuffer(target, 0);
    buffers[idx] = GlBuffer{buf, target, aligned_size};
}

void RhiDevice::WebGl2Backend::destroy_buffer(uint32_t idx) noexcept {
    if (idx < buffers.size() && buffers[idx].id != 0) {
        if (ctx != 0 && !context_lost) {
            emscripten_webgl_make_context_current(ctx);
            glDeleteBuffers(1, &buffers[idx].id);
        }
        buffers[idx] = GlBuffer{};
    }
    // Invalidate cached VAOs referencing this buffer
    for (auto it = vao_cache.begin(); it != vao_cache.end();) {
        const uint64_t vb_id = (it->first >> 20) & 0xFFFFFULL;
        const uint64_t ib_id = it->first & 0xFFFFFULL;
        if (vb_id == idx || ib_id == idx) {
            if (ctx != 0 && !context_lost && it->second) glDeleteVertexArrays(1, &it->second);
            it = vao_cache.erase(it);
        } else {
            ++it;
        }
    }
}

void RhiDevice::WebGl2Backend::write_buffer(uint32_t idx, uint64_t offset,
                                            std::span<const std::byte> data) noexcept {
    if (ctx == 0 || context_lost || data.empty() || idx >= buffers.size() || buffers[idx].id == 0) return;
    emscripten_webgl_make_context_current(ctx);
    const auto& b = buffers[idx];
    if (b.target == GL_ELEMENT_ARRAY_BUFFER) {
        glBindVertexArray(0);
    }
    glBindBuffer(b.target, b.id);
    glBufferSubData(b.target, static_cast<GLintptr>(offset), static_cast<GLsizeiptr>(data.size()), data.data());
    glBindBuffer(b.target, 0);
}

void RhiDevice::WebGl2Backend::create_texture(uint32_t idx, const AdapterCapabilities& caps,
                                              const TextureDesc& desc,
                                              std::vector<PendingTextureWrite>& pending) noexcept {
    if (ctx == 0 || context_lost) return;
    emscripten_webgl_make_context_current(ctx);
    if (textures.size() <= idx) textures.resize(idx + 1);
    if (textures[idx].id != 0) {
        destroy_texture(idx);
    }

    GLenum internal_fmt = GL_RGBA8, gl_fmt = GL_RGBA, gl_type = GL_UNSIGNED_BYTE;
    bool is_comp = false, is_depth = false, is_int = false, is_float_unfilt = false;
    map_gl_tex_format(desc.format, desc.render_attachment, caps.supports_color_buffer_float,
                      internal_fmt, gl_fmt, gl_type, is_comp, is_depth, is_int, is_float_unfilt);

    const uint32_t w = std::max(1u, desc.width);
    const uint32_t h = std::max(1u, desc.height);
    const uint32_t mips = std::max(1u, desc.mip_levels);

    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexStorage2D(GL_TEXTURE_2D, static_cast<GLsizei>(mips), internal_fmt,
                   static_cast<GLsizei>(w), static_cast<GLsizei>(h));

    if (is_depth || is_int || is_float_unfilt) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    } else {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mips > 1 ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    textures[idx] = GlTexture{tex, internal_fmt, gl_fmt, gl_type, w, h, mips,
                              is_comp, is_depth, is_int, is_float_unfilt};

    for (const auto& pw : pending) {
        if (pw.rgba.empty()) continue;
        if (is_comp) {
            write_texture_compressed(idx, pw.mip_level, pw.width, pw.height, desc.format, pw.rgba);
        } else if (is_float_unfilt && pw.bytes_per_row == pw.width * 16u) {
            std::span<const float> fspan(reinterpret_cast<const float*>(pw.rgba.data()),
                                         pw.rgba.size() / sizeof(float));
            write_texture_float(idx, pw.width, pw.height, true, fspan);
        } else if (is_float_unfilt && pw.bytes_per_row == pw.width * 4u) {
            std::span<const float> fspan(reinterpret_cast<const float*>(pw.rgba.data()),
                                         pw.rgba.size() / sizeof(float));
            write_texture_float(idx, pw.width, pw.height, false, fspan);
        } else {
            write_texture_rgba8(idx, pw.mip_level, pw.width, pw.height, pw.rgba);
        }
    }
    pending.clear();
}

void RhiDevice::WebGl2Backend::destroy_texture(uint32_t idx) noexcept {
    if (idx < textures.size() && textures[idx].id != 0) {
        if (ctx != 0 && !context_lost) {
            emscripten_webgl_make_context_current(ctx);
            glDeleteTextures(1, &textures[idx].id);
        }
        textures[idx] = GlTexture{};
    }
    for (auto it = fbo_cache.begin(); it != fbo_cache.end();) {
        const uint32_t cid = static_cast<uint32_t>(it->first >> 32);
        const uint32_t did = static_cast<uint32_t>(it->first & 0xFFFFFFFFu);
        if (cid == idx || did == idx) {
            if (ctx != 0 && !context_lost && it->second) glDeleteFramebuffers(1, &it->second);
            it = fbo_cache.erase(it);
        } else {
            ++it;
        }
    }
}

void RhiDevice::WebGl2Backend::write_texture_rgba8(uint32_t idx, uint32_t mip_level,
                                                   uint32_t width, uint32_t height,
                                                   std::span<const uint8_t> rgba) noexcept {
    if (ctx == 0 || context_lost || idx >= textures.size() || textures[idx].id == 0) return;
    emscripten_webgl_make_context_current(ctx);
    const auto& t = textures[idx];
    glBindTexture(GL_TEXTURE_2D, t.id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, static_cast<GLint>(mip_level), 0, 0,
                    static_cast<GLsizei>(width), static_cast<GLsizei>(height),
                    GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    glBindTexture(GL_TEXTURE_2D, 0);
}

void RhiDevice::WebGl2Backend::write_texture_float(uint32_t idx, uint32_t width, uint32_t height,
                                                   bool is_rgba, std::span<const float> data) noexcept {
    if (ctx == 0 || context_lost || idx >= textures.size() || textures[idx].id == 0) return;
    emscripten_webgl_make_context_current(ctx);
    const auto& t = textures[idx];
    glBindTexture(GL_TEXTURE_2D, t.id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0,
                    static_cast<GLsizei>(width), static_cast<GLsizei>(height),
                    is_rgba ? GL_RGBA : GL_RED, GL_FLOAT, data.data());
    glBindTexture(GL_TEXTURE_2D, 0);
}

void RhiDevice::WebGl2Backend::write_texture_compressed(uint32_t idx, uint32_t mip_level,
                                                        uint32_t width, uint32_t height,
                                                        TextureFormat /*fmt*/,
                                                        std::span<const uint8_t> blocks) noexcept {
    if (ctx == 0 || context_lost || idx >= textures.size() || textures[idx].id == 0) return;
    emscripten_webgl_make_context_current(ctx);
    const auto& t = textures[idx];
    glBindTexture(GL_TEXTURE_2D, t.id);
    glCompressedTexSubImage2D(GL_TEXTURE_2D, static_cast<GLint>(mip_level), 0, 0,
                              static_cast<GLsizei>(width), static_cast<GLsizei>(height),
                              t.internal_format, static_cast<GLsizei>(blocks.size()), blocks.data());
    glBindTexture(GL_TEXTURE_2D, 0);
}

void RhiDevice::WebGl2Backend::create_sampler(uint32_t idx, const SamplerDesc& desc) noexcept {
    if (ctx == 0 || context_lost) return;
    emscripten_webgl_make_context_current(ctx);
    if (samplers.size() <= idx) samplers.resize(idx + 1);
    if (samplers[idx].id != 0) {
        glDeleteSamplers(1, &samplers[idx].id);
    }
    GLuint s = 0;
    glGenSamplers(1, &s);
    glSamplerParameteri(s, GL_TEXTURE_MIN_FILTER, desc.linear ? GL_LINEAR : GL_NEAREST);
    glSamplerParameteri(s, GL_TEXTURE_MAG_FILTER, desc.linear ? GL_LINEAR : GL_NEAREST);
    const GLint wrap = desc.clamp_to_edge ? GL_CLAMP_TO_EDGE : GL_REPEAT;
    glSamplerParameteri(s, GL_TEXTURE_WRAP_S, wrap);
    glSamplerParameteri(s, GL_TEXTURE_WRAP_T, wrap);
    if (desc.comparison) {
        glSamplerParameteri(s, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
        glSamplerParameteri(s, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
    }
    samplers[idx] = GlSampler{s};
}

void RhiDevice::WebGl2Backend::create_pipeline(uint32_t idx, const PipelineDesc& desc,
                                               bool& out_ready, RhiDevice& dev) noexcept {
    if (ctx == 0 || context_lost) return;
    if (pipes.size() <= idx) pipes.resize(idx + 1);
    if (pipes[idx].program != 0) {
        glDeleteProgram(pipes[idx].program);
        pipes[idx] = GlPipeline{};
    }
    if (desc.is_compute || desc.glsl_vs_source.empty() || desc.glsl_fs_source.empty()) {
        out_ready = false;
        return;
    }

    emscripten_webgl_make_context_current(ctx);
    std::string log_buf;
    GLuint vs = compile_gl_shader(GL_VERTEX_SHADER, desc.glsl_vs_source, log_buf);
    if (!vs) {
        log_message(LogLevel::Error, "WebGL2", desc.label + " VS compile failed: " + log_buf);
        dev.note_uncaptured_error();
        out_ready = false;
        return;
    }
    log_buf.clear();
    GLuint fs = compile_gl_shader(GL_FRAGMENT_SHADER, desc.glsl_fs_source, log_buf);
    if (!fs) {
        log_message(LogLevel::Error, "WebGL2", desc.label + " FS compile failed: " + log_buf);
        glDeleteShader(vs);
        dev.note_uncaptured_error();
        out_ready = false;
        return;
    }

    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint linked = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) {
        GLint log_len = 0;
        glGetProgramiv(prog, GL_INFO_LOG_LENGTH, &log_len);
        if (log_len > 1) {
            log_buf.resize(static_cast<size_t>(log_len));
            glGetProgramInfoLog(prog, log_len, nullptr, log_buf.data());
        }
        log_message(LogLevel::Error, "WebGL2", desc.label + " link failed: " + log_buf);
        glDeleteProgram(prog);
        dev.note_uncaptured_error();
        out_ready = false;
        return;
    }

    GlPipeline gp;
    gp.program = prog;
    gp.vertex_layouts = desc.vertex_layouts;
    gp.has_depth = desc.has_depth;
    gp.depth_write = desc.depth_write;
    gp.cull_back = desc.cull_back;
    gp.cull_front = desc.cull_front;
    gp.depth_only = desc.depth_only;
    gp.alpha_blend = desc.alpha_blend;
    gp.additive_blend = desc.additive_blend;
    gp.first_instance_loc = glGetUniformLocation(prog, "uFirstInstance");

    // Bind Uniform Blocks named bg<G>_b<B> to UBO slot G*4 + B
    GLint num_blocks = 0;
    glGetProgramiv(prog, GL_ACTIVE_UNIFORM_BLOCKS, &num_blocks);
    char name_buf[128];
    for (GLint bi = 0; bi < num_blocks; ++bi) {
        GLsizei len = 0;
        glGetActiveUniformBlockName(prog, static_cast<GLuint>(bi), sizeof(name_buf), &len, name_buf);
        uint32_t g = 0, b = 0;
        if (parse_bg_binding(name_buf, g, b)) {
            glUniformBlockBinding(prog, static_cast<GLuint>(bi), g * 4u + b);
        }
    }

    // Bind Sampler uniforms named tex_g<G>_b<B> to sequential texture units
    glUseProgram(prog);
    GLint num_uniforms = 0;
    glGetProgramiv(prog, GL_ACTIVE_UNIFORMS, &num_uniforms);
    uint32_t next_unit = 0;
    for (GLint ui = 0; ui < num_uniforms; ++ui) {
        GLsizei len = 0;
        GLint size = 0;
        GLenum type = 0;
        glGetActiveUniform(prog, static_cast<GLuint>(ui), sizeof(name_buf), &len, &size, &type, name_buf);
        uint32_t g = 0, b = 0;
        if (parse_tex_binding(name_buf, g, b)) {
            const GLint loc = glGetUniformLocation(prog, name_buf);
            if (loc >= 0) {
                const uint32_t unit = next_unit++;
                glUniform1i(loc, static_cast<GLint>(unit));
                gp.samplers.push_back(GlSamplerBinding{loc, g, b, unit});
            }
        }
    }
    glUseProgram(0);

    gp.valid = true;
    pipes[idx] = std::move(gp);
    out_ready = true;
}

void RhiDevice::WebGl2Backend::copy_texture(uint32_t dst_idx, uint32_t src_idx) noexcept {
    if (ctx == 0 || context_lost || dst_idx >= textures.size() || src_idx >= textures.size()) return;
    const auto& dst_t = textures[dst_idx];
    const auto& src_t = textures[src_idx];
    if (dst_t.id == 0 || src_t.id == 0) return;
    emscripten_webgl_make_context_current(ctx);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, copy_fbo);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, src_t.id, 0);
    glBindTexture(GL_TEXTURE_2D, dst_t.id);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0,
                        static_cast<GLsizei>(std::min(src_t.width, dst_t.width)),
                        static_cast<GLsizei>(std::min(src_t.height, dst_t.height)));
    glBindTexture(GL_TEXTURE_2D, 0);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
}

VoidResult RhiDevice::WebGl2Backend::submit_render_pass(const RenderPassSubmitDesc& desc,
                                                        const std::vector<BindGroupSlot>& bgs) noexcept {
    if (ctx == 0 || context_lost) return {};
    if (desc.pipeline.id >= pipes.size() || !pipes[desc.pipeline.id].valid) return {};
    emscripten_webgl_make_context_current(ctx);

    const auto& gp = pipes[desc.pipeline.id];

    // 1. Bind target framebuffer
    uint32_t target_w = surface_width;
    uint32_t target_h = surface_height;
    GLuint fbo = 0;
    const uint32_t c_id = desc.depth_only ? 0u : desc.color_target.id;
    const uint32_t d_id = desc.depth_target.id;

    if (c_id != 0 || d_id != 0) {
        if (c_id != 0 && c_id < textures.size() && textures[c_id].id != 0) {
            target_w = textures[c_id].width;
            target_h = textures[c_id].height;
        } else if (d_id != 0 && d_id < textures.size() && textures[d_id].id != 0) {
            target_w = textures[d_id].width;
            target_h = textures[d_id].height;
        }
        const uint64_t fbo_key = (static_cast<uint64_t>(c_id) << 32) | static_cast<uint64_t>(d_id);
        auto it = fbo_cache.find(fbo_key);
        if (it != fbo_cache.end()) {
            fbo = it->second;
        } else {
            glGenFramebuffers(1, &fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            if (c_id != 0 && c_id < textures.size() && textures[c_id].id != 0) {
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[c_id].id, 0);
                GLenum draw_buf = GL_COLOR_ATTACHMENT0;
                glDrawBuffers(1, &draw_buf);
            } else {
                GLenum none = GL_NONE;
                glDrawBuffers(1, &none);
            }
            if (d_id != 0 && d_id < textures.size() && textures[d_id].id != 0) {
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, textures[d_id].id, 0);
            }
            const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
            if (status != GL_FRAMEBUFFER_COMPLETE) {
                log_message(LogLevel::Error, "WebGL2", "FBO incomplete: " + std::to_string(status));
            }
            fbo_cache[fbo_key] = fbo;
        }
    } else if (!surface_configured) {
        return {};
    }

    glBindFramebuffer(GL_FRAMEBUFFER, fbo);

    // 2. Viewport & Clear
    if (desc.viewport_width > 0 && desc.viewport_height > 0) {
        const GLint gl_y = static_cast<GLint>(target_h) - static_cast<GLint>(desc.viewport_y + desc.viewport_height);
        glViewport(static_cast<GLint>(desc.viewport_x), std::max(0, gl_y),
                   static_cast<GLsizei>(desc.viewport_width), static_cast<GLsizei>(desc.viewport_height));
        glEnable(GL_SCISSOR_TEST);
        glScissor(static_cast<GLint>(desc.viewport_x), std::max(0, gl_y),
                  static_cast<GLsizei>(desc.viewport_width), static_cast<GLsizei>(desc.viewport_height));
    } else {
        glViewport(0, 0, static_cast<GLsizei>(target_w), static_cast<GLsizei>(target_h));
        glDisable(GL_SCISSOR_TEST);
    }

    GLbitfield clear_mask = 0;
    if (!desc.depth_only && desc.clear_color) {
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glClearColor(desc.clear_rgba[0], desc.clear_rgba[1], desc.clear_rgba[2], desc.clear_rgba[3]);
        clear_mask |= GL_COLOR_BUFFER_BIT;
    }
    if (desc.clear_depth && (d_id != 0 || fbo == 0)) {
        glDepthMask(GL_TRUE);
        glClearDepthf(1.0f);
        clear_mask |= GL_DEPTH_BUFFER_BIT;
    }
    if (clear_mask != 0) {
        glClear(clear_mask);
    }

    // 3. Pipeline render state
    if (gp.has_depth) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LESS);
    } else {
        glDisable(GL_DEPTH_TEST);
    }
    glDepthMask(gp.depth_write ? GL_TRUE : GL_FALSE);
    glColorMask(gp.depth_only ? GL_FALSE : GL_TRUE,
                gp.depth_only ? GL_FALSE : GL_TRUE,
                gp.depth_only ? GL_FALSE : GL_TRUE,
                gp.depth_only ? GL_FALSE : GL_TRUE);

    if (gp.cull_back || gp.cull_front) {
        glEnable(GL_CULL_FACE);
        glFrontFace(GL_CCW);
        glCullFace(gp.cull_front ? GL_FRONT : GL_BACK);
    } else {
        glDisable(GL_CULL_FACE);
    }

    if (gp.additive_blend) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE);
    } else if (gp.alpha_blend) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    } else {
        glDisable(GL_BLEND);
    }

    // 4. Bind program, UBOs, and textures/samplers
    glUseProgram(gp.program);
    if (gp.first_instance_loc >= 0) {
        glUniform1i(gp.first_instance_loc, static_cast<GLint>(desc.first_instance));
    }

    for (uint32_t gi = 0; gi < desc.bind_groups.size() && gi < 4u; ++gi) {
        const uint32_t bg_id = desc.bind_groups[gi].id;
        if (bg_id == 0 || bg_id >= bgs.size() || !bgs[bg_id].alive) continue;
        for (const auto& entry : bgs[bg_id].desc.entries) {
            if (entry.buffer && entry.binding < 4u) {
                const uint32_t bid = entry.buffer.id;
                if (bid < buffers.size() && buffers[bid].id != 0) {
                    const GLsizeiptr sz = entry.size > 0
                                              ? static_cast<GLsizeiptr>(entry.size)
                                              : static_cast<GLsizeiptr>(buffers[bid].size - entry.offset);
                    glBindBufferRange(GL_UNIFORM_BUFFER, gi * 4u + entry.binding, buffers[bid].id,
                                      static_cast<GLintptr>(entry.offset), sz);
                }
            }
        }
    }

    for (const auto& sb : gp.samplers) {
        GLuint tex_id = 0;
        bool unfilterable = false;
        GLuint samp_id = 0;
        if (sb.group < desc.bind_groups.size()) {
            const uint32_t bg_id = desc.bind_groups[sb.group].id;
            if (bg_id != 0 && bg_id < bgs.size() && bgs[bg_id].alive) {
                for (const auto& entry : bgs[bg_id].desc.entries) {
                    if (entry.binding == sb.binding && entry.texture) {
                        const uint32_t tid = entry.texture.id;
                        if (tid < textures.size() && textures[tid].id != 0) {
                            tex_id = textures[tid].id;
                            unfilterable = textures[tid].is_integer || textures[tid].is_float_unfilterable;
                        }
                    } else if (entry.sampler && samp_id == 0) {
                        const uint32_t sid = entry.sampler.id;
                        if (sid < samplers.size() && samplers[sid].id != 0) {
                            samp_id = samplers[sid].id;
                        }
                    }
                }
            }
        }
        glActiveTexture(GL_TEXTURE0 + sb.tex_unit);
        glBindTexture(GL_TEXTURE_2D, tex_id);
        glBindSampler(sb.tex_unit, unfilterable ? 0u : samp_id);
    }

    // 5. Bind VAO and draw
    const uint32_t vb_id = desc.vertex_buffer.id;
    const uint32_t ib_id = desc.index_buffer.id;
    if (!gp.vertex_layouts.empty() && vb_id != 0 && vb_id < buffers.size() && buffers[vb_id].id != 0) {
        const uint64_t vao_key = (static_cast<uint64_t>(desc.pipeline.id) << 40) |
                                 (static_cast<uint64_t>(vb_id) << 20) |
                                 static_cast<uint64_t>(ib_id);
        GLuint vao = 0;
        auto it = vao_cache.find(vao_key);
        if (it != vao_cache.end()) {
            vao = it->second;
        } else {
            glGenVertexArrays(1, &vao);
            glBindVertexArray(vao);
            glBindBuffer(GL_ARRAY_BUFFER, buffers[vb_id].id);
            const auto& layout = gp.vertex_layouts[0];
            for (const auto& attr : layout.attributes) {
                GLint comps = 3;
                switch (attr.format) {
                case VertexAttribFormat::Float32x2: comps = 2; break;
                case VertexAttribFormat::Float32x3: comps = 3; break;
                case VertexAttribFormat::Float32x4: comps = 4; break;
                }
                glEnableVertexAttribArray(attr.shader_location);
                glVertexAttribPointer(attr.shader_location, comps, GL_FLOAT, GL_FALSE,
                                      static_cast<GLsizei>(layout.array_stride),
                                      reinterpret_cast<const void*>(static_cast<uintptr_t>(attr.offset)));
            }
            if (ib_id != 0 && ib_id < buffers.size() && buffers[ib_id].id != 0) {
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[ib_id].id);
            }
            glBindVertexArray(0);
            vao_cache[vao_key] = vao;
        }
        glBindVertexArray(vao);
        if (ib_id != 0 && desc.index_count > 0) {
            if (desc.instance_count > 1) {
                glDrawElementsInstanced(GL_TRIANGLES, static_cast<GLsizei>(desc.index_count),
                                        GL_UNSIGNED_INT, nullptr, static_cast<GLsizei>(desc.instance_count));
            } else {
                glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(desc.index_count), GL_UNSIGNED_INT, nullptr);
            }
        }
        glBindVertexArray(0);
    } else if (desc.index_count > 0 && !desc.vertex_buffer && !desc.index_buffer) {
        glBindVertexArray(empty_vao);
        if (desc.instance_count > 1) {
            glDrawArraysInstanced(GL_TRIANGLES, 0, static_cast<GLsizei>(desc.index_count),
                                  static_cast<GLsizei>(desc.instance_count));
        } else {
            glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(desc.index_count));
        }
        glBindVertexArray(0);
    }

    glUseProgram(0);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    return {};
}

Result<std::vector<uint8_t>> RhiDevice::WebGl2Backend::readback_texture_region(
    uint32_t idx, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t bpp) noexcept {
    if (ctx == 0 || context_lost || idx >= textures.size() || textures[idx].id == 0) {
        return make_error(ErrorCode::InvalidArgument, "WebGL2 texture invalid for readback");
    }
    const auto& t = textures[idx];
    if (w == 0 || h == 0 || x >= t.width || y >= t.height) {
        return make_error(ErrorCode::InvalidArgument, "readback region empty or out of bounds");
    }
    const uint32_t rw = std::min(w, t.width - x);
    const uint32_t rh = std::min(h, t.height - y);
    const uint32_t gl_y = t.height - (y + rh);
    emscripten_webgl_make_context_current(ctx);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fbo);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.id, 0);
    std::vector<uint8_t> tmp(static_cast<size_t>(rw) * rh * 4u);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(static_cast<GLint>(x), static_cast<GLint>(gl_y),
                 static_cast<GLsizei>(rw), static_cast<GLsizei>(rh),
                 GL_RGBA, GL_UNSIGNED_BYTE, tmp.data());
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);

    // Flip vertically to match WebGPU top-down row order
    const size_t row_bytes = static_cast<size_t>(rw) * std::max(4u, bpp);
    std::vector<uint8_t> out(tmp.size());
    for (uint32_t row = 0; row < rh; ++row) {
        std::memcpy(out.data() + static_cast<size_t>(row) * row_bytes,
                    tmp.data() + static_cast<size_t>(rh - 1u - row) * row_bytes,
                    row_bytes);
    }
    return out;
}

void RhiDevice::WebGl2Backend::present_surface() noexcept {
    if (ctx != 0 && !context_lost) {
        emscripten_webgl_make_context_current(ctx);
        glFlush();
    }
}

VoidResult RhiDevice::initialize_webgl2(const platform::NativeSurfaceDesc& surface_desc) noexcept {
    if (stats_.webgl2_active && gl2_ && gl2_->ctx != 0) return {};
    if (!gl2_) gl2_ = std::make_unique<WebGl2Backend>();
    gl2_->owner = this;
    gl2_->last_surface_desc = surface_desc;

    std::string selector = surface_desc.canvas_selector.empty() ? "#canvas" : surface_desc.canvas_selector;
    if (selector[0] != '#' && selector[0] != '.') {
        selector = "#" + selector;
    }
    gl2_->canvas_selector = selector;

    const int has_canvas = EM_ASM_INT({
        if (typeof document !== 'undefined') return 1;
        if (typeof Module !== 'undefined' && Module.canvas) return 1;
        if (typeof globalThis !== 'undefined' && globalThis.Module && globalThis.Module.canvas) return 1;
        if (typeof GL !== 'undefined' && GL.offscreenCanvases && GL.offscreenCanvases['canvas']) return 1;
        return 0;
    });
    if (has_canvas == 0) {
        return make_error(ErrorCode::NotFound, "no canvas available for WebGL2");
    }

    EmscriptenWebGLContextAttributes attrs;
    emscripten_webgl_init_context_attributes(&attrs);
    attrs.majorVersion = 2;
    attrs.minorVersion = 0;
    attrs.alpha = EM_FALSE;
    attrs.depth = EM_TRUE;
    attrs.stencil = EM_FALSE;
    attrs.antialias = EM_FALSE;
    attrs.preserveDrawingBuffer = EM_TRUE;
    attrs.powerPreference = EM_WEBGL_POWER_PREFERENCE_HIGH_PERFORMANCE;

    EMSCRIPTEN_WEBGL_CONTEXT_HANDLE ctx = emscripten_webgl_create_context(selector.c_str(), &attrs);
    if (ctx <= 0) {
        return make_error(ErrorCode::InternalError, "emscripten_webgl_create_context(WebGL2) failed");
    }
    if (emscripten_webgl_make_context_current(ctx) != EMSCRIPTEN_RESULT_SUCCESS) {
        emscripten_webgl_destroy_context(ctx);
        return make_error(ErrorCode::InternalError, "emscripten_webgl_make_context_current failed");
    }

    gl2_->ctx = ctx;
    gl2_->context_lost = false;
    glGenVertexArrays(1, &gl2_->empty_vao);
    glGenFramebuffers(1, &gl2_->copy_fbo);
    glGenFramebuffers(1, &gl2_->read_fbo);

    emscripten_set_webglcontextlost_callback(selector.c_str(), gl2_.get(), EM_FALSE, &on_webgl_context_lost);
    emscripten_set_webglcontextrestored_callback(selector.c_str(), gl2_.get(), EM_FALSE, &on_webgl_context_restored);

    const char* renderer_cstr = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    const char* vendor_cstr = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
    std::string renderer_str = renderer_cstr ? renderer_cstr : "WebGL2";
    std::string vendor_str = vendor_cstr ? vendor_cstr : "";
    const std::string hay = to_lower_ascii(renderer_str + " " + vendor_str);
    const bool is_sw = hay.find("swiftshader") != std::string::npos ||
                       hay.find("llvmpipe") != std::string::npos ||
                       hay.find("lavapipe") != std::string::npos ||
                       hay.find("softpipe") != std::string::npos ||
                       hay.find("software") != std::string::npos ||
                       hay.find("basic render") != std::string::npos ||
                       hay.find("warp") != std::string::npos;

    GLint max_tex = 4096;
    GLint max_ubo = 16384;
    GLint max_units = 16;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_tex);
    glGetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE, &max_ubo);
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &max_units);

    caps_.backend = GraphicsBackend::WebGL2;
    caps_.max_bind_groups = 4;
    caps_.max_texture_dimension_2d = static_cast<uint32_t>(std::max(1024, max_tex));
    caps_.max_storage_buffer_binding_size = 0;
    caps_.max_uniform_block_size = static_cast<uint32_t>(std::max(16384, max_ubo));
    caps_.max_texture_image_units = static_cast<uint32_t>(std::max(8, max_units));
    caps_.supports_compute = false;
    caps_.supports_storage_buffers = false;
    caps_.supports_indirect_draw = false;
    caps_.supports_indirect_first_instance = false;
    caps_.supports_r32uint_render_target = false;
    caps_.supports_color_buffer_float = emscripten_webgl_enable_extension(ctx, "EXT_color_buffer_float") != 0;
    caps_.supports_etc2 = emscripten_webgl_enable_extension(ctx, "WEBGL_compressed_texture_etc") != 0;
    caps_.supports_astc = emscripten_webgl_enable_extension(ctx, "WEBGL_compressed_texture_astc") != 0;
    caps_.supports_bc7 = emscripten_webgl_enable_extension(ctx, "EXT_texture_compression_bptc") != 0;
    caps_.software_adapter = is_sw;
    caps_.recommended_tier = is_sw ? QualityTier::Low : QualityTier::Medium;
    caps_.adapter_name = renderer_str;

    stats_.webgl2_active = true;
    stats_.webgpu_active = false;
    stats_.active_backend = GraphicsBackend::WebGL2;
    log_message(LogLevel::Info, "WebGL2", caps_.adapter_name);

    for (uint32_t i = 1; i < buffers_.size(); ++i) if (buffers_[i].alive) create_backend_buffer(i);
    for (uint32_t i = 1; i < textures_.size(); ++i) if (textures_[i].alive) create_backend_texture(i);
    for (uint32_t i = 1; i < samplers_.size(); ++i) if (samplers_[i].alive) create_backend_sampler(i);
    for (uint32_t i = 1; i < bgls_.size(); ++i) if (bgls_[i].alive) create_backend_bgl(i);
    for (uint32_t i = 1; i < bgs_.size(); ++i) if (bgs_[i].alive) create_backend_bg(i);
    for (uint32_t i = 1; i < pipelines_.size(); ++i) {
        if (pipelines_[i].ready || !pipelines_[i].desc.glsl_vs_source.empty()) {
            create_backend_pipeline(i, true);
        }
    }

    return {};
}

void RhiDevice::shutdown_webgl2() noexcept {
    if (gl2_) {
        gl2_->release_device_objects();
        if (gl2_->ctx != 0) {
            emscripten_webgl_destroy_context(gl2_->ctx);
            gl2_->ctx = 0;
        }
    }
    stats_.webgl2_active = false;
    if (!stats_.webgpu_active) {
        stats_.active_backend = GraphicsBackend::None;
    }
}

bool RhiDevice::has_webgl2_device() const noexcept {
    return stats_.webgl2_active && gl2_ && gl2_->ctx != 0 && !gl2_->context_lost;
}

#else

VoidResult RhiDevice::initialize_webgl2(const platform::NativeSurfaceDesc&) noexcept {
    return make_error(ErrorCode::UnsupportedVersion, "WebGL2 backend only available on Emscripten");
}

void RhiDevice::shutdown_webgl2() noexcept {}

bool RhiDevice::has_webgl2_device() const noexcept { return false; }

#endif // MOONLITE_HAS_WEBGL2 && __EMSCRIPTEN__

} // namespace moonlite::rhi

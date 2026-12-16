#include "moonlite/rhi/rhi_device.hpp"
#include "webgl2_backend.hpp"
#include "moonlite/core/hash.hpp"
#include "moonlite/core/log.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <string>

#if MOONLITE_HAS_WEBGPU
#include <webgpu/webgpu.h>
#if MOONLITE_WEBGPU_WGPU_NATIVE
#include <webgpu/wgpu.h>
#endif
#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif
#endif

namespace moonlite::rhi {

#if MOONLITE_HAS_WEBGPU

namespace {

inline WGPUStringView wgpu_str(std::string_view sv) noexcept {
    if (sv.empty()) return WGPUStringView{nullptr, 0};
    return WGPUStringView{sv.data(), sv.size()};
}

WGPUTextureFormat to_wgpu_format(TextureFormat fmt) noexcept {
    switch (fmt) {
    case TextureFormat::RGBA8Unorm: return WGPUTextureFormat_RGBA8Unorm;
    case TextureFormat::RGBA16Float: return WGPUTextureFormat_RGBA16Float;
    case TextureFormat::BGRA8Unorm: return WGPUTextureFormat_BGRA8Unorm;
    case TextureFormat::Depth32Float: return WGPUTextureFormat_Depth32Float;
    case TextureFormat::R32Uint: return WGPUTextureFormat_R32Uint;
    case TextureFormat::R32Float: return WGPUTextureFormat_R32Float;
    case TextureFormat::RGBA32Float: return WGPUTextureFormat_RGBA32Float;
    case TextureFormat::BC7RGBAUnorm: return WGPUTextureFormat_BC7RGBAUnorm;
    case TextureFormat::ETC2RGBA8Unorm: return WGPUTextureFormat_ETC2RGBA8Unorm;
    case TextureFormat::ASTC4x4Unorm: return WGPUTextureFormat_ASTC4x4Unorm;
    }
    return WGPUTextureFormat_RGBA8Unorm;
}

TextureFormat from_wgpu_format(WGPUTextureFormat fmt) noexcept {
    switch (fmt) {
    case WGPUTextureFormat_RGBA8Unorm: return TextureFormat::RGBA8Unorm;
    case WGPUTextureFormat_RGBA16Float: return TextureFormat::RGBA16Float;
    case WGPUTextureFormat_BGRA8Unorm: return TextureFormat::BGRA8Unorm;
    case WGPUTextureFormat_Depth32Float: return TextureFormat::Depth32Float;
    case WGPUTextureFormat_R32Uint: return TextureFormat::R32Uint;
    case WGPUTextureFormat_R32Float: return TextureFormat::R32Float;
    case WGPUTextureFormat_BC7RGBAUnorm: return TextureFormat::BC7RGBAUnorm;
    case WGPUTextureFormat_ETC2RGBA8Unorm: return TextureFormat::ETC2RGBA8Unorm;
    case WGPUTextureFormat_ASTC4x4Unorm: return TextureFormat::ASTC4x4Unorm;
    default: return TextureFormat::BGRA8Unorm;
    }
}

WGPUBufferUsage to_wgpu_buffer_usage(uint32_t u) noexcept {
    WGPUBufferUsage out = WGPUBufferUsage_None;
    if (u & static_cast<uint32_t>(BufferUsage::Vertex)) out |= WGPUBufferUsage_Vertex;
    if (u & static_cast<uint32_t>(BufferUsage::Index)) out |= WGPUBufferUsage_Index;
    if (u & static_cast<uint32_t>(BufferUsage::Uniform)) out |= WGPUBufferUsage_Uniform;
    if (u & static_cast<uint32_t>(BufferUsage::Storage)) out |= WGPUBufferUsage_Storage;
    if (u & static_cast<uint32_t>(BufferUsage::Indirect)) out |= WGPUBufferUsage_Indirect;
    if (u & static_cast<uint32_t>(BufferUsage::CopyDst)) out |= WGPUBufferUsage_CopyDst;
    if (u & static_cast<uint32_t>(BufferUsage::CopySrc)) out |= WGPUBufferUsage_CopySrc;
    return out;
}

WGPUShaderStage to_wgpu_visibility(uint32_t v) noexcept {
    WGPUShaderStage out = WGPUShaderStage_None;
    if (v & static_cast<uint32_t>(ShaderVisibility::Vertex)) out |= WGPUShaderStage_Vertex;
    if (v & static_cast<uint32_t>(ShaderVisibility::Fragment)) out |= WGPUShaderStage_Fragment;
    if (v & static_cast<uint32_t>(ShaderVisibility::Compute)) out |= WGPUShaderStage_Compute;
    return out;
}

WGPUVertexFormat to_wgpu_vertex_fmt(VertexAttribFormat f) noexcept {
    switch (f) {
    case VertexAttribFormat::Float32x2: return WGPUVertexFormat_Float32x2;
    case VertexAttribFormat::Float32x3: return WGPUVertexFormat_Float32x3;
    case VertexAttribFormat::Float32x4: return WGPUVertexFormat_Float32x4;
    }
    return WGPUVertexFormat_Float32x3;
}

} // namespace

struct RhiDevice::WebGpuBackend {
    WGPUInstance instance{nullptr};
    WGPUSurface surface{nullptr};
    WGPUAdapter adapter{nullptr};
    WGPUDevice device{nullptr};
    WGPUQueue queue{nullptr};
    WGPUTextureFormat surface_format{WGPUTextureFormat_BGRA8Unorm};
    TextureFormat app_surface_format{TextureFormat::BGRA8Unorm};
    WGPUTexture current_surface_texture{nullptr};
    WGPUCommandEncoder batch_encoder{nullptr};
    WGPUTextureView batch_surface_view{nullptr};
    bool batch_active{false};
    bool surface_configured{false};
    bool adapter_done{false};
    bool device_done{false};
    bool device_lost_flag{false};
    bool fallback_to_webgl2{false};
    platform::NativeSurfaceDesc last_surface_desc{};
    std::shared_ptr<bool> lifetime_token{std::make_shared<bool>(true)};

    std::vector<WGPUBuffer> buffers{nullptr};
    std::vector<WGPUTexture> textures{nullptr};
    std::vector<WGPUTextureView> texture_views{nullptr};
    std::vector<WGPUSampler> samplers{nullptr};
    std::vector<WGPUBindGroupLayout> bgls{nullptr};
    std::vector<WGPUBindGroup> bgs{nullptr};
    std::vector<WGPURenderPipeline> render_pipes{nullptr};
    std::vector<WGPUComputePipeline> compute_pipes{nullptr};

    void release_device_objects() noexcept {
        for (auto p : render_pipes) if (p) wgpuRenderPipelineRelease(p);
        for (auto p : compute_pipes) if (p) wgpuComputePipelineRelease(p);
        for (auto bg : bgs) if (bg) wgpuBindGroupRelease(bg);
        for (auto bgl : bgls) if (bgl) wgpuBindGroupLayoutRelease(bgl);
        for (auto s : samplers) if (s) wgpuSamplerRelease(s);
        for (auto tv : texture_views) if (tv) wgpuTextureViewRelease(tv);
        for (auto t : textures) if (t) { wgpuTextureDestroy(t); wgpuTextureRelease(t); }
        for (auto b : buffers) if (b) { wgpuBufferDestroy(b); wgpuBufferRelease(b); }

        std::fill(render_pipes.begin(), render_pipes.end(), nullptr);
        std::fill(compute_pipes.begin(), compute_pipes.end(), nullptr);
        std::fill(bgs.begin(), bgs.end(), nullptr);
        std::fill(bgls.begin(), bgls.end(), nullptr);
        std::fill(samplers.begin(), samplers.end(), nullptr);
        std::fill(texture_views.begin(), texture_views.end(), nullptr);
        std::fill(textures.begin(), textures.end(), nullptr);
        std::fill(buffers.begin(), buffers.end(), nullptr);
        if (batch_surface_view) {
            wgpuTextureViewRelease(batch_surface_view);
            batch_surface_view = nullptr;
        }
        if (batch_encoder) {
            wgpuCommandEncoderRelease(batch_encoder);
            batch_encoder = nullptr;
        }
        batch_active = false;
        if (current_surface_texture) {
            wgpuTextureRelease(current_surface_texture);
            current_surface_texture = nullptr;
        }
        surface_configured = false;
    }

    ~WebGpuBackend() noexcept {
        if (lifetime_token) *lifetime_token = false;
        release_device_objects();
        if (queue) wgpuQueueRelease(queue);
        if (device) wgpuDeviceRelease(device);
        if (adapter) wgpuAdapterRelease(adapter);
        if (surface) wgpuSurfaceRelease(surface);
        if (instance) wgpuInstanceRelease(instance);
    }
};

namespace {

WGPUSurface create_surface_from_desc(WGPUInstance instance, const platform::NativeSurfaceDesc& desc) noexcept {
    if (!instance || desc.kind == platform::NativeSurfaceDesc::Kind::None) return nullptr;
#if defined(__EMSCRIPTEN__)
    if (desc.kind == platform::NativeSurfaceDesc::Kind::EmscriptenCanvas) {
        const int has_canvas = EM_ASM_INT({
            if (typeof document !== 'undefined') return 1;
            if (typeof Module !== 'undefined' && Module.canvas) return 1;
            if (typeof globalThis !== 'undefined' && globalThis.Module && globalThis.Module.canvas) return 1;
            if (typeof GL !== 'undefined' && GL.offscreenCanvases && GL.offscreenCanvases['canvas']) return 1;
            return 0;
        });
        if (has_canvas == 0) {
            return nullptr;
        }
        WGPUEmscriptenSurfaceSourceCanvasHTMLSelector canvas_src = WGPU_EMSCRIPTEN_SURFACE_SOURCE_CANVAS_HTML_SELECTOR_INIT;
        canvas_src.selector = wgpu_str(desc.canvas_selector);
        WGPUSurfaceDescriptor sdesc = WGPU_SURFACE_DESCRIPTOR_INIT;
        sdesc.nextInChain = &canvas_src.chain;
        return wgpuInstanceCreateSurface(instance, &sdesc);
    }
#elif defined(_WIN32)
    if (desc.kind == platform::NativeSurfaceDesc::Kind::Win32 && desc.surface) {
        WGPUSurfaceSourceWindowsHWND win = WGPU_SURFACE_SOURCE_WINDOWS_HWND_INIT;
        win.hinstance = desc.instance;
        win.hwnd = desc.surface;
        WGPUSurfaceDescriptor sdesc = WGPU_SURFACE_DESCRIPTOR_INIT;
        sdesc.nextInChain = &win.chain;
        return wgpuInstanceCreateSurface(instance, &sdesc);
    }
#elif defined(__APPLE__)
    if (desc.kind == platform::NativeSurfaceDesc::Kind::MetalLayer && desc.metal_layer) {
        WGPUSurfaceSourceMetalLayer metal = WGPU_SURFACE_SOURCE_METAL_LAYER_INIT;
        metal.layer = desc.metal_layer;
        WGPUSurfaceDescriptor sdesc = WGPU_SURFACE_DESCRIPTOR_INIT;
        sdesc.nextInChain = &metal.chain;
        return wgpuInstanceCreateSurface(instance, &sdesc);
    }
#elif defined(__linux__)
    if (desc.kind == platform::NativeSurfaceDesc::Kind::X11 && desc.display && desc.window_id != 0) {
        WGPUSurfaceSourceXlibWindow x11 = WGPU_SURFACE_SOURCE_XLIB_WINDOW_INIT;
        x11.display = desc.display;
        x11.window = static_cast<uint64_t>(desc.window_id);
        WGPUSurfaceDescriptor sdesc = WGPU_SURFACE_DESCRIPTOR_INIT;
        sdesc.nextInChain = &x11.chain;
        return wgpuInstanceCreateSurface(instance, &sdesc);
    }
    if (desc.kind == platform::NativeSurfaceDesc::Kind::Wayland && desc.display && desc.surface) {
        WGPUSurfaceSourceWaylandSurface wl = WGPU_SURFACE_SOURCE_WAYLAND_SURFACE_INIT;
        wl.display = desc.display;
        wl.surface = desc.surface;
        WGPUSurfaceDescriptor sdesc = WGPU_SURFACE_DESCRIPTOR_INIT;
        sdesc.nextInChain = &wl.chain;
        return wgpuInstanceCreateSurface(instance, &sdesc);
    }
#endif
    return nullptr;
}

void on_adapter_callback(WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView msg,
                         void* userdata1, void* /*userdata2*/) noexcept {
    auto* gpu = static_cast<RhiDevice::WebGpuBackend*>(userdata1);
    if (status == WGPURequestAdapterStatus_Success && adapter) {
        gpu->adapter = adapter;
    } else if (msg.data && msg.length > 0) {
        log_message(LogLevel::Error, "WebGPU", std::string_view(msg.data, msg.length));
    }
    gpu->adapter_done = true;
}

void on_device_callback(WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView msg,
                        void* userdata1, void* /*userdata2*/) noexcept {
    auto* gpu = static_cast<RhiDevice::WebGpuBackend*>(userdata1);
    if (status == WGPURequestDeviceStatus_Success && device) {
        gpu->device = device;
        gpu->queue = wgpuDeviceGetQueue(device);
    } else if (msg.data && msg.length > 0) {
        log_message(LogLevel::Error, "WebGPU", std::string_view(msg.data, msg.length));
    }
    gpu->device_done = true;
}

void on_device_lost_cb(WGPUDevice const* /*device*/, WGPUDeviceLostReason reason, WGPUStringView msg,
                       void* userdata1, void* /*userdata2*/) noexcept {
    if (reason == WGPUDeviceLostReason_Destroyed) return;
    auto* gpu = static_cast<RhiDevice::WebGpuBackend*>(userdata1);
    if (gpu) {
        gpu->device_lost_flag = true;
    }
    if (msg.data && msg.length > 0) {
        log_message(LogLevel::Warn, "WebGPU", std::string_view(msg.data, msg.length));
    }
}

void on_uncaptured_error_cb(WGPUDevice const* /*device*/, WGPUErrorType /*type*/, WGPUStringView msg,
                            void* ud1, void* /*ud2*/) noexcept {
    if (auto* dev = static_cast<RhiDevice*>(ud1)) dev->note_uncaptured_error();
    if (msg.data && msg.length > 0) {
        log_message(LogLevel::Error, "WebGPU", std::string_view(msg.data, msg.length));
    }
}

std::string lowercase_str(std::string_view sv) noexcept {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    return out;
}

std::string info_field_string(const WGPUStringView& v) noexcept {
    if (!v.data || v.length == 0) return {};
    return std::string(v.data, v.length);
}

void query_adapter_caps(WGPUAdapter adapter, AdapterCapabilities& caps) noexcept {
    WGPULimits limits = WGPU_LIMITS_INIT;
    if (wgpuAdapterGetLimits(adapter, &limits) == WGPUStatus_Success) {
        caps.max_bind_groups = std::min<uint32_t>(4, limits.maxBindGroups);
        caps.max_texture_dimension_2d = limits.maxTextureDimension2D;
        caps.max_storage_buffer_binding_size = limits.maxStorageBufferBindingSize;
    }
    WGPUAdapterInfo info = WGPU_ADAPTER_INFO_INIT;
    if (wgpuAdapterGetInfo(adapter, &info) == WGPUStatus_Success) {
        const std::string vendor = info_field_string(info.vendor);
        const std::string architecture = info_field_string(info.architecture);
        const std::string device = info_field_string(info.device);
        const std::string description = info_field_string(info.description);
        if (!device.empty()) {
            caps.adapter_name = device;
        } else if (!description.empty()) {
            caps.adapter_name = description;
        } else if (!architecture.empty()) {
            caps.adapter_name = architecture;
        } else if (!vendor.empty()) {
            caps.adapter_name = vendor;
        }
        const std::string hay = lowercase_str(vendor + " " + architecture + " " + device + " " + description);
        const bool software_name = hay.find("swiftshader") != std::string::npos ||
                                   hay.find("llvmpipe") != std::string::npos ||
                                   hay.find("lavapipe") != std::string::npos ||
                                   hay.find("softpipe") != std::string::npos ||
                                   hay.find("software") != std::string::npos ||
                                   hay.find("basic render") != std::string::npos ||
                                   hay.find("warp") != std::string::npos;
        caps.software_adapter = (info.adapterType == WGPUAdapterType_CPU) || software_name;
        if (caps.software_adapter) {
            if (caps.adapter_name == "NullAdapter" || caps.adapter_name.empty()) caps.adapter_name = "Software";
            caps.recommended_tier = QualityTier::Low;
        } else if (info.adapterType == WGPUAdapterType_DiscreteGPU) {
            caps.recommended_tier = QualityTier::High;
        } else if (info.adapterType == WGPUAdapterType_IntegratedGPU) {
            caps.recommended_tier = QualityTier::Medium;
        } else {
            caps.recommended_tier = QualityTier::Medium;
        }
        wgpuAdapterInfoFreeMembers(info);
    }
    caps.supports_bc7 = wgpuAdapterHasFeature(adapter, WGPUFeatureName_TextureCompressionBC) != 0;
    caps.supports_etc2 = wgpuAdapterHasFeature(adapter, WGPUFeatureName_TextureCompressionETC2) != 0;
    caps.supports_astc = wgpuAdapterHasFeature(adapter, WGPUFeatureName_TextureCompressionASTC) != 0;
}

} // namespace

RhiDevice::RhiDevice(AdapterCapabilities caps) noexcept
    : caps_(caps), gpu_(std::make_unique<WebGpuBackend>()), gl2_(std::make_unique<WebGl2Backend>()) {}

RhiDevice::~RhiDevice() noexcept = default;

VoidResult RhiDevice::initialize_webgpu(const platform::NativeSurfaceDesc& surface_desc) noexcept {
    if (stats_.webgpu_active && gpu_->device) return {};

    gpu_->last_surface_desc = surface_desc;
    if (!gpu_->instance) {
        WGPUInstanceDescriptor idesc = WGPU_INSTANCE_DESCRIPTOR_INIT;
        gpu_->instance = wgpuCreateInstance(&idesc);
        if (!gpu_->instance) {
            return make_error(ErrorCode::InternalError, "wgpuCreateInstance failed");
        }
    }

    if (!gpu_->surface && surface_desc.kind != platform::NativeSurfaceDesc::Kind::None) {
        gpu_->surface = create_surface_from_desc(gpu_->instance, surface_desc);
    }

    gpu_->adapter_done = false;
    WGPURequestAdapterOptions aopts = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
    aopts.compatibleSurface = gpu_->surface;
    aopts.powerPreference = WGPUPowerPreference_HighPerformance;
    WGPURequestAdapterCallbackInfo acb = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
    acb.mode = WGPUCallbackMode_AllowSpontaneous;
    acb.callback = &on_adapter_callback;
    acb.userdata1 = gpu_.get();

    WGPUFuture afut = wgpuInstanceRequestAdapter(gpu_->instance, &aopts, acb);
#if MOONLITE_WEBGPU_WGPU_NATIVE
    (void)afut;
    while (!gpu_->adapter_done) {
        wgpuInstanceProcessEvents(gpu_->instance);
    }
#else
    WGPUFutureWaitInfo await{afut, 0};
    wgpuInstanceWaitAny(gpu_->instance, 1, &await, UINT64_MAX);
#endif
    if (!gpu_->adapter) {
        return make_error(ErrorCode::NotFound, "no WebGPU adapter available");
    }

    query_adapter_caps(gpu_->adapter, caps_);

    std::vector<WGPUFeatureName> req_features;
    if (caps_.supports_bc7) req_features.push_back(WGPUFeatureName_TextureCompressionBC);
    if (caps_.supports_etc2) req_features.push_back(WGPUFeatureName_TextureCompressionETC2);
    if (caps_.supports_astc) req_features.push_back(WGPUFeatureName_TextureCompressionASTC);

    gpu_->device_done = false;
    WGPUDeviceDescriptor ddesc = WGPU_DEVICE_DESCRIPTOR_INIT;
    ddesc.label = wgpu_str("MoonLiteDevice");
    ddesc.requiredFeatureCount = req_features.size();
    ddesc.requiredFeatures = req_features.empty() ? nullptr : req_features.data();
    ddesc.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
    ddesc.deviceLostCallbackInfo.callback = &on_device_lost_cb;
    ddesc.deviceLostCallbackInfo.userdata1 = gpu_.get();
    ddesc.uncapturedErrorCallbackInfo.callback = &on_uncaptured_error_cb;
    ddesc.uncapturedErrorCallbackInfo.userdata1 = this;

    WGPURequestDeviceCallbackInfo dcb = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
    dcb.mode = WGPUCallbackMode_AllowSpontaneous;
    dcb.callback = &on_device_callback;
    dcb.userdata1 = gpu_.get();

    WGPUFuture dfut = wgpuAdapterRequestDevice(gpu_->adapter, &ddesc, dcb);
#if MOONLITE_WEBGPU_WGPU_NATIVE
    (void)dfut;
    while (!gpu_->device_done) {
        wgpuInstanceProcessEvents(gpu_->instance);
    }
#else
    WGPUFutureWaitInfo dwait{dfut, 0};
    wgpuInstanceWaitAny(gpu_->instance, 1, &dwait, UINT64_MAX);
#endif
    if (!gpu_->device || !gpu_->queue) {
        return make_error(ErrorCode::InternalError, "wgpuAdapterRequestDevice failed");
    }

    caps_.backend = GraphicsBackend::WebGPU;
    stats_.webgpu_active = true;
    stats_.webgl2_active = false;
    stats_.active_backend = GraphicsBackend::WebGPU;
    log_message(LogLevel::Info, "WebGPU", caps_.adapter_name);

    // Upload any resources created prior to device init
    for (uint32_t i = 1; i < buffers_.size(); ++i) if (buffers_[i].alive) create_backend_buffer(i);
    for (uint32_t i = 1; i < textures_.size(); ++i) if (textures_[i].alive) create_backend_texture(i);
    for (uint32_t i = 1; i < samplers_.size(); ++i) if (samplers_[i].alive) create_backend_sampler(i);
    for (uint32_t i = 1; i < bgls_.size(); ++i) if (bgls_[i].alive) create_backend_bgl(i);
    for (uint32_t i = 1; i < bgs_.size(); ++i) if (bgs_[i].alive) create_backend_bg(i);
    for (uint32_t i = 1; i < pipelines_.size(); ++i) if (pipelines_[i].ready) create_backend_pipeline(i, true);

    return {};
}

void RhiDevice::register_async_init(TaskGraph& tg, const platform::NativeSurfaceDesc& surface,
                                    BackendPreference preference) noexcept {
    gpu_->last_surface_desc = surface;
    gpu_->fallback_to_webgl2 = false;

    if (preference == BackendPreference::WebGL2Only) {
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
        tg.add_task("WebGL2.Init", [this, surface]() -> Result<TaskState> {
            if (auto r = initialize_webgl2(surface); !r) return std::unexpected(r.error());
            return TaskState::Completed;
        });
#else
        tg.add_task("WebGL2.Init", []() -> Result<TaskState> {
            return make_error(ErrorCode::UnsupportedVersion, "WebGL2 backend not enabled");
        });
#endif
        return;
    }

    const TaskId t_inst = tg.add_task("WebGPU.CreateInstance", [this, surface, preference]() -> Result<TaskState> {
#if defined(__EMSCRIPTEN__)
        const int has_nav_gpu = EM_ASM_INT({
            return (typeof navigator !== 'undefined' && !!navigator.gpu) ? 1 : 0;
        });
        if (has_nav_gpu == 0) {
#if MOONLITE_HAS_WEBGL2
            if (preference == BackendPreference::Auto) {
                gpu_->fallback_to_webgl2 = true;
                return TaskState::Completed;
            }
#endif
            return make_error(ErrorCode::NotFound, "navigator.gpu unavailable");
        }
#else
        (void)preference;
#endif
        if (!gpu_->instance) {
            WGPUInstanceDescriptor idesc = WGPU_INSTANCE_DESCRIPTOR_INIT;
            gpu_->instance = wgpuCreateInstance(&idesc);
            if (!gpu_->instance) return make_error(ErrorCode::InternalError, "wgpuCreateInstance failed");
        }
        gpu_->adapter_done = false;
        WGPURequestAdapterOptions aopts = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
        aopts.compatibleSurface = nullptr;
        aopts.powerPreference = WGPUPowerPreference_HighPerformance;
        WGPURequestAdapterCallbackInfo acb = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
        acb.mode = WGPUCallbackMode_AllowSpontaneous;
        acb.callback = &on_adapter_callback;
        acb.userdata1 = gpu_.get();
        wgpuInstanceRequestAdapter(gpu_->instance, &aopts, acb);
        return TaskState::Completed;
    });

    const TaskId t_adapter = tg.add_task("WebGPU.PollAdapter", [this, surface, preference]() -> Result<TaskState> {
        if (gpu_->fallback_to_webgl2) return TaskState::Completed;
        wgpuInstanceProcessEvents(gpu_->instance);
        if (!gpu_->adapter_done) return TaskState::Running;
        if (!gpu_->adapter) {
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
            if (preference == BackendPreference::Auto) {
                log_message(LogLevel::Info, "RHI", "WebGPU adapter unavailable; falling back to WebGL2");
                gpu_->fallback_to_webgl2 = true;
                return TaskState::Completed;
            }
#else
            (void)surface;
            (void)preference;
#endif
            return make_error(ErrorCode::NotFound, "WebGPU adapter unavailable");
        }
        if (!gpu_->surface && surface.kind != platform::NativeSurfaceDesc::Kind::None) {
            gpu_->surface = create_surface_from_desc(gpu_->instance, surface);
        }
        query_adapter_caps(gpu_->adapter, caps_);

        std::vector<WGPUFeatureName> req_features;
        if (caps_.supports_bc7) req_features.push_back(WGPUFeatureName_TextureCompressionBC);
        if (caps_.supports_etc2) req_features.push_back(WGPUFeatureName_TextureCompressionETC2);
        if (caps_.supports_astc) req_features.push_back(WGPUFeatureName_TextureCompressionASTC);

        gpu_->device_done = false;
        WGPUDeviceDescriptor ddesc = WGPU_DEVICE_DESCRIPTOR_INIT;
        ddesc.label = wgpu_str("MoonLiteDevice");
        ddesc.requiredFeatureCount = req_features.size();
        ddesc.requiredFeatures = req_features.empty() ? nullptr : req_features.data();
        ddesc.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
        ddesc.deviceLostCallbackInfo.callback = &on_device_lost_cb;
        ddesc.deviceLostCallbackInfo.userdata1 = gpu_.get();
        ddesc.uncapturedErrorCallbackInfo.callback = &on_uncaptured_error_cb;
        ddesc.uncapturedErrorCallbackInfo.userdata1 = this;

        WGPURequestDeviceCallbackInfo dcb = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
        dcb.mode = WGPUCallbackMode_AllowSpontaneous;
        dcb.callback = &on_device_callback;
        dcb.userdata1 = gpu_.get();
        wgpuAdapterRequestDevice(gpu_->adapter, &ddesc, dcb);
        return TaskState::Completed;
    }, {t_inst});

    tg.add_task("WebGPU.PollDevice", [this, surface, preference]() -> Result<TaskState> {
        if (gpu_->fallback_to_webgl2) {
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
            if (auto r = initialize_webgl2(surface); !r) {
                log_message(LogLevel::Error, "WebGL2", r.error().message);
                return std::unexpected(r.error());
            }
            return TaskState::Completed;
#else
            return make_error(ErrorCode::UnsupportedVersion, "WebGL2 fallback not enabled");
#endif
        }
        wgpuInstanceProcessEvents(gpu_->instance);
        if (!gpu_->device_done) return TaskState::Running;
        if (!gpu_->device) {
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
            if (preference == BackendPreference::Auto) {
                if (gpu_->adapter) { wgpuAdapterRelease(gpu_->adapter); gpu_->adapter = nullptr; }
                if (gpu_->surface) { wgpuSurfaceRelease(gpu_->surface); gpu_->surface = nullptr; }
                if (auto r = initialize_webgl2(surface); !r) return std::unexpected(r.error());
                return TaskState::Completed;
            }
#else
            (void)surface;
            (void)preference;
#endif
            return make_error(ErrorCode::InternalError, "WebGPU device request failed");
        }
        caps_.backend = GraphicsBackend::WebGPU;
        stats_.webgpu_active = true;
        stats_.webgl2_active = false;
        stats_.active_backend = GraphicsBackend::WebGPU;
        for (uint32_t i = 1; i < buffers_.size(); ++i) if (buffers_[i].alive) create_backend_buffer(i);
        for (uint32_t i = 1; i < textures_.size(); ++i) if (textures_[i].alive) create_backend_texture(i);
        for (uint32_t i = 1; i < samplers_.size(); ++i) if (samplers_[i].alive) create_backend_sampler(i);
        for (uint32_t i = 1; i < bgls_.size(); ++i) if (bgls_[i].alive) create_backend_bgl(i);
        for (uint32_t i = 1; i < bgs_.size(); ++i) if (bgs_[i].alive) create_backend_bg(i);
        for (uint32_t i = 1; i < pipelines_.size(); ++i) if (pipelines_[i].ready) create_backend_pipeline(i, true);
        return TaskState::Completed;
    }, {t_adapter});
}

VoidResult RhiDevice::configure_surface(uint32_t width, uint32_t height) noexcept {
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (stats_.webgl2_active && gl2_) {
        return gl2_->configure_surface(caps_, width, height);
    }
#endif
    if (!gpu_->device || !gpu_->surface || width == 0 || height == 0) {
        return make_error(ErrorCode::InvalidArgument, "surface or device missing");
    }
    WGPUSurfaceCapabilities scaps = WGPU_SURFACE_CAPABILITIES_INIT;
    if (wgpuSurfaceGetCapabilities(gpu_->surface, gpu_->adapter, &scaps) == WGPUStatus_Success) {
        if (scaps.formatCount > 0) {
            gpu_->surface_format = scaps.formats[0];
            for (size_t i = 0; i < scaps.formatCount; ++i) {
                const auto f = scaps.formats[i];
                if (f == WGPUTextureFormat_RGBA8Unorm || f == WGPUTextureFormat_BGRA8Unorm) {
                    gpu_->surface_format = f;
                    break;
                }
            }
            gpu_->app_surface_format = from_wgpu_format(gpu_->surface_format);
        }
        wgpuSurfaceCapabilitiesFreeMembers(scaps);
    }

    WGPUSurfaceConfiguration cfg = WGPU_SURFACE_CONFIGURATION_INIT;
    cfg.device = gpu_->device;
    cfg.format = gpu_->surface_format;
    cfg.usage = WGPUTextureUsage_RenderAttachment;
    uint32_t surface_w = width;
    uint32_t surface_h = height;
    if (caps_.is_software_adapter()) {
        // The final tonemap + UI pass runs at the swapchain resolution; shrink it on CPU
        // rasterizers and let the browser upscale the canvas.
        surface_w = std::max(1u, (width + 1u) / 2u);
        surface_h = std::max(1u, (height + 1u) / 2u);
    }
    cfg.width = surface_w;
    cfg.height = surface_h;
    cfg.presentMode = WGPUPresentMode_Fifo;
    wgpuSurfaceConfigure(gpu_->surface, &cfg);
    gpu_->surface_configured = true;
    return {};
}

void RhiDevice::shutdown_webgpu() noexcept {
    gpu_->release_device_objects();
    if (gpu_->queue) { wgpuQueueRelease(gpu_->queue); gpu_->queue = nullptr; }
    if (gpu_->device) { wgpuDeviceRelease(gpu_->device); gpu_->device = nullptr; }
    if (gpu_->adapter) { wgpuAdapterRelease(gpu_->adapter); gpu_->adapter = nullptr; }
    if (gpu_->surface) { wgpuSurfaceRelease(gpu_->surface); gpu_->surface = nullptr; }
    stats_.webgpu_active = false;
    if (!stats_.webgl2_active) stats_.active_backend = GraphicsBackend::None;
}

bool RhiDevice::has_webgpu_device() const noexcept {
    return stats_.webgpu_active && gpu_->device != nullptr;
}

TextureFormat RhiDevice::surface_format() const noexcept {
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (stats_.webgl2_active) return TextureFormat::RGBA8Unorm;
#endif
#if MOONLITE_HAS_WEBGPU
    return gpu_->app_surface_format;
#else
    return TextureFormat::BGRA8Unorm;
#endif
}

void RhiDevice::create_backend_buffer(uint32_t idx) noexcept {
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (stats_.webgl2_active && gl2_) {
        gl2_->create_buffer(idx, buffers_[idx].desc);
        return;
    }
#endif
    if (gpu_->buffers.size() <= idx) gpu_->buffers.resize(idx + 1, nullptr);
    if (!gpu_->device) return;
    if (gpu_->buffers[idx]) {
        wgpuBufferDestroy(gpu_->buffers[idx]);
        wgpuBufferRelease(gpu_->buffers[idx]);
        gpu_->buffers[idx] = nullptr;
    }
    auto& desc = buffers_[idx].desc;
    const uint64_t aligned_size = std::max<uint64_t>(4, (desc.size + 3ULL) & ~3ULL);
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.label = wgpu_str(desc.label);
    bd.size = aligned_size;
    bd.usage = to_wgpu_buffer_usage(desc.usage) | WGPUBufferUsage_CopyDst;
    gpu_->buffers[idx] = wgpuDeviceCreateBuffer(gpu_->device, &bd);
    if (gpu_->buffers[idx] && !desc.initial_data.empty()) {
        const size_t n = std::min<size_t>(desc.initial_data.size(), static_cast<size_t>(aligned_size));
        wgpuQueueWriteBuffer(gpu_->queue, gpu_->buffers[idx], 0, desc.initial_data.data(), n);
        if (!desc.retain_cpu_copy) {
            desc.initial_data.clear();
            desc.initial_data.shrink_to_fit();
        }
    }
}

void RhiDevice::create_backend_texture(uint32_t idx) noexcept {
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (stats_.webgl2_active && gl2_) {
        gl2_->create_texture(idx, caps_, textures_[idx].desc, textures_[idx].pending_writes);
        return;
    }
#endif
    if (gpu_->textures.size() <= idx) {
        gpu_->textures.resize(idx + 1, nullptr);
        gpu_->texture_views.resize(idx + 1, nullptr);
    }
    if (!gpu_->device) return;
    if (gpu_->texture_views[idx]) { wgpuTextureViewRelease(gpu_->texture_views[idx]); gpu_->texture_views[idx] = nullptr; }
    if (gpu_->textures[idx]) { wgpuTextureDestroy(gpu_->textures[idx]); wgpuTextureRelease(gpu_->textures[idx]); gpu_->textures[idx] = nullptr; }

    const auto& desc = textures_[idx].desc;
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.label = wgpu_str(desc.label);
    td.dimension = WGPUTextureDimension_2D;
    td.size = {std::max(1u, desc.width), std::max(1u, desc.height), 1};
    td.mipLevelCount = std::max(1u, desc.mip_levels);
    td.sampleCount = std::max(1u, desc.sample_count);
    td.format = to_wgpu_format(desc.format);
    const bool is_compressed = (desc.format == TextureFormat::BC7RGBAUnorm ||
                                desc.format == TextureFormat::ETC2RGBA8Unorm ||
                                desc.format == TextureFormat::ASTC4x4Unorm);
    const bool is_depth = (desc.format == TextureFormat::Depth32Float);
    td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst | WGPUTextureUsage_CopySrc;
    if (desc.render_attachment && !is_compressed) td.usage |= WGPUTextureUsage_RenderAttachment;
    if (desc.storage_binding && !is_compressed && !is_depth) td.usage |= WGPUTextureUsage_StorageBinding;

    gpu_->textures[idx] = wgpuDeviceCreateTexture(gpu_->device, &td);
    if (gpu_->textures[idx]) {
        gpu_->texture_views[idx] = wgpuTextureCreateView(gpu_->textures[idx], nullptr);
        if (gpu_->queue && !textures_[idx].pending_writes.empty()) {
            for (const auto& w : textures_[idx].pending_writes) {
                WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
                dst.texture = gpu_->textures[idx];
                dst.mipLevel = w.mip_level;
                WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
                layout.bytesPerRow = w.bytes_per_row ? w.bytes_per_row : (w.width * 4);
                layout.rowsPerImage = w.rows_per_image ? w.rows_per_image : w.height;
                WGPUExtent3D extent{w.width, w.height, 1};
                wgpuQueueWriteTexture(gpu_->queue, &dst, w.rgba.data(), w.rgba.size(), &layout, &extent);
            }
            textures_[idx].pending_writes.clear();
        }
    }
}

void RhiDevice::create_backend_sampler(uint32_t idx) noexcept {
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (stats_.webgl2_active && gl2_) {
        gl2_->create_sampler(idx, samplers_[idx].desc);
        return;
    }
#endif
    if (gpu_->samplers.size() <= idx) gpu_->samplers.resize(idx + 1, nullptr);
    if (!gpu_->device) return;
    if (gpu_->samplers[idx]) { wgpuSamplerRelease(gpu_->samplers[idx]); gpu_->samplers[idx] = nullptr; }
    const auto& sdesc = samplers_[idx].desc;
    WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
    sd.label = wgpu_str(sdesc.label);
    sd.magFilter = sdesc.linear ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
    sd.minFilter = sdesc.linear ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
    sd.mipmapFilter = sdesc.linear ? WGPUMipmapFilterMode_Linear : WGPUMipmapFilterMode_Nearest;
    const WGPUAddressMode am = sdesc.clamp_to_edge ? WGPUAddressMode_ClampToEdge : WGPUAddressMode_Repeat;
    sd.addressModeU = am;
    sd.addressModeV = am;
    sd.addressModeW = am;
    sd.maxAnisotropy = 1;
    if (sdesc.comparison) {
        sd.compare = WGPUCompareFunction_LessEqual;
    }
    gpu_->samplers[idx] = wgpuDeviceCreateSampler(gpu_->device, &sd);
}

void RhiDevice::create_backend_bgl(uint32_t idx) noexcept {
    if (gpu_->bgls.size() <= idx) gpu_->bgls.resize(idx + 1, nullptr);
    if (!gpu_->device) return;
    if (gpu_->bgls[idx]) { wgpuBindGroupLayoutRelease(gpu_->bgls[idx]); gpu_->bgls[idx] = nullptr; }

    const auto& desc = bgls_[idx].desc;
    std::vector<WGPUBindGroupLayoutEntry> entries;
    entries.reserve(desc.entries.size());
    for (const auto& e : desc.entries) {
        WGPUBindGroupLayoutEntry we = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
        we.binding = e.binding;
        we.visibility = to_wgpu_visibility(e.visibility);
        switch (e.kind) {
        case BindingKind::UniformBuffer:
            we.buffer.type = WGPUBufferBindingType_Uniform;
            we.buffer.minBindingSize = e.min_binding_size;
            break;
        case BindingKind::StorageBuffer:
            we.buffer.type = WGPUBufferBindingType_Storage;
            we.buffer.minBindingSize = e.min_binding_size;
            break;
        case BindingKind::ReadOnlyStorageBuffer:
            we.buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
            we.buffer.minBindingSize = e.min_binding_size;
            break;
        case BindingKind::Sampler:
            we.sampler.type = WGPUSamplerBindingType_Filtering;
            break;
        case BindingKind::ComparisonSampler:
            we.sampler.type = WGPUSamplerBindingType_Comparison;
            break;
        case BindingKind::Texture2D:
            we.texture.sampleType = WGPUTextureSampleType_Float;
            we.texture.viewDimension = WGPUTextureViewDimension_2D;
            break;
        case BindingKind::Texture2DDepth:
            we.texture.sampleType = WGPUTextureSampleType_Depth;
            we.texture.viewDimension = WGPUTextureViewDimension_2D;
            break;
        case BindingKind::Texture2DUint:
            we.texture.sampleType = WGPUTextureSampleType_Uint;
            we.texture.viewDimension = WGPUTextureViewDimension_2D;
            break;
        case BindingKind::Texture2DUnfilterableFloat:
            we.texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
            we.texture.viewDimension = WGPUTextureViewDimension_2D;
            break;
        }
        entries.push_back(we);
    }

    WGPUBindGroupLayoutDescriptor bld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bld.label = wgpu_str(desc.label);
    bld.entryCount = entries.size();
    bld.entries = entries.data();
    gpu_->bgls[idx] = wgpuDeviceCreateBindGroupLayout(gpu_->device, &bld);
}

void RhiDevice::create_backend_bg(uint32_t idx) noexcept {
    if (gpu_->bgs.size() <= idx) gpu_->bgs.resize(idx + 1, nullptr);
    if (!gpu_->device) return;
    if (gpu_->bgs[idx]) { wgpuBindGroupRelease(gpu_->bgs[idx]); gpu_->bgs[idx] = nullptr; }

    const auto& desc = bgs_[idx].desc;
    if (desc.layout.id == 0 || desc.layout.id >= gpu_->bgls.size() || !gpu_->bgls[desc.layout.id]) return;

    std::vector<WGPUBindGroupEntry> entries;
    entries.reserve(desc.entries.size());
    for (const auto& e : desc.entries) {
        WGPUBindGroupEntry we = WGPU_BIND_GROUP_ENTRY_INIT;
        we.binding = e.binding;
        if (e.buffer && e.buffer.id < gpu_->buffers.size() && gpu_->buffers[e.buffer.id]) {
            we.buffer = gpu_->buffers[e.buffer.id];
            we.offset = e.offset;
            we.size = (e.size == 0) ? WGPU_WHOLE_SIZE : e.size;
        } else if (e.texture && e.texture.id < gpu_->texture_views.size() && gpu_->texture_views[e.texture.id]) {
            we.textureView = gpu_->texture_views[e.texture.id];
        } else if (e.sampler && e.sampler.id < gpu_->samplers.size() && gpu_->samplers[e.sampler.id]) {
            we.sampler = gpu_->samplers[e.sampler.id];
        }
        entries.push_back(we);
    }

    WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd.label = wgpu_str(desc.label);
    bgd.layout = gpu_->bgls[desc.layout.id];
    bgd.entryCount = entries.size();
    bgd.entries = entries.data();
    gpu_->bgs[idx] = wgpuDeviceCreateBindGroup(gpu_->device, &bgd);
}

void RhiDevice::create_backend_pipeline(uint32_t idx, bool wait_ready) noexcept {
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (stats_.webgl2_active && gl2_) {
        bool ready = false;
        gl2_->create_pipeline(idx, pipelines_[idx].desc, ready, *this);
        pipelines_[idx].ready = ready;
        return;
    }
#endif
#if defined(__EMSCRIPTEN__) && MOONLITE_WEBGPU_EMDAWN
    // Dawn's Emscripten callbacks are driven by JS promises. A blocking spin
    // would prevent the promise from resolving, so always stay asynchronous.
    wait_ready = false;
#endif
    if (gpu_->render_pipes.size() <= idx) {
        gpu_->render_pipes.resize(idx + 1, nullptr);
        gpu_->compute_pipes.resize(idx + 1, nullptr);
    }
    if (!gpu_->device) {
        pipelines_[idx].ready = true; // Null-backend ready
        return;
    }
    if (gpu_->render_pipes[idx]) { wgpuRenderPipelineRelease(gpu_->render_pipes[idx]); gpu_->render_pipes[idx] = nullptr; }
    if (gpu_->compute_pipes[idx]) { wgpuComputePipelineRelease(gpu_->compute_pipes[idx]); gpu_->compute_pipes[idx] = nullptr; }

    const auto& desc = pipelines_[idx].desc;
    if (desc.wgsl_source.empty()) {
        pipelines_[idx].ready = true;
        return;
    }

    WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = wgpu_str(desc.wgsl_source);
    WGPUShaderModuleDescriptor smd = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    smd.label = wgpu_str(desc.label);
    smd.nextInChain = &wgsl.chain;
    WGPUShaderModule sm = wgpuDeviceCreateShaderModule(gpu_->device, &smd);
    if (!sm) return;

    std::vector<WGPUBindGroupLayout> layouts;
    for (RhiBindGroupLayoutHandle lh : desc.bind_group_layouts) {
        if (lh && lh.id < gpu_->bgls.size() && gpu_->bgls[lh.id]) {
            layouts.push_back(gpu_->bgls[lh.id]);
        }
    }
    WGPUPipelineLayout pl = nullptr;
    if (!layouts.empty()) {
        WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        pld.bindGroupLayoutCount = layouts.size();
        pld.bindGroupLayouts = layouts.data();
        pl = wgpuDeviceCreatePipelineLayout(gpu_->device, &pld);
    }

    struct AsyncPipeCtx {
        RhiDevice* dev;
        RhiDevice::WebGpuBackend* gpu;
        std::shared_ptr<bool> token;
        uint32_t slot_idx;
        bool done{false};
    };

    pipelines_[idx].ready = false;
    ++stats_.pending_async_pipelines;

    if (desc.is_compute) {
        WGPUComputePipelineDescriptor cpd = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
        cpd.label = wgpu_str(desc.label);
        cpd.layout = pl;
        cpd.compute.module = sm;
        cpd.compute.entryPoint = wgpu_str(desc.cs_entry);

#if MOONLITE_WEBGPU_WGPU_NATIVE
        (void)wait_ready;
        gpu_->compute_pipes[idx] = wgpuDeviceCreateComputePipeline(gpu_->device, &cpd);
        pipelines_[idx].ready = (gpu_->compute_pipes[idx] != nullptr);
        if (stats_.pending_async_pipelines > 0) --stats_.pending_async_pipelines;
#else
        auto* ctx = new AsyncPipeCtx{this, gpu_.get(), gpu_->lifetime_token, idx, false};
        WGPUCreateComputePipelineAsyncCallbackInfo cb = WGPU_CREATE_COMPUTE_PIPELINE_ASYNC_CALLBACK_INFO_INIT;
        cb.mode = WGPUCallbackMode_AllowSpontaneous;
        cb.userdata1 = ctx;
        cb.callback = [](WGPUCreatePipelineAsyncStatus status, WGPUComputePipeline pipe, WGPUStringView msg,
                         void* ud1, void*) {
            auto* c = static_cast<AsyncPipeCtx*>(ud1);
            if (*c->token && c->slot_idx < c->dev->pipelines_.size()) {
                if (status == WGPUCreatePipelineAsyncStatus_Success && pipe) {
                    if (c->slot_idx >= c->gpu->compute_pipes.size()) {
                        c->gpu->compute_pipes.resize(c->slot_idx + 1, nullptr);
                    }
                    c->gpu->compute_pipes[c->slot_idx] = pipe;
                    c->dev->pipelines_[c->slot_idx].ready = true;
                } else if (msg.data && msg.length > 0) {
                    log_message(LogLevel::Error, "WebGPU", std::string_view(msg.data, msg.length));
                }
                if (c->dev->stats_.pending_async_pipelines > 0) --c->dev->stats_.pending_async_pipelines;
            } else if (pipe) {
                wgpuComputePipelineRelease(pipe);
            }
            c->done = true;
            delete c;
        };
        if (wait_ready) {
            bool local_done = false;
            struct SyncWrap { AsyncPipeCtx inner; bool* done_ptr; };
            delete ctx;
            auto* sw = new SyncWrap{{this, gpu_.get(), gpu_->lifetime_token, idx, false}, &local_done};
            cb.userdata1 = sw;
            cb.callback = [](WGPUCreatePipelineAsyncStatus status, WGPUComputePipeline pipe, WGPUStringView msg,
                             void* ud1, void*) {
                auto* w = static_cast<SyncWrap*>(ud1);
                if (*w->inner.token && w->inner.slot_idx < w->inner.dev->pipelines_.size()) {
                    if (status == WGPUCreatePipelineAsyncStatus_Success && pipe) {
                        if (w->inner.slot_idx >= w->inner.gpu->compute_pipes.size()) {
                            w->inner.gpu->compute_pipes.resize(w->inner.slot_idx + 1, nullptr);
                        }
                        w->inner.gpu->compute_pipes[w->inner.slot_idx] = pipe;
                        w->inner.dev->pipelines_[w->inner.slot_idx].ready = true;
                    } else if (msg.data && msg.length > 0) {
                        log_message(LogLevel::Error, "WebGPU", std::string_view(msg.data, msg.length));
                    }
                    if (w->inner.dev->stats_.pending_async_pipelines > 0) --w->inner.dev->stats_.pending_async_pipelines;
                } else if (pipe) {
                    wgpuComputePipelineRelease(pipe);
                }
                *w->done_ptr = true;
                delete w;
            };
            wgpuDeviceCreateComputePipelineAsync(gpu_->device, &cpd, cb);
            while (!local_done) {
                wgpuInstanceProcessEvents(gpu_->instance);
            }
        } else {
            wgpuDeviceCreateComputePipelineAsync(gpu_->device, &cpd, cb);
        }
#endif
    } else {
        std::vector<std::vector<WGPUVertexAttribute>> attr_storage(desc.vertex_layouts.size());
        std::vector<WGPUVertexBufferLayout> vbl;
        vbl.reserve(desc.vertex_layouts.size());
        for (size_t i = 0; i < desc.vertex_layouts.size(); ++i) {
            for (const auto& a : desc.vertex_layouts[i].attributes) {
                WGPUVertexAttribute wa = WGPU_VERTEX_ATTRIBUTE_INIT;
                wa.format = to_wgpu_vertex_fmt(a.format);
                wa.offset = a.offset;
                wa.shaderLocation = a.shader_location;
                attr_storage[i].push_back(wa);
            }
            WGPUVertexBufferLayout wl = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
            wl.stepMode = WGPUVertexStepMode_Vertex;
            wl.arrayStride = desc.vertex_layouts[i].array_stride;
            wl.attributeCount = attr_storage[i].size();
            wl.attributes = attr_storage[i].data();
            vbl.push_back(wl);
        }

        WGPUBlendState blend = WGPU_BLEND_STATE_INIT;
        blend.color.operation = WGPUBlendOperation_Add;
        blend.color.srcFactor = WGPUBlendFactor_SrcAlpha;
        blend.color.dstFactor = desc.additive_blend ? WGPUBlendFactor_One : WGPUBlendFactor_OneMinusSrcAlpha;
        blend.alpha.operation = WGPUBlendOperation_Add;
        blend.alpha.srcFactor = WGPUBlendFactor_One;
        blend.alpha.dstFactor = desc.additive_blend ? WGPUBlendFactor_One : WGPUBlendFactor_OneMinusSrcAlpha;

        WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
        target.format = to_wgpu_format(desc.color_format);
        target.writeMask = WGPUColorWriteMask_All;
        if (desc.alpha_blend || desc.additive_blend) {
            target.blend = &blend;
        }

        WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
        frag.module = sm;
        frag.entryPoint = wgpu_str(desc.fs_entry);
        frag.targetCount = desc.depth_only ? 0 : 1;
        frag.targets = desc.depth_only ? nullptr : &target;

        WGPUDepthStencilState dss = WGPU_DEPTH_STENCIL_STATE_INIT;
        dss.format = to_wgpu_format(desc.depth_format);
        dss.depthWriteEnabled = desc.depth_write ? WGPUOptionalBool_True : WGPUOptionalBool_False;
        // Depth test must be LessEqual even for read-only (depth_write=false) passes such as the
        // Forward+ PBR pass that runs after a depth prepass: the fragment depth is bit-identical
        // to the prepass value on several WebGPU implementations, and a strict Less test would
        // reject every fragment.
        dss.depthCompare = WGPUCompareFunction_LessEqual;

        WGPURenderPipelineDescriptor rpd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        rpd.label = wgpu_str(desc.label);
        rpd.layout = pl;
        rpd.vertex.module = sm;
        rpd.vertex.entryPoint = wgpu_str(desc.vs_entry);
        rpd.vertex.bufferCount = vbl.size();
        rpd.vertex.buffers = vbl.data();
        rpd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        rpd.primitive.cullMode = desc.cull_front ? WGPUCullMode_Front
                                                 : (desc.cull_back ? WGPUCullMode_Back : WGPUCullMode_None);
        rpd.primitive.frontFace = WGPUFrontFace_CCW;
        rpd.multisample.count = 1;
        rpd.multisample.mask = 0xFFFFFFFFu;
        if (!desc.depth_only) {
            rpd.fragment = &frag;
        }
        if (desc.has_depth || desc.depth_only) {
            rpd.depthStencil = &dss;
        }

#if MOONLITE_WEBGPU_WGPU_NATIVE
        (void)wait_ready;
        gpu_->render_pipes[idx] = wgpuDeviceCreateRenderPipeline(gpu_->device, &rpd);
        pipelines_[idx].ready = (gpu_->render_pipes[idx] != nullptr);
        if (stats_.pending_async_pipelines > 0) --stats_.pending_async_pipelines;
#else
        if (wait_ready) {
            bool local_done = false;
            struct SyncWrap { RhiDevice* dev; RhiDevice::WebGpuBackend* gpu; std::shared_ptr<bool> token; uint32_t slot_idx; bool* done_ptr; };
            auto* sw = new SyncWrap{this, gpu_.get(), gpu_->lifetime_token, idx, &local_done};
            WGPUCreateRenderPipelineAsyncCallbackInfo cb = WGPU_CREATE_RENDER_PIPELINE_ASYNC_CALLBACK_INFO_INIT;
            cb.mode = WGPUCallbackMode_AllowSpontaneous;
            cb.userdata1 = sw;
            cb.callback = [](WGPUCreatePipelineAsyncStatus status, WGPURenderPipeline pipe, WGPUStringView msg,
                             void* ud1, void*) {
                auto* w = static_cast<SyncWrap*>(ud1);
                if (*w->token && w->slot_idx < w->dev->pipelines_.size()) {
                    if (status == WGPUCreatePipelineAsyncStatus_Success && pipe) {
                        if (w->slot_idx >= w->gpu->render_pipes.size()) {
                            w->gpu->render_pipes.resize(w->slot_idx + 1, nullptr);
                        }
                        w->gpu->render_pipes[w->slot_idx] = pipe;
                        w->dev->pipelines_[w->slot_idx].ready = true;
                    } else if (msg.data && msg.length > 0) {
                        log_message(LogLevel::Error, "WebGPU", std::string_view(msg.data, msg.length));
                    }
                    if (w->dev->stats_.pending_async_pipelines > 0) --w->dev->stats_.pending_async_pipelines;
                } else if (pipe) {
                    wgpuRenderPipelineRelease(pipe);
                }
                *w->done_ptr = true;
                delete w;
            };
            wgpuDeviceCreateRenderPipelineAsync(gpu_->device, &rpd, cb);
            while (!local_done) {
                wgpuInstanceProcessEvents(gpu_->instance);
            }
        } else {
            auto* ctx = new AsyncPipeCtx{this, gpu_.get(), gpu_->lifetime_token, idx, false};
            WGPUCreateRenderPipelineAsyncCallbackInfo cb = WGPU_CREATE_RENDER_PIPELINE_ASYNC_CALLBACK_INFO_INIT;
            cb.mode = WGPUCallbackMode_AllowSpontaneous;
            cb.userdata1 = ctx;
            cb.callback = [](WGPUCreatePipelineAsyncStatus status, WGPURenderPipeline pipe, WGPUStringView msg,
                             void* ud1, void*) {
                auto* c = static_cast<AsyncPipeCtx*>(ud1);
                if (*c->token && c->slot_idx < c->dev->pipelines_.size()) {
                    if (status == WGPUCreatePipelineAsyncStatus_Success && pipe) {
                        if (c->slot_idx >= c->gpu->render_pipes.size()) {
                            c->gpu->render_pipes.resize(c->slot_idx + 1, nullptr);
                        }
                        c->gpu->render_pipes[c->slot_idx] = pipe;
                        c->dev->pipelines_[c->slot_idx].ready = true;
                    } else if (msg.data && msg.length > 0) {
                        log_message(LogLevel::Error, "WebGPU", std::string_view(msg.data, msg.length));
                    }
                    if (c->dev->stats_.pending_async_pipelines > 0) --c->dev->stats_.pending_async_pipelines;
                } else if (pipe) {
                    wgpuRenderPipelineRelease(pipe);
                }
                delete c;
            };
            wgpuDeviceCreateRenderPipelineAsync(gpu_->device, &rpd, cb);
        }
#endif
    }

    if (pl) wgpuPipelineLayoutRelease(pl);
    wgpuShaderModuleRelease(sm);
}

#else
struct RhiDevice::WebGpuBackend {};
RhiDevice::RhiDevice(AdapterCapabilities caps) noexcept
    : caps_(caps), gl2_(std::make_unique<WebGl2Backend>()) {}
RhiDevice::~RhiDevice() noexcept = default;
VoidResult RhiDevice::initialize_webgpu(const platform::NativeSurfaceDesc&) noexcept { return {}; }
void RhiDevice::register_async_init(TaskGraph& tg, const platform::NativeSurfaceDesc& surface,
                                    BackendPreference preference) noexcept {
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (preference != BackendPreference::WebGPUOnly) {
        tg.add_task("WebGL2.Init", [this, surface]() -> Result<TaskState> {
            if (auto r = initialize_webgl2(surface); !r) return std::unexpected(r.error());
            return TaskState::Completed;
        });
    }
#else
    (void)tg;
    (void)surface;
    (void)preference;
#endif
}
VoidResult RhiDevice::configure_surface(uint32_t w, uint32_t h) noexcept {
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (stats_.webgl2_active && gl2_) return gl2_->configure_surface(caps_, w, h);
#else
    (void)w;
    (void)h;
#endif
    return {};
}
void RhiDevice::shutdown_webgpu() noexcept {}
bool RhiDevice::has_webgpu_device() const noexcept { return false; }
TextureFormat RhiDevice::surface_format() const noexcept {
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (stats_.webgl2_active) return TextureFormat::RGBA8Unorm;
#endif
    return TextureFormat::BGRA8Unorm;
}
void RhiDevice::create_backend_buffer(uint32_t idx) noexcept {
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (stats_.webgl2_active && gl2_) gl2_->create_buffer(idx, buffers_[idx].desc);
#else
    (void)idx;
#endif
}
void RhiDevice::create_backend_texture(uint32_t idx) noexcept {
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (stats_.webgl2_active && gl2_) gl2_->create_texture(idx, caps_, textures_[idx].desc, textures_[idx].pending_writes);
#else
    (void)idx;
#endif
}
void RhiDevice::create_backend_sampler(uint32_t idx) noexcept {
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (stats_.webgl2_active && gl2_) gl2_->create_sampler(idx, samplers_[idx].desc);
#else
    (void)idx;
#endif
}
void RhiDevice::create_backend_bgl(uint32_t) noexcept {}
void RhiDevice::create_backend_bg(uint32_t) noexcept {}
void RhiDevice::create_backend_pipeline(uint32_t idx, bool) noexcept {
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (stats_.webgl2_active && gl2_) {
        bool ready = false;
        gl2_->create_pipeline(idx, pipelines_[idx].desc, ready, *this);
        pipelines_[idx].ready = ready;
        return;
    }
#endif
    if (idx < pipelines_.size()) pipelines_[idx].ready = true;
}
#endif

RhiBufferHandle RhiDevice::create_buffer(BufferDesc desc) noexcept {
    uint32_t id = 0;
    if (!free_buffers_.empty()) {
        id = free_buffers_.back();
        free_buffers_.pop_back();
        buffers_[id] = BufferSlot{std::move(desc), true, stats_.device_generation, 0};
    } else {
        id = static_cast<uint32_t>(buffers_.size());
        buffers_.push_back(BufferSlot{std::move(desc), true, stats_.device_generation, 0});
    }
    ++stats_.live_buffers;
    create_backend_buffer(id);
    return RhiBufferHandle{id};
}

RhiTextureHandle RhiDevice::create_texture(TextureDesc desc) noexcept {
    uint32_t id = 0;
    if (!free_textures_.empty()) {
        id = free_textures_.back();
        free_textures_.pop_back();
        textures_[id] = TextureSlot{std::move(desc), true, stats_.device_generation, 0, {}};
    } else {
        id = static_cast<uint32_t>(textures_.size());
        textures_.push_back(TextureSlot{std::move(desc), true, stats_.device_generation, 0, {}});
    }
    ++stats_.live_textures;
    create_backend_texture(id);
    return RhiTextureHandle{id};
}

RhiSamplerHandle RhiDevice::create_sampler(SamplerDesc desc) noexcept {
    const uint32_t id = static_cast<uint32_t>(samplers_.size());
    samplers_.push_back(SamplerSlot{std::move(desc), true, stats_.device_generation});
    create_backend_sampler(id);
    return RhiSamplerHandle{id};
}

RhiBindGroupLayoutHandle RhiDevice::create_bind_group_layout(BindGroupLayoutDesc desc) noexcept {
    const uint32_t id = static_cast<uint32_t>(bgls_.size());
    bgls_.push_back(BindGroupLayoutSlot{std::move(desc), true, stats_.device_generation});
    create_backend_bgl(id);
    return RhiBindGroupLayoutHandle{id};
}

RhiBindGroupHandle RhiDevice::create_bind_group(BindGroupDesc desc) noexcept {
    uint32_t id = 0;
    if (!free_bgs_.empty()) {
        id = free_bgs_.back();
        free_bgs_.pop_back();
        bgs_[id] = BindGroupSlot{std::move(desc), true, stats_.device_generation};
    } else {
        id = static_cast<uint32_t>(bgs_.size());
        bgs_.push_back(BindGroupSlot{std::move(desc), true, stats_.device_generation});
    }
    create_backend_bg(id);
    return RhiBindGroupHandle{id};
}

Result<RhiPipelineHandle> RhiDevice::create_pipeline_async(PipelineDesc desc, bool wait_ready) noexcept {
    if (desc.state_hash == 0) {
        desc.state_hash = fnv1a_64(desc.label) ^ fnv1a_64(desc.wgsl_source) ^
                          fnv1a_64(desc.glsl_vs_source) ^ fnv1a_64(desc.glsl_fs_source) ^
                          (static_cast<uint64_t>(desc.color_format) << 8) ^
                          (desc.has_depth ? 0x10000ULL : 0ULL) ^
                          (desc.depth_only ? 0x20000ULL : 0ULL) ^
                          (desc.alpha_blend ? 0x40000ULL : 0ULL) ^
                          (desc.additive_blend ? 0x80000ULL : 0ULL);
    }
    for (uint32_t i = 1; i < pipelines_.size(); ++i) {
        if (pipelines_[i].desc.state_hash == desc.state_hash &&
            (pipelines_[i].ready || !wait_ready)) {
            return RhiPipelineHandle{i};
        }
    }
    const uint32_t id = static_cast<uint32_t>(pipelines_.size());
    pipelines_.push_back(PipelineSlot{std::move(desc), false, stats_.device_generation});
    ++stats_.live_pipelines;
    create_backend_pipeline(id, wait_ready);
    return RhiPipelineHandle{id};
}

void RhiDevice::poll_async_pipelines() noexcept {
#if MOONLITE_HAS_WEBGPU
    if (gpu_->instance) {
        wgpuInstanceProcessEvents(gpu_->instance);
    }
#endif
}

void RhiDevice::destroy_buffer(RhiBufferHandle h) noexcept {
    if (h.id == 0 || h.id >= buffers_.size()) return;
    if (buffers_[h.id].alive) {
        buffers_[h.id].alive = false;
        buffers_[h.id].desc.initial_data.clear();
        free_buffers_.push_back(h.id);
        if (stats_.live_buffers > 0) --stats_.live_buffers;
#if MOONLITE_HAS_WEBGPU
        if (h.id < gpu_->buffers.size() && gpu_->buffers[h.id]) {
            wgpuBufferDestroy(gpu_->buffers[h.id]);
            wgpuBufferRelease(gpu_->buffers[h.id]);
            gpu_->buffers[h.id] = nullptr;
        }
#endif
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
        if (stats_.webgl2_active && gl2_) gl2_->destroy_buffer(h.id);
#endif
    }
}

void RhiDevice::destroy_texture(RhiTextureHandle h) noexcept {
    if (h.id == 0 || h.id >= textures_.size()) return;
    if (textures_[h.id].alive) {
        textures_[h.id].alive = false;
        free_textures_.push_back(h.id);
        if (stats_.live_textures > 0) --stats_.live_textures;
#if MOONLITE_HAS_WEBGPU
        if (h.id < gpu_->texture_views.size() && gpu_->texture_views[h.id]) {
            wgpuTextureViewRelease(gpu_->texture_views[h.id]);
            gpu_->texture_views[h.id] = nullptr;
        }
        if (h.id < gpu_->textures.size() && gpu_->textures[h.id]) {
            wgpuTextureDestroy(gpu_->textures[h.id]);
            wgpuTextureRelease(gpu_->textures[h.id]);
            gpu_->textures[h.id] = nullptr;
        }
#endif
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
        if (stats_.webgl2_active && gl2_) gl2_->destroy_texture(h.id);
#endif
    }
}

void RhiDevice::destroy_bind_group(RhiBindGroupHandle h) noexcept {
    if (h.id == 0 || h.id >= bgs_.size()) return;
    if (bgs_[h.id].alive) {
        bgs_[h.id].alive = false;
        free_bgs_.push_back(h.id);
#if MOONLITE_HAS_WEBGPU
        if (h.id < gpu_->bgs.size() && gpu_->bgs[h.id]) {
            wgpuBindGroupRelease(gpu_->bgs[h.id]);
            gpu_->bgs[h.id] = nullptr;
        }
#endif
    }
}

VoidResult RhiDevice::write_buffer(RhiBufferHandle h, uint64_t offset, std::span<const std::byte> data) noexcept {
    if (!is_buffer_alive(h)) {
        return make_error(ErrorCode::ResourceDestroyed, "buffer destroyed or invalid");
    }
    auto& slot = buffers_[h.id];
    if (offset > slot.desc.size || data.size() > slot.desc.size - offset) {
        return make_error(ErrorCode::OutOfBounds, "write_buffer out of bounds");
    }
#if MOONLITE_HAS_WEBGPU
    const bool wgpu_ready = gpu_->queue && h.id < gpu_->buffers.size() && gpu_->buffers[h.id];
#else
    const bool wgpu_ready = false;
#endif
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    const bool gl2_ready = stats_.webgl2_active && gl2_ && h.id < gl2_->buffers.size() && gl2_->buffers[h.id].id != 0;
#else
    const bool gl2_ready = false;
#endif
    const bool backend_ready = wgpu_ready || gl2_ready;
    if (slot.desc.retain_cpu_copy || !backend_ready) {
        if (slot.desc.initial_data.size() < slot.desc.size) {
            slot.desc.initial_data.resize(static_cast<size_t>(slot.desc.size));
        }
        if (!data.empty()) {
            std::memcpy(slot.desc.initial_data.data() + offset, data.data(), data.size());
        }
    }
    if (!data.empty()) {
#if MOONLITE_HAS_WEBGPU
        if (wgpu_ready) {
            wgpuQueueWriteBuffer(gpu_->queue, gpu_->buffers[h.id], offset, data.data(), data.size());
        }
#endif
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
        if (gl2_ready) {
            gl2_->write_buffer(h.id, offset, data);
        }
#endif
    }
    return {};
}

VoidResult RhiDevice::write_texture_rgba8(RhiTextureHandle h, uint32_t width, uint32_t height,
                                          std::span<const uint8_t> rgba) noexcept {
    return write_texture_mip_rgba8(h, 0, width, height, rgba);
}

VoidResult RhiDevice::write_texture_rgba32f(RhiTextureHandle h, uint32_t width, uint32_t height,
                                            std::span<const float> rgba) noexcept {
    if (!is_texture_alive(h)) return make_error(ErrorCode::ResourceDestroyed, "texture invalid");
    if (rgba.size() < size_t(width) * height * 4) {
        return make_error(ErrorCode::OutOfBounds, "rgba32f data smaller than texture");
    }
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (stats_.webgl2_active && gl2_ && h.id < gl2_->textures.size() && gl2_->textures[h.id].id != 0) {
        gl2_->write_texture_float(h.id, width, height, true, rgba);
        return {};
    }
#endif
#if MOONLITE_HAS_WEBGPU
    if (gpu_->queue && h.id < gpu_->textures.size() && gpu_->textures[h.id]) {
        WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        dst.texture = gpu_->textures[h.id];
        WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
        layout.bytesPerRow = width * 16u;
        layout.rowsPerImage = height;
        WGPUExtent3D extent{width, height, 1};
        wgpuQueueWriteTexture(gpu_->queue, &dst, rgba.data(), rgba.size_bytes(), &layout, &extent);
        return {};
    }
#endif
    PendingTextureWrite w;
    w.mip_level = 0;
    w.width = width;
    w.height = height;
    w.bytes_per_row = width * 16u;
    w.rows_per_image = height;
    const auto* raw = reinterpret_cast<const uint8_t*>(rgba.data());
    w.rgba.assign(raw, raw + rgba.size_bytes());
    auto& pending = textures_[h.id].pending_writes;
    pending.clear();
    pending.push_back(std::move(w));
    return {};
}

VoidResult RhiDevice::write_texture_r32f(RhiTextureHandle h, uint32_t width, uint32_t height,
                                         std::span<const float> r) noexcept {
    if (!is_texture_alive(h)) return make_error(ErrorCode::ResourceDestroyed, "texture invalid");
    if (r.size() < size_t(width) * height) {
        return make_error(ErrorCode::OutOfBounds, "r32f data smaller than texture");
    }
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (stats_.webgl2_active && gl2_ && h.id < gl2_->textures.size() && gl2_->textures[h.id].id != 0) {
        gl2_->write_texture_float(h.id, width, height, false, r);
        return {};
    }
#endif
#if MOONLITE_HAS_WEBGPU
    if (gpu_->queue && h.id < gpu_->textures.size() && gpu_->textures[h.id]) {
        WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        dst.texture = gpu_->textures[h.id];
        WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
        layout.bytesPerRow = width * 4u;
        layout.rowsPerImage = height;
        WGPUExtent3D extent{width, height, 1};
        wgpuQueueWriteTexture(gpu_->queue, &dst, r.data(), r.size_bytes(), &layout, &extent);
        return {};
    }
#endif
    PendingTextureWrite w;
    w.mip_level = 0;
    w.width = width;
    w.height = height;
    w.bytes_per_row = width * 4u;
    w.rows_per_image = height;
    const auto* raw = reinterpret_cast<const uint8_t*>(r.data());
    w.rgba.assign(raw, raw + r.size_bytes());
    auto& pending = textures_[h.id].pending_writes;
    pending.clear();
    pending.push_back(std::move(w));
    return {};
}

VoidResult RhiDevice::write_texture_mip_rgba8(RhiTextureHandle h, uint32_t mip_level,
                                              uint32_t width, uint32_t height,
                                              std::span<const uint8_t> rgba) noexcept {
    if (!is_texture_alive(h)) return make_error(ErrorCode::ResourceDestroyed, "texture invalid");
    if (rgba.size() < size_t(width) * height * 4) {
        return make_error(ErrorCode::OutOfBounds, "rgba data smaller than texture mip");
    }
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (stats_.webgl2_active && gl2_ && h.id < gl2_->textures.size() && gl2_->textures[h.id].id != 0) {
        gl2_->write_texture_rgba8(h.id, mip_level, width, height, rgba);
        return {};
    }
#endif
#if MOONLITE_HAS_WEBGPU
    if (gpu_->queue && h.id < gpu_->textures.size() && gpu_->textures[h.id]) {
        WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        dst.texture = gpu_->textures[h.id];
        dst.mipLevel = mip_level;
        WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
        layout.bytesPerRow = width * 4;
        layout.rowsPerImage = height;
        WGPUExtent3D extent{width, height, 1};
        wgpuQueueWriteTexture(gpu_->queue, &dst, rgba.data(), rgba.size(), &layout, &extent);
    } else
#endif
    {
        PendingTextureWrite w;
        w.mip_level = mip_level;
        w.width = width;
        w.height = height;
        w.bytes_per_row = width * 4;
        w.rows_per_image = height;
        w.rgba.assign(rgba.begin(), rgba.end());
        auto& pending = textures_[h.id].pending_writes;
        bool replaced = false;
        for (auto& existing : pending) {
            if (existing.mip_level == mip_level) {
                existing = std::move(w);
                replaced = true;
                break;
            }
        }
        if (!replaced) pending.push_back(std::move(w));
    }
    return {};
}

VoidResult RhiDevice::write_texture_mip_compressed(RhiTextureHandle h, uint32_t mip_level,
                                                  uint32_t width, uint32_t height,
                                                  TextureFormat format,
                                                  std::span<const uint8_t> blocks) noexcept {
    if (!is_texture_alive(h)) return make_error(ErrorCode::ResourceDestroyed, "texture invalid");
    const bool is_compressed = (format == TextureFormat::BC7RGBAUnorm ||
                                format == TextureFormat::ETC2RGBA8Unorm ||
                                format == TextureFormat::ASTC4x4Unorm);
    if (!is_compressed) return make_error(ErrorCode::InvalidArgument, "not a compressed format");
    const uint32_t blocks_x = (width + 3u) / 4u;
    const uint32_t blocks_y = (height + 3u) / 4u;
    const size_t required = static_cast<size_t>(blocks_x) * blocks_y * 16u;
    if (blocks.size() < required) {
        return make_error(ErrorCode::OutOfBounds, "compressed block data smaller than texture mip");
    }
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (stats_.webgl2_active && gl2_ && h.id < gl2_->textures.size() && gl2_->textures[h.id].id != 0) {
        gl2_->write_texture_compressed(h.id, mip_level, width, height, format, blocks.subspan(0, required));
        return {};
    }
#endif
#if MOONLITE_HAS_WEBGPU
    if (gpu_->queue && h.id < gpu_->textures.size() && gpu_->textures[h.id]) {
        WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        dst.texture = gpu_->textures[h.id];
        dst.mipLevel = mip_level;
        WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
        layout.bytesPerRow = blocks_x * 16u;
        layout.rowsPerImage = blocks_y;
        WGPUExtent3D extent{width, height, 1};
        wgpuQueueWriteTexture(gpu_->queue, &dst, blocks.data(), required, &layout, &extent);
    } else
#endif
    {
        PendingTextureWrite w;
        w.mip_level = mip_level;
        w.width = width;
        w.height = height;
        w.bytes_per_row = blocks_x * 16u;
        w.rows_per_image = blocks_y;
        w.rgba.assign(blocks.begin(), blocks.begin() + static_cast<ptrdiff_t>(required));
        textures_[h.id].pending_writes.push_back(std::move(w));
    }
    return {};
}

VoidResult RhiDevice::submit_compute_pass(RhiPipelineHandle compute_pipe,
                                          std::span<const RhiBindGroupHandle> bind_groups,
                                          uint32_t gx, uint32_t gy, uint32_t gz) noexcept {
    if (!is_pipeline_ready(compute_pipe)) {
        return make_error(ErrorCode::InvalidArgument, "compute pipeline not ready");
    }
    const auto t0 = std::chrono::steady_clock::now();
    ++stats_.compute_dispatches_this_frame;
#if MOONLITE_HAS_WEBGPU
    if (gpu_->device && gpu_->queue &&
        compute_pipe.id < gpu_->compute_pipes.size() && gpu_->compute_pipes[compute_pipe.id]) {
        const bool own_encoder = !(gpu_->batch_active && gpu_->batch_encoder);
        WGPUCommandEncoder enc = own_encoder ? wgpuDeviceCreateCommandEncoder(gpu_->device, nullptr)
                                             : gpu_->batch_encoder;
        WGPUComputePassEncoder cp = wgpuCommandEncoderBeginComputePass(enc, nullptr);
        wgpuComputePassEncoderSetPipeline(cp, gpu_->compute_pipes[compute_pipe.id]);
        for (uint32_t gi = 0; gi < bind_groups.size(); ++gi) {
            const uint32_t bg_id = bind_groups[gi].id;
            if (bg_id != 0 && bg_id < gpu_->bgs.size() && gpu_->bgs[bg_id]) {
                wgpuComputePassEncoderSetBindGroup(cp, gi, gpu_->bgs[bg_id], 0, nullptr);
            }
        }
        wgpuComputePassEncoderDispatchWorkgroups(cp, gx, gy, gz);
        wgpuComputePassEncoderEnd(cp);
        wgpuComputePassEncoderRelease(cp);
        if (own_encoder) {
            WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
            wgpuCommandEncoderRelease(enc);
            wgpuQueueSubmit(gpu_->queue, 1, &cmd);
            wgpuCommandBufferRelease(cmd);
        }
    }
#endif
    stats_.compute_pass_ms += std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t0).count();
    return {};
}

VoidResult RhiDevice::copy_texture(RhiTextureHandle dst, RhiTextureHandle src) noexcept {
    if (!is_texture_alive(dst) || !is_texture_alive(src)) {
        return make_error(ErrorCode::ResourceDestroyed, "copy_texture handle invalid");
    }
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (stats_.webgl2_active && gl2_) {
        gl2_->copy_texture(dst.id, src.id);
        return {};
    }
#endif
#if MOONLITE_HAS_WEBGPU
    if (!gpu_->device || !gpu_->queue || dst.id >= gpu_->textures.size() || src.id >= gpu_->textures.size()) {
        return {};
    }
    WGPUTexture dst_tex = gpu_->textures[dst.id];
    WGPUTexture src_tex = gpu_->textures[src.id];
    if (!dst_tex || !src_tex) return {};
    const bool own_encoder = !(gpu_->batch_active && gpu_->batch_encoder);
    WGPUCommandEncoder enc = own_encoder ? wgpuDeviceCreateCommandEncoder(gpu_->device, nullptr)
                                         : gpu_->batch_encoder;
    WGPUTexelCopyTextureInfo src_info = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    src_info.texture = src_tex;
    WGPUTexelCopyTextureInfo dst_info = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    dst_info.texture = dst_tex;
    const auto& sd = textures_[src.id].desc;
    WGPUExtent3D extent{std::max(1u, sd.width), std::max(1u, sd.height), 1};
    wgpuCommandEncoderCopyTextureToTexture(enc, &src_info, &dst_info, &extent);
    if (own_encoder) {
        WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
        wgpuCommandEncoderRelease(enc);
        wgpuQueueSubmit(gpu_->queue, 1, &cmd);
        wgpuCommandBufferRelease(cmd);
    }
#endif
    return {};
}

VoidResult RhiDevice::submit_render_pass(const RenderPassSubmitDesc& desc) noexcept {
    if (!is_pipeline_ready(desc.pipeline)) {
        return make_error(ErrorCode::InvalidArgument, "render pipeline not ready");
    }
    const auto t0 = std::chrono::steady_clock::now();
    ++stats_.draw_calls_this_frame;
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (stats_.webgl2_active && gl2_) {
        auto r = gl2_->submit_render_pass(desc, bgs_);
        stats_.render_pass_ms += std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - t0).count();
        return r;
    }
#endif
#if MOONLITE_HAS_WEBGPU
    if (!gpu_->device || !gpu_->queue ||
        desc.pipeline.id >= gpu_->render_pipes.size() || !gpu_->render_pipes[desc.pipeline.id]) {
        return {};
    }

    WGPUTextureView color_view = nullptr;
    bool owns_color_view = false;
    if (!desc.depth_only) {
        if (desc.color_target) {
            if (desc.color_target.id < gpu_->texture_views.size()) {
                color_view = gpu_->texture_views[desc.color_target.id];
            }
        } else if (gpu_->surface && gpu_->surface_configured) {
            if (gpu_->batch_active && gpu_->batch_encoder) {
                // Share one surface texture view across every pass recorded in this batch.
                if (!gpu_->batch_surface_view) {
                    if (!gpu_->current_surface_texture) {
                        WGPUSurfaceTexture st = WGPU_SURFACE_TEXTURE_INIT;
                        wgpuSurfaceGetCurrentTexture(gpu_->surface, &st);
                        if (st.status == WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal ||
                            st.status == WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) {
                            gpu_->current_surface_texture = st.texture;
                        } else if (st.texture) {
                            wgpuTextureRelease(st.texture);
                        }
                    }
                    if (gpu_->current_surface_texture) {
                        gpu_->batch_surface_view = wgpuTextureCreateView(gpu_->current_surface_texture, nullptr);
                    }
                }
                color_view = gpu_->batch_surface_view;
            } else if (gpu_->current_surface_texture) {
                color_view = wgpuTextureCreateView(gpu_->current_surface_texture, nullptr);
                owns_color_view = true;
            } else {
                WGPUSurfaceTexture st = WGPU_SURFACE_TEXTURE_INIT;
                wgpuSurfaceGetCurrentTexture(gpu_->surface, &st);
                if (st.status == WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal ||
                    st.status == WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) {
                    gpu_->current_surface_texture = st.texture;
                    color_view = wgpuTextureCreateView(st.texture, nullptr);
                    owns_color_view = true;
                } else if (st.texture) {
                    wgpuTextureRelease(st.texture);
                }
            }
        }
        if (!color_view) {
            return {};
        }
    }

    WGPURenderPassColorAttachment color_att = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    if (!desc.depth_only) {
        color_att.view = color_view;
        color_att.loadOp = desc.clear_color ? WGPULoadOp_Clear : WGPULoadOp_Load;
        color_att.storeOp = WGPUStoreOp_Store;
        color_att.clearValue = WGPUColor{desc.clear_rgba[0], desc.clear_rgba[1], desc.clear_rgba[2], desc.clear_rgba[3]};
    }

    WGPURenderPassDepthStencilAttachment depth_att = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
    const bool has_depth = desc.depth_target && desc.depth_target.id < gpu_->texture_views.size() &&
                           gpu_->texture_views[desc.depth_target.id] != nullptr;
    if (has_depth) {
        depth_att.view = gpu_->texture_views[desc.depth_target.id];
        depth_att.depthLoadOp = desc.clear_depth ? WGPULoadOp_Clear : WGPULoadOp_Load;
        depth_att.depthStoreOp = WGPUStoreOp_Store;
        depth_att.depthClearValue = 1.0f;
    }

    if (desc.depth_only && !has_depth) return {};

    WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rpd.colorAttachmentCount = desc.depth_only ? 0 : 1;
    rpd.colorAttachments = desc.depth_only ? nullptr : &color_att;
    if (has_depth) {
        rpd.depthStencilAttachment = &depth_att;
    }

    const bool own_encoder = !(gpu_->batch_active && gpu_->batch_encoder);
    WGPUCommandEncoder enc = own_encoder ? wgpuDeviceCreateCommandEncoder(gpu_->device, nullptr)
                                         : gpu_->batch_encoder;
    WGPURenderPassEncoder rp = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
    wgpuRenderPassEncoderSetPipeline(rp, gpu_->render_pipes[desc.pipeline.id]);

    if (desc.viewport_width > 0 && desc.viewport_height > 0) {
        wgpuRenderPassEncoderSetViewport(rp,
                                       static_cast<float>(desc.viewport_x),
                                       static_cast<float>(desc.viewport_y),
                                       static_cast<float>(desc.viewport_width),
                                       static_cast<float>(desc.viewport_height),
                                       0.0f, 1.0f);
        wgpuRenderPassEncoderSetScissorRect(rp, desc.viewport_x, desc.viewport_y,
                                          desc.viewport_width, desc.viewport_height);
    }

    for (uint32_t gi = 0; gi < desc.bind_groups.size(); ++gi) {
        const uint32_t bg_id = desc.bind_groups[gi].id;
        if (bg_id != 0 && bg_id < gpu_->bgs.size() && gpu_->bgs[bg_id]) {
            wgpuRenderPassEncoderSetBindGroup(rp, gi, gpu_->bgs[bg_id], 0, nullptr);
        }
    }
    if (desc.vertex_buffer && desc.vertex_buffer.id < gpu_->buffers.size() && gpu_->buffers[desc.vertex_buffer.id]) {
        wgpuRenderPassEncoderSetVertexBuffer(rp, 0, gpu_->buffers[desc.vertex_buffer.id], 0, WGPU_WHOLE_SIZE);
    }
    if (desc.index_buffer && desc.index_buffer.id < gpu_->buffers.size() && gpu_->buffers[desc.index_buffer.id]) {
        wgpuRenderPassEncoderSetIndexBuffer(rp, gpu_->buffers[desc.index_buffer.id], WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
        if (desc.indirect_buffer && desc.indirect_buffer.id < gpu_->buffers.size() && gpu_->buffers[desc.indirect_buffer.id]) {
            wgpuRenderPassEncoderDrawIndexedIndirect(rp, gpu_->buffers[desc.indirect_buffer.id], desc.indirect_offset);
        } else if (desc.index_count > 0) {
            wgpuRenderPassEncoderDrawIndexed(rp, desc.index_count, desc.instance_count, 0, 0, desc.first_instance);
        }
    } else if (desc.index_count > 0 && !desc.vertex_buffer && !desc.index_buffer) {
        // Fullscreen triangle / vertexless instanced billboard pass (e.g. PostFX / GPU Particles / GPU Bullets)
        wgpuRenderPassEncoderDraw(rp, desc.index_count, desc.instance_count, 0, desc.first_instance);
    }
    wgpuRenderPassEncoderEnd(rp);
    wgpuRenderPassEncoderRelease(rp);

    if (own_encoder) {
        WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
        wgpuCommandEncoderRelease(enc);
        wgpuQueueSubmit(gpu_->queue, 1, &cmd);
        wgpuCommandBufferRelease(cmd);
    }

    if (owns_color_view) wgpuTextureViewRelease(color_view);
#endif
    stats_.render_pass_ms += std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t0).count();
    return {};
}

void RhiDevice::begin_command_batch() noexcept {
#if MOONLITE_HAS_WEBGPU
    if (!gpu_ || !gpu_->device || !gpu_->queue || gpu_->batch_active) return;
    if (!gpu_->batch_encoder) gpu_->batch_encoder = wgpuDeviceCreateCommandEncoder(gpu_->device, nullptr);
    gpu_->batch_active = (gpu_->batch_encoder != nullptr);
#endif
}

void RhiDevice::end_command_batch() noexcept {
#if MOONLITE_HAS_WEBGPU
    if (!gpu_) return;
    if (gpu_->batch_active && gpu_->batch_encoder && gpu_->queue) {
        WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(gpu_->batch_encoder, nullptr);
        gpu_->batch_encoder = nullptr;
        gpu_->batch_active = false;
        if (cmd) {
            wgpuQueueSubmit(gpu_->queue, 1, &cmd);
            wgpuCommandBufferRelease(cmd);
        }
    } else {
        gpu_->batch_active = false;
    }
    if (gpu_->batch_surface_view) {
        wgpuTextureViewRelease(gpu_->batch_surface_view);
        gpu_->batch_surface_view = nullptr;
    }
#endif
}

bool RhiDevice::command_batch_active() const noexcept {
#if MOONLITE_HAS_WEBGPU
    return gpu_ && gpu_->batch_active;
#else
    return false;
#endif
}

VoidResult RhiDevice::present_surface() noexcept {
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (stats_.webgl2_active && gl2_) {
        gl2_->present_surface();
        return {};
    }
#endif
#if MOONLITE_HAS_WEBGPU
#if !defined(__EMSCRIPTEN__)
    if (gpu_->surface && gpu_->surface_configured) {
        wgpuSurfacePresent(gpu_->surface);
    }
#endif
    // WebGPU canvas presents automatically at the end of the JS task. The texture
    // wrapper must be dropped every frame so the next frame fetches a fresh one.
    if (gpu_->current_surface_texture) {
        wgpuTextureRelease(gpu_->current_surface_texture);
        gpu_->current_surface_texture = nullptr;
    }
#endif
    return {};
}

Result<std::vector<uint8_t>> RhiDevice::readback_buffer(RhiBufferHandle h, uint64_t offset, uint64_t size) noexcept {
#if MOONLITE_HAS_WEBGPU && !defined(__EMSCRIPTEN__)
    if (!gpu_->device || !gpu_->queue || !is_buffer_alive(h) ||
        h.id >= gpu_->buffers.size() || !gpu_->buffers[h.id]) {
        return make_error(ErrorCode::InvalidArgument, "cannot readback buffer without active WebGPU device");
    }
    const uint64_t aligned_sz = (size + 3ULL) & ~3ULL;
    WGPUBufferDescriptor sbd = WGPU_BUFFER_DESCRIPTOR_INIT;
    sbd.size = aligned_sz;
    sbd.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
    WGPUBuffer staging = wgpuDeviceCreateBuffer(gpu_->device, &sbd);
    if (!staging) return make_error(ErrorCode::InternalError, "staging buffer creation failed");

    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(gpu_->device, nullptr);
    wgpuCommandEncoderCopyBufferToBuffer(enc, gpu_->buffers[h.id], offset, staging, 0, aligned_sz);
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuCommandEncoderRelease(enc);
    wgpuQueueSubmit(gpu_->queue, 1, &cmd);
    wgpuCommandBufferRelease(cmd);

    struct MapCtx { bool done{false}; WGPUMapAsyncStatus status{WGPUMapAsyncStatus_Error}; } ctx;
    WGPUBufferMapCallbackInfo mcb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    mcb.mode = WGPUCallbackMode_AllowSpontaneous;
    mcb.userdata1 = &ctx;
    mcb.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void* ud1, void*) {
        auto* c = static_cast<MapCtx*>(ud1);
        c->status = status;
        c->done = true;
    };
    WGPUFuture fut = wgpuBufferMapAsync(staging, WGPUMapMode_Read, 0, aligned_sz, mcb);
#if MOONLITE_WEBGPU_WGPU_NATIVE
    (void)fut;
    while (!ctx.done) {
        wgpuDevicePoll(gpu_->device, 1, nullptr);
        wgpuInstanceProcessEvents(gpu_->instance);
    }
#else
    WGPUFutureWaitInfo w{fut, 0};
    wgpuInstanceWaitAny(gpu_->instance, 1, &w, UINT64_MAX);
    while (!ctx.done) wgpuInstanceProcessEvents(gpu_->instance);
#endif

    std::vector<uint8_t> out(static_cast<size_t>(size));
    if (ctx.status == WGPUMapAsyncStatus_Success) {
        const void* mapped = wgpuBufferGetConstMappedRange(staging, 0, aligned_sz);
        if (mapped) std::memcpy(out.data(), mapped, static_cast<size_t>(size));
        wgpuBufferUnmap(staging);
    }
    wgpuBufferDestroy(staging);
    wgpuBufferRelease(staging);
    return out;
#else
    (void)h; (void)offset; (void)size;
    return make_error(ErrorCode::UnsupportedVersion, "buffer readback requires native WebGPU");
#endif
}

Result<std::vector<uint8_t>> RhiDevice::readback_texture_rgba8(RhiTextureHandle h) noexcept {
    return readback_texture_bytes(h, 4u);
}

Result<std::vector<uint8_t>> RhiDevice::readback_texture_bytes(RhiTextureHandle h, uint32_t bytes_per_pixel) noexcept {
#if MOONLITE_HAS_WEBGPU && !defined(__EMSCRIPTEN__)
    if (!gpu_->device || !gpu_->queue || !is_texture_alive(h) ||
        h.id >= gpu_->textures.size() || !gpu_->textures[h.id]) {
        return make_error(ErrorCode::InvalidArgument, "cannot readback texture without active WebGPU device");
    }
    const auto& desc = textures_[h.id].desc;
    const uint32_t bpp = std::max(1u, bytes_per_pixel);
    const uint32_t unpadded_bpr = desc.width * bpp;
    const uint32_t padded_bpr = (unpadded_bpr + 255u) & ~255u;
    const uint64_t total_sz = static_cast<uint64_t>(padded_bpr) * desc.height;

    WGPUBufferDescriptor sbd = WGPU_BUFFER_DESCRIPTOR_INIT;
    sbd.size = total_sz;
    sbd.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
    WGPUBuffer staging = wgpuDeviceCreateBuffer(gpu_->device, &sbd);
    if (!staging) return make_error(ErrorCode::InternalError, "staging buffer creation failed");

    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(gpu_->device, nullptr);
    WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    src.texture = gpu_->textures[h.id];
    WGPUTexelCopyBufferInfo dst = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    dst.buffer = staging;
    dst.layout.bytesPerRow = padded_bpr;
    dst.layout.rowsPerImage = desc.height;
    WGPUExtent3D extent{desc.width, desc.height, 1};
    wgpuCommandEncoderCopyTextureToBuffer(enc, &src, &dst, &extent);
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuCommandEncoderRelease(enc);
    wgpuQueueSubmit(gpu_->queue, 1, &cmd);
    wgpuCommandBufferRelease(cmd);

    struct MapCtx { bool done{false}; WGPUMapAsyncStatus status{WGPUMapAsyncStatus_Error}; } ctx;
    WGPUBufferMapCallbackInfo mcb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    mcb.mode = WGPUCallbackMode_AllowSpontaneous;
    mcb.userdata1 = &ctx;
    mcb.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void* ud1, void*) {
        auto* c = static_cast<MapCtx*>(ud1);
        c->status = status;
        c->done = true;
    };
    WGPUFuture fut = wgpuBufferMapAsync(staging, WGPUMapMode_Read, 0, total_sz, mcb);
#if MOONLITE_WEBGPU_WGPU_NATIVE
    (void)fut;
    while (!ctx.done) {
        wgpuDevicePoll(gpu_->device, 1, nullptr);
        wgpuInstanceProcessEvents(gpu_->instance);
    }
#else
    WGPUFutureWaitInfo w{fut, 0};
    wgpuInstanceWaitAny(gpu_->instance, 1, &w, UINT64_MAX);
    while (!ctx.done) wgpuInstanceProcessEvents(gpu_->instance);
#endif

    std::vector<uint8_t> out(static_cast<size_t>(unpadded_bpr) * desc.height);
    if (ctx.status == WGPUMapAsyncStatus_Success) {
        const auto* mapped = static_cast<const uint8_t*>(wgpuBufferGetConstMappedRange(staging, 0, total_sz));
        if (mapped) {
            for (uint32_t row = 0; row < desc.height; ++row) {
                std::memcpy(out.data() + size_t(row) * unpadded_bpr,
                            mapped + size_t(row) * padded_bpr,
                            unpadded_bpr);
            }
        }
        wgpuBufferUnmap(staging);
    }
    wgpuBufferDestroy(staging);
    wgpuBufferRelease(staging);
    return out;
#else
    (void)h;
    (void)bytes_per_pixel;
    return make_error(ErrorCode::UnsupportedVersion, "texture readback requires native WebGPU");
#endif
}

Result<std::vector<uint8_t>> RhiDevice::readback_texture_region(RhiTextureHandle h, uint32_t x, uint32_t y,
                                                                 uint32_t width, uint32_t height,
                                                                 uint32_t bytes_per_pixel) noexcept {
#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (stats_.webgl2_active && gl2_) {
        if (!is_texture_alive(h)) {
            return make_error(ErrorCode::InvalidArgument, "cannot readback texture: invalid handle");
        }
        return gl2_->readback_texture_region(h.id, x, y, width, height, bytes_per_pixel);
    }
#endif
#if MOONLITE_HAS_WEBGPU && !defined(__EMSCRIPTEN__)
    if (!gpu_->device || !gpu_->queue || !is_texture_alive(h) ||
        h.id >= gpu_->textures.size() || !gpu_->textures[h.id]) {
        return make_error(ErrorCode::InvalidArgument, "cannot readback texture without active WebGPU device");
    }
    const auto& desc = textures_[h.id].desc;
    if (width == 0 || height == 0 || x >= desc.width || y >= desc.height) {
        return make_error(ErrorCode::InvalidArgument, "readback region empty or out of bounds");
    }
    const uint32_t rw = std::min(width, desc.width - x);
    const uint32_t rh = std::min(height, desc.height - y);
    const uint32_t bpp = std::max(1u, bytes_per_pixel);
    const uint32_t unpadded_bpr = rw * bpp;
    const uint32_t padded_bpr = (unpadded_bpr + 255u) & ~255u;
    const uint64_t total_sz = static_cast<uint64_t>(padded_bpr) * rh;

    WGPUBufferDescriptor sbd = WGPU_BUFFER_DESCRIPTOR_INIT;
    sbd.size = total_sz;
    sbd.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
    WGPUBuffer staging = wgpuDeviceCreateBuffer(gpu_->device, &sbd);
    if (!staging) return make_error(ErrorCode::InternalError, "staging buffer creation failed");

    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(gpu_->device, nullptr);
    WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    src.texture = gpu_->textures[h.id];
    src.origin.x = x;
    src.origin.y = y;
    WGPUTexelCopyBufferInfo dst = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    dst.buffer = staging;
    dst.layout.bytesPerRow = padded_bpr;
    dst.layout.rowsPerImage = rh;
    WGPUExtent3D extent{rw, rh, 1};
    wgpuCommandEncoderCopyTextureToBuffer(enc, &src, &dst, &extent);
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuCommandEncoderRelease(enc);
    wgpuQueueSubmit(gpu_->queue, 1, &cmd);
    wgpuCommandBufferRelease(cmd);

    struct MapCtx { bool done{false}; WGPUMapAsyncStatus status{WGPUMapAsyncStatus_Error}; } ctx;
    WGPUBufferMapCallbackInfo mcb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    mcb.mode = WGPUCallbackMode_AllowSpontaneous;
    mcb.userdata1 = &ctx;
    mcb.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void* ud1, void*) {
        auto* c = static_cast<MapCtx*>(ud1);
        c->status = status;
        c->done = true;
    };
    WGPUFuture fut = wgpuBufferMapAsync(staging, WGPUMapMode_Read, 0, total_sz, mcb);
#if MOONLITE_WEBGPU_WGPU_NATIVE
    (void)fut;
    while (!ctx.done) {
        wgpuDevicePoll(gpu_->device, 1, nullptr);
        wgpuInstanceProcessEvents(gpu_->instance);
    }
#else
    WGPUFutureWaitInfo w{fut, 0};
    wgpuInstanceWaitAny(gpu_->instance, 1, &w, UINT64_MAX);
    while (!ctx.done) wgpuInstanceProcessEvents(gpu_->instance);
#endif

    std::vector<uint8_t> out(static_cast<size_t>(unpadded_bpr) * rh);
    if (ctx.status == WGPUMapAsyncStatus_Success) {
        const auto* mapped = static_cast<const uint8_t*>(wgpuBufferGetConstMappedRange(staging, 0, total_sz));
        if (mapped) {
            for (uint32_t row = 0; row < rh; ++row) {
                std::memcpy(out.data() + size_t(row) * unpadded_bpr,
                            mapped + size_t(row) * padded_bpr,
                            unpadded_bpr);
            }
        }
        wgpuBufferUnmap(staging);
    }
    wgpuBufferDestroy(staging);
    wgpuBufferRelease(staging);
    return out;
#else
    (void)h; (void)x; (void)y; (void)width; (void)height; (void)bytes_per_pixel;
    return make_error(ErrorCode::UnsupportedVersion, "texture region readback requires native WebGPU");
#endif
}

VoidResult RhiDevice::handle_device_lost() noexcept {
    ++stats_.device_generation;
    ++stats_.rebuild_count;

#if MOONLITE_HAS_WEBGL2 && defined(__EMSCRIPTEN__)
    if (stats_.webgl2_active && gl2_) {
        const auto saved_surface = gl2_->last_surface_desc;
        gl2_->release_device_objects();
        if (gl2_->ctx != 0) {
            emscripten_webgl_destroy_context(gl2_->ctx);
            gl2_->ctx = 0;
        }
        stats_.webgl2_active = false;
        if (auto r = initialize_webgl2(saved_surface); !r) {
            return r;
        }
    }
#endif
#if MOONLITE_HAS_WEBGPU
    if (stats_.webgpu_active && gpu_->instance) {
        const auto saved_surface = gpu_->last_surface_desc;
        gpu_->release_device_objects();
        if (gpu_->queue) { wgpuQueueRelease(gpu_->queue); gpu_->queue = nullptr; }
        if (gpu_->device) { wgpuDeviceRelease(gpu_->device); gpu_->device = nullptr; }
        if (gpu_->adapter) { wgpuAdapterRelease(gpu_->adapter); gpu_->adapter = nullptr; }
        stats_.webgpu_active = false;
        if (auto r = initialize_webgpu(saved_surface); !r) {
            return r;
        }
    }
#endif

    for (size_t i = 1; i < buffers_.size(); ++i) {
        if (buffers_[i].alive) buffers_[i].device_gen = stats_.device_generation;
    }
    for (size_t i = 1; i < textures_.size(); ++i) {
        if (textures_[i].alive) textures_[i].device_gen = stats_.device_generation;
    }
    for (size_t i = 1; i < samplers_.size(); ++i) {
        if (samplers_[i].alive) samplers_[i].device_gen = stats_.device_generation;
    }
    for (size_t i = 1; i < bgls_.size(); ++i) {
        if (bgls_[i].alive) bgls_[i].device_gen = stats_.device_generation;
    }
    for (size_t i = 1; i < bgs_.size(); ++i) {
        if (bgs_[i].alive) bgs_[i].device_gen = stats_.device_generation;
    }
    for (size_t i = 1; i < pipelines_.size(); ++i) {
        if (pipelines_[i].ready) pipelines_[i].device_gen = stats_.device_generation;
    }

    if (on_reset_) {
        on_reset_(stats_.device_generation);
    }
    return {};
}

bool RhiDevice::is_buffer_alive(RhiBufferHandle h) const noexcept {
    return h.id != 0 && h.id < buffers_.size() && buffers_[h.id].alive;
}

bool RhiDevice::is_texture_alive(RhiTextureHandle h) const noexcept {
    return h.id != 0 && h.id < textures_.size() && textures_[h.id].alive;
}

bool RhiDevice::is_pipeline_ready(RhiPipelineHandle h) const noexcept {
    return h.id != 0 && h.id < pipelines_.size() && pipelines_[h.id].ready;
}

uint32_t RhiDevice::resource_generation(RhiBufferHandle h) const noexcept {
    if (h.id == 0 || h.id >= buffers_.size()) return 0;
    return buffers_[h.id].device_gen;
}

void RhiDevice::add_script_ref(uint32_t resource_id) noexcept {
    if (resource_id != 0 && resource_id < textures_.size()) ++textures_[resource_id].script_refs;
}

void RhiDevice::release_script_ref(uint32_t resource_id) noexcept {
    if (resource_id != 0 && resource_id < textures_.size() && textures_[resource_id].script_refs > 0) {
        --textures_[resource_id].script_refs;
    }
}

void RhiDevice::explicit_destroy(uint32_t resource_id) noexcept {
    destroy_texture(RhiTextureHandle{resource_id});
}

bool RhiDevice::is_alive(uint32_t resource_id) const noexcept {
    return is_texture_alive(RhiTextureHandle{resource_id});
}

void RhiUploadQueue::enqueue(std::function<void(RhiDevice&)> work) noexcept {
    if (work) pending_.push_back(UploadTask{std::move(work)});
}

uint32_t RhiUploadQueue::flush_budget(RhiDevice& device, double budget_ms) noexcept {
    if (pending_.empty()) return 0;
    const auto t0 = std::chrono::steady_clock::now();
    uint32_t executed = 0;
    size_t idx = 0;
    while (idx < pending_.size()) {
        pending_[idx].work(device);
        ++executed;
        ++idx;
        if (budget_ms > 0.0) {
            const double elapsed_ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t0).count();
            if (elapsed_ms >= budget_ms) break;
        }
    }
    if (idx > 0) {
        pending_.erase(pending_.begin(), pending_.begin() + static_cast<ptrdiff_t>(idx));
    }
    return executed;
}

} // namespace moonlite::rhi

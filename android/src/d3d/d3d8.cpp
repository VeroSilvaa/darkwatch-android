// Direct3D 8 (XDK 5849) entry points the title calls, implemented on the host renderer.
// Resource creation, locking and the XG helpers stay recompiled: they only manage memory.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

#include "app/app.h"
#include "common/menu.h"
#include "common/debug_tools.h"
#include "common/options.h"
#include "core/diag.h"
#include "core/input.h"
#include "d3d/gpu_frame.h"
#include "gpu/backend.h"
#include "gpu/texture.h"
#include "gpu/vertex.h"
#include "xdk/d3d8.h"
#include "xdk/hle.h"
#include "xdk/layout.h"

using namespace kernel;

// configs written before the SDK knew the name
#ifndef SYM_D3DDevice_BeginPush
#define SYM_D3DDevice_BeginPush FFFFFE00
#define HAS_D3DDevice_BeginPush 0
#endif
#ifndef SYM_D3DDevice_EndPush
#define SYM_D3DDevice_EndPush FFFFFE01
#define HAS_D3DDevice_EndPush 0
#endif
#ifndef SYM_D3DDevice_SetPalette
#define SYM_D3DDevice_SetPalette FFFFFE02
#define HAS_D3DDevice_SetPalette 0
#endif
#ifndef SYM_D3DDevice_GetVertexShaderFunction
#define SYM_D3DDevice_GetVertexShaderFunction FFFFFE03
#define HAS_D3DDevice_GetVertexShaderFunction 0
#endif
#ifndef SYM_D3DDevice_LoadVertexShaderProgram
#define SYM_D3DDevice_LoadVertexShaderProgram FFFFFE04
#define HAS_D3DDevice_LoadVertexShaderProgram 0
#endif

namespace d3d {

namespace {

// A/B switch: 0 draws on the title's thread, as before
#ifndef XBE_RENDER_THREAD
#define XBE_RENDER_THREAD 1
#endif
constexpr bool kRenderThread = XBE_RENDER_THREAD;

// D3D globals of this build
constexpr uint32_t kDevice = SYM(D3D_Device);        // the static CDevice, g_pDevice points at it
constexpr uint32_t kDevicePtr = SYM(D3D_pDevice);
constexpr uint32_t kIndexData = SYM(D3D_IndexData);  // index data base the inline draws read
constexpr uint32_t kDirtyFlags = SYM(D3D_DirtyFlags);
constexpr uint32_t kTextureState = SYM(D3D_DeferredTextureState);  // [4][32]
constexpr uint32_t kRenderState = SYM(D3D_RenderState);            // [166]
constexpr uint32_t kStreams = SYM(D3D_Streams);                    // [16] stride, offset, buffer
constexpr uint32_t kSimpleEncode = SYM(D3D_SimpleRenderStateEncode);

// CDevice fields mirrored so the recompiled getters and resource code see what the XDK would
constexpr uint32_t kDevPush = XDK_CDevice_Push;
constexpr uint32_t kDevThreshold = XDK_CDevice_PushThreshold;
constexpr uint32_t kDevBaseVertex = XDK_CDevice_BaseVertex;
constexpr uint32_t kDevIndexBuffer = XDK_CDevice_IndexBuffer;
constexpr uint32_t kDevTextures = XDK_CDevice_Textures;
constexpr uint32_t kDevRenderTarget = XDK_CDevice_RenderTarget;
constexpr uint32_t kDevDepth = XDK_CDevice_Depth;
constexpr uint32_t kDevSwapCount = XDK_CDevice_SwapCount;
constexpr uint32_t kDevBackBuffer = XDK_CDevice_BackBuffer;
constexpr uint32_t kDevFrontBuffer = XDK_CDevice_FrontBuffer;
constexpr uint32_t kDevZScale = XDK_CDevice_ZScale;
constexpr uint32_t kDevSuperX = XDK_CDevice_SuperSampleX;
constexpr uint32_t kDevSuperY = XDK_CDevice_SuperSampleY;
constexpr uint32_t kDevTransforms = XDK_CDevice_Transforms;
constexpr uint32_t kDevPalettes = XDK_CDevice_Palettes;
constexpr uint32_t kStageStates = XDK_TextureState_Stage;
constexpr uint32_t kStreamSize = XDK_Stream_Size;

// D3DResource, D3DPixelContainer and D3DSurface fields
constexpr uint32_t kResCommon = 0;  // reference counts and type
constexpr uint32_t kResData = 4;
constexpr uint32_t kResLock = 8;
constexpr uint32_t kContainerFormat = 12;
constexpr uint32_t kContainerSize = 16;
constexpr uint32_t kSurfaceParent = 0x14;
constexpr uint32_t kSurfaceBytes = 24;
constexpr uint32_t kHeaderBytes = 20;  // a header without the surface parent

// Common: the device's references in bits 19 to 22, the type in bits 16 to 18
constexpr uint32_t kInternalRefs = 0x780000;
constexpr uint32_t kTitleRefs = 0xFFFF;  // the title's references
constexpr uint32_t kInternalRef = 0x80000;
constexpr uint32_t kTypeMask = 0x70000;
constexpr uint32_t kTypeTexture = 0x40000;
constexpr uint32_t kTypeSurface = 0x50000;

constexpr uint32_t kVsConstants = 192;  // hardware vertex constant registers
constexpr uint32_t kPsConstants = 16;

gpu::State g_state;
std::unique_ptr<gpu::Backend> g_backend;
std::recursive_mutex g_lock;

std::unordered_map<uint32_t, std::shared_ptr<gpu::VertexShader>> g_vs;
constexpr uint32_t kVertexProgramSlots = 136;
struct VertexProgramState {
    std::array<std::array<uint32_t, 4>, kVertexProgramSlots> words{};
    std::array<bool, kVertexProgramSlots> valid{};
    std::shared_ptr<gpu::VertexShader> declaration;
    uint32_t start = 0;
    uint32_t error = 0;
    bool selected = false;
};
VertexProgramState g_vertex_program;
std::unordered_map<uint32_t, std::shared_ptr<gpu::PixelShader>> g_ps;
std::array<uint32_t, 3> g_buffers{};  // front, back surfaces
uint32_t g_buffer_count = 2;
uint32_t g_depth = 0;
uint32_t g_scratch_push = 0;
uint32_t g_scratch_size = 0;
uint32_t g_walk = 0;  // first scratch command not read yet
uint32_t g_constant_load = 0;  // hardware constant register, advanced by a W component write

uint32_t Dev(uint32_t off) { return R32(kDevice + off); }
void SetDev(uint32_t off, uint32_t v) { W32(kDevice + off, v); }

// The device's own references: a count in bits 19 to 22 of the resource's first dword. A surface's first one
// also holds its parent. The library's functions do it when the image has them, inlined ones are done here.
void AddRef(X86Context& ctx, uint32_t res) {
    if (!res) return;
#if HAS_D3D_InternalAddRef
    GUEST_CALL(D3D_InternalAddRef, ctx, {res});
#else
    (void)ctx;
    uint32_t common = R32(res + kResCommon);
    bool surface = (common & kTypeMask) == kTypeSurface;
    if (!(common & kInternalRefs) && surface) {
        if (uint32_t parent = R32(res + kSurfaceParent)) W32(parent, R32(parent) + kInternalRef);
    }
    W32(res, R32(res) + kInternalRef);
#endif
}
void Release(X86Context& ctx, uint32_t res) {
    if (!res) return;
#if HAS_D3D_InternalRelease
    GUEST_CALL(D3D_InternalRelease, ctx, {res});
#else
    (void)ctx;
    // the library frees a resource nothing holds any more; without its function the memory stays
    auto drop = [](uint32_t r) {
        W32(r, R32(r) - kInternalRef);
        bool unheld = !(R32(r) & (kInternalRefs | kTitleRefs));
        if (unheld) LOG_FIRST(8, "d3d: resource %08X is not freed, the image has no D3D_InternalRelease", r);
    };
    uint32_t common = R32(res + kResCommon);
    bool surface = (common & kTypeMask) == kTypeSurface;
    if ((common & kInternalRefs) == kInternalRef && surface) {
        if (uint32_t parent = R32(res + kSurfaceParent)) drop(parent);
    }
    drop(res);
#endif
}

void Walk(uint32_t end);
void LoadVertexConstants(uint32_t reg, const void* source, uint32_t words);

// Hardware commands a caller still pushes go to a scratch buffer, rewound at every request once Walk has read it
uint32_t ScratchPush(uint32_t bytes = 0) {
    Walk(Dev(kDevPush));
    uint32_t need = std::max<uint32_t>(0x10000, (bytes + 0x1FFF) & ~0xFFFu);
    if (need > g_scratch_size) {
        if (g_scratch_push) mem::FreeContiguous(g_scratch_push);
        g_scratch_push = mem::AllocContiguous(need, 0, 0xFFFFFFFF, 0x1000);
        g_scratch_size = need;
    }
    SetDev(kDevPush, g_scratch_push);
    SetDev(kDevThreshold, g_scratch_push + g_scratch_size - 0x1000);
    g_walk = g_scratch_push;
    return g_scratch_push;
}

gpu::Surface SurfaceOf(uint32_t header) {
    gpu::Surface s;
    s.header = header;
    if (header) {
        s.data = R32(header + kResData);
        s.format = R32(header + kContainerFormat);
        s.size = R32(header + kContainerSize);
    }
    return s;
}

uint32_t NewSurface(uint32_t w, uint32_t h, uint32_t fmt, uint32_t bpp) {
    uint32_t pitch = (w * bpp + 63) & ~63u;
    uint32_t data = mem::AllocContiguous(pitch * h, 0, 0xFFFFFFFF, 0x1000);
    uint32_t hdr = mem::AllocSystem(kSurfaceBytes);
    W32(hdr + kResCommon, 0x000D0001);  // surface, one reference, one internal reference held by the device
    W32(hdr + kResData, mem::PhysicalFromVirtual(data));
    W32(hdr + kResLock, 0);
    W32(hdr + kContainerFormat, 0x00010021 | (fmt << 8));  // dma A, 2D, one level
    W32(hdr + kContainerSize, (w - 1) | (h - 1) << 12 | (pitch / 64 - 1) << 24);
    W32(hdr + kSurfaceParent, 0);
    return hdr;
}

void SyncDeferred() {
    // deferred states live in the title's memory, the inline SetRenderState and SetTextureStageState write them
    for (uint32_t i = gpu::kRsDeferredFirst; i < gpu::kRsComplexFirst; i++) g_state.rs[i] = R32(kRenderState + i * 4);
    for (int s = 0; s < 4; s++) {
        uint32_t stage = kTextureState + s * kStageStates * 4;
        for (uint32_t i = 0; i < gpu::kTssBumpEnvMat00; i++) g_state.tss[s][i] = R32(stage + i * 4);
    }
}

float ZScale(const gpu::Surface& zs) {
    uint32_t f = zs.header ? (zs.format >> 8) & 0xFF : 0x2E;
    return f == 0x2C || f == 0x30 ? 65535.0f : 16777215.0f;
}

float g_view_scale = 1.0f;

// c-38 and c-37 hold the viewport scale and offset, as D3D_GetViewportOffsetAndScale computes them
constexpr uint32_t kViewportScale = 58;
constexpr uint32_t kViewportOffset = 59;

bool g_own_constants = false;  // D3DSCM_NORESERVEDCONSTANTS: c-38 and c-37 are the title's

void UpdateViewportConstants() {
    auto& v = g_state.viewport;
    g_state.zscale = ZScale(g_state.zs);
    bool backbuffer = g_state.rt.header == Dev(kDevBackBuffer);
    uint32_t mode = g_state.rs[backbuffer ? gpu::kRsMultiSampleMode : gpu::kRsMultiSampleRenderTargetMode];
    bool sampled = g_state.rt.header && !gpu::Format((g_state.rt.format >> 8) & 0xFF).swizzled && mode;
    // The XDK packs mode 1/2 samples into a linear surface; shaders still see the reduced coordinate grid.
    // shortcut: creation-time supersample factors remain 1; non-1x presentation modes need allocation support.
    float sx = sampled ? 0.5f : 1.0f, sy = sampled && mode == 2 ? 0.5f : 1.0f;
    g_state.sample_scale_x = sx;
    g_state.sample_scale_y = sy;
    std::memcpy(HostPtr(kDevice + kDevSuperX), &sx, 4);
    std::memcpy(HostPtr(kDevice + kDevSuperY), &sy, 4);
    if (XDK_CDevice_Flags != xdk::kUnknown)
        SetDev(XDK_CDevice_Flags, (Dev(XDK_CDevice_Flags) & ~0x8000u) | (sampled ? 0x8000u : 0));
    float offset = sampled && g_state.rs[gpu::kRsMultiSampleAntiAlias] ? -0.5f : 0.0f;
    // Darkwatch: the host never allocates the supersampled surface (factors above stay 1), so c-38/c-37
    // follow the surface the draw really lands on. Scaled by the 0.5 sample factor they put every
    // vertex-shader draw made with MULTISAMPLERENDERTARGETMODE on (dust, smoke, glowing eyes: vhash
    // 1C3376...) at half its position, toward the top-left corner (sessions 012/013: c-38 160,-120 on a
    // 640x480 target and viewport).
    float hw = v.w * 0.5f, hh = v.h * 0.5f;
    g_state.reserved_viewport_constants = !g_own_constants;
    if (!g_own_constants) {
        g_state.vsc[kViewportScale] = {hw * g_view_scale, -hh * g_view_scale, (v.max_z - v.min_z) * g_state.zscale, 0};
        g_state.vsc[kViewportOffset] = {v.x + g_state.ss_offset_x + hw + offset,
                                        v.y + g_state.ss_offset_y + hh + offset, v.min_z * g_state.zscale, 0};
    }
    // the viewport as the library's SetViewport stores it, for inlined readers
    if (XDK_CDevice_Viewport != xdk::kUnknown) {
        uint32_t p = kDevice + XDK_CDevice_Viewport;
        W32(p, v.x);
        W32(p + 4, v.y);
        W32(p + 8, v.w);
        W32(p + 12, v.h);
        std::memcpy(HostPtr(p + 16), &v.min_z, 4);
        std::memcpy(HostPtr(p + 20), &v.max_z, 4);
    }
}

void SetComplex(uint32_t rs, uint32_t v) {
    bool backbuffer = g_state.rt.header == Dev(kDevBackBuffer);
    bool sampling = rs == gpu::kRsMultiSampleAntiAlias ||
                    rs == (backbuffer ? gpu::kRsMultiSampleMode : gpu::kRsMultiSampleRenderTargetMode);
    std::unique_lock<std::recursive_mutex> lock(g_lock, std::defer_lock);
    if (sampling) {
        lock.lock();
        Walk(Dev(kDevPush));
    }
    g_state.rs[rs] = v;
    W32(kRenderState + rs * 4, v);
    if (sampling) UpdateViewportConstants();
}

// The library's default render and texture stage states; its pushes land in the scratch buffer
void ApplyDefaultStates(X86Context& ctx) {
#if HAS_D3D_InitDefaultState
    GUEST_CALL(D3D_InitDefaultState, ctx, {});
#else
    (void)ctx;
    LOG_FIRST(1, "d3d: the image has no D3D_InitDefaultState, default states were not applied");
#endif
}

}  // namespace

gpu::State& State() { return g_state; }
std::recursive_mutex& Lock() { return g_lock; }

// draws grow about the viewport's centre, depth stays
void ViewScale(float xy) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    g_view_scale = xy;
    UpdateViewportConstants();
}

void ApplyAmbientOcclusion(const std::array<float, 16>& projection) {
    std::lock_guard lock(g_lock);
    if (!g_backend) return;
    Walk(Dev(kDevPush));
    g_backend->AmbientOcclusion(g_state, projection);
}

}  // namespace d3d

using namespace d3d;

// device

namespace {
// D3DPRESENT_PARAMETERS fields
constexpr uint32_t kPpWidth = 0;
constexpr uint32_t kPpHeight = 4;
constexpr uint32_t kPpFormat = 8;
constexpr uint32_t kPpCount = 12;
constexpr uint32_t kPpAutoDepth = 0x20;
constexpr uint32_t kPpDepthFormat = 0x24;
constexpr uint32_t kPpFlags = 0x28;
constexpr uint32_t kPpInterval = 0x30;

struct PresentParams {
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t count;
    uint32_t auto_depth;
    uint32_t depth_format;
    uint32_t interval;
};

PresentParams ReadPresentParams(uint32_t pp) {
    PresentParams p;
    p.width = R32(pp + kPpWidth);
    p.height = R32(pp + kPpHeight);
    p.format = R32(pp + kPpFormat);
    p.count = std::max<uint32_t>(R32(pp + kPpCount), 1);
    p.auto_depth = R32(pp + kPpAutoDepth);
    p.depth_format = R32(pp + kPpDepthFormat);
    p.interval = R32(pp + kPpInterval);
    if (!p.width) p.width = 640;
    if (!p.height) p.height = 480;
    return p;
}

void CreateBuffers(const PresentParams& p) {
    uint32_t color_fmt = gpu::LinearColorFormat(p.format);
    g_buffer_count = std::min<uint32_t>(p.count + 1, 3);
    for (uint32_t i = 0; i < g_buffer_count; i++) g_buffers[i] = NewSurface(p.width, p.height, color_fmt, 4);
    g_depth = 0;
    if (p.auto_depth) {
        uint32_t zf = gpu::LinearDepthFormat(p.depth_format);
        g_depth = NewSurface(p.width, p.height, zf, zf == 0x30 || zf == 0x31 ? 2 : 4);  // 0x30 LIN_D16, 0x31 LIN_F16
    }
}

void EnsureBackend(uint32_t w, uint32_t h) {
    if (g_backend) return;
    g_backend = gpu::CreateBackend();
    if (!g_backend->Init(w, h)) LOGE("d3d: renderer init failed");
    if (kRenderThread) g_backend = gpu::CreateThreadedBackend(std::move(g_backend));
}

// the device fields the recompiled getters read: targets, super sampling and depth scale
void ApplyDeviceTargets() {
    SetDev(kDevRenderTarget, g_buffers[1]);
    SetDev(kDevDepth, g_depth);
    SetDev(kDevBackBuffer, g_buffers[1]);
    SetDev(kDevFrontBuffer, g_buffers[1]);
    float one = 1.0f;
    uint32_t depth_format = g_depth ? R32(g_depth + kContainerFormat) >> 8 & 0xFF : 0;
    float zs = depth_format == 0x30 ? 65535.0f : 16777215.0f;
    std::memcpy(HostPtr(kDevice + kDevSuperX), &one, 4);
    std::memcpy(HostPtr(kDevice + kDevSuperY), &one, 4);
    std::memcpy(HostPtr(kDevice + kDevZScale), &zs, 4);
    // fields the library's init sets that inlined library code and the default states read
    // (v16: BackBufferScale was missing here — the movie VS setup reads dev+0x96C/+0x970
    // and computed c96.x/c96.y = 0 from the zeroed fields; upstream writes 1.0/1.0)
    if (XDK_CDevice_AutoDepth != xdk::kUnknown) SetDev(XDK_CDevice_AutoDepth, g_depth);
    if (XDK_CDevice_BackBufferScale != xdk::kUnknown) {
        std::memcpy(HostPtr(kDevice + XDK_CDevice_BackBufferScale), &one, 4);
        std::memcpy(HostPtr(kDevice + XDK_CDevice_BackBufferScale + 4), &one, 4);
    }
    // 60 Hz, widescreen
    if (XDK_CDevice_DisplayFlags != xdk::kUnknown) SetDev(XDK_CDevice_DisplayFlags, 0x400000 | (app::Widescreen() ? 0x10000 : 0));
}
}  // namespace

HLE_STDCALL(Direct3D_CreateDevice, 6) {
    XDK_REQUIRE("d3d", XDK_DATA(D3D_Device), XDK_DATA(D3D_pDevice), XDK_DATA(D3D_DirtyFlags),
                XDK_DATA(D3D_DeferredTextureState), XDK_DATA(D3D_RenderState), XDK_DATA(D3D_Streams),
                XDK_DATA(D3D_SimpleRenderStateEncode));
    XDK_REQUIRE("d3d", XDK_KEY(CDevice_Push), XDK_KEY(CDevice_PushThreshold), XDK_KEY(CDevice_BaseVertex),
                XDK_KEY(CDevice_IndexBuffer), XDK_KEY(CDevice_ZScale), XDK_KEY(CDevice_SuperSampleX),
                XDK_KEY(CDevice_SuperSampleY), XDK_KEY(CDevice_Transforms), XDK_KEY(CDevice_Textures),
                XDK_KEY(CDevice_RenderTarget), XDK_KEY(CDevice_Depth), XDK_KEY(CDevice_BackBuffer),
                XDK_KEY(CDevice_FrontBuffer), XDK_KEY(CDevice_SwapCount), XDK_KEY(CDevice_Size),
                XDK_KEY(DirtyFlags_Texture), XDK_KEY(TextureState_Stage), XDK_KEY(Stream_Size),
                XDK_KEY(Stream_Stride), XDK_KEY(Stream_Buffer));
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    uint32_t pp = a[4];  // D3DPRESENT_PARAMETERS
    PresentParams p = ReadPresentParams(pp);
    LOGI("d3d: CreateDevice %ux%u format %X buffers %u depth %u format %X interval %X flags %X multisample %X",
         p.width, p.height, p.format, p.count, p.auto_depth, p.depth_format, p.interval, R32(pp + kPpFlags),
         R32(pp + 0x10));
    std::memset(HostPtr(kDevice), 0, XDK_CDevice_Size);
    W32(kDevicePtr, kDevice);
    ScratchPush();

    CreateBuffers(p);
    EnsureBackend(p.width, p.height);
    g_state = gpu::State{};
    g_vertex_program = {};
    g_constant_load = 0;
    if (XDK_CDevice_VertexShaderHandle != xdk::kUnknown) SetDev(XDK_CDevice_VertexShaderHandle, 0);
    if (XDK_CDevice_VertexProgramStart != xdk::kUnknown) SetDev(XDK_CDevice_VertexProgramStart, 0);
    g_state.viewport = {0, 0, p.width, p.height, 0.0f, 1.0f};
    ApplyDeviceTargets();
    g_state.rt = SurfaceOf(g_buffers[1]);
    g_state.zs = SurfaceOf(g_depth);
    UpdateViewportConstants();
    ApplyDefaultStates(ctx);
    if (a[5]) W32(a[5], kDevice);
    return 0;
}

HLE_STDCALL(D3DDevice_Release, 0) { return 1; }

// synchronisation, the renderer never runs behind

namespace {
// perf diagnostic: who blocks on which surface, once each
void LogBlockOnce(X86Context& ctx, uint32_t data) {
    static std::unordered_set<uint32_t> seen;
    if (!diag::Perf() || !seen.insert(data).second) return;
    uint32_t code[4] = {};
    uint32_t n = 0;
    for (uint32_t i = 0; i < 32 && n < 4; i++) {
        uint32_t v = R32(ctx.esp + i * 4);
        if (v >= X86CodeBase && v < X86CodeEnd) code[n++] = v;
    }
    LOGI("d3d: BlockOnResource on surface %08X, stack %08X %08X %08X %08X", data, code[0], code[1], code[2], code[3]);
}
}  // namespace

HLE_STDCALL(D3D_BlockOnResource, 1) {
    uint32_t res = a[0];
    if (res && g_backend) {
        std::lock_guard<std::recursive_mutex> lock(g_lock);
        uint32_t type = R32(res + kResCommon) & kTypeMask;
        if (type == kTypeTexture || type == kTypeSurface) {
            uint32_t data = mem::VirtualFromPhysical(R32(res + kResData));
            LogBlockOnce(ctx, data);
            g_backend->Sync(data, 0);
        } else {
            g_backend->WaitResource(res);
        }
    }
    gpu::MarkDirty(res);
    return 0;
}
// lock(resource, face, level, locked, rect, flags): D3DLOCK_NOOVERWRITE skips the block above, yet a
// title may read what the GPU drew
HLE_WRAP(Lock2DSurface, 6) {
    uint32_t res = a[0];
    if ((a[5] & 0x20) && res && g_backend) {  // D3DLOCK_NOOVERWRITE
        std::lock_guard<std::recursive_mutex> lock(g_lock);
        g_backend->SyncLate(mem::VirtualFromPhysical(R32(res + kResData)));
    }
}
HLE_STDCALL(D3DResource_BlockUntilNotBusy, 1) {
    if (a[0] && g_backend) {
        std::lock_guard<std::recursive_mutex> lock(g_lock);
        g_backend->WaitResource(a[0]);
    }
    gpu::MarkDirty(a[0]);
    return 0;
}
HLE_STDCALL(D3D_BlockOnNonSurfaceResource, 1) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (!R32(kDevicePtr)) return 0;  // original helper does not touch the resource without a device
    // Host batches track the resource directly; guest GPU timestamps are not host fence IDs.
    if (a[0] && g_backend) g_backend->WaitResource(a[0]);
    gpu::MarkDirty(a[0]);
    return 0;  // original API is void, RET 4
}
HLE_STDCALL(D3DResource_IsBusy, 1) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    return a[0] && g_backend && g_backend->Busy(a[0]) ? 1 : 0;
}
HLE_STDCALL(D3D_BlockOnTime, 2) { return 0; }
HLE_STDCALL(D3DDevice_BlockOnFence, 1) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (g_backend) g_backend->WaitFence(a[0]);
    return 0;
}
HLE_STDCALL(D3DDevice_InsertFence, 0) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    return g_backend ? g_backend->Fence() : 0;
}
HLE_STDCALL(D3DDevice_IsFencePending, 1) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    return g_backend && g_backend->FencePending(a[0]) ? 1 : 0;
}
HLE_STDCALL(D3D_SetFence, 1) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    return g_backend ? g_backend->Fence() : 0;
}
HLE_STDCALL(D3D_KickOffAndWaitForIdle, 0) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (g_backend) g_backend->Flush();
    return 0;
}
HLE_FASTCALL(CDevice_KickOff, 0) { return 0; }

HLE_STDCALL(D3DDevice_MakeSpace, 0) {
    LOG_FIRST(16, "d3d: MakeSpace from %08X, some caller still pushes hardware commands", R32(ctx.esp));
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    return ScratchPush();
}
HLE_STDCALL(D3D_MakeRequestedSpace, 2) {
    LOG_FIRST(16, "d3d: MakeRequestedSpace from %08X", R32(ctx.esp));
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    return ScratchPush();
}

HLE_STDCALL(D3DDevice_BlockUntilVerticalBlank, 0) {
    using clock = std::chrono::steady_clock;
    static const auto origin = clock::now();
    constexpr auto period = std::chrono::nanoseconds(16666667);
    // Wait for the next refresh boundary, rather than adding a refresh to the caller's work.
    const auto elapsed = clock::now() - origin;
    std::this_thread::sleep_until(origin + (elapsed / period + 1) * period);
    return 0;
}
HLE_STDCALL(D3DDevice_SetFlickerFilter, 1) { return 0; }
HLE_STDCALL(D3DDevice_SetSoftDisplayFilter, 1) { return 0; }
HLE_STDCALL(D3DDevice_EnableOverlay, 1) { return 0; }
// the front buffer, read back at the guest size, is kept for the next instance after a quick reboot, which may
// fade from it at its first frames
HLE_STDCALL(D3DDevice_PersistDisplay, 0) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    uint32_t front = g_buffers[0];
    uint32_t size = R32(front + kContainerSize);
    uint32_t pitch = ((size >> 24 & 0xFF) + 1) * 64;
    uint32_t height = (size >> 12 & 0xFFF) + 1;
    uint32_t bytes = pitch * height;
    uint32_t data = mem::VirtualFromPhysical(R32(front + kResData));
    if (g_backend) g_backend->Sync(data, bytes);
    uint32_t common = R32(front + kResCommon);
    kernel::SavePersistedDisplay(common, R32(front + kContainerFormat), size, HostPtr(data), bytes);
    LOGI("d3d: PersistDisplay, %u bytes", bytes);
    return 0;
}
HLE_STDCALL(D3DDevice_FlushVertexCache, 0) { return 0; }

namespace {
constexpr uint32_t kGammaRampBytes = 3 * 256;  // D3DGAMMARAMP: red, green, blue
}  // namespace

HLE_STDCALL(D3DDevice_SetGammaRamp, 2) {
    uint8_t ramp[kGammaRampBytes];
    std::memcpy(ramp, HostPtr(a[1]), kGammaRampBytes);
    if (g_backend) g_backend->SetGamma(ramp);
    return 0;
}

// targets and presentation

HLE_STDCALL(D3DDevice_SetRenderTarget, 2) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    Walk(Dev(kDevPush));
    uint32_t rt = a[0] ? a[0] : Dev(kDevRenderTarget);
    uint32_t zs = a[1];
    AddRef(ctx, rt);
    uint32_t old_rt = Dev(kDevRenderTarget);
    uint32_t old_zs = Dev(kDevDepth);
    SetDev(kDevRenderTarget, rt);
    SetDev(kDevDepth, zs);
    AddRef(ctx, zs);
    Release(ctx, old_rt);
    Release(ctx, old_zs);
    g_state.rt = SurfaceOf(rt);
    g_state.zs = SurfaceOf(zs);
    // SetRenderTarget resets the viewport to the whole target
    uint32_t w;
    uint32_t h;
    gpu::SurfaceSize(g_state.rt, w, h);
    g_state.viewport = {0, 0, w, h, 0.0f, 1.0f};
    UpdateViewportConstants();
    return 0;
}

HLE_STDCALL(D3DDevice_GetBackBuffer2, 1) {
    int32_t i = int32_t(a[0]);
    // -1 the front buffer, 0 and up the back buffers
    uint32_t back = std::min<uint32_t>(uint32_t(i) + 1, g_buffer_count - 1);
    uint32_t s = i < 0 ? g_buffers[0] : g_buffers[back];
    W32(s, R32(s) + 1);
    return s;
}

HLE_STDCALL(D3DDevice_GetRenderTarget2, 0) {
    uint32_t s = Dev(kDevRenderTarget);
    if (s) W32(s, R32(s) + 1);
    return s;
}

HLE_STDCALL(D3DDevice_GetDepthStencilSurface2, 0) {
    uint32_t s = Dev(kDevDepth);
    if (s) W32(s, R32(s) + 1);
    return s;
}

namespace {
std::atomic<uint32_t> g_presents{0};
uint64_t g_backend_presents = 0;

constexpr bool kGammaKnown = XDK_CDevice_GammaPending != xdk::kUnknown && XDK_CDevice_GammaRamps != xdk::kUnknown;

// the ramp an inlined SetGammaRamp left for the vertical blank that shows this swap
void ApplyPendingGamma() {
    if (!g_backend || !kGammaKnown) return;
    uint32_t i = Dev(kDevSwapCount) & 1;
    uint32_t pending = XDK_CDevice_GammaPending + i * 4;
    if (Dev(pending) != 1) return;
    SetDev(pending, 0);
    const void* ramp = HostPtr(kDevice + XDK_CDevice_GammaRamps + i * kGammaRampBytes);
    g_backend->SetGamma(static_cast<const uint8_t*>(ramp));
}

// like the XDK, the surfaces stay put and their memory rotates: titles keep back buffer pointers and copy its data
void RotateBuffers() {
    uint32_t last = g_buffers[g_buffer_count - 1];
    uint32_t data = R32(last + kResData);
    uint32_t lock = R32(last + kResLock);
    for (uint32_t i = g_buffer_count - 1; i > 0; i--) {
        W32(g_buffers[i] + kResData, R32(g_buffers[i - 1] + kResData));
        W32(g_buffers[i] + kResLock, R32(g_buffers[i - 1] + kResLock));
    }
    W32(g_buffers[0] + kResData, data);
    W32(g_buffers[0] + kResLock, lock);
}
}  // namespace

HLE_STDCALL(D3DDevice_Swap, 1) {
    game::WaitWhileUnfocused();
    app::SplashFirstFrame();
    // handed over from the previous instance: the window opens on the second frame, the first picture with
    // anything drawn over it right after
    if (app::HandingOver() && g_presents >= 2) {
        {
            std::lock_guard<std::recursive_mutex> lock(g_lock);
            if (g_backend) g_backend->Flush();
        }
        app::FinishHandover();
    }
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    g_presents++;
    // the kept display is shown until the title presents its own
    kernel::SetSavedDataAddress(0);
    ApplyPendingGamma();
    if (g_backend) {
        g_backend->Present(SurfaceOf(g_buffers[1]));
        // the title records one frame while the GPU draws the one before it: a GPU bound frame rate then paces the
        // game like a frame rate cap, and the frame times the game measures match the frames shown
        if (g_backend_presents) gpu::WaitGpuFrame(g_backend_presents - 1);
        g_backend_presents++;
    }
    app::PaceFrame();
    // The input model's frame boundary, as the SDK's Windows host publishes it in app::Pace: held keys, wheel
    // pulses and mouse velocity become the frame's snapshot here, once per Swap, before the game's next reads.
    input::AdvanceFrame(uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count()));
    RotateBuffers();
    g_state.rt = SurfaceOf(Dev(kDevRenderTarget));
    uint32_t n = Dev(kDevSwapCount) + 1;
    SetDev(kDevSwapCount, n);
    return n;
}

HLE_STDCALL(D3DDevice_Clear, 6) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    const uint8_t* rects = a[0] && a[1] ? static_cast<const uint8_t*>(HostPtr(a[1])) : nullptr;
    if (g_backend) g_backend->Clear(g_state, a[0], rects, a[2], a[3], ArgF(a, 4), a[5]);
    return 0;
}

HLE_STDCALL(D3DDevice_CopyRects, 5) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (g_backend) g_backend->Copy(SurfaceOf(a[0]), SurfaceOf(a[3]), a[2], a[1], a[4]);
    return 0;
}

HLE_STDCALL(D3DDevice_SetViewport, 1) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    Walk(Dev(kDevPush));
    uint32_t v = a[0];
    g_state.viewport = {R32(v), R32(v + 4), R32(v + 8), R32(v + 12), GF(v + 16), GF(v + 20)};
    g_state.scissor_count = 0;
    UpdateViewportConstants();
    return 0;
}

HLE_STDCALL(D3DDevice_SetScissors, 3) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    g_state.scissor_count = std::min<uint32_t>(a[0], 8);
    for (uint32_t i = 0; i < g_state.scissor_count * 4; i++) g_state.scissors[i] = R32(a[2] + i * 4);
    return 0;
}

HLE_STDCALL(D3DDevice_SetScreenSpaceOffset, 2) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    Walk(Dev(kDevPush));
    g_state.ss_offset_x = ArgF(a, 0);
    g_state.ss_offset_y = ArgF(a, 1);
    // v16: the XDK stores x + 0.53125 / y + 0.53125 in the device (layout.toml:29);
    // inlined game code (the movie VS setup) reads dev+0xEF8/+0xEFC, which stayed 0.0
    if (XDK_CDevice_ScreenSpaceOffset != xdk::kUnknown) {
        float ox = g_state.ss_offset_x + 0.53125f, oy = g_state.ss_offset_y + 0.53125f;
        std::memcpy(HostPtr(kDevice + XDK_CDevice_ScreenSpaceOffset), &ox, 4);
        std::memcpy(HostPtr(kDevice + XDK_CDevice_ScreenSpaceOffset + 4), &oy, 4);
    }
    UpdateViewportConstants();
    return 0;
}

// render states

HLE_FASTCALL(D3DDevice_SetRenderState_Simple, 0) {
    uint32_t method = a[0] & 0x1FFC;
    uint32_t value = a[1];
    g_state.simple[method >> 2] = value;
    return 0;
}

HLE_STDCALL(D3DDevice_SetRenderStateNotInline, 2) {
    uint32_t rs = a[0];
    uint32_t v = a[1];
    if (rs < gpu::kRsDeferredFirst) {
        uint32_t method = R32(kSimpleEncode + rs * 4) & 0x1FFC;
        g_state.simple[method >> 2] = v;
        // the XDK keeps D3D__RenderState[rs] too, and RenderWare skips a state equal to it: left stale, a blend
        // the engine meant to change stays (Blood Vision's glow added onto itself every frame, half the screen white)
        W32(kRenderState + rs * 4, v);
    } else if (rs < gpu::kRsMax) {
        SetComplex(rs, v);
    }
    return 0;
}

#define COMPLEX_STATE(name, rs)                       \
    HLE_STDCALL(D3DDevice_SetRenderState_##name, 1) { \
        SetComplex(rs, a[0]);                         \
        return 0;                                     \
    }
COMPLEX_STATE(PSTextureModes, gpu::kRsPsTextureModes)
COMPLEX_STATE(VertexBlend, gpu::kRsVertexBlend)
COMPLEX_STATE(FogColor, gpu::kRsFogColor)
COMPLEX_STATE(FillMode, gpu::kRsFillMode)
COMPLEX_STATE(BackFillMode, gpu::kRsBackFillMode)
COMPLEX_STATE(TwoSidedLighting, gpu::kRsTwoSidedLighting)
COMPLEX_STATE(NormalizeNormals, gpu::kRsNormalizeNormals)
COMPLEX_STATE(ZEnable, gpu::kRsZEnable)
COMPLEX_STATE(StencilEnable, gpu::kRsStencilEnable)
COMPLEX_STATE(StencilFail, gpu::kRsStencilFail)
COMPLEX_STATE(FrontFace, gpu::kRsFrontFace)
COMPLEX_STATE(CullMode, gpu::kRsCullMode)
COMPLEX_STATE(TextureFactor, gpu::kRsTextureFactor)
COMPLEX_STATE(LogicOp, gpu::kRsLogicOp)
COMPLEX_STATE(EdgeAntiAlias, gpu::kRsEdgeAntiAlias)
COMPLEX_STATE(MultiSampleAntiAlias, gpu::kRsMultiSampleAntiAlias)
COMPLEX_STATE(MultiSampleMask, gpu::kRsMultiSampleMask)
COMPLEX_STATE(MultiSampleMode, gpu::kRsMultiSampleMode)
COMPLEX_STATE(MultiSampleRenderTargetMode, gpu::kRsMultiSampleRenderTargetMode)
COMPLEX_STATE(ShadowFunc, gpu::kRsShadowFunc)
COMPLEX_STATE(LineWidth, gpu::kRsLineWidth)
COMPLEX_STATE(SampleAlpha, gpu::kRsSampleAlpha)
COMPLEX_STATE(Dxt1NoiseEnable, gpu::kRsDxt1NoiseEnable)
COMPLEX_STATE(YuvEnable, gpu::kRsYuvEnable)
COMPLEX_STATE(OcclusionCullEnable, gpu::kRsOcclusionCullEnable)
COMPLEX_STATE(StencilCullEnable, gpu::kRsStencilCullEnable)
COMPLEX_STATE(RopZCmpAlwaysRead, gpu::kRsRopZCmpAlwaysRead)
COMPLEX_STATE(RopZRead, gpu::kRsRopZRead)
COMPLEX_STATE(DoNotCullUncompressed, gpu::kRsDoNotCullUncompressed)

HLE_STDCALL(D3DDevice_SetTextureState_TexCoordIndex, 2) {
    g_state.tss[a[0] & 3][gpu::kTssTexCoordIndex] = a[1];
    W32(kTextureState + ((a[0] & 3) * kStageStates + gpu::kTssTexCoordIndex) * 4, a[1]);
    return 0;
}
HLE_STDCALL(D3DDevice_SetTextureState_BumpEnv, 3) {
    if (a[1] >= gpu::kTssBumpEnvMat00 && a[1] <= gpu::kTssBumpEnvLOffset) g_state.tss[a[0] & 3][a[1]] = a[2];
    return 0;
}
HLE_STDCALL(D3DDevice_SetTextureState_BorderColor, 2) {
    g_state.tss[a[0] & 3][gpu::kTssBorderColor] = a[1];
    return 0;
}
HLE_STDCALL(D3DDevice_SetTextureState_ColorKeyColor, 2) {
    g_state.tss[a[0] & 3][gpu::kTssColorKeyColor] = a[1];
    return 0;
}
HLE_STDCALL(D3DDevice_SetTextureStageStateNotInline, 3) {
    uint32_t stage = a[0] & 3;
    uint32_t type = a[1];
    uint32_t v = a[2];
    if (type < gpu::kTssCount) {
        g_state.tss[stage][type] = v;
        W32(kTextureState + (stage * kStageStates + type) * 4, v);
    }
    return 0;
}

namespace {
// the XDK's transform types: view 0, projection 1, texture 2 to 5, world 6 to 9; the renderer keeps Direct3D 8's
// numbers (view 2, projection 3, texture 16, world 256)
uint32_t D3D8TransformType(uint32_t t) {
    if (t < 2) return t + 2;
    if (t < 6) return t + 14;
    return t + 250;
}
}  // namespace

// the device copy is what GetTransform reads
HLE_STDCALL(D3DDevice_SetTransform, 2) {
    uint32_t t = a[0];
    if (t >= 10) return 0;
    std::memcpy(HostPtr(kDevice + kDevTransforms + t * 64), HostPtr(a[1]), 64);
    uint32_t pc = D3D8TransformType(t);
    std::memcpy(g_state.transforms[pc].data(), HostPtr(a[1]), 64);
    return 0;
}

HLE_STDCALL(D3DDevice_SetMaterial, 1) {
    std::memcpy(g_state.material.data(), HostPtr(a[0]), 17 * 4);
    return 0;
}

// the XDK keeps its own light lists, the renderer gets a copy
HLE_WRAP(D3DDevice_SetLight, 2) {
    uint32_t i = a[0];
    uint32_t l = a[1];
    if (i < 8 && l) {
        std::lock_guard<std::recursive_mutex> lock(g_lock);
        std::memcpy(g_state.lights[i].data(), HostPtr(l), 26 * 4);
    }
}
HLE_WRAP(D3DDevice_LightEnable, 2) {
    uint32_t i = a[0];
    uint32_t on = a[1];
    if (i < 8) {
        std::lock_guard<std::recursive_mutex> lock(g_lock);
        g_state.light_enable = on ? g_state.light_enable | 1u << i : g_state.light_enable & ~(1u << i);
    }
}

// resources in use

HLE_STDCALL(D3DDevice_SetTexture, 2) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    uint32_t stage = a[0] & 3;
    uint32_t tex = a[1];
    uint32_t old = Dev(kDevTextures + stage * 4);
    // bound again: the AddRef and Release would cancel out
    bool same = tex == old;
    if (!same) AddRef(ctx, tex);
    SetDev(kDevTextures + stage * 4, tex);
    if (!same) Release(ctx, old);
    g_state.textures[stage] = tex;
    W32(kDirtyFlags, R32(kDirtyFlags) | XDK_DirtyFlags_Texture);
    return 0;
}

// SetPalette(stage, palette): the colours a P8 texture of the stage looks up
HLE_STDCALL(D3DDevice_SetPalette, 2) {
    XDK_REQUIRE("d3d", XDK_KEY(CDevice_Palettes));
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    uint32_t stage = a[0] & 3;
    uint32_t pal = a[1];
    uint32_t old = Dev(kDevPalettes + stage * 4);
    AddRef(ctx, pal);
    SetDev(kDevPalettes + stage * 4, pal);
    Release(ctx, old);
    g_state.palettes[stage] = pal;
    return 0;
}

// SwitchTexture(method, data, format), fastcall: a swizzled texture of the bound one's shape replaces it. It is
// bound through a header of the stage's own holding the bound texture's fields with the new data and format.
HLE_FASTCALL(D3DDevice_SwitchTexture, 1) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    static uint32_t headers[4];
    // texture methods from 0x1B00, 0x40 per stage
    uint32_t stage = (((a[0] & 0x1FFC) - 0x1B00) >> 6) & 3;
    uint32_t cur = g_state.textures[stage];
    uint32_t& h = headers[stage];
    if (!h) h = mem::AllocSystem(kHeaderBytes);
    if (cur && cur != h) std::memcpy(HostPtr(h), HostPtr(cur), kHeaderBytes);
    W32(h + kResData, a[1]);
    W32(h + kContainerFormat, a[2]);
    g_state.textures[stage] = h;
    return 0;
}

HLE_STDCALL(D3DDevice_SetStreamSource, 3) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    uint32_t n = a[0] & 15;
    uint32_t vb = a[1];
    uint32_t stride = a[2];
    uint32_t stream = kStreams + n * kStreamSize;
    uint32_t old = R32(stream + XDK_Stream_Buffer);
    bool same = vb == old;
    if (!same) AddRef(ctx, vb);
    W32(stream + XDK_Stream_Stride, stride);
    W32(stream + XDK_Stream_Buffer, vb);
    if (!same) Release(ctx, old);
    g_state.streams[n] = {vb, stride};
    return 0;
}

HLE_STDCALL(D3DDevice_SetIndices, 2) {
    XDK_REQUIRE("d3d", XDK_DATA(D3D_IndexData));
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    uint32_t ib = a[0];
    uint32_t old = Dev(kDevIndexBuffer);
    bool same = ib == old;
    if (!same) AddRef(ctx, ib);
    W32(kIndexData, ib ? R32(ib + kResData) : 0);
    SetDev(kDevIndexBuffer, ib);
    SetDev(kDevBaseVertex, a[1]);
    if (!same) Release(ctx, old);
    g_state.index_buffer = ib;
    g_state.index_data = ib ? R32(ib + kResData) : 0;
    g_state.base_vertex = a[1];
    return 0;
}

// shaders

bool ShaderTraceSpan(uint32_t address, uint32_t bytes);

uint32_t VertexProgramError(const char* reason, uint32_t result) {
    LOG_FIRST(32, "d3d: vertex program %s; returning %08X", reason, result);
    return result;
}

void SetVertexSelectionState(uint32_t handle, uint32_t start) {
    g_state.vs_handle = handle;
    // Public query state is distinct from the SDK's private declaration object pointer.
    if (XDK_CDevice_VertexShaderHandle != xdk::kUnknown) SetDev(XDK_CDevice_VertexShaderHandle, handle);
    if (XDK_CDevice_VertexProgramStart != xdk::kUnknown) SetDev(XDK_CDevice_VertexProgramStart, start);
}

uint32_t ReadVertexProgram(const VertexProgramState& bank, uint32_t start, std::vector<uint32_t>& words) {
    words.clear();
    for (uint32_t i = start; i < kVertexProgramSlots; i++) {
        if (!bank.valid[i]) return VertexProgramError("selection reaches an unloaded instruction", 0x80004005u);
        const auto& w = bank.words[i];
        uint32_t mac = w[1] >> 21 & 15, ilu = w[1] >> 25 & 7;
        bool output = (w[3] & 0xF000) && ((w[3] & 4) ? ilu != 0 : mac != 0 && mac != 13);
        if (mac > 13 || (output && !(w[3] & 0x800)))
            return VertexProgramError("opcode or constant-writing instruction is unsupported", 0x80004001u);
        words.insert(words.end(), w.begin(), w.end());
        if (w[3] & 1) return 0;
    }
    return VertexProgramError("selection has no final instruction", 0x80004005u);
}

void PublishVertexProgram(VertexProgramState bank, const std::vector<uint32_t>& words, uint32_t handle) {
    // A submitted shader owns its words. Replacing the active range must not mutate queued draws or their cached hash.
    if (g_vertex_program.error || g_vertex_program.declaration != bank.declaration || !g_state.vs ||
        g_state.vs->program_type != 0x2078 || g_state.vs->program != words) {
        auto effective = std::make_shared<gpu::VertexShader>(*bank.declaration);
        effective->program = words;
        effective->program_type = 0x2078;
        effective->hash = 0;
        g_state.vs = std::move(effective);
    }
    g_state.vs_handle = handle;
    bank.error = 0;
    g_vertex_program = std::move(bank);
}

uint32_t WriteVertexProgram(VertexProgramState& bank, uint32_t slot, const uint32_t* words, uint32_t count) {
    if (slot > kVertexProgramSlots || count > kVertexProgramSlots - slot)
        return VertexProgramError("upload range exceeds instruction memory", 0x80070057u);
    for (uint32_t i = 0; i < count; i++) {
        std::copy_n(words + i * 4, 4, bank.words[slot + i].begin());
        bank.valid[slot + i] = true;
    }
    return 0;
}

uint32_t CommitVertexUpload(VertexProgramState bank) {
    if (bank.selected) {
        std::vector<uint32_t> words;
        if (uint32_t error = ReadVertexProgram(bank, bank.start, words)) {
            // Instruction writes persist, including split uploads. Block draws until the selected range is executable.
            bank.error = error;
            g_vertex_program = std::move(bank);
            return error;
        }
        PublishVertexProgram(std::move(bank), words, g_state.vs_handle);
    } else {
        bank.error = 0;
        g_vertex_program = std::move(bank);
    }
    return 0;
}

uint32_t LoadVertexProgramHandle(const std::shared_ptr<gpu::VertexShader>& shader, uint32_t slot, bool select) {
    if (shader->program_type && shader->program_type != 0x2078)
        return VertexProgramError("state/read-write shader type is unsupported", 0x80004001u);
    if (shader->program.size() % 4 || shader->program.size() / 4 > kVertexProgramSlots)
        return VertexProgramError("stored program length is invalid", 0x80070057u);
    Walk(Dev(kDevPush));  // earlier raw constants precede this handle's declaration constants
    auto bank = g_vertex_program;
    if (uint32_t error = WriteVertexProgram(bank, slot, shader->program.data(), uint32_t(shader->program.size() / 4))) return error;
    if (select) {
        bank.declaration = shader;
        bank.start = slot;
        bank.selected = !shader->program.empty();
    }
    uint32_t error = CommitVertexUpload(std::move(bank));
    // Declaration constants are part of the handle's load packets, never part of Select or raw upload.
    for (const auto& [reg, value] : shader->constants)
        LoadVertexConstants(reg, value.data(), 4);
    // v14 diagnostic: declaration constants of the loaded VS for the movie
    // shader's c96/c97 (vsc slots 96/97). A shader that declares 96/97 is
    // logged on every load (capped at 32/session); shaders without them are
    // logged only for the first 1024 loads (v16: raised from 16, which the
    // session-45 log hit exactly at 8.804 s and hid later loads), so the
    // movie load cannot be hidden behind unrelated shaders.
    {
        const std::array<float, 4>* c96 = nullptr;
        const std::array<float, 4>* c97 = nullptr;
        for (const auto& [reg, value] : shader->constants) {
            if (reg == 96) c96 = &value;
            else if (reg == 97) c97 = &value;
        }
        static unsigned vsdef_hits = 0, vsdef_absent = 0;
        if ((c96 || c97) ? vsdef_hits < 32 : vsdef_absent < 1024) {
            if (c96 || c97) ++vsdef_hits; else ++vsdef_absent;
            if (c96 && c97)
                LOGI("movie: vsdef handle=%08X ndefs=%zu reg96=(%.4f,%.4f,%.4f,%.4f) reg97=(%.4f,%.4f,%.4f,%.4f)",
                     shader->handle, shader->constants.size(), (*c96)[0], (*c96)[1], (*c96)[2], (*c96)[3],
                     (*c97)[0], (*c97)[1], (*c97)[2], (*c97)[3]);
            else if (c96)
                LOGI("movie: vsdef handle=%08X ndefs=%zu reg96=(%.4f,%.4f,%.4f,%.4f) reg97=absent",
                     shader->handle, shader->constants.size(), (*c96)[0], (*c96)[1], (*c96)[2], (*c96)[3]);
            else if (c97)
                LOGI("movie: vsdef handle=%08X ndefs=%zu reg96=absent reg97=(%.4f,%.4f,%.4f,%.4f)",
                     shader->handle, shader->constants.size(), (*c97)[0], (*c97)[1], (*c97)[2], (*c97)[3]);
            else
                LOGI("movie: vsdef handle=%08X ndefs=%zu reg96=absent reg97=absent",
                     shader->handle, shader->constants.size());
        }
    }
    if (select) {
        SetVertexSelectionState(shader->handle, slot);
        if (shader->program.empty()) g_state.vs = shader;
    }
    return error;
}

HLE_STDCALL(D3DDevice_CreateVertexShader, 4) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    uint32_t decl = a[0];
    uint32_t func = a[1];
    uint32_t out = a[2];
    auto vs = std::make_shared<gpu::VertexShader>();
    if (decl) {
        for (uint32_t i = 0; i < 1024; i++) {
            uint32_t t = R32(decl + i * 4);
            vs->decl.push_back(t);
            if (t == 0xFFFFFFFF) break;
        }
    }
    if (func) {
        uint32_t hdr = R32(func);
        vs->program_type = hdr & 0xFFFF;
        uint32_t n = hdr >> 16;
        for (uint32_t i = 0; i < n * 4; i++) vs->program.push_back(R32(func + 4 + i * 4));
    }
    gpu::ParseDeclaration(*vs);
    uint32_t rec = mem::AllocSystem(16, 16);
    vs->handle = rec | 1;
    g_vs[vs->handle] = vs;
    W32(out, vs->handle);
    LOG_FIRST(64, "d3d: vertex shader %08X, %zu decl tokens, %zu instructions, type %X", vs->handle, vs->decl.size(),
              vs->program.size() / 4, vs->program_type);
    return 0;
}

HLE_STDCALL(D3DDevice_DeleteVertexShader, 1) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    auto it = g_vs.find(a[0]);
    if (it != g_vs.end()) {
        mem::FreeSystem(a[0] & ~1u);
        g_vs.erase(it);
    }
    return 0;
}

HLE_STDCALL(D3DDevice_GetVertexShaderFunction, 3) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    auto it = g_vs.find(a[0]);
    uint32_t words = it == g_vs.end() ? 0 : uint32_t(it->second->program.size());
    uint32_t need = words ? 4 + words * 4 : 0, room = R32(a[2]);
    W32(a[2], need);
    if (need > room) return a[1] ? 0x88760867 : 0;  // D3DERR_MOREDATA
    if (!a[1] || !need) return 0;
    W32(a[1], it->second->program_type | words / 4 << 16);
    for (uint32_t i = 0; i < words; i++) W32(a[1] + 4 + i * 4, it->second->program[i]);
    return 0;
}

HLE_STDCALL(D3DDevice_SetVertexShader, 1) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    uint32_t h = a[0];
    if (h & 1) {
        auto it = g_vs.find(h);
        if (it == g_vs.end()) return VertexProgramError("Set uses an unknown handle", 0x80070057u);
        return LoadVertexProgramHandle(it->second, 0, true);
    }
    g_vertex_program.declaration.reset();
    g_vertex_program.selected = false;
    g_vertex_program.error = 0;
    SetVertexSelectionState(h, 0);
    g_state.vs = nullptr;
    return 0;
}

HLE_FASTCALL(D3DDevice_SetVertexShaderConstant1Fast, 0) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    Walk(Dev(kDevPush));
    LoadVertexConstants(a[0], HostPtr(a[1]), 4);
    // v16 diagnostic: when the game writes c96/c97 (the movie VS setup), dump
    // the device fields its computation reads, once per session. With the fix
    // the expected values are 1.0, 1.0, 0,0,640,480, 0.0, 1.0, 16777215.0,
    // 1.0, 1.0, <non-zero>, <non-zero>; without it dev96C/dev970/sso read 0.0.
    if ((a[0] == 96 || a[0] == 97)) {
        static bool dev_dumped = false;
        if (!dev_dumped) {
            dev_dumped = true;
            float dev96c = XDK_CDevice_BackBufferScale != xdk::kUnknown ? GF(kDevice + XDK_CDevice_BackBufferScale) : 0.0f;
            float dev970 = XDK_CDevice_BackBufferScale != xdk::kUnknown ? GF(kDevice + XDK_CDevice_BackBufferScale + 4) : 0.0f;
            uint32_t vpx = XDK_CDevice_Viewport != xdk::kUnknown ? R32(kDevice + XDK_CDevice_Viewport) : g_state.viewport.x;
            uint32_t vpy = XDK_CDevice_Viewport != xdk::kUnknown ? R32(kDevice + XDK_CDevice_Viewport + 4) : g_state.viewport.y;
            uint32_t vpw = XDK_CDevice_Viewport != xdk::kUnknown ? R32(kDevice + XDK_CDevice_Viewport + 8) : g_state.viewport.w;
            uint32_t vph = XDK_CDevice_Viewport != xdk::kUnknown ? R32(kDevice + XDK_CDevice_Viewport + 12) : g_state.viewport.h;
            float minz = XDK_CDevice_Viewport != xdk::kUnknown ? GF(kDevice + XDK_CDevice_Viewport + 16) : g_state.viewport.min_z;
            float maxz = XDK_CDevice_Viewport != xdk::kUnknown ? GF(kDevice + XDK_CDevice_Viewport + 20) : g_state.viewport.max_z;
            float ssox = XDK_CDevice_ScreenSpaceOffset != xdk::kUnknown ? GF(kDevice + XDK_CDevice_ScreenSpaceOffset) : 0.0f;
            float ssoy = XDK_CDevice_ScreenSpaceOffset != xdk::kUnknown ? GF(kDevice + XDK_CDevice_ScreenSpaceOffset + 4) : 0.0f;
            LOGI("movie: dev96C=%f dev970=%f vp=%d,%d,%d,%d minz=%f maxz=%f zscale=%f ssx=%f ssy=%f sso=%f,%f",
                 dev96c, dev970, (int)vpx, (int)vpy, (int)vpw, (int)vph, minz, maxz, GF(kDevice + kDevZScale),
                 GF(kDevice + kDevSuperX), GF(kDevice + kDevSuperY), ssox, ssoy);
        }
    }
    return 0;
}

HLE_FASTCALL(D3DDevice_SetVertexShaderConstant1, 0) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    Walk(Dev(kDevPush));
    LoadVertexConstants(a[0], HostPtr(a[1]), 4);
    return 0;
}

HLE_FASTCALL(D3DDevice_SetVertexShaderConstant4, 0) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    Walk(Dev(kDevPush));
    LoadVertexConstants(a[0], HostPtr(a[1]), 16);
    return 0;
}

HLE_FASTCALL(D3DDevice_SetVertexShaderConstantNotInlineFast, 1) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    Walk(Dev(kDevPush));
    LoadVertexConstants(a[0], HostPtr(a[1]), a[2]);
    return 0;
}

HLE_STDCALL(D3DDevice_LoadVertexShader, 2) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    auto it = g_vs.find(a[0]);
    if (it == g_vs.end()) return VertexProgramError("Load uses an unknown handle", 0x80070057u);
    return LoadVertexProgramHandle(it->second, a[1], false);
}

bool ShaderTraceSpan(uint32_t address, uint32_t bytes) {
    uint64_t end = uint64_t(address) + bytes;
    if (!address || end > (uint64_t(1) << 32)) return false;
    for (uint64_t page = address & ~(mem::kPage - 1u); page < end; page += mem::kPage)
        if (!mem::IsCommitted(uint32_t(page))) return false;
    return true;
}

void TraceVertexProgram(X86Context& ctx, uint32_t program, uint32_t slot) {
    if (!diag::Perf()) return;
    static std::atomic<unsigned> calls{0};
    unsigned call = calls.fetch_add(1, std::memory_order_relaxed);
    if (call >= 32) return;
    uint32_t caller = ShaderTraceSpan(ctx.esp, 4) ? R32(ctx.esp) : 0;
    if (!ShaderTraceSpan(program, 4)) {
        LOGR("d3d raw-vp call=%u caller=%08X program=%08X slot=%u unreadable header; host upload",
             call, caller, program, slot);
        return;
    }
    uint32_t header = R32(program), count = header >> 16;
    // The header type is diagnostic only: the original raw uploader ignores its low16 bits.
    constexpr uint32_t slots = 136;
    bool bounded = slot <= slots && count <= slots - slot;
    bool readable = bounded && ShaderTraceSpan(program, 4 + count * 16);
    LOGR("d3d raw-vp call=%u caller=%08X program=%08X slot=%u header=%08X instructions=%u capture=%s; host upload",
         call, caller, program, slot, header, count, !bounded ? "outside136slots" : readable ? "complete" : "unreadable");
    if (!readable) return;
    std::array<uint32_t, slots * 4> words{};
    std::memcpy(words.data(), HostPtr(program + 4), count * 16);
    for (uint32_t first = 0; first < count * 4; first += 32) {
        char line[32 * 9 + 1]{};
        uint32_t n = std::min(32u, count * 4 - first);
        for (uint32_t i = 0; i < n; i++) std::snprintf(line + i * 9, 10, "%08X ", words[first + i]);
        LOGR("d3d raw-vp words call=%u first=%u count=%u %s", call, first, n, line);
    }
}

#if HAS_D3DDevice_LoadVertexShaderProgram
HLE_STDCALL(D3DDevice_LoadVertexShaderProgram, 2) {
    TraceVertexProgram(ctx, a[0], a[1]);
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (!ShaderTraceSpan(a[0], 4)) return 0x80070057u;
    uint32_t count = R32(a[0]) >> 16;
    if (a[1] > kVertexProgramSlots || count > kVertexProgramSlots - a[1] ||
        !ShaderTraceSpan(a[0], 4 + count * 16)) return 0x80070057u;
    std::array<uint32_t, kVertexProgramSlots * 4> words{};
    std::memcpy(words.data(), HostPtr(a[0] + 4), count * 16);
    auto bank = g_vertex_program;
    if (uint32_t error = WriteVertexProgram(bank, a[1], words.data(), count)) return error;
    return CommitVertexUpload(std::move(bank));
}
#endif

void TraceVertexSelection(X86Context& ctx, uint32_t handle, uint32_t slot) {
    if (!diag::Perf()) return;
    static std::atomic<unsigned> calls{0};
    unsigned call = calls.fetch_add(1, std::memory_order_relaxed);
    if (call >= 64) return;
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    auto it = g_vs.find(handle);
    const auto* requested = it == g_vs.end() ? nullptr : it->second.get();
    uint32_t caller = ShaderTraceSpan(ctx.esp, 4) ? R32(ctx.esp) : 0;
    LOGR("d3d select-vp call=%u caller=%08X handle=%08X slot=%u known=%u decl_tokens=%zu stored_words=%zu host_handle=%08X host_words=%zu before selection",
         call, caller, handle, slot, requested != nullptr, requested ? requested->decl.size() : 0,
         requested ? requested->program.size() : 0, g_state.vs_handle, g_state.vs ? g_state.vs->program.size() : 0);
}

HLE_STDCALL(D3DDevice_SelectVertexShader, 2) {
    TraceVertexSelection(ctx, a[0], a[1]);
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (a[1] >= kVertexProgramSlots) return 0x80070057u;
    auto bank = g_vertex_program;
    uint32_t handle = a[0] ? a[0] : g_state.vs_handle;
    if (a[0]) {
        auto it = g_vs.find(a[0]);
        if (it == g_vs.end()) return VertexProgramError("Select uses an unknown handle", 0x80070057u);
        bank.declaration = it->second;
    }
    if (!bank.declaration) return VertexProgramError("Select has no programmable declaration", 0x80004001u);
    if (bank.declaration->program_type && bank.declaration->program_type != 0x2078)
        return VertexProgramError("state/read-write selection is unsupported", 0x80004001u);
    bank.start = a[1];
    bank.selected = true;
    SetVertexSelectionState(handle, a[1]);
    std::vector<uint32_t> words;
    if (uint32_t error = ReadVertexProgram(bank, bank.start, words)) {
        bank.error = error;
        g_vertex_program = std::move(bank);
        g_state.vs_handle = handle;
        return error;
    }
    PublishVertexProgram(std::move(bank), words, handle);
    return 0;
}
HLE_STDCALL(D3DDevice_SetShaderConstantMode, 1) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    Walk(Dev(kDevPush));
    g_own_constants = a[0] & 0x10;  // D3DSCM_NORESERVEDCONSTANTS
    UpdateViewportConstants();
    return 0;
}

HLE_STDCALL(D3DDevice_CreatePixelShader, 2) {
    XDK_REQUIRE("d3d", XDK_KEY(PixelShader_Definition));
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    uint32_t definition = XDK_PixelShader_Definition + 4;
    uint32_t rec = mem::AllocSystem(definition + sizeof(gpu::PixelShader::def), 16);
    if (!rec) return 0x8007000E;
    // Recompiled callers inspect and clone the XDK object, including its inline definition.
    W32(rec, 1);
    W32(rec + 4, 1);
    W32(rec + XDK_PixelShader_Definition, rec + definition);
    std::memcpy(HostPtr(rec + definition), HostPtr(a[0]), sizeof(gpu::PixelShader::def));
    auto ps = std::make_shared<gpu::PixelShader>();
    std::memcpy(ps->def, HostPtr(rec + definition), sizeof(ps->def));
    ps->handle = rec;
    g_ps[rec] = ps;
    W32(a[1], rec);
    return 0;
}

HLE_STDCALL(D3DDevice_DeletePixelShader, 1) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    W32(a[0], R32(a[0]) - 1);
    if (!R32(a[0])) {
        // Only allocations made by this HLE belong to its system-memory allocator.
        if (g_ps.erase(a[0]) && R32(a[0] + 4)) mem::FreeSystem(a[0]);
    }
    return 0;
}

HLE_STDCALL(D3DDevice_SetPixelShader, 1) {
    XDK_REQUIRE("d3d", XDK_KEY(PixelShader_Definition), XDK_KEY(CDevice_PixelShader));
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    SetDev(XDK_CDevice_PixelShader, a[0]);
    g_state.ps = nullptr;
    if (!a[0]) return 0;
    const void* def = HostPtr(R32(a[0] + XDK_PixelShader_Definition));
    static std::unordered_map<uint32_t, std::shared_ptr<gpu::PixelShader>> made;
    auto it = g_ps.find(a[0]);
    auto& ps = it != g_ps.end() ? it->second : made[a[0]];
    if (!ps || std::memcmp(ps->def, def, sizeof(ps->def))) {
        ps = std::make_shared<gpu::PixelShader>();
        ps->handle = a[0];
        std::memcpy(ps->def, def, sizeof(ps->def));
    }
    g_state.ps = ps;
    // the definition loads the combiner state like the XDK pushes it
    const uint32_t* d = g_state.ps->def;
    auto put = [&](uint32_t method, uint32_t v) { g_state.simple[method >> 2] = v; };
    for (int i = 0; i < 8; i++) {
        put(gpu::kMPsAlphaInputs + i * 4, d[0 + i]);
        put(gpu::kMPsConstant0 + i * 4, d[10 + i]);
        put(gpu::kMPsConstant1 + i * 4, d[18 + i]);
        put(gpu::kMPsAlphaOutputs + i * 4, d[26 + i]);
        put(gpu::kMPsRgbInputs + i * 4, d[34 + i]);
        put(gpu::kMPsRgbOutputs + i * 4, d[45 + i]);
    }
    put(gpu::kMPsFinalAbcd, d[8]);
    put(gpu::kMPsFinalEfgh, d[9]);
    put(gpu::kMPsCompareMode, d[42]);
    put(gpu::kMPsFinalConstant0, d[43]);
    put(gpu::kMPsFinalConstant1, d[44]);
    put(gpu::kMPsCombinerCount, d[53]);
    put(gpu::kMPsDotMapping, d[55]);
    put(gpu::kMPsInputTexture, d[56]);
    SetComplex(gpu::kRsPsTextureModes, d[54]);
    return 0;
}

HLE_STDCALL(D3DDevice_SetPixelShaderConstant, 3) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    uint32_t reg = a[0];
    uint32_t src = a[1];
    uint32_t n = a[2];
    for (uint32_t i = 0; i < n && reg + i < kPsConstants; i++) {
        std::memcpy(g_state.psc[reg + i].data(), HostPtr(src + i * 16), 16);
    }
    gpu::ApplyPixelConstants(g_state, reg, n);
    return 0;
}

// drawing

// android debug: /storage/emulated/0/Darkwatch/drawcall.txt present -> once a second, the draw call sites (return
// address plus three ebp frames) and how many draws each made
void DebugDrawCaller(X86Context& ctx) {
    if constexpr (!kDebugTools) return;
    static bool on = false; static auto checked = std::chrono::steady_clock::time_point{};
    static std::map<std::array<uint32_t, 6>, unsigned> sites; static unsigned frames_draws = 0;
    const auto now = std::chrono::steady_clock::now();
    if (now - checked > std::chrono::seconds(1)) {
        checked = now;
        if (on) {
            std::vector<std::pair<unsigned, std::array<uint32_t, 6>>> v;
            for (auto& [k, c] : sites) v.push_back({c, k});
            std::sort(v.rbegin(), v.rend());
            LOGI("drawcall: %u draws, %zu sites", frames_draws, v.size());
            for (size_t i = 0; i < v.size() && i < 120; ++i)
                LOGI("drawcall: %6u %06X %06X %06X %06X %06X %06X", v[i].first, v[i].second[0], v[i].second[1], v[i].second[2], v[i].second[3], v[i].second[4], v[i].second[5]);
        }
        sites.clear(); frames_draws = 0;
        FILE* f = std::fopen("/storage/emulated/0/Darkwatch/drawcall.txt", "r");
        on = f != nullptr; if (f) std::fclose(f);
    }
    if (!on) return;
    // heuristic stack walk: words on the stack inside the title's code (the recompiler pushes real return addresses)
    std::array<uint32_t, 6> k{};
    int n = 0;
    for (uint32_t at = ctx.esp; n < 6 && at < ctx.esp + 0x600; at += 4) {
        if (!mem::IsCommitted(at)) break;
        const uint32_t v = R32(at);
        if (v >= 0x11000 && v < 0x260000) k[n++] = v;
    }
    ++sites[k]; ++frames_draws;
}

void DrawSource(uint32_t api, uint32_t caller) {
    bool capture = diag::CaptureEnabled();
    g_state.draw_api = capture ? api : 0;
    g_state.draw_caller = capture ? caller : 0;
}

HLE_STDCALL(D3DDevice_DrawVertices, 3) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    SyncDeferred();
    if (g_vertex_program.error) return g_vertex_program.error;
    DebugDrawCaller(ctx);
    DrawSource(SYM(D3DDevice_DrawVertices), !diag::CaptureEnabled() ? 0 : R32(ctx.esp));
    if (g_backend) g_backend->Draw(g_state, a[0], a[1], a[2], nullptr);
    return 0;
}

HLE_STDCALL(D3DDevice_DrawIndexedVertices, 3) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    SyncDeferred();
    if (g_vertex_program.error) return g_vertex_program.error;
    DebugDrawCaller(ctx);
    DrawSource(SYM(D3DDevice_DrawIndexedVertices), !diag::CaptureEnabled() ? 0 : R32(ctx.esp));
    const uint8_t* indices = a[2] ? static_cast<const uint8_t*>(HostPtr(a[2])) : nullptr;
    if (g_backend) g_backend->Draw(g_state, a[0], 0, a[1], indices);
    return 0;
}

// DrawVerticesUP(prim, count, vertices, stride): the vertices are copied to a ring the render thread reads, stream 0
// points there through a vertex buffer header for the draw. A half of the ring is written again once the draws
// that read it are done.
namespace {
constexpr uint32_t kUpRing = 4u << 20;
constexpr uint32_t kUpHalf = kUpRing / 2;
uint32_t g_up_ring = 0;
uint32_t g_up_pos = 0;
uint32_t g_up_header = 0;
uint32_t g_up_fence[2] = {};

uint32_t UpVertices(const void* src, uint32_t bytes) {
    if (!g_up_ring) {
        g_up_ring = mem::AllocContiguous(kUpRing, 0, 0xFFFFFFFF, 0x1000);
        g_up_header = mem::AllocSystem(kHeaderBytes);
        std::memset(HostPtr(g_up_header), 0, kHeaderBytes);
        W32(g_up_header + kResCommon, 1);  // a vertex buffer, one reference
    }
    bytes = std::min(bytes, kUpHalf);
    uint32_t room = (bytes + 63) & ~63u;
    uint32_t pos = g_up_pos + room > kUpRing ? 0 : g_up_pos;
    // the halves the last copy ended in and this one ends in
    uint32_t from = g_up_pos ? (g_up_pos - 1) / kUpHalf : 1;
    uint32_t to = (pos + room - 1) / kUpHalf;
    if (to != from) {
        g_up_fence[from] = g_backend->Fence();
        g_backend->WaitFence(g_up_fence[to]);
    }
    std::memcpy(HostPtr(g_up_ring + pos), src, bytes);
    g_up_pos = pos + room;
    W32(g_up_header + kResData, mem::PhysicalFromVirtual(g_up_ring + pos));
    return g_up_header;
}

void DrawUp(uint32_t prim, uint32_t count, const void* vertices, uint32_t stride, uint32_t api = 0, uint32_t caller = 0) {
    if (!g_backend || !count || !stride) return;
    if (g_vertex_program.error) return;
    SyncDeferred();
    auto stream = g_state.streams[0];
    g_state.streams[0] = {UpVertices(vertices, count * stride), stride};
    DrawSource(api, caller);
    g_backend->Draw(g_state, prim, 0, count, nullptr);
    g_state.streams[0] = stream;
}

// bytes per vertex of the bound format: stream 0 of the FVF or of the shader's declaration
uint32_t VertexBytes() {
    if (g_state.vs_handle & 1) return g_state.vs ? g_state.vs->stream_stride[0] : 0;
    gpu::VertexShader fvf;
    gpu::FvfInputs(g_state.vs_handle, fvf);
    return fvf.stream_stride[0];
}

uint32_t g_push_begin = 0;
}  // namespace

// Begin/End immediate mode. Titles inline Begin and the vertex data calls, so their commands are read from the
// scratch buffer.
namespace d3d {
namespace {
// push buffer methods: begin/end, inline vertices, vertex data of 2 floats, 4 bytes and 4 floats per slot
constexpr uint32_t kMBeginEnd = 0x17FC;
constexpr uint32_t kMInlineArray = 0x1818;
constexpr uint32_t kMVertexData2F = 0x1880;
constexpr uint32_t kMVertexData2FEnd = 0x1900;
constexpr uint32_t kMVertexData4UB = 0x1940;
constexpr uint32_t kMVertexData4UBEnd = 0x1980;
constexpr uint32_t kMVertexData4F = 0x1A00;
constexpr uint32_t kMVertexData4FEnd = 0x1B00;

constexpr uint32_t kImSlots = 16;
constexpr uint32_t kImFloats = kImSlots * 4;

uint32_t g_im_prim = 0;           // open primitive
uint32_t g_im_mask = 0;           // slots it wrote
float g_im_attr[kImFloats];       // 16 slots of x y z w
std::vector<float> g_im_vertices;  // every slot per vertex

// draws the open primitive: the slots it wrote are FLOAT4 inputs of the bound program, or of the fixed pipeline
void EndPrimitive() {
    struct Made {
        std::shared_ptr<gpu::VertexShader> from;
        std::shared_ptr<gpu::VertexShader> vs;
    };
    // the render thread tells shaders apart by pointer: one object per program and slot set, the program kept alive
    static std::map<std::pair<gpu::VertexShader*, uint32_t>, Made> made;
    static std::vector<float> packed;
    uint32_t prim = g_im_prim;
    uint32_t count = uint32_t(g_im_vertices.size() / kImFloats);
    uint32_t handle = g_state.vs_handle;
    g_im_prim = 0;
    if (!prim || !count) return;
    bool pretransformed = !(handle & 1) && (handle & 0xE) == 4;  // D3DFVF_XYZRHW
    if (pretransformed) LOG_FIRST(1, "d3d: pretransformed immediate mode vertices are not supported");
    auto bound = g_state.vs;
    auto from = handle & 1 ? bound : nullptr;
    Made& m = made[{from.get(), g_im_mask}];
    if (!m.vs) {
        m.from = from;
        m.vs = std::make_shared<gpu::VertexShader>();
        if (from) {
            m.vs->program = from->program;
            m.vs->program_type = from->program_type;
        }
        for (uint32_t s = 0; s < kImSlots; s++) {
            if (!(g_im_mask >> s & 1)) continue;
            m.vs->inputs[s] = {0, m.vs->stream_stride[0], 0x42};  // FLOAT4
            m.vs->stream_stride[0] += 16;
        }
    }
    packed.clear();
    for (uint32_t v = 0; v < count; v++) {
        for (uint32_t s = 0; s < kImSlots; s++) {
            const float* slot = &g_im_vertices[v * kImFloats + s * 4];
            if (g_im_mask >> s & 1) packed.insert(packed.end(), slot, slot + 4);
        }
    }
    g_state.vs = m.vs;
    g_state.vs_handle = handle | 1;
    DrawUp(prim, count, packed.data(), m.vs->stream_stride[0]);
    g_state.vs = bound;
    g_state.vs_handle = handle;
}

// one value of a method: begin/end opens or draws the primitive, vertex data fills a slot
void ApplyImmediateMethod(uint32_t m, uint32_t v) {
    float f;
    float* a = g_im_attr;
    bool last = true;  // the slot's last component
    std::memcpy(&f, &v, 4);
    if (m == kMBeginEnd) {  // 0 ends
        if (v) {
            g_im_prim = v;
            g_im_mask = 0;
            g_im_vertices.clear();
        } else {
            EndPrimitive();
        }
        return;
    }
    if (m >= kMVertexData2F && m < kMVertexData2FEnd) {  // 2 floats, z = 0 and w = 1
        a += (m - kMVertexData2F) / 8 * 4;
        last = (m - kMVertexData2F) / 4 & 1;
        a[last] = f;
        a[2] = 0;
        a[3] = 1;
    } else if (m >= kMVertexData4UB && m < kMVertexData4UBEnd) {  // 4 bytes
        a += (m - kMVertexData4UB) / 4 * 4;
        for (int c = 0; c < 4; c++) a[c] = (v >> c * 8 & 0xFF) / 255.0f;
    } else if (m >= kMVertexData4F && m < kMVertexData4FEnd) {  // 4 floats
        uint32_t component = (m - kMVertexData4F) / 4 & 3;
        a += (m - kMVertexData4F) / 16 * 4;
        last = component == 3;
        a[component] = f;
    } else {
        return;
    }
    if (!g_im_prim) return;
    g_im_mask |= 1u << (a - g_im_attr) / 4;
    // slot 0, the position, completes a vertex
    if (a == g_im_attr && last) g_im_vertices.insert(g_im_vertices.end(), g_im_attr, g_im_attr + kImFloats);
}

bool ApplyVertexConstantMethod(uint32_t method, uint32_t value) {
    if (method == 0x1EA4) {
        g_constant_load = std::min<uint32_t>(value, uint32_t(g_state.vsc.size()));
        if (value >= g_state.vsc.size()) LOG_FIRST(8, "d3d: raw vertex constant register %u is out of range", value);
        return true;
    }
    if (method < 0xB80 || method >= 0xC00) return false;
    uint32_t component = (method - 0xB80) / 4 % 4;
    if (g_constant_load >= g_state.vsc.size()) {
        LOG_FIRST(8, "d3d: raw vertex constant data exceeds register storage");
        return true;
    }
    std::memcpy(&g_state.vsc[g_constant_load][component], &value, sizeof(value));
    // v14 diagnostic: trace writes to vsc[96]/vsc[97] (the movie VS reads
    // c96/c97 from there). Only a completed float4 whose value changed is
    // logged, first 32 changes per session; the hot path pays one compare
    // when the slot is not 96/97.
    if (component == 3 && (g_constant_load == 96 || g_constant_load == 97)) {
        static std::array<std::array<float, 4>, 2> prev{};
        static unsigned seq = 0;
        const auto& cur = g_state.vsc[g_constant_load];
        std::array<float, 4>& old = prev[g_constant_load - 96];
        if (cur != old) {
            old = cur;
            if (seq < 32)
                LOGI("movie: vscwrite seq=%u reg=%u val=(%.4f,%.4f,%.4f,%.4f) vs_handle=%08X", seq,
                     g_constant_load, cur[0], cur[1], cur[2], cur[3], g_state.vs_handle);
            ++seq;
        }
    }
    if (component == 3) g_constant_load++;
    return true;
}

void LoadVertexConstants(uint32_t reg, const void* source, uint32_t words) {
    ApplyVertexConstantMethod(0x1EA4, reg);
    uint32_t room = (uint32_t(g_state.vsc.size()) - g_constant_load) * 4;
    if (words > room) LOG_FIRST(8, "d3d: vertex constant upload exceeds register storage");
    for (uint32_t i = 0; i < std::min(words, room); i++) {
        uint32_t value;
        std::memcpy(&value, static_cast<const uint8_t*>(source) + i * 4, 4);
        ApplyVertexConstantMethod(0xB80 + (i % 32) * 4, value);
    }
}

// reads the commands pushed since the last call: vertex data between a begin and an end is drawn, visibility tests
// are run, constants are loaded, the rest is skipped
void Walk(uint32_t end) {
    if (!g_walk || end < g_walk || end > g_scratch_push + g_scratch_size) return;
    uint32_t p = g_walk;
    for (; p + 4 <= end;) {
        // count in bits 18 to 28, bit 30 keeps the method for every value
        uint32_t head = R32(p);
        uint32_t method = head & 0x1FFC;
        uint32_t n = (head >> 18) & 0x7FF;
        if (head & 0xA0030003) { g_walk = end; return; }  // anything but a method header
        if (n * 4 > end - p - 4) break;  // retry the whole packet when its payload is published
        p += 4;
        for (uint32_t i = 0; i < n; i++, p += 4) {
            uint32_t m = head & 0x40000000 ? method : method + i * 4;
            uint32_t v = R32(p);
            if (ApplyVertexConstantMethod(m, v)) continue;
            ApplyImmediateMethod(m, v);
        }
    }
    g_walk = p;
}
}  // namespace
}  // namespace d3d

HLE_STDCALL(D3DDevice_DrawVerticesUP, 4) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    DrawUp(a[0], a[1], HostPtr(a[2]), a[3], SYM(D3DDevice_DrawVerticesUP),
           !diag::CaptureEnabled() ? 0 : R32(ctx.esp));
    return 0;
}

static void DrawPushedPrimitive(uint32_t prim, const std::vector<uint32_t>& vertices, uint32_t api = 0, uint32_t caller = 0) {
    uint32_t stride = VertexBytes();
    uint32_t bytes = uint32_t(vertices.size()) * 4;
    if (stride && bytes % stride == 0) {
        DrawUp(prim, bytes / stride, vertices.data(), stride, api, caller);
    } else {
        LOG_FIRST(8, "d3d: EndPush primitive %u dropped, %u bytes of vertices of %u", prim, bytes, stride);
    }
}

// BeginPush(dwords) hands out room for raw hardware commands, EndPush(end) runs what the title wrote there:
// a primitive between two begin/end writes with its vertices inline, any other method as a simple state.
HLE_STDCALL(D3DDevice_BeginPush, 1) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    g_push_begin = ScratchPush(a[0] * 4);
    return g_push_begin;
}

HLE_STDCALL(D3DDevice_EndPush, 1) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    static std::vector<uint32_t> vertices;
    uint32_t prim = 0;
    uint32_t end = a[0];
    for (uint32_t p = g_push_begin; g_push_begin && p + 4 <= end;) {
        // count in bits 18 to 28, bit 30 keeps the method for every value
        uint32_t head = R32(p);
        uint32_t method = head & 0x1FFC;
        uint32_t n = (head >> 18) & 0x7FF;
        p += 4;
        if ((head & 0xA0030003) || n * 4 > end - p) {  // anything but a method header
            LOG_FIRST(8, "d3d: EndPush stops at command %08X, %u bytes before the end", head, end - p);
            break;
        }
        for (uint32_t i = 0; i < n; i++, p += 4) {
            uint32_t m = head & 0x40000000 ? method : method + i * 4;
            uint32_t v = R32(p);
            if (ApplyVertexConstantMethod(m, v)) continue;
            if (m == kMInlineArray) {
                if (prim) vertices.push_back(v);
            } else if (m != kMBeginEnd) {
                if (m >> 2 < g_state.simple.size()) g_state.simple[m >> 2] = v;
            } else if (v) {
                prim = v;
                vertices.clear();
            } else if (prim) {
                DrawPushedPrimitive(prim, vertices, SYM(D3DDevice_EndPush),
                                    !diag::CaptureEnabled() ? 0 : R32(ctx.esp));
                prim = 0;
            }
        }
    }
    g_push_begin = 0;
    ScratchPush();
    return a[0];
}

// frame buffer compression tiles are the console's memory controller's business
HLE_STDCALL(D3DDevice_SetTile, 2) { return 0; }

HLE_STDCALL(D3DDevice_Begin, 1) {
    LOG_FIRST(4, "d3d: Begin/End immediate mode is not supported");
    return 0;
}
// the library's End pushes the end of the primitive, here it is drawn
HLE_STDCALL(D3DDevice_End, 0) {
    XDK_REQUIRE("d3d", XDK_KEY(CDevice_Flags));
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    Walk(Dev(kDevPush));
    EndPrimitive();
    SetDev(XDK_CDevice_Flags, Dev(XDK_CDevice_Flags) & ~0x1800u);
    return 0;
}

// [[hook]] behind an End the title inlined
void EndImmediate(X86Context&, uint8_t*) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    Walk(Dev(kDevPush));
}

/*
 * o2n-local: scene_taa (o2n/config.h), NVN service thread: the two passes
 * that turn the game's 3D scene, drawn a part of a texel aside each frame
 * (nvn_dk.c taa_*), into its picture: uptaa gathers the frames in an image
 * of the picture's size, uptaasharp sharpens that into the game's picture.
 * They run on a graphics queue of their own, as the upscalers of
 * nvn_upscale.c do and for the same reason: nothing the game's queue has
 * bound changes. The caller's fences put them in order.
 */

#include <switch.h>

#include <deko3d.h>
#include <string.h>

#include "nvn_priv.h"
#include "o2n/gfx.h"
#include "o2n/log.h"

#include "upscale_vsh_dksh.h"
#include "uptaa_fsh_dksh.h"
#include "uptaasharp_fsh_dksh.h"

#define TA_SLICES 4u
#define TA_SLICE 0x3000u
#define TA_CMD_SIZE 0x2800u
#define TA_O_UBO 0x2800u
#define TA_O_DESC 0x2900u
#define TA_O_SAMP 0x2A00u
#define TA_O_TS 0x2A80u
#define TA_DATA (TA_SLICES * TA_SLICE)
_Static_assert(TA_DATA % DK_MEMBLOCK_ALIGNMENT == 0, "data block size");

enum { TS_VS, TS_TAA, TS_SHARP, TS_COUNT };

typedef struct {
    float size[4], inv[4], par[4], m[4][4], dz[4], lin[4], ext[4], edge[4];
} TaUniforms;
_Static_assert(sizeof(TaUniforms) == 176, "std140 block");

static struct {
    bool tried, ready;
    DkMemBlock code, data, mem;
    DkShader sh[TS_COUNT];
    DkQueue q;
    DkCmdBuf cb;
    DkImage hist[2];
    uint32_t w, h, last; /* the history's size, and which of the two is the last result */
    DkFence fence[TA_SLICES];
    bool armed[TA_SLICES];
    uint32_t slice;
    DkRasterizerState rs;
    DkColorState cs;
    DkColorWriteState cws;
    DkDepthStencilState ds;
    float ms; /* the passes' GPU time, a running mean */
} g_ta;

static uint32_t ta_align(uint32_t v, uint32_t a)
{
    return (v + a - 1) & ~(a - 1);
}

static bool ta_setup(uint32_t w, uint32_t h)
{
    DkDevice dev = g_nvn.dev;
    const struct {
        const uint8_t *data;
        uint32_t size;
    } mods[TS_COUNT] = {
        {upscale_vsh_dksh, upscale_vsh_dksh_size},
        {uptaa_fsh_dksh, uptaa_fsh_dksh_size},
        {uptaasharp_fsh_dksh, uptaasharp_fsh_dksh_size},
    };
    uint32_t ctl[TS_COUNT], csz[TS_COUNT], off[TS_COUNT], total = 0;
    for (uint32_t i = 0; i < TS_COUNT; i++) {
        uint32_t f[4];
        memcpy(f, mods[i].data, sizeof(f));
        if (f[0] != 0x48534B44u || (uint64_t)f[2] + f[3] > mods[i].size || !f[3]) {
            return false;
        }
        ctl[i] = f[2];
        csz[i] = f[3];
        off[i] = total;
        total = ta_align(total + f[3], DK_SHADER_CODE_ALIGNMENT);
    }
    DkMemBlockMaker mm;
    dkMemBlockMakerDefaults(&mm, dev,
                            ta_align(total + DK_SHADER_CODE_UNUSABLE_SIZE, DK_MEMBLOCK_ALIGNMENT));
    mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code;
    g_ta.code = o2n_nvn_memblock(&mm);
    dkMemBlockMakerDefaults(&mm, dev, TA_DATA);
    g_ta.data = g_ta.code ? o2n_nvn_memblock(&mm) : NULL;
    if (!g_ta.data) {
        return false;
    }
    uint8_t *code = dkMemBlockGetCpuAddr(g_ta.code);
    const uint32_t e0 = o2n_nvn_dk_errors();
    for (uint32_t i = 0; i < TS_COUNT; i++) {
        memcpy(code + off[i], mods[i].data + ctl[i], csz[i]);
        DkShaderMaker sm;
        dkShaderMakerDefaults(&sm, g_ta.code, off[i]);
        sm.control = mods[i].data;
        dkShaderInitialize(&g_ta.sh[i], &sm);
        if (o2n_nvn_dk_errors() != e0 || !dkShaderIsValid(&g_ta.sh[i])) {
            return false;
        }
    }
    memset(dkMemBlockGetCpuAddr(g_ta.data), 0, TA_DATA);
    /* 10 bits a channel: the small share a new frame gets still moves the
       result by less than one of the screen's steps. */
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, dev);
    lm.flags = DkImageFlags_UsageRender;
    lm.format = DkImageFormat_RGB10A2_Unorm;
    lm.dimensions[0] = w;
    lm.dimensions[1] = h;
    DkImageLayout l;
    dkImageLayoutInitialize(&l, &lm);
    const uint32_t one = ta_align((uint32_t)dkImageLayoutGetSize(&l), dkImageLayoutGetAlignment(&l));
    dkMemBlockMakerDefaults(&mm, dev, ta_align(one * 2u, DK_MEMBLOCK_ALIGNMENT));
    mm.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
    g_ta.mem = o2n_nvn_dk_errors() == e0 ? o2n_nvn_memblock(&mm) : NULL;
    if (!g_ta.mem) {
        return false;
    }
    dkImageInitialize(&g_ta.hist[0], &l, g_ta.mem, 0);
    dkImageInitialize(&g_ta.hist[1], &l, g_ta.mem, one);
    g_ta.w = w;
    g_ta.h = h;
    DkQueueMaker qm;
    dkQueueMakerDefaults(&qm, dev);
    qm.flags = DkQueueFlags_Graphics | DkQueueFlags_MediumPrio | DkQueueFlags_DisableZcull;
    g_ta.q = dkQueueCreate(&qm);
    DkCmdBufMaker cbm;
    dkCmdBufMakerDefaults(&cbm, dev);
    g_ta.cb = g_ta.q ? dkCmdBufCreate(&cbm) : NULL;
    if (!g_ta.cb || o2n_nvn_dk_errors() != e0) {
        return false;
    }
    dkRasterizerStateDefaults(&g_ta.rs);
    g_ta.rs.cullMode = DkFace_None;
    dkColorStateDefaults(&g_ta.cs);
    dkColorWriteStateDefaults(&g_ta.cws);
    dkDepthStencilStateDefaults(&g_ta.ds);
    g_ta.ds.depthTestEnable = false;
    g_ta.ds.depthWriteEnable = false;
    O2N_INFO("NVN: scene_taa: the scene's frames are gathered at %ux%u (%u KiB)", w, h,
             (unsigned)(dkMemBlockGetSize(g_ta.mem) >> 10));
    return true;
}

bool o2n_taa_ready(uint32_t w, uint32_t h)
{
    if (!g_ta.tried) {
        g_ta.tried = true;
        g_ta.ready = ta_setup(w, h);
        if (!g_ta.ready) {
            O2N_ERR("NVN: scene_taa: the set-up failed; the game's own stretch stays");
        }
    }
    return g_ta.ready && w == g_ta.w && h == g_ta.h;
}

float o2n_taa_ms(void)
{
    return g_ta.ms;
}

static void ta_pass(uint32_t fs, const DkImageView *target, const DkResHandle *h, uint32_t n)
{
    DkCmdBuf cb = g_ta.cb;
    dkCmdBufBindRenderTarget(cb, target, NULL);
    DkViewport vp = {0.0f, 0.0f, (float)g_ta.w, (float)g_ta.h, 0.0f, 1.0f};
    dkCmdBufSetViewports(cb, 0, &vp, 1);
    DkScissor sc = {0, 0, g_ta.w, g_ta.h};
    dkCmdBufSetScissors(cb, 0, &sc, 1);
    const DkShader *pair[2] = {&g_ta.sh[TS_VS], &g_ta.sh[fs]};
    dkCmdBufBindShaders(cb, DkStageFlag_GraphicsMask, pair, 2);
    dkCmdBufBindTextures(cb, DkStage_Fragment, 0, h, n);
    dkCmdBufDraw(cb, DkPrimitive_Triangles, 3, 1, 0, 0);
}

bool o2n_taa_run(const O2nTaaFrame *f, const DkFence *before, const DkImageView *scene,
                 const DkImageView *depth, const DkImageView *out, DkFence *done)
{
    if (!g_ta.ready) {
        return false;
    }
    const uint32_t s = g_ta.slice, base = s * TA_SLICE;
    uint8_t *cpu = (uint8_t *)dkMemBlockGetCpuAddr(g_ta.data) + base;
    const DkGpuAddr gpu = dkMemBlockGetGpuAddr(g_ta.data) + base;
    volatile uint64_t *ts = (volatile uint64_t *)(cpu + TA_O_TS);
    if (g_ta.armed[s]) {
        dkFenceWait(&g_ta.fence[s], -1);
        g_ta.armed[s] = false;
        if (ts[1] && ts[3] > ts[1]) {
            const float ms = (float)((ts[3] - ts[1]) * 625u / 384u) / 1e6f;
            g_ta.ms = g_ta.ms > 0.0f ? g_ta.ms + (ms - g_ta.ms) * 0.1f : ms;
        }
    }
    g_ta.slice = (s + 1) % TA_SLICES;
    ts[0] = ts[1] = ts[2] = ts[3] = 0;
    TaUniforms u = {
        .size = {(float)f->w, (float)f->h, (float)g_ta.w, (float)g_ta.h},
        .inv = {1.0f / (float)f->w, 1.0f / (float)f->h, 1.0f / (float)g_ta.w, 1.0f / (float)g_ta.h},
        .par = {f->jx, f->jy, depth ? f->share : 1.0f, f->closer},
        .dz = {f->dz[0], f->dz[1], f->sharp, f->smooth},
        .lin = {f->lin[0], f->lin[1], f->in_place ? 1.0f : 0.0f, 0.0f},
        .ext = {f->ext[0], f->ext[1], f->ext[2], f->ext[3]},
        .edge = {f->edge[0], f->edge[1], f->edge[2], f->edge[3]},
    };
    memcpy(u.m, f->m, sizeof(u.m));
    memcpy(cpu + TA_O_UBO, &u, sizeof(u));
    DkImageView pv, nv;
    dkImageViewDefaults(&pv, &g_ta.hist[g_ta.last]);
    dkImageViewDefaults(&nv, &g_ta.hist[g_ta.last ^ 1u]);
    DkImageDescriptor *d = (DkImageDescriptor *)(cpu + TA_O_DESC);
    dkImageDescriptorInitialize(&d[0], scene, false, false);
    dkImageDescriptorInitialize(&d[1], depth ? depth : scene, false, false);
    dkImageDescriptorInitialize(&d[2], &pv, false, false);
    dkImageDescriptorInitialize(&d[3], &nv, false, false);
    DkSampler smp;
    dkSamplerDefaults(&smp);
    smp.wrapMode[0] = smp.wrapMode[1] = smp.wrapMode[2] = DkWrapMode_ClampToEdge;
    dkSamplerDescriptorInitialize((DkSamplerDescriptor *)(cpu + TA_O_SAMP), &smp);
    smp.minFilter = smp.magFilter = DkFilter_Linear;
    dkSamplerDescriptorInitialize((DkSamplerDescriptor *)(cpu + TA_O_SAMP) + 1, &smp);
    DkCmdBuf cb = g_ta.cb;
    dkCmdBufClear(cb);
    dkCmdBufAddMemory(cb, g_ta.data, base, TA_CMD_SIZE);
    dkCmdBufWaitFence(cb, (DkFence *)before);
    dkCmdBufReportCounter(cb, DkCounter_Timestamp, gpu + TA_O_TS);
    dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);
    dkCmdBufBindImageDescriptorSet(cb, gpu + TA_O_DESC, 4);
    dkCmdBufBindSamplerDescriptorSet(cb, gpu + TA_O_SAMP, 2);
    dkCmdBufBindRasterizerState(cb, &g_ta.rs);
    dkCmdBufBindColorState(cb, &g_ta.cs);
    dkCmdBufBindColorWriteState(cb, &g_ta.cws);
    dkCmdBufBindDepthStencilState(cb, &g_ta.ds);
    dkCmdBufBindVtxAttribState(cb, NULL, 0);
    dkCmdBufBindVtxBufferState(cb, NULL, 0);
    dkCmdBufBindUniformBuffer(cb, DkStage_Fragment, 0, gpu + TA_O_UBO, 0x100);
    const DkResHandle in[3] = {dkMakeTextureHandle(0, 0), dkMakeTextureHandle(1, 0),
                               dkMakeTextureHandle(2, 1)};
    ta_pass(TS_TAA, &nv, in, 3);
    dkCmdBufBarrier(cb, DkBarrier_Fragments, DkInvalidateFlags_Image);
    /* In place the scene is what this pass draws over: not bound. */
    const DkResHandle got[2] = {dkMakeTextureHandle(3, 1),
                                dkMakeTextureHandle(f->in_place ? 3 : 0, 0)};
    ta_pass(TS_SHARP, out, got, 2);
    dkCmdBufReportCounter(cb, DkCounter_Timestamp, gpu + TA_O_TS + 16);
    dkCmdBufSignalFence(cb, done, true);
    dkCmdBufSignalFence(cb, &g_ta.fence[s], false);
    g_ta.armed[s] = true;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    dkQueueSubmitCommands(g_ta.q, dkCmdBufFinishList(cb));
    dkQueueFlush(g_ta.q);
    g_ta.last ^= 1u;
    return true;
}

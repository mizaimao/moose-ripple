/* Print the native Direct3D 7 draw counters of the display driver. Run it
 * before and after an application; the difference is what that run drew,
 * set aside and uploaded. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rb2kd3d7.h"
#include "ddsurface.h"

static int report(void);

/* d7draw -watch FILE SECONDS: once a second, for SECONDS or until FILE.stop exists, one line of
 * the counters that say whether frames are drawn, copied to the screen and shown, appended to
 * FILE; once a minute the whole report as well. Run it beside a full-screen program
 * whose picture stops changing: the counters of a display mode are gone when the program
 * leaves it. Counts are totals since the mode was set (display driver) or since boot
 * (miniport); flip is the newest page flip: the surface shown before, the one shown after,
 * their images and the result. */
static int watch(const char *file, int seconds)
{
    char stop[MAX_PATH];
    DWORD start = GetTickCount();
    int n;
    _snprintf(stop, sizeof(stop) - 1, "%s.stop", file);
    stop[sizeof(stop) - 1] = 0;
    if (!freopen(file, "a", stdout)) return 1;
    for (n = 0; n < seconds && GetFileAttributesA(stop) == INVALID_FILE_ATTRIBUTES; ++n) {
        static RB2K_D7_DRAWSTATS s;
        static RB2K_D7_PROFILE p;
        HDC dc = CreateDCA("DISPLAY", NULL, NULL, NULL);
        printf("D7WATCH ms=%lu", GetTickCount() - start);
        if (dc && ExtEscape(dc, RB2K_D3D7_DRAW_ESCAPE, 0, NULL, sizeof(s), (LPSTR)&s) > 0 &&
            s.version == RB2K_D7_DRAWSTATS_VERSION) {
            const ULONG *l = s.flipLog[(s.flips - 1) & 7];
            printf(" dp2=%lu dp2_failed=%lu last_failure=%08lx last_op=%lu skipped=%lu draw_failed=%lu flips=%lu "
                   "flip_copies=%lu targets=%lu target_failed=%lu", s.dp2Calls, s.dp2Failures, s.lastFailure,
                   s.lastFailureOp, s.skippedCalls, s.drawFailures, s.flips, s.flipPresents, s.targets, s.targetFailures);
            if (s.flips) printf(" flip=%lx,%lx,%lx,%lx,%08lx", l[0], l[1], l[2], l[3], l[4]);
            printf(" ps_created=%lu vs_created=%lu vs_translated=%lu", s.psCreated, s.vsCreated, s.vsTranslated);
            /* the time inside the draw callback (DrawPrimitives2), against the second it is printed in */
            if (s.frequency > 0) printf(" dp2_us=%I64d", s.dp2Ticks * 1000000 / s.frequency);
        } else printf(" display=none");
        if (dc && ExtEscape(dc, RB2K_D3D7_PROFILE_ESCAPE, 0, NULL, sizeof(p), (LPSTR)&p) > 0)
            printf(" mp_draws=%lu mp_draw_submits=%lu mp_clears=%lu mp_presents=%lu mp_present_failed=%lu "
                   "mp_uploads=%lu refused=%lu requests_failed=%lu commands_failed=%lu page_copies=%lu "
                   "page_copy_failed=%lu pages_stale=%lu chain=%lu", p.op[RB2K_D7_DRAW].calls,
                   p.op[RB2K_D7_DRAW].submits, p.op[RB2K_D7_CLEAR].calls, p.op[RB2K_D7_PRESENT].calls,
                   p.op[RB2K_D7_PRESENT].failed, p.op[RB2K_D7_UPLOAD].calls, p.failCount, p.requestFailures,
                   p.commandFailures, p.memoryPresents, p.memoryFailures, p.memoryStale, p.memoryChain);
        if (dc && ExtEscape(dc, RB2K_D3D7_PROFILE_ESCAPE, 0, NULL, sizeof(p), (LPSTR)&p) > 0) {
            int i;   /* bytes sent to the host so far, by operation (RB2K_D7_* order) */
            printf(" mp_bytes");
            for (i = 0; i < RB2K_D7_OPS; ++i) printf("%c%lu", i ? ',' : '=', p.op[i].bytes);
        }
        if (dc && ExtEscape(dc, RB2K_D3D7_PROFILE_ESCAPE, 0, NULL, sizeof(p), (LPSTR)&p) > 0)
            printf(" host_shaders=%lu host_shader_bytes=%lu vs_made=%lu,%lu,%lu ps_made=%lu,%lu,%lu",
                   p.shaders, p.shaderBytes,
                   p.caches[RB2K_CACHE_VS_PROGRAM][0], p.caches[RB2K_CACHE_VS_PROGRAM][1], p.caches[RB2K_CACHE_VS_PROGRAM][2],
                   p.caches[RB2K_CACHE_PS_SHADER][0], p.caches[RB2K_CACHE_PS_SHADER][1], p.caches[RB2K_CACHE_PS_SHADER][2]);
        printf("\n");
        if (dc) DeleteDC(dc);
        if (n % 60 == 59) report();
        fflush(stdout);
        Sleep(1000);
    }
    return 0;
}

/* "alive [label]": what the miniport keeps on the host now (issue 457), one D7ALIVE line. */
static int alive(const char *label)
{
    RB2K_DD_ALIVE a;
    HDC dc = GetDC(NULL);
    int ok = dc && ExtEscape(dc, RB2K_DD_ALIVE_ESCAPE, 0, NULL, sizeof(a), (LPSTR)&a) > 0;
    if (dc) ReleaseDC(NULL, dc);
    if (!ok) { printf("D7ALIVE %s unavailable\n", label); return 1; }
    printf("D7ALIVE %s images=%lu image_slots=%lu image_bytes=%lu textures=%lu texture_slots=%lu texture_bytes=%lu "
           "budget=%lu attachments=%lu programs=%lu program_bytes=%lu buffers=%lu buffer_bytes=%lu kept=%lu "
           "kept_bytes=%lu queries=%lu gl_contexts=%lu desktop=%lu next_id=%lu ff_keys=%lu element_sets=%lu\n", label,
           a.images, a.imageSlots, a.imageBytes, a.textures, a.textureSlots, a.textureBytes, a.textureBudget,
           a.textureAttachments, a.programs, a.programBytes, a.buffers, a.bufferBytes, a.keptBuffers, a.keptBytes,
           a.queries, a.rvdContexts, a.memoryResource, a.nextId, a.ffKeys, a.elementSets);
    printf("D7ALIVEP %s gl_context=%lu stale=%lu present_cache=%lu flags=0x%lx presents=%lu present_readbacks=%lu "
           "present_bytes=%lu dd_presents=%lu interval_us=%lu back=%lu visible=%lu visible_page=%lu logical_page=%lu "
           "newest_page=%lu mem_uploads=%lu mem_pixels=%lu mem_presents=%lu mem_failures=%lu primary=%lux%lux%lu "
           "gl_scanout=%lu\n", label, a.memoryGlContext, a.memoryStale, a.presentCache, a.flags, a.presents,
           a.presentReadbacks, a.presentBytes, a.presentCount, a.presentIntervalUs, a.memoryBack, a.memoryVisible,
           a.visiblePage, a.logicalPage, a.newestPage, a.memoryUploads, a.memoryPixelsSent, a.memoryPresents,
           a.memoryFailures, a.primaryWidth, a.primaryHeight, a.primaryBits, a.glScanout);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "alive")) return alive(argc >= 3 ? argv[2] : "now");
    if (argc == 4 && !strcmp(argv[1], "-watch")) return watch(argv[2], atoi(argv[3]));
    return report();
}

static int report(void)
{
    static const char *const skips[RB2K_D7_SKIPS] = {
        "fill", "stencil", "stage1", "vertex", "texture", "combiner", "primitive", "clear"
    };
    static const char *const ignored[RB2K_D7_IGNORED] = { "fog", "colorkey", "clipplane", "mipmap", "lighting" };
    RB2K_D7_DRAWSTATS s;
    HDC dc = CreateDCA("DISPLAY", NULL, NULL, NULL);
    ULONG i;
    if (!dc || ExtEscape(dc, RB2K_D3D7_DRAW_ESCAPE, 0, NULL, sizeof(s), (LPSTR)&s) <= 0 ||
        s.version != RB2K_D7_DRAWSTATS_VERSION) {
        puts("D7DRAW unavailable");
        return 1;
    }
    printf("D7DRAW drawn=%lu calls=%lu skipped_calls=%lu textures=%lu uploads=%lu upload_bytes=%lu "
           "checks=%lu upload_failures=%lu check_failures=%lu\n", s.drawn, s.drawCalls, s.skippedCalls,
           s.textures, s.uploads, s.uploadBytes, s.checks, s.uploadFailures, s.checkFailures);
    printf("D7DRAW skipped");
    for (i = 0; i < RB2K_D7_SKIPS; ++i) printf(" %s=%lu", skips[i], s.skipped[i]);
    printf(" ignored");
    for (i = 0; i < RB2K_D7_IGNORED; ++i) printf(" %s=%lu", ignored[i], s.ignored[i]);
    printf("\nD7VERTEX last_fvf=%lx last_stride=%lu sites", s.vertexFvf, s.vertexStride);
    for (i = 0; i < RB2K_D7_VERTEX_SITES; ++i) if (s.vertexSites[i]) printf(" %lu=%lu", i, s.vertexSites[i]);
    printf("\nD7DRAW textures_by_format none=%lu argb8888=%lu xrgb8888=%lu rgb565=%lu argb1555=%lu xrgb1555=%lu argb4444=%lu compressed=%lu video=%lu texblts=%lu texblt_failures=%lu\n",
           s.registered[0], s.registered[1], s.registered[2], s.registered[3], s.registered[4],
           s.registered[5], s.registered[6], s.registered[7], s.videoTextures, s.texBlts, s.texBltFailures);
    printf("D7DRAW dp2_calls=%lu dp2_failures=%lu last_failure=%08lx last_failure_op=%lu draw_failures=%lu",
           s.dp2Calls, s.dp2Failures, s.lastFailure, s.lastFailureOp, s.drawFailures);
    printf("\nD7DRAW opcodes");
    for (i = 0; i < RB2K_D7_OPCODES; ++i) if (s.opcodes[i]) printf(" %lu=%lu", i, s.opcodes[i]);
    printf("\nD7DRAW refused range=%lu vbcaps=%lu linear=%lu address=%lu probe=%lu immediate=%lu length=%lu "
           "other=%lu bad_positions=%lu\n", s.failSites[0], s.failSites[1], s.failSites[2], s.failSites[3],
           s.failSites[4], s.failSites[5], s.failSites[6], s.failSites[7], s.badPositions);
    printf("D7DRAW last_refused op=%lu first=%lu low=%lu high=%lu available=%lu offset=%lu linear=%lu "
           "flags=%lx stride=%lu count=%lu\n", s.lastRange[0], s.lastRange[1], s.lastRange[2], s.lastRange[3],
           s.lastRange[4], s.lastRange[5], s.lastRange[6], s.lastRange[7], s.lastRange[8], s.lastRange[9]);
    printf("D7DRAW last_draw_error=%lu color=%lx alpha=%lx blend=%lx alphatest=%lx depth=%lx texture=%lu "
           "sampler=%lx zbuffer=%lu\n", s.lastDrawError, s.lastDrawState[0], s.lastDrawState[1],
           s.lastDrawState[2], s.lastDrawState[3], s.lastDrawState[4], s.lastDrawState[5],
           s.lastDrawState[6], s.lastDrawState[7]);
    for (i = 0; i < sizeof(s.states) / sizeof(s.states[0]) && s.states[i].calls; ++i)
        printf("D7STATE %lu calls=%lu primitives=%lu color=%lx alpha=%lx blend=%lx alphatest=%lx depth=%lx "
               "cull=%lu shade=%lu fvf=%lx texformat=%lu transform=%lu\n", i, s.states[i].calls, s.states[i].primitives,
               s.states[i].colorStage, s.states[i].alphaStage, s.states[i].blend, s.states[i].alphaTest,
               s.states[i].depthState, s.states[i].cull, s.states[i].shade, s.states[i].fvf, s.states[i].texFormat,
               s.states[i].transform);
    printf("D7DRAW surface_refusals=%lu small_depth_draws=%lu last_why=%lu target=%lx %lux%lu depth=%lx %lux%lu ztest=%lu "
           "zwrite=%lu stencil=%lu\n", s.surfaceRefusals, s.smallDepthDraws,
           s.surfaceRefusal[0], s.surfaceRefusal[1], s.surfaceRefusal[2] >> 16,
           s.surfaceRefusal[2] & 0xffff, s.surfaceRefusal[3], s.surfaceRefusal[4] >> 16, s.surfaceRefusal[4] & 0xffff,
           s.surfaceRefusal[5] & 1, (s.surfaceRefusal[5] >> 1) & 1, (s.surfaceRefusal[5] >> 2) & 1);
    printf("D7DRAW state_overflow=%lu past_window_calls=%lu skipped_triangles=%lu\n", s.stateOverflow, s.beyondCalls,
           s.beyondVertices);
    printf("D7XFORM types");
    for (i = 0; i < 32; ++i) if (s.transformTypes[i]) printf(" %lu=%lu", i, s.transformTypes[i]);
    putchar('\n');
    printf("D7TEXW writes=%lu checks_skipped=%lu blank_samples=%lu\n", s.textureWrites, s.checksSkipped, s.blankSamples);
    {
        static const int depth[3] = { 8, 16, 32 };
        int m;
        for (m = 0; m < 3; ++m)
            printf("D7DDMODE bpp=%d info=%lu info_failed=%lu reason=%lu enable_failed=%lu\n", depth[m],
                   s.ddModes[m][0], s.ddModes[m][1], s.ddModes[m][2], s.ddModes[m][3]);
    }
    printf("D7CODE display_drawstats=%08lx\n", s.codeAt);
    if (s.frequency > 0)
        printf("D7TIME requests=%lu dp2_us=%I64d check_us=%I64d upload_us=%I64d copy_us=%I64d draw_us=%I64d\n", s.drawRequests,
               s.dp2Ticks * 1000000 / s.frequency, s.checkTicks * 1000000 / s.frequency,
               s.uploadTicks * 1000000 / s.frequency, s.copyTicks * 1000000 / s.frequency,
               s.drawTicks * 1000000 / s.frequency);
    printf("D7REG mipmaps=%lu managed=%lu chains=%lu stops=%lu,%lu,%lu,%lu,%lu no_memory=%lu full=%lu peak=%lu\n",
           s.regMipmaps, s.regManaged, s.mipChains, s.mipStops[0], s.mipStops[1], s.mipStops[2], s.mipStops[3],
           s.mipStops[4], s.regNoMemory, s.regFull, s.regPeak);
    printf("D7REG no_memory_caps=%08lx caps2=%08lx format=%08lx transform_flags=%08lx\n", s.noMemoryCaps,
           s.noMemoryCaps2, s.noMemoryFormat, s.transformFlags);
    {
        ULONG k;
        printf("D7REG short_chains=%lu\n", s.sizeStops);
        for (k = 0; k < 16 && k < s.sizeStops; ++k) {
            ULONG j;
            printf("D7REG short_chain-%lu top=%lux%lu stop=%lu levels=%lu fourcc=%08lx caps=%08lx:", k,
                   s.sizeStopLog[k][0] >> 16, s.sizeStopLog[k][0] & 0xffff, s.sizeStopLog[k][1] >> 16,
                   s.sizeStopLog[k][1] & 0xffff, s.sizeStopLog[k][2], s.sizeStopChain[k][15]);
            for (j = 0; j < 15 && s.sizeStopChain[k][j]; ++j)
                printf(" %lux%lu", s.sizeStopChain[k][j] >> 16, s.sizeStopChain[k][j] & 0xffff);
            printf("\n");
        }
    }
    printf("D7REG no_memory known=%lu sublevel=%lu other=%lu size_stop top=%lux%lu level=%lu want=%lux%lu got=%lux%lu "
           "format=%08lx fourcc=%08lx\n", s.noMemoryKnown, s.noMemorySublevel, s.noMemoryOther, s.sizeStop[0] >> 16,
           s.sizeStop[0] & 0xffff, s.sizeStop[1], s.sizeStop[2] >> 16, s.sizeStop[2] & 0xffff, s.sizeStop[3] >> 16,
           s.sizeStop[3] & 0xffff, s.sizeStop[4], s.sizeStop[5]);
    {
        int k;
        printf("D7FLIP flips=%lu presents=%lu fronts=%lu backs=%lu chain_blts=%lu targets=%lu target_failures=%lu\n",
               s.flips, s.flipPresents, s.chainFronts, s.chainBacks, s.chainBlts, s.targets, s.targetFailures);
        for (k = 0; k < 8 && k < (int)s.flips; ++k) {
            const ULONG *l = s.flipLog[(s.flips - 1 - k) & 7];
            printf("D7FLIP log-%d curr=%08lx targ=%08lx shown=%lx drawn=%lx hr=%08lx curr_obj=%08lx targ_obj=%08lx clears=%lu\n", k,
                   l[0], l[1], l[2], l[3], l[4], l[5], l[6], l[7]);
        }
        for (k = 0; k < 8 && k < (int)s.locks; ++k) {
            const ULONG *l = s.lockLog[(s.locks - 1 - k) & 7];
            printf("D7LOCK log-%d caps=%08lx size=%lux%lu vidmem=%08lx data=%08lx hr=%08lx obj=%08lx image=%lx%s%s "
                   "chain_target=%lx clears=%lu\n", k, l[0], l[1] >> 16, l[1] & 0xffff, l[2], l[3], l[4], l[5], l[6] & 0xffff,
                   l[6] & 0x10000 ? " flip_back" : "", l[6] & 0x20000 ? " flip_front" : "", l[6] >> 20, l[7]);
        }
        printf("D7LOCK count=%lu drawn_locks=%lu drawn_writes=%lu\n", s.locks, s.drawnLocks, s.drawnWrites);
        for (k = 0; k < 48 && k < (int)s.chainEvents; ++k) {
            static const char *kinds[] = { "?", "flip", "lock", "target", "registered", "copied", "lockdone", "unlock", "blt" };
            const ULONG *e = s.chainLog[k];
            ULONG kind = e[0] >> 24;
            printf("D7CHAIN %2d %-10s clears=%lu local=%08lx global=%08lx more=%08lx image_page=%08lx\n", k,
                   kinds[kind < 9 ? kind : 0], e[0] & 0xffffff, e[1], e[2], e[3], e[4]);
        }
        for (k = 0; k < 8 && k < (int)s.creates; ++k) {
            const ULONG *l = s.createLog[(s.creates - 1 - k) & 7];
            printf("D7CREATE log-%d caps=%08lx size=%lux%lu count=%lu slots=%lu end=%lu hr=%08lx\n", k, l[0], l[1] >> 16,
                   l[1] & 0xffff, l[2], l[3] >> 8, l[3] & 255, l[4]);
        }
        printf("D9DDI unresolved=%lu ignored scissor=%lu targets=%lu blt=%lu fill=%lu query=%lu constants=%lu "
               "frequency=%lu mips=%lu\n", s.d9Unresolved, s.d9Ignored[0], s.d9Ignored[1], s.d9Ignored[2],
               s.d9Ignored[3], s.d9Ignored[4], s.d9Ignored[5], s.d9Ignored[6], s.d9Ignored[7]);
        printf("D9OCC made=%lu begun=%lu counted=%lu visible=%lu polls=%lu fences=%lu\n", s.occlusion[0],
               s.occlusion[1], s.occlusion[2], s.occlusion[3], s.occlusion[4], s.occlusion[5]);
        printf("D7LWMIP draws=%lu last=%lux%lu format=%lu handle=%lu lower=%lu blts_one_level=%lu blts_size=%lu "
               "blts_other=%lu last_src=%lux%lu\n", s.lwDraws, s.lwSize >> 16, s.lwSize & 0xffff, s.lwFormat, s.lwHandle,
               s.lwLower, s.lwBltOneLevel, s.lwBltSize, s.lwBltOther, s.lwBltSrcSize >> 16, s.lwBltSrcSize & 0xffff);
        {
            int site, k2;
            for (site = 0; site < 2; ++site) {
                printf("D7FFWHY site=%s", site ? "triangles" : "shader");
                for (k2 = 0; k2 < 10; ++k2) printf(" %lu", s.ffWhy[site][k2]);
                printf("\n");
            }
            printf("D7XFBUF static=%lu/%lu rewritten=%lu/%lu untracked=%lu/%lu\n", s.xfCount[0], s.xfBytes[0],
                   s.xfCount[1], s.xfBytes[1], s.xfCount[2], s.xfBytes[2]);
        }
        printf("D7RTT target_textures=%lu texture_skips=%lu,%lu,%lu,%lu\n", s.targetTextures, s.texSkips[0],
               s.texSkips[1], s.texSkips[2], s.texSkips[3]);
        printf("D7FLIP targets");
        for (k = 0; k < 8 && k < (int)s.targets; ++k) printf(" %lx", s.targetLog[(s.targets - 1 - k) & 7]);
        printf("\n");
    }
    printf("D7SURF refused=%lu caps=%08lx flags=%08lx size=%lux%lu format=%08lx count=%lu\n", s.surfaceRefused, s.refusedCaps,
           s.refusedFlags, s.refusedWidth, s.refusedHeight, s.refusedFormat, s.refusedCount);
    printf("D8INFO version=%lx buffers=%lu stream_draws=%lu requests", s.d8Version, s.d8Buffers, s.d8StreamDraws);
    for (i = 0; i < 32; ++i) if (s.d8Requests[i]) printf(" %lu=%lu", i, s.d8Requests[i]);
    printf(" contexts");
    for (i = 0; i < 8; ++i) if (s.d8ContextKinds[i]) printf(" %lu=%lu", i, s.d8ContextKinds[i]);
    printf("\n");
    printf("D8PS created=%lu draws=%lu last_detail=%lx failed", s.psCreated, s.psDraws, s.psLastDetail);
    for (i = 0; i < 8; ++i) printf(" %lu", s.psFailed[i]);
    printf("\n");
    printf("D8VS created=%lu translated=%lu draws=%lu stage_draws=%lu stage_failed=%lu last_detail=%lx failed",
           s.vsCreated, s.vsTranslated, s.vsDraws, s.vsStageDraws, s.stageFailed, s.vsLastDetail);
    for (i = 0; i < 8; ++i) printf(" %lu", s.vsFailed[i]);
    printf("\n");
    /* Draws from host buffers; left: shade, program, stream, buffer, index, range, read, user memory. */
    printf("D8HOST draws=%lu buffers=%lu summed_chunks=%lu uploads=%lu upload_bytes=%lu scans=%lu scan_hits=%lu "
           "rewrites=%lu streamed=%lu arenas=%lu sum_skips=%lu stream_hits=%lu direct=%lu asked=%lu refused=%lu left",
           s.hostDraws, s.hostBuffers, s.hostSummed, s.hostUploads, s.hostUploadBytes, s.hostScans, s.hostScanHits,
           s.hostRewrites, s.hostStreamed, s.hostArenas, s.hostSumSkips, s.hostStreamHits,
           s.hostDirect[0], s.hostDirect[1], s.hostDirect[2]);
    for (i = 0; i < 8; ++i) printf(" %lu", s.hostLeft[i]);
    printf("\n");
    {
        RB2K_D8_WRITESTATS w;
        if (ExtEscape(dc, RB2K_D3D7_DRAW_ESCAPE, 0, NULL, sizeof(w), (LPSTR)&w) > 0)
            printf("D8WRITES created=%lu tracked=%lu locks=%lu unlocks=%lu blits=%lu clean_chunks=%lu\n",
                   w.created, w.tracked, w.locks, w.unlocks, w.blits, w.cleanChunks);
    }
    {
        RB2K_D7_BATCHSTATS b = { 0 };
        BOOL hasGpu = ExtEscape(dc, RB2K_D3D7_DRAW_ESCAPE, 0, NULL, sizeof(b), (LPSTR)&b) > 0;
        if (hasGpu || ExtEscape(dc, RB2K_D3D7_DRAW_ESCAPE, 0, NULL, FIELD_OFFSET(RB2K_D7_BATCHSTATS, gpuDraws), (LPSTR)&b) > 0) {
            printf("D7BATCH full=%lu target=%lu request=%lu dp2_end=%lu bytes=%I64u fixed=%lu shader=%lu buffered=%lu uploads=%lu\n",
                   b.flush[RbBatchFull], b.flush[RbBatchTarget], b.flush[RbBatchRequest], b.flush[RbBatchReturn],
                   b.bytes, b.records7, b.records8, b.buffered, b.uploads);
            printf("D8TL draws=%lu index16=%lu index32=%lu user_stream=%lu gathered=%lu sparse=%lu range=%I64u emitted=%I64u\n",
                   b.tlDraws, b.indexed16, b.indexed32, b.userDraws, b.gatheredDraws, b.sparseDraws,
                   b.rangeVertices, b.emittedVertices);
            if (hasGpu) printf("D8TLGPU draws=%I64u input=%I64u packed=%I64u blocks=%I64u\n", b.gpuDraws, b.inputVertices, b.packedVertices, b.blockDraws);
            if (hasGpu) printf("D8TLTIME dp2=%I64d before=%I64u range=%I64u setup=%I64u fill=%I64u gather=%I64u queue=%I64u record=%I64u\n",
                               s.dp2Ticks, b.tlTicks[0], b.tlTicks[1], b.tlTicks[2], b.tlTicks[3], b.tlTicks[4], b.tlTicks[5], b.tlTicks[6]);
        }
    }
    {
        /* Vertex shaders with no program for host buffers: by the translator's reason (version, truncated,
         * opcode, register, modifier, overflow, other), then refused by the miniport or without elements. */
        ULONG k;
        printf("D8HOSTPROG fails=%lu last_detail=%lx last_elements=%lu last_bytes=%lu reasons", s.hostProgramFails,
               s.hostProgramDetail, s.hostProgramElements, s.hostProgramBytes);
        for (i = 0; i < 9; ++i) printf(" %lu", s.hostProgramReasons[i]);
        printf("\n");
        for (i = 0; i < s.hostProgramFails && i < 4; ++i) {
            printf("D8HOSTPROG %lu decl", i);
            for (k = 0; k < 24 && s.hostProgramDecl[i][k] != 0xffffffff; ++k) printf(" %08lx", s.hostProgramDecl[i][k]);
            printf("\n");
        }
        /* The last events, oldest first: what each word is, is in host_log (display_d3d7.c). */
        static const char *const kinds[7] = { "?", "register", "release", "made", "upload", "draw", "rewritten" };
        ULONG n = s.hostLogCount < 48 ? s.hostLogCount : 48, first = s.hostLogCount - n;
        for (i = 0; i < n; ++i) {
            const ULONG *t = s.hostLog[(first + i) % 48];
            printf("D8HOSTLOG %lu %s %lx %lx %lx %lx %lx %lx %lx\n", first + i, kinds[t[0] < 7 ? t[0] : 0],
                   t[1], t[2], t[3], t[4], t[5], t[6], t[7]);
        }
    }
    for (i = 0; i < s.vsCreated && i < 4; ++i) {
        ULONG k, words = (s.vsLog[i][1] + s.vsLog[i][2]) / 4;
        printf("D8VS %lu handle=%lx decl=%lu code=%lu w=", i, s.vsLog[i][0], s.vsLog[i][1], s.vsLog[i][2]);
        for (k = 0; k < words && k < 45; ++k) printf("%s%lx", k ? "," : "", s.vsLog[i][3 + k]);
        printf("\n");
    }
    for (i = 0; i < s.psLogCount && i < 6; ++i) {
        ULONG k, words = s.psLog[i][1] / 4;
        printf("D8PSLOG %lu handle=%lx bytes=%lu w=", i, s.psLog[i][0], s.psLog[i][1]);
        for (k = 0; k < words && k < 42; ++k) printf("%s%lx", k ? "," : "", s.psLog[i][2 + k]);
        printf("\n");
    }
    printf("D8BLOCKS uploads=%lu last_status=%lu upload_failures=%lu\n", s.blockUploads, s.blockStatus, s.uploadFailures);
    printf("D7EVICT evictions=%lu creates=%lu room_status=%lx textures=%lu\n", s.evictions, s.evictedCreates, s.roomStatus,
           s.textures);
    printf("D8STATESET begin=%lu end=%lu delete=%lu execute=%lu capture=%lu create=%lu other=%lu failures=%lu\n",
           s.stateSets[0], s.stateSets[1], s.stateSets[2], s.stateSets[3], s.stateSets[4], s.stateSets[5], s.stateSets[6],
           s.blockFailures);
    for (i = 0; i < s.comboCount && i < 24; ++i)
        printf("D8COMBO vs=%lx ps=%lx blend=%lx alphatest=%lx fog=%lx depth=%lx calls=%lu\n", s.combos[i][0],
               s.combos[i][1], s.combos[i][2], s.combos[i][3], s.combos[i][4], s.combos[i][5], s.combos[i][6]);
    if (s.d8LogCount) {
        printf("D8GDI2");
        for (i = 0; i < s.d8LogCount && i < 24; ++i) printf(" %lx/%lu", s.d8Log[i][0], s.d8Log[i][1]);
        printf("\n");
    }
    for (i = 0; i < s.d8TraceCount && i < 64; ++i)
        printf("D8TRACE %lu op=%lu n=%lu flags=%lx w=%lx,%lx,%lx,%lx\n", i, s.d8Trace[i][0], s.d8Trace[i][1],
               s.d8Trace[i][2], s.d8Trace[i][3], s.d8Trace[i][4], s.d8Trace[i][5], s.d8Trace[i][6]);
    if (s.historyStop) {
        ULONG n = s.historyNext < 32 ? s.historyNext : 32, k;
        for (k = 0; k < n; ++k) {
            const ULONG *h = s.history[(s.historyNext - n + k) % 32];
            printf("D7HIST %lu flags=%lx voffset=%lu vlength=%lu surface=%08lx vbuffer=%08lx linear=%lu "
                   "req=%lu min_start=%ld max_end=%lu hr=%08lx\n", s.historyNext - n + k, h[0], h[1], h[2],
                   h[3], h[4], h[5], h[6], (LONG)h[7], h[8], h[9]);
        }
    }
    {
        /* Miniport time per operation and the scene flight, totals since boot. */
        static const char *const names[RB2K_D7_OPS] = { "clear", "draw", "read", "upload", "flush", "present", "other" };
        RB2K_D7_PROFILE p;
        RB2K_D7_FLIGHT f;
        if (ExtEscape(dc, RB2K_D3D7_PROFILE_ESCAPE, 0, NULL, sizeof(p), (LPSTR)&p) > 0 && p.frequency > 0)
            for (i = 0; i < RB2K_D7_OPS; ++i)
                printf("D7PROFILE op=%s calls=%lu submits=%lu bytes=%lu failed=%lu op_us=%I64d queue_us=%I64d "
                       "fence_us=%I64d\n", names[i], p.op[i].calls, p.op[i].submits, p.op[i].bytes, p.op[i].failed,
                       p.op[i].ticks * 1000000 / p.frequency, p.op[i].queueTicks * 1000000 / p.frequency,
                       p.op[i].fenceTicks * 1000000 / p.frequency);
        if (ExtEscape(dc, RB2K_D3D7_PROFILE_ESCAPE, 0, NULL, sizeof(p), (LPSTR)&p) > 0) {
            static const char *const kinds[RB2K_CACHE_KINDS] = { "dsa", "blend", "shader", "sampler", "sampler1",
                                                                 "vs_program", "ps_shader", "ps_sampler" };
            for (i = 0; i < RB2K_CACHE_KINDS; ++i)
                printf("D7CACHE kind=%s hits=%lu new=%lu replaced=%lu\n", kinds[i], p.caches[i][0], p.caches[i][1],
                       p.caches[i][2]);
            printf("D7SHADERS made=%lu text_bytes=%lu\n", p.shaders, p.shaderBytes);
            printf("D7CODE miniport_frame_reserve=%08lx\n", p.codeAt);
            printf("D7BUFFERS made=%lu freed=%lu uploads=%lu upload_bytes=%lu draws=%lu\n", p.buffersMade, p.buffersFreed,
                   p.bufferUploads, p.bufferBytes, p.bufferDraws);
            {
                RB2K_QUEUE_WAIT_STATS w;
                if (ExtEscape(dc, RB2K_D3D7_PROFILE_ESCAPE, 0, NULL, sizeof(w), (LPSTR)&w) > 0 && w.frequency > 0)
                    printf("D7WAIT readbacks=%lu attach_us=%I64d transfer_us=%I64d detach_us=%I64d copy_us=%I64d "
                           "kicks=%lu kick_us=%I64d nudges=%lu nudge_us=%I64d polls=%lu flips=%lu flip_us=%I64d "
                           "early_submits=%lu presents_held=%lu presents_late=%lu presents_shown=%lu\n", w.readbacks, w.attachTicks * 1000000 / w.frequency,
                           w.transferTicks * 1000000 / w.frequency, w.detachTicks * 1000000 / w.frequency,
                           w.copyTicks * 1000000 / w.frequency, w.kicks, w.kickTicks * 1000000 / w.frequency,
                           w.nudges, w.nudgeTicks * 1000000 / w.frequency, w.polls, w.flips,
                           w.flipTicks * 1000000 / w.frequency, w.earlySubmits, w.presentsHeld, w.presentsLate, w.presentsShown);
            }
            {
                RB2K_PS_CONSTANT_STATS c;
                if (ExtEscape(dc, RB2K_D3D7_PROFILE_ESCAPE, 0, NULL, sizeof(c), (LPSTR)&c) > 0)
                    printf("D8PSCONST writes=%lu reused=%lu bytes_avoided=%I64u\n", c.writes, c.reused, c.bytesAvoided);
            }
            /* Frame pacing: for each stretch of presents (a test of a benchmark), its scene frames,
             * their average rate, and how long they took: half of them at most median, 95% and 99%
             * at most those times (upper ends of the counting buckets), the longest, and how many
             * took more than about 33 and 100 ms. Light frames (menus, loading screens) are only
             * counted, with the time they took together. */
            if (p.frequency > 0) {
                ULONG seg, k;
                for (seg = 0; seg <= p.paceSegment && seg < RB2K_PACE_SEGMENTS; ++seg) {
                    const RB2K_PACE_SEGMENT *s = &p.pace[seg];
                    ULONG times = 0, sum = 0, over33 = 0, over100 = 0;
                    LONGLONG at[3] = { 0, 0, 0 };
                    for (k = 0; k < RB2K_PACE_BUCKETS; ++k) times += s->buckets[k];
                    if (s->frames < 20) continue;   /* a dialog, a mode change */
                    for (k = 0; k < RB2K_PACE_BUCKETS && times; ++k) {
                        ULONG h = RB2K_PACE_FIRST_SHIFT + (k ? (k - 1) / 2 : 0), half = k ? (k - 1) & 1 : 0;
                        LONGLONG lower = !k ? 0 : half ? (LONGLONG)3 << (h - 1) : (LONGLONG)1 << h;
                        LONGLONG upper = !k ? (LONGLONG)1 << h : half ? (LONGLONG)2 << h : (LONGLONG)3 << (h - 1);
                        LONGLONG lowerUs = lower * 1000000 / p.frequency;
                        sum += s->buckets[k];
                        if (!at[0] && sum * 2 >= times) at[0] = upper;
                        if (!at[1] && (LONGLONG)sum * 100 >= (LONGLONG)times * 95) at[1] = upper;
                        if (!at[2] && (LONGLONG)sum * 100 >= (LONGLONG)times * 99) at[2] = upper;
                        if (lowerUs >= 33000) over33 += s->buckets[k];
                        if (lowerUs >= 100000) over100 += s->buckets[k];
                    }
                    printf("D7PACE stretch=%lu at_s=%I64d presents=%lu scene_frames=%lu scene_s=%I64d.%I64d fps_x10=%I64d "
                           "median_ms<=%I64d p95_ms<=%I64d p99_ms<=%I64d longest_ms=%I64d over_33ms=%lu over_100ms=%lu "
                           "long_with_uploads=%lu long_with_shaders=%lu long_other=%lu light_frames=%lu light_s=%I64d.%I64d\n", seg,
                           (s->start - p.pace[0].start) / p.frequency, s->frames, times,
                           s->total / p.frequency, s->total * 10 / p.frequency % 10,
                           s->total ? (LONGLONG)times * 10 * p.frequency / s->total : 0,
                           at[0] * 1000 / p.frequency, at[1] * 1000 / p.frequency, at[2] * 1000 / p.frequency,
                           s->longest * 1000 / p.frequency, over33, over100, s->longUploads, s->longShaders, s->longOther,
                           s->lightFrames,
                           s->lightTotal / p.frequency, s->lightTotal * 10 / p.frequency % 10);
                }
                /* Slow scene frames: times in 0.1 ms; ops clear draw read upload flush present other
                 * (a present's own time falls in the frame after it). */
                for (k = 0; k < p.slowCount && k < RB2K_SLOW_FRAMES; ++k)
                    printf("D7SLOW stretch=%lu at_ms=%lu ms10=%lu uploads=%lu upload_kb=%lu shaders=%lu shader_bytes=%lu "
                           "buffer_uploads=%lu draws=%lu ops10=%lu,%lu,%lu,%lu,%lu,%lu,%lu fence10=%lu queue10=%lu throttle10=%lu\n",
                           p.slow[k].segment, p.slow[k].atMs, p.slow[k].ms10, p.slow[k].uploads, p.slow[k].uploadKB,
                           p.slow[k].shaders, p.slow[k].shaderBytes, p.slow[k].bufferUploads, p.slow[k].draws,
                           p.slow[k].opMs10[0], p.slow[k].opMs10[1], p.slow[k].opMs10[2], p.slow[k].opMs10[3],
                           p.slow[k].opMs10[4], p.slow[k].opMs10[5], p.slow[k].opMs10[6],
                           p.slow[k].fenceMs10, p.slow[k].queueMs10, p.slow[k].throttleMs10);
                if (p.slowCount > RB2K_SLOW_FRAMES) printf("D7SLOW more=%lu\n", p.slowCount - RB2K_SLOW_FRAMES);
            }
        }
        if (ExtEscape(dc, RB2K_D3D7_PROFILE_ESCAPE, 0, NULL, sizeof(p), (LPSTR)&p) > 0)
            printf("D7REFUSED site=%lu status=%lu stage=%lu count=%lu first_site=%lu first_status=%lu first_stage=%lu\n",
                   p.failSite, p.failStatus, p.failStage, p.failCount, p.firstSite, p.firstStatus, p.firstStage);
        if (ExtEscape(dc, RB2K_D3D7_PROFILE_ESCAPE, 0, NULL, sizeof(p), (LPSTR)&p) > 0)
            printf("D7FIRST requests_failed=%lu ioctl=%08lx status=%lu id=%lx commands_failed=%lu stage=%lu status=%lu\n",
                   p.requestFailures, p.firstRequest, p.firstRequestStatus, p.firstRequestId,
                   p.commandFailures, p.firstCommandStage, p.firstCommandStatus);
        if (ExtEscape(dc, RB2K_D3D7_FLIGHT_ESCAPE, 0, NULL, sizeof(f), (LPSTR)&f) > 0 && f.frequency > 0)
            printf("D7FLIGHT queued=%lu completed=%lu peak=%lu throttle_waits=%lu throttle_us=%I64d "
                   "access_waits=%lu access_us=%I64d\n", f.queued, f.completed, f.peak, f.throttleWaits,
                   f.throttleTicks * 1000000 / f.frequency, f.accessWaits, f.accessTicks * 1000000 / f.frequency);
    }
    DeleteDC(dc);
    return 0;
}

// E15c-diag, finding F (i-1, i-2). Does GPU work handed over later run beside work handed over
// earlier? Answered on the GPU's own clock (review M8): every op of interest writes the GPU's
// %globaltimer to host memory, and the CPU only ever waits on host memory (no spinning in the
// driver, so no driver lock is held by the waiting thread).
//
// Stream 1 runs: stamp S1 -> X -> stamp S3 -> flag. Stream 2 runs one stamp S2.
//   hold:            X = a stream wait, released by the CPU 100 ms after it saw S1 (so the
//                    wait is known to be reached on the GPU). S2 is handed over during the hold.
//   kernel_later:    X = a ~50 ms one-block kernel; S2 handed over 5 ms after S1 was seen.
//   kernel_together: X = the same kernel; stream 1's work and S2 are both queued first, then
//                    handed over back to back (stream 1's flush, then stream 2's).
//   kernel_s1_flush_only: the same queuing, but only stream 1 is flushed: is S2 handed over with
//                    it? (5 ms after S1 is seen, the probe records whether S2 has run, then
//                    flushes stream 2.) (concur-check-2 flushed S2 alone first: fix check X2.)
//   spin_later, spin_together: as kernel_later / kernel_together, but X = a kernel that only
//                    reads the GPU's clock for 50 ms (spin_kernel: no memory touched at all), to
//                    rule out that X's reads of host memory are what holds stream 2 back.
// Stream 2 is: same context; same context at the highest stream priority; a second context.
// Reported: S2 - S1 and S3 - S1 in ms (GPU clock), and whether S2 ran at once, only after
// stream 1's X, or later but before X ended (another context's turn on the GPU).
//
// Version 5 (E15d) adds copy-engine copies in stream 2 beside stream 1's 50 ms one-block kernel
// (spin_kernel), for C3's prefetch "on a side stream". A copy cannot stamp the GPU's clock, so these
// are timed on the CPU's, from the first enqueue call (with HAGS on a copy can finish during its
// own enqueue call): the CPU watches host memory for the copy's result and for stream 1's flag
// (written after its kernel) and notes which shows first. Each copy's result is the 8 KiB marker
// copied back to host memory; the verdict needs it to show before stream 1's flag. Same context, at normal and at the
// highest stream priority. Cases: copy_d2h_8k (device to host), copy_h2d_d2h_8k (host to device,
// then back), copy_h2d_64m_then_d2h_8k (a 64 MiB copy to the GPU, the size of a prefetch, then an
// 8 KiB marker back).
//
// Safety: every wait has a deadline below the Windows 2 s GPU timeout; exit, Ctrl-C and any
// failure release the stream wait.

#include <ctime>

#include <cstdlib>
#include <cstring>
#include <atomic>
#include "kernels_ptx.h"
#include "probe_common.h"

using namespace probe;

static volatile uint32_t* g_box = nullptr;  // [0] flag, [16] done, [32] stop (poll kernel)
static void release_all() {
    if (g_box) {
        g_box[32] = 1;
        g_box[16] = 0x7FFFFFFFu;
    }
}
#ifdef _WIN32
static BOOL WINAPI on_console(DWORD) {
    release_all();
    return FALSE;
}
#endif
[[noreturn]] static void die(const char* why) {
    release_all();
    std::printf("{\"test\":\"done\",\"error\":\"%s\"}\n", why);
    std::fflush(stdout);
    std::_Exit(3);
}

struct Side {  // one place stream 2 can live
    const char* name;
    CUcontext ctx;
    CUstream st;
    CUfunction stamp;
};

int main() {
    std::atexit(release_all);
#ifdef _WIN32
    SetConsoleCtrlHandler(on_console, TRUE);
#endif
    std::printf("{\"test\":\"system\",\"probe\":\"concur-check-5\",\"unix_time\":%lld,\"cpu\":%s,%s}\n",
                (long long)std::time(nullptr), jstr(cpu_brand()).c_str(), os_json().c_str());
    if (!load_driver() || !cu.StreamWaitValue32 || !cu.CtxCreate || !cu.StreamCreateWithPriority) {
        std::printf("{\"test\":\"done\",\"error\":\"driver lacks a needed call\"}\n");
        return 0;
    }
    CK(cu.Init(0));
    CUdevice dev;
    CK(cu.DeviceGet(&dev, 0));
    CUcontext ctx;
    CK(cu.PrimaryCtxRetain(&ctx, dev));
    CK(cu.CtxSetCurrent(ctx));
    CUmodule mod;
    CK(cu.ModuleLoadData(&mod, kKernelsPtx));
    CUfunction f_poll, f_stamp;
    CK(cu.ModuleGetFunction(&f_poll, mod, "poll_kernel"));
    CK(cu.ModuleGetFunction(&f_stamp, mod, "stamp_kernel"));
    CUfunction f_spin;
    CK(cu.ModuleGetFunction(&f_spin, mod, "spin_kernel"));
    CUstream s1, s2, s2h;
    CK(cu.StreamCreate(&s1, 1));
    CK(cu.StreamCreate(&s2, 1));
    int least = 0, greatest = 0;
    CK(cu.CtxGetStreamPriorityRange(&least, &greatest));
    CK(cu.StreamCreateWithPriority(&s2h, 1, greatest));
    void* box = nullptr;
    void* stamps = nullptr;
    CK(cu.MemHostAlloc(&box, 4096, 0x01 | 0x02));     // portable + mapped
    CK(cu.MemHostAlloc(&stamps, 4096, 0x01 | 0x02));
    g_box = static_cast<volatile uint32_t*>(box);
    volatile uint64_t* st = static_cast<volatile uint64_t*>(stamps);
    CUdeviceptr d, dst;
    CK(cu.MemHostGetDevicePointer(&d, box, 0));
    CK(cu.MemHostGetDevicePointer(&dst, stamps, 0));
    CUdeviceptr dflag = d, ddone = d + 64, dstop = d + 128, dtrips = d + 192;
    CUdeviceptr dS1 = dst, dS2 = dst + 8, dS3 = dst + 16;

    // the second context: its own module and stream; the host memory is portable
    CUcontext ctx2;
    CK(cu.CtxCreate(&ctx2, 0, dev));
    CUmodule mod2;
    CK(cu.ModuleLoadData(&mod2, kKernelsPtx));
    CUfunction f_stamp2;
    CK(cu.ModuleGetFunction(&f_stamp2, mod2, "stamp_kernel"));
    CUstream s2o;
    CK(cu.StreamCreate(&s2o, 1));
    CUdeviceptr dS2o;
    CK(cu.MemHostGetDevicePointer(&dS2o, (void*)(st + 1), 0));
    CK(cu.CtxSetCurrent(ctx));
    int conc = -1, engines = -1, tcc = -1;  // what the driver says the device can do
    cu.DeviceGetAttribute(&conc, 31, dev);     // CU_DEVICE_ATTRIBUTE_CONCURRENT_KERNELS
    cu.DeviceGetAttribute(&engines, 40, dev);  // CU_DEVICE_ATTRIBUTE_ASYNC_ENGINE_COUNT
    cu.DeviceGetAttribute(&tcc, 35, dev);      // CU_DEVICE_ATTRIBUTE_TCC_DRIVER (0 = WDDM)
    const char* conns = std::getenv("CUDA_DEVICE_MAX_CONNECTIONS");
    std::printf("{\"test\":\"setup\",\"stream_priority_range\":[%d,%d],\"concurrent_kernels\":%d,"
                "\"async_engine_count\":%d,\"tcc_driver\":%d,\"cuda_device_max_connections\":%s}\n",
                least, greatest, conc, engines, tcc, conns ? jstr(conns).c_str() : "null");

    const Side sides[] = {{"same_context", ctx, s2, f_stamp},
                          {"same_context_high_priority", ctx, s2h, f_stamp},
                          {"second_context", ctx2, s2o, f_stamp2}};
    const char* tests[] = {"hold", "kernel_later", "kernel_together", "kernel_s1_flush_only", "spin_later",
                           "spin_together"};
    if (!pin_to(4)) die("pin");
    auto wait_nz = [](volatile uint64_t* p, double us, const char* why) {
        double t0 = now_us();
        while (*p == 0)
            if (now_us() - t0 > us) die(why);
    };
    auto flush_s2 = [&](const Side& sd) {
        CK(cu.CtxSetCurrent(sd.ctx));
        CUresult q = cu.StreamQuery(sd.st);  // hand it to the GPU
        if (q != 0 && q != kNotReady) die("stream 2 flush");
        CK(cu.CtxSetCurrent(ctx));
    };
    auto launch_s2 = [&](const Side& sd, bool flush) {
        CK(cu.CtxSetCurrent(sd.ctx));
        CUdeviceptr p = sd.ctx == ctx ? dS2 : dS2o;
        void* a[] = {&p};
        CK(cu.LaunchKernel(sd.stamp, 1, 1, 1, 32, 1, 1, 0, sd.st, a, nullptr));
        CK(cu.CtxSetCurrent(ctx));
        if (flush) flush_s2(sd);
    };
    for (int rep = 0; rep < 3; ++rep)
        for (const Side& sd : sides)
            for (const char* tn : tests) {
                std::string t = tn;
                st[0] = 0;
                st[1] = 0;
                st[2] = 0;
                g_box[0] = 0;
                g_box[16] = 0;
                g_box[32] = 0;
                unsigned first = 1;
                void* ap[] = {&ddone, &dflag, &dstop, &first, &dtrips};
                void* a1[] = {&dS1};
                void* a3[] = {&dS3};
                unsigned long long spin_ns = 50000000ull;
                void* sp[] = {&spin_ns};
                CK(cu.LaunchKernel(f_stamp, 1, 1, 1, 32, 1, 1, 0, s1, a1, nullptr));
                if (t == "hold")
                    CK(cu.StreamWaitValue32(s1, ddone, 1, 0x0));
                else if (t.rfind("spin", 0) == 0)  // 50 ms on the GPU clock, no memory touched
                    CK(cu.LaunchKernel(f_spin, 1, 1, 1, 32, 1, 1, 0, s1, sp, nullptr));
                else
                    CK(cu.LaunchKernel(f_poll, 1, 1, 1, 32, 1, 1, 0, s1, ap, nullptr));  // ~50 ms: nobody answers
                CK(cu.LaunchKernel(f_stamp, 1, 1, 1, 32, 1, 1, 0, s1, a3, nullptr));
                CK(cu.StreamWriteValue32(s1, dflag, 1, 0));
                bool together = t == "kernel_together" || t == "kernel_s1_flush_only" || t == "spin_together";
                if (together) launch_s2(sd, false);  // queued, not yet handed over
                CUresult q = cu.StreamQuery(s1);
                if (q != 0 && q != kNotReady) die("stream 1 flush");
                if (t == "kernel_together" || t == "spin_together") flush_s2(sd);  // right after stream 1's
                wait_nz(&st[0], 200000, "S1 never ran");
                double seen = now_us();  // S1 ran: stream 1 has reached X on the GPU
                double sub = -1;
                int s2_ran_with_s1_flush = -1;  // kernel_s1_flush_only: 1 if S2 ran before its own flush
                if (t == "hold") {
                    while (now_us() - seen < 5000) {
                    }
                    sub = now_us() - seen;
                    launch_s2(sd, true);
                    while (now_us() - seen < 100000) {  // the hold
                    }
                    g_box[16] = 1;  // release
                } else if (t == "kernel_later" || t == "spin_later") {
                    while (now_us() - seen < 5000) {
                    }
                    sub = now_us() - seen;
                    launch_s2(sd, true);
                } else if (t == "kernel_s1_flush_only") {
                    while (now_us() - seen < 5000) {
                    }
                    s2_ran_with_s1_flush = st[1] != 0;
                    sub = now_us() - seen;  // its own flush, if it had not run
                    flush_s2(sd);
                }
                double w0 = now_us();
                while ((int32_t)(g_box[0] - 1) < 0)
                    if (now_us() - w0 > 500000) die("stream 1 never finished");
                wait_nz(&st[1], 500000, "S2 never ran");
                wait_nz(&st[2], 1000, "S3 missing");
                double s21 = ((double)st[1] - (double)st[0]) / 1e6, s31 = ((double)st[2] - (double)st[0]) / 1e6;
                // ran within 1 ms of being handed over; only after X; or in between (another context's turn)
                double handed = sub < 0 ? 0 : sub / 1000;
                const char* verdict = s21 < 0              ? "ran_before_stream1_started"  // another context went first
                                      : s21 < handed + 1.0 ? "ran_at_once"
                                      : s21 >= s31 - 1.0  ? "waited_for_stream1"
                                                          : "ran_later_before_stream1_finished";
                std::printf("{\"test\":\"concur\",\"rep\":%d,\"stream2\":\"%s\",\"case\":\"%s\","
                            "\"s2_handed_over_ms_after_s1_seen\":%.2f,\"s2_minus_s1_ms\":%.3f,\"s3_minus_s1_ms\":%.3f,"
                            "\"s2_ran_with_s1_flush\":%d,\"verdict\":\"%s\"}\n",
                            rep, sd.name, tn, sub / 1000, s21, s31, s2_ran_with_s1_flush, verdict);
                std::fflush(stdout);
                // drain everything before the next case
                for (CUstream x : {s1, s2, s2h}) {
                    double t0 = now_us();
                    while ((q = cu.StreamQuery(x)) == kNotReady)
                        if (now_us() - t0 > 500000) die("drain");
                    if (q != 0) die("stream error");
                }
                CK(cu.CtxSetCurrent(ctx2));
                {
                    double t0 = now_us();
                    while ((q = cu.StreamQuery(s2o)) == kNotReady)
                        if (now_us() - t0 > 500000) die("drain 2");
                    if (q != 0) die("stream error 2");
                }
                CK(cu.CtxSetCurrent(ctx));
            }
    // ---- E15d: copies in stream 2 beside stream 1's 50 ms kernel (CPU clock)
    {
        const size_t big = (size_t)64 << 20;
        CUdeviceptr dbuf;
        CK(cu.MemAlloc(&dbuf, big));
        void* hbig = nullptr;
        void* hmark = nullptr;
        CK(cu.MemHostAlloc(&hbig, big, 0x01));
        CK(cu.MemHostAlloc(&hmark, 8192, 0x01 | 0x02));
        std::memset(hbig, 0xAB, big);
        volatile uint32_t* mark = static_cast<volatile uint32_t*>(hmark);
        auto drain = [&](CUstream x, const char* why) {
            double t0 = now_us();
            CUresult q;
            while ((q = cu.StreamQuery(x)) == kNotReady)
                if (now_us() - t0 > 500000) die(why);
            if (q != 0) die(why);
        };
        CK(cu.MemcpyHtoDAsync(dbuf, hbig, big, s1));  // the device buffer holds 0xAB.. from here on
        drain(s1, "copy setup");
        const char* ccases[] = {"copy_d2h_8k", "copy_h2d_d2h_8k", "copy_h2d_64m_then_d2h_8k"};
        const Side csides[] = {sides[0], sides[1]};
        for (int rep = 0; rep < 3; ++rep)
            for (const Side& sd : csides)
                for (const char* cn : ccases) {
                    std::string c = cn;
                    st[0] = 0;
                    st[2] = 0;
                    g_box[0] = 0;
                    std::memset(hmark, 0, 8192);  // the whole marker: its first and last words are watched
                    std::atomic_thread_fence(std::memory_order_seq_cst);
                    void* a1[] = {&dS1};
                    void* a3[] = {&dS3};
                    unsigned long long spin_ns = 50000000ull;
                    void* sp[] = {&spin_ns};
                    CK(cu.LaunchKernel(f_stamp, 1, 1, 1, 32, 1, 1, 0, s1, a1, nullptr));
                    CK(cu.LaunchKernel(f_spin, 1, 1, 1, 32, 1, 1, 0, s1, sp, nullptr));
                    CK(cu.LaunchKernel(f_stamp, 1, 1, 1, 32, 1, 1, 0, s1, a3, nullptr));
                    CK(cu.StreamWriteValue32(s1, dflag, 1, 0));
                    CUresult q = cu.StreamQuery(s1);
                    if (q != 0 && q != kNotReady) die("stream 1 flush");
                    wait_nz(&st[0], 200000, "S1 never ran");
                    double seen = now_us();
                    while (now_us() - seen < 5000) {
                    }
                    double te = now_us();  // with HAGS on, work can start during the enqueue call
                    if (c == "copy_d2h_8k") {
                        CK(cu.MemcpyDtoHAsync(hmark, dbuf, 8192, sd.st));
                    } else if (c == "copy_h2d_d2h_8k") {
                        CK(cu.MemcpyHtoDAsync(dbuf, hbig, 8192, sd.st));
                        CK(cu.MemcpyDtoHAsync(hmark, dbuf, 8192, sd.st));
                    } else {
                        CK(cu.MemcpyHtoDAsync(dbuf, hbig, big, sd.st));
                        CK(cu.MemcpyDtoHAsync(hmark, dbuf, 8192, sd.st));
                    }
                    q = cu.StreamQuery(sd.st);
                    if (q != 0 && q != kNotReady) die("stream 2 flush");
                    double th = now_us(), tc = -1, tf = -1;  // th: after the flush
                    while (tc < 0 || tf < 0) {
                        double t = now_us();
                        if (tc < 0 && mark[0] != 0 && mark[2047] != 0) tc = t;  // the marker's first and last words
                        if (tf < 0 && (int32_t)(g_box[0] - 1) >= 0) tf = t;
                        if (t - te > 500000) die("copy case: a result never showed");
                    }
                    if (mark[0] != 0xABABABABu || mark[2047] != 0xABABABABu) die("copy case: wrong data");
                    wait_nz(&st[2], 1000, "S3 missing");
                    double s31 = ((double)st[2] - (double)st[0]) / 1e6;
                    // stream 1's kernel runs 50 ms and the copies are queued 5 ms in: a copy that ran beside
                    // it shows tens of ms before the flag; one that waited, after it. Within 5 ms: unclear.
                    const char* verdict = tf - tc > 5000 ? "ran_beside" : tc > tf ? "waited_for_stream1" : "unclear";
                    std::printf("{\"test\":\"concur_copy\",\"rep\":%d,\"stream2\":\"%s\",\"case\":\"%s\","
                                "\"first_enqueue_ms_after_s1_seen\":%.2f,\"enqueue_and_flush_ms\":%.3f,"
                                "\"copy_seen_ms_after_first_enqueue\":%.3f,\"stream1_flag_seen_ms_after_first_enqueue\":%.3f,"
                                "\"s3_minus_s1_ms\":%.3f,\"verdict\":\"%s\"}\n",
                                rep, sd.name, cn, (te - seen) / 1000, (th - te) / 1000, (tc - te) / 1000, (tf - te) / 1000,
                                s31, verdict);
                    std::fflush(stdout);
                    drain(s1, "drain s1");
                    drain(sd.st, "drain s2");
                }
    }
    pin_to(-1);
    std::printf("{\"test\":\"done\"}\n");
    return 0;
}

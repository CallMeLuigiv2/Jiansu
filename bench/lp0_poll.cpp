// E15c-diag, the LP 0 intervention. No model is loaded.
//
// Claim under test: a GPU round trip from logical processor 0 is slow (23 us against 4-6 us)
// because each trip's queue operation raises a GPU interrupt, all handled on LP 0, and the
// waiting thread on LP 0 only sees the answer after the handler.
// Intervention: the same round trip without the GPU's command queue. A kernel (poll_kernel)
// polls host memory and answers in host memory, so no queue operation completes per trip.
// Prediction if the claim is right: LP 0's interrupt rate stays near idle and LP 0's trip is as
// fast as LP 2's. If LP 0 stays slow, the claim is wrong.
// Each window is also run with the queue's round trip (stream wait + stream write) as before.

#include <cstring>
#include <string>
#include <ctime>
#ifdef _WIN32
#include <pdh.h>
#endif

#include "kernels_ptx.h"
#include "probe_common.h"

using namespace probe;

static volatile uint32_t* g_box = nullptr;  // [0] flag, [16] done, [32] stop, [48] trips_done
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
    std::printf("{\"test\":\"done\",\"error\":%s}\n", jstr(why).c_str());
    std::fflush(stdout);
    std::_Exit(3);  // not exit(): other threads may be inside the driver (fix check n7)
}
static void pin(int lp) {
    if (!pin_to(lp)) die("could not pin a thread");
}

// LP 0's interrupts/s and % interrupt time over a window (PDH, loaded at run time).
struct Lp0Counters {
#ifdef _WIN32
    typedef LONG(WINAPI* OpenQ)(LPCWSTR, DWORD_PTR, PDH_HQUERY*);
    typedef LONG(WINAPI* AddC)(PDH_HQUERY, LPCWSTR, DWORD_PTR, PDH_HCOUNTER*);
    typedef LONG(WINAPI* Collect)(PDH_HQUERY);
    typedef LONG(WINAPI* GetV)(PDH_HCOUNTER, DWORD, LPDWORD, PPDH_FMT_COUNTERVALUE);
    Collect collect = nullptr;
    GetV get = nullptr;
    PDH_HQUERY q = nullptr;
    PDH_HCOUNTER c[3] = {};
    bool ok = false;
    void init() {
        HMODULE h = LoadLibraryA("pdh.dll");
        if (!h) return;
        auto open = (OpenQ)(void*)GetProcAddress(h, "PdhOpenQueryW");
        auto add = (AddC)(void*)GetProcAddress(h, "PdhAddEnglishCounterW");
        collect = (Collect)(void*)GetProcAddress(h, "PdhCollectQueryData");
        get = (GetV)(void*)GetProcAddress(h, "PdhGetFormattedCounterValue");
        if (!open || !add || !collect || !get || open(nullptr, 0, &q) != 0) return;
        const wchar_t* paths[3] = {L"\\Processor(0)\\Interrupts/sec", L"\\Processor(0)\\% Interrupt Time",
                                   L"\\Processor(0)\\DPCs Queued/sec"};
        for (int i = 0; i < 3; ++i)
            if (add(q, paths[i], 0, &c[i]) != 0) return;
        ok = true;
    }
    void start() {
        if (ok) collect(q);
    }
    void stop(double* v) {
        for (int i = 0; i < 3; ++i) v[i] = -1;
        if (!ok || collect(q) != 0) return;
        for (int i = 0; i < 3; ++i) {
            PDH_FMT_COUNTERVALUE x;
            if (get(c[i], PDH_FMT_DOUBLE, nullptr, &x) == 0) v[i] = x.doubleValue;
        }
    }
#else
    bool ok = false;
    void init() {}
    void start() {}
    void stop(double* v) {
        for (int i = 0; i < 3; ++i) v[i] = -1;
    }
#endif
};

int main(int argc, char** argv) {
    bool only_idle_trace = argc > 1 && std::string(argv[1]) == "--idle-trace";
    std::atexit(release_all);
#ifdef _WIN32
    SetConsoleCtrlHandler(on_console, TRUE);
#endif
    std::printf("{\"test\":\"system\",\"probe\":\"lp0-poll-5\",\"unix_time\":%lld,\"cpu\":%s,%s}\n",
                (long long)std::time(nullptr), jstr(cpu_brand()).c_str(), os_json().c_str());
    if (!load_driver() || !cu.StreamWaitValue32) {
        std::printf("{\"test\":\"done\",\"error\":\"driver lacks a needed call\"}\n");
        return 0;
    }
    CK(cu.Init(0));
    CUdevice dev;
    CK(cu.DeviceGet(&dev, 0));
    load_nvml(dev);
    CUcontext ctx;
    CK(cu.PrimaryCtxRetain(&ctx, dev));
    CK(cu.CtxSetCurrent(ctx));
    CUmodule mod;
    CK(cu.ModuleLoadData(&mod, kKernelsPtx));
    CUfunction f_poll, f_read;
    CK(cu.ModuleGetFunction(&f_poll, mod, "poll_kernel"));
    CK(cu.ModuleGetFunction(&f_read, mod, "gpu_read_kernel"));
    CUstream st;
    CK(cu.StreamCreate(&st, 1));
    void* box = nullptr;
    CK(cu.MemHostAlloc(&box, 4096, 0x01 | 0x02));
    g_box = static_cast<volatile uint32_t*>(box);
    CUdeviceptr dbox;
    CK(cu.MemHostGetDevicePointer(&dbox, box, 0));
    CUdeviceptr dflag = dbox, ddone = dbox + 64, dstop = dbox + 128, dtrips = dbox + 192;
    CUdeviceptr big, out;
    CK(cu.MemAlloc(&big, (size_t)64 << 20));
    CK(cu.MemAlloc(&out, 4));
    int sm = 46;
    cu.DeviceGetAttribute(&sm, 16, dev);
    Lp0Counters pc;
    pc.init();

    auto drain = [&](const char* where) {
        double t0 = now_us();
        CUresult q;
        while ((q = cu.StreamQuery(st)) == kNotReady)
            if (now_us() - t0 > 1e6) die(where);
        if (q != 0) die(where);
    };
    auto warm = [&](double ms) {  // keep the GPU in its working power state (P2) between windows
        unsigned long long n = ((size_t)64 << 20) / 16;
        void* a[] = {&big, &n, &out};
        double t0 = now_us();
        while (now_us() - t0 < ms * 1000) {
            CK(cu.LaunchKernel(f_read, (unsigned)sm * 8, 1, 1, 256, 1, 1, 0, st, a, nullptr));
            drain("warm");
        }
    };
    auto report = [&](const char* mode, int lp, std::vector<double>& trips, long all, double el, const double* c) {
        Stats s = stats(trips);
        unsigned mhz = 0, mem = 0, gen = 0;
        if (nv.dev && nv.GetClockInfo) {
            nv.GetClockInfo(nv.dev, 1, &mhz);
            nv.GetClockInfo(nv.dev, 2, &mem);
        }
        if (nv.dev && nv.GetCurrPcieLinkGeneration) nv.GetCurrPcieLinkGeneration(nv.dev, &gen);
        std::printf("{\"test\":\"lp0_poll\",\"mode\":\"%s\",\"cpu_lp\":%d,\"trips\":%zu,\"trips_per_s\":%.0f,"
                    "\"median_us\":%.2f,\"p10_us\":%.2f,\"p90_us\":%.2f,\"lp0_interrupts_per_s\":%.0f,"
                    "\"lp0_interrupt_time_pct\":%.1f,\"lp0_dpcs_per_s\":%.0f,\"sm_mhz\":%u,\"mem_mhz\":%u,\"pcie_gen\":%u}\n",
                    mode, lp, trips.size(), all / el, s.median, s.p10, s.p90, c[0], c[1], c[2], mhz, mem, gen);
        std::fflush(stdout);
    };

    // The kernel's round trip: windows of 1.2 s, each made of kernel runs of at most 0.3 s.
    auto poll_window = [&](int lp) {
        warm(300);
        pin(lp);
        std::vector<double> trips;
        trips.reserve(1 << 20);
        long all_trips = 0;  // every trip, the untimed ones too
        double c[3];
        pc.start();
        double t0 = now_us();
        uint32_t base = 1;
        while (now_us() - t0 < 1.2e6) {
            g_box[0] = 0;
            g_box[16] = base - 1;
            g_box[32] = 0;
            g_box[48] = 0xFFFFFFFFu;
            std::atomic_thread_fence(std::memory_order_seq_cst);
            void* a[] = {&ddone, &dflag, &dstop, &base, &dtrips};
            CK(cu.LaunchKernel(f_poll, 1, 1, 1, 32, 1, 1, 0, st, a, nullptr));
            CUresult q = cu.StreamQuery(st);  // WDDM: hand the launch to the GPU now
            if (q != 0 && q != kNotReady) die("poll launch");
            double r0 = now_us();
            uint32_t i = 0;
            bool first = true;
            while (now_us() - r0 < 300000) {
                uint32_t want = base + i;
                double a0 = now_us();
                g_box[16] = want;
                double w0 = now_us();
                while ((int32_t)(g_box[0] - want) < 0) {
                    if (now_us() - w0 > (first ? 200000 : 20000)) die("poll kernel stopped answering");
                }
                if (!first) trips.push_back(now_us() - a0);  // the first trip includes the kernel's start
                first = false;
                ++all_trips;
                ++i;
            }
            g_box[32] = 1;  // stop the kernel
            drain("poll end");
            if (g_box[48] < i) die("poll kernel answered fewer trips than counted");
            base += i + 16;
        }
        double el = (now_us() - t0) / 1e6;
        pc.stop(c);
        pin(-1);
        report("kernel_polls_host_memory", lp, trips, all_trips, el, c);
    };
    // The queue's round trip, as in E15c and Part A: stream wait + stream write, 64 at a time.
    auto queue_window = [&](int lp) {
        warm(300);
        pin(lp);
        std::vector<double> trips;
        trips.reserve(1 << 20);
        long all_trips = 0;  // every trip, the untimed ones too
        double c[3];
        g_box[0] = 0;
        g_box[16] = 0;
        uint32_t seq = 1;
        pc.start();
        double t0 = now_us();
        while (now_us() - t0 < 1.2e6) {
            for (int i = 0; i < 64; ++i) {
                CK(cu.StreamWaitValue32(st, ddone, seq + i, 0x0));
                CK(cu.StreamWriteValue32(st, dflag, seq + i, 0));
            }
            CUresult q = cu.StreamQuery(st);
            if (q != 0 && q != kNotReady) die("queue flush");
            for (int i = 0; i < 64; ++i, ++seq) {
                double a0 = now_us();
                g_box[16] = seq;
                double w0 = now_us();
                while ((int32_t)(g_box[0] - seq) < 0)
                    if (now_us() - w0 > 50000) die("queue trip timeout");
                if (i > 0) trips.push_back(now_us() - a0);
                ++all_trips;
            }
            drain("queue batch");
        }
        double el = (now_us() - t0) / 1e6;
        pc.stop(c);
        pin(-1);
        report("stream_wait_and_write", lp, trips, all_trips, el, c);
    };

    // ---- Part 3 (--idle-trace): LP 0 and LP 2 queue round trips in 200 ms slices, starting
    // from an idle GPU and then from a warm one, with LP 0's interrupts and the GPU state per slice.
    if (only_idle_trace) {
        auto slices = [&](const char* start, int lp, int n) {
            pin(lp);
            g_box[0] = 0;
            g_box[16] = 0;
            uint32_t seq = 1;
            double t_start = now_us();
            for (int k = 0; k < n; ++k) {
                std::vector<double> trips;
                trips.reserve(1 << 20);
                long all_trips = 0;  // every trip, the untimed ones too
                double c[3];
                pc.start();
                double s0 = now_us();
                while (now_us() - s0 < 200000) {
                    for (int i = 0; i < 64; ++i) {
                        CK(cu.StreamWaitValue32(st, ddone, seq + i, 0x0));
                        CK(cu.StreamWriteValue32(st, dflag, seq + i, 0));
                    }
                    CUresult q = cu.StreamQuery(st);
                    if (q != 0 && q != kNotReady) die("trace flush");
                    for (int i = 0; i < 64; ++i, ++seq) {
                        double a0 = now_us();
                        g_box[16] = seq;
                        double w0 = now_us();
                        while ((int32_t)(g_box[0] - seq) < 0)
                            if (now_us() - w0 > 50000) die("trace trip");
                        if (i > 0) trips.push_back(now_us() - a0);
                        ++all_trips;
                    }
                    drain("trace batch");
                }
                double el = (now_us() - s0) / 1e6;
                pc.stop(c);
                Stats st2 = stats(trips);
                unsigned mhz = 0, mem = 0, gen = 0;
                int ps = -1;
                if (nv.dev && nv.GetClockInfo) {
                    nv.GetClockInfo(nv.dev, 1, &mhz);
                    nv.GetClockInfo(nv.dev, 2, &mem);
                }
                if (nv.dev && nv.GetCurrPcieLinkGeneration) nv.GetCurrPcieLinkGeneration(nv.dev, &gen);
                if (nv.dev && nv.GetPerformanceState) nv.GetPerformanceState(nv.dev, &ps);
                std::printf("{\"test\":\"idle_trace\",\"start\":\"%s\",\"cpu_lp\":%d,\"t_ms\":%.0f,\"trips_per_s\":%.0f,"
                            "\"median_us\":%.2f,\"p90_us\":%.2f,\"lp0_interrupts_per_s\":%.0f,\"lp0_interrupt_time_pct\":%.1f,"
                            "\"lp0_dpcs_per_s\":%.0f,\"interrupts_per_trip\":%.2f,\"sm_mhz\":%u,\"mem_mhz\":%u,"
                            "\"pstate\":%d,\"pcie_gen\":%u}\n",
                            start, lp, (now_us() - t_start) / 1000, all_trips / el, st2.median, st2.p90, c[0], c[1], c[2],
                            all_trips ? c[0] / (all_trips / el) : 0.0, mhz, mem, ps, gen);
                std::fflush(stdout);
            }
            pin(-1);
        };
        for (int lp : {0, 2}) {
            std::this_thread::sleep_for(std::chrono::seconds(5));  // the GPU drops to idle (P8)
            slices("from_idle", lp, 15);
            warm(1000);
            slices("warm", lp, 8);
        }
        std::printf("{\"test\":\"done\"}\n");
        return 0;
    }

    const int lps[] = {2, 0, 1, 4, 0, 2};
    for (int lp : lps) {
        poll_window(lp);
        queue_window(lp);
    }

    // ---- Part 2: while round trips run on stream 1, how long does other GPU work wait?
    // (a) a tiny kernel on a second stream of the same context, from a thread on LP 6;
    // (b) a "frame" (one 64 MiB read, ~0.2 ms) every 16.7 ms in a second context, from LP 8.
    // Round trips: none, the queue's (stream wait + write), or the polling kernel's.
    CUstream st2;
    CK(cu.StreamCreate(&st2, 1));
    CUdeviceptr scratch;
    CK(cu.MemAlloc(&scratch, 256));
    CUfunction f_tiny;
    CK(cu.ModuleGetFunction(&f_tiny, mod, "tiny_kernel"));
    struct Other {
        std::thread th;
        std::atomic<bool> quit{false}, failed{false};
        long n = 0;
        double sum = 0, mx = 0;
    };
    auto start_stream2 = [&](Other& o) {
        o.th = std::thread([&] {
            pin(6);
            if (cu.CtxSetCurrent(ctx) != 0) {
                o.failed = true;
                return;
            }
            while (!o.quit.load()) {
                double t0 = now_us();
                void* a[] = {&scratch};
                if (cu.LaunchKernel(f_tiny, 1, 1, 1, 32, 1, 1, 0, st2, a, nullptr) != 0) {
                    o.failed = true;
                    return;
                }
                CUresult q;
                while ((q = cu.StreamQuery(st2)) == kNotReady)
                    if (now_us() - t0 > 1.5e6) {
                        o.failed = true;
                        return;
                    }
                if (q != 0) {
                    o.failed = true;
                    return;
                }
                double l = now_us() - t0;
                o.sum += l;
                o.mx = std::max(o.mx, l);
                ++o.n;
            }
        });
    };
    auto start_frames = [&](Other& o) {
        o.th = std::thread([&] {
            pin(8);
            CUcontext c2;
            CUmodule m2;
            CUfunction f;
            CUstream s2;
            CUdeviceptr b2, o2;
            if (!cu.CtxCreate || cu.CtxCreate(&c2, 0, dev) != 0 || cu.ModuleLoadDataOpt(&m2, kKernelsPtx) != 0 ||
                cu.ModuleGetFunction(&f, m2, "gpu_read_kernel") != 0 || cu.StreamCreate(&s2, 1) != 0 ||
                cu.MemAlloc(&b2, (size_t)64 << 20) != 0 || cu.MemAlloc(&o2, 4) != 0) {
                o.failed = true;
                return;
            }
            unsigned long long n = ((size_t)64 << 20) / 16;
            double next = now_us();
            while (!o.quit.load()) {
                double t0 = now_us();
                void* a[] = {&b2, &n, &o2};
                if (cu.LaunchKernel(f, (unsigned)sm * 8, 1, 1, 256, 1, 1, 0, s2, a, nullptr) != 0) {
                    o.failed = true;
                    return;
                }
                CUresult q;
                while ((q = cu.StreamQuery(s2)) == kNotReady)  // spin: a sleep would last a 15.6 ms tick
                    if (now_us() - t0 > 1.5e6) {
                        o.failed = true;
                        return;
                    }
                double l = now_us() - t0;
                o.sum += l;
                o.mx = std::max(o.mx, l);
                ++o.n;
                next += 16667;
                while (now_us() < next && !o.quit.load()) {  // spin to the next frame (LP 8 is free)
                }
            }
            if (cu.CtxDestroy) cu.CtxDestroy(c2);
        });
    };
    auto trips_for = [&](const char* kind, double seconds) {
        pin(2);
        double t0 = now_us();
        if (!strcmp(kind, "none")) {
            while (now_us() - t0 < seconds * 1e6) {
            }
        } else if (!strcmp(kind, "queue")) {
            g_box[0] = 0;
            g_box[16] = 0;
            uint32_t seq = 1;
            while (now_us() - t0 < seconds * 1e6) {
                for (int i = 0; i < 64; ++i) {
                    CK(cu.StreamWaitValue32(st, ddone, seq + i, 0x0));
                    CK(cu.StreamWriteValue32(st, dflag, seq + i, 0));
                }
                CUresult q = cu.StreamQuery(st);
                if (q != 0 && q != kNotReady) die("p2 queue flush");
                for (int i = 0; i < 64; ++i, ++seq) {
                    g_box[16] = seq;
                    double w0 = now_us();
                    while ((int32_t)(g_box[0] - seq) < 0)
                        if (now_us() - w0 > 50000) die("p2 queue trip");
                }
                drain("p2 queue batch");
            }
        } else {
            uint32_t base = 1;
            while (now_us() - t0 < seconds * 1e6) {
                g_box[0] = 0;
                g_box[16] = base - 1;
                g_box[32] = 0;
                g_box[48] = 0xFFFFFFFFu;
                std::atomic_thread_fence(std::memory_order_seq_cst);
                void* a[] = {&ddone, &dflag, &dstop, &base, &dtrips};
                CK(cu.LaunchKernel(f_poll, 1, 1, 1, 32, 1, 1, 0, st, a, nullptr));
                CUresult q = cu.StreamQuery(st);
                if (q != 0 && q != kNotReady) die("p2 poll launch");
                double r0 = now_us();
                uint32_t i = 0;
                bool first = true;
                while (now_us() - r0 < 300000) {
                    uint32_t want = base + i;
                    g_box[16] = want;
                    double w0 = now_us();
                    while ((int32_t)(g_box[0] - want) < 0)
                        if (now_us() - w0 > (first ? 200000 : 20000)) die("p2 poll trip");
                    first = false;
                    ++i;
                }
                g_box[32] = 1;
                drain("p2 poll end");
                base += i + 16;
            }
        }
        pin(-1);
    };
    const char* trip_kinds[] = {"none", "queue", "poll_kernel", "none"};
    for (const char* tk : trip_kinds)
        for (int which = 0; which < 2; ++which) {
            warm(300);
            Other o;
            if (which == 0) start_stream2(o);
            else start_frames(o);
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            trips_for(tk, 1.2);
            o.quit = true;
            o.th.join();
            if (o.failed) die("other work failed");
            std::printf("{\"test\":\"other_work\",\"trips\":\"%s\",\"other\":\"%s\",\"count\":%ld,"
                        "\"mean_us\":%.1f,\"max_us\":%.1f}\n",
                        tk, which == 0 ? "tiny_kernel_same_context_stream2" : "frame_in_second_context", o.n,
                        o.n ? o.sum / o.n : 0.0, o.mx);
            std::fflush(stdout);
        }
    std::printf("{\"test\":\"done\"}\n");
    return 0;
}

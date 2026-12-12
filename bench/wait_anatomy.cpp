// E15c-hags: what a GPU-side wait on host memory costs, and why. No model is loaded.
//
// Seen in E15c-hags (same PC, hardware GPU scheduling, HAGS, on): a round trip through the GPU's
// queue (the GPU waits for a value in pinned host memory, then writes a flag there; one trip per
// submission) took 53 to 71 us, against 4 us with HAGS off, with about 2 interrupts and 4 DPCs on
// LP 0 per trip.
//
// Parts (each also reports LP 0's interrupts and DPCs per operation, and the GPU's state):
//  W1  delay sweep. The CPU writes the value D us after it saw the GPU's previous answer, so the
//      GPU has been waiting about D us. The delays run in a shuffled order, twice, with the GPU
//      warmed before each one (smoke run: it fell to P5 during a 7 s sweep in order); a row whose
//      SM clock was below 2,000 MHz at its start is marked "cold". 64 wait+write pairs are queued
//      per submission (E15c-hags' 53 to 71 us was one trip per submission). "D" counts from when
//      the CPU saw the previous answer, 1 to 2 us after the GPU wrote it, and for small D the GPU
//      may not have reached the next wait yet, so those rows are partly the W2 case. Readings
//      of "answer time" (CPU write to CPU sees the answer) against D:
//        - flat and narrow: a fixed cost each time a wait blocks;
//        - a sawtooth: the GPU re-checks on a timer started when it blocked (period = the
//          sawtooth's);
//        - flat but spread evenly over a range: a timer that runs on its own (the histograms
//          show the spread).
//  W2  waits that never block: the value is already in memory when the GPU reaches the wait.
//  W3  trains: 8 (or 64) operations queued in one submission; a watcher thread on LP 4, which
//      starts watching before the first enqueue, records when each one's effect becomes visible
//      in host memory (a stream write's value; a tiny kernel's +1 on a host float). With HAGS on
//      the GPU starts work while the CPU is still queuing, so a step can show before the flush
//      call (negative "from flush call"), and steps that finish during the queuing are paced by
//      the CPU's enqueue calls, not by the GPU. Kinds: writes, kernels,
//      kernel then write, satisfied wait then write; writes and kernel-then-write again with a
//      thread spinning on LP 0 (where the GPU's interrupts go), so LP 0 never sleeps: if the
//      per-step cost drops, waking LP 0 is part of it.
//  REF the same round trip through a kernel that polls host memory (no queue operation per trip).
// Version 4 (E15d) adds:
//  W1b a blocked wait followed by a kernel (the mailbox's case) against a wait followed by a
//      write, at D = 0, 30 and 100 us, the same way as W1 (64 pairs per submission).
//  W3  kernel_event: an event record between kernels (only the kernels are watched), and graph
//      trains: the same trains recorded once as a CUDA graph and started by one call, so their
//      gaps are the GPU's own, not the pace of the CPU's enqueue calls. In a graph the stream
//      writes use the values 1 to n, and the flag is reset before each launch.
// The main thread runs on LP 2 (not LP 0: E15c-diag). The GPU is warmed before each part.
// A GPU wait is normally released within 1 to 2 ms. Every watchdog calls die(), and exit runs
// release_all() (atexit), which releases every queued wait; the watchdogs fire after 50 to 200 ms.
// Windows resets a GPU stuck for about 2 s.

#include <algorithm>
#include <atomic>
#include <cstring>
#include <random>
#include <thread>
#include <string>
#include <vector>
#include <ctime>
#ifdef _WIN32
#include <pdh.h>
#endif

#include "kernels_ptx.h"
#include "probe_common.h"

using namespace probe;

static volatile uint32_t* g_box = nullptr;  // [0] flag, [16] done, [32] stop, [48] trips_done, [64] float count
static void release_all() {  // lets every queued wait and the polling kernel finish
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
    std::_Exit(3);  // not exit(): other threads may be inside the driver
}

// LP 0's interrupts/s, % interrupt time and DPCs/s over a window (PDH, loaded at run time).
// The same counters as lp0_poll.cpp.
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

// LP 0's counters per operation: rates over the window divided by operations per second.
static std::string lp0_json(const double* c, double ops, double seconds) {
    double per_s = seconds > 0 ? ops / seconds : 0;
    char b[200];  // (% interrupt time is not reported: PDH gave it in ~10 % steps, unrelated to the work)
    std::snprintf(b, sizeof(b), "\"lp0_interrupts_per_op\":%.2f,\"lp0_dpcs_per_op\":%.2f",
                  (c[0] >= 0 && per_s > 0) ? c[0] / per_s : -1.0, (c[2] >= 0 && per_s > 0) ? c[2] / per_s : -1.0);
    return b;
}

static unsigned sm_mhz_now() {
    unsigned mhz = 0;
    if (nv.dev && nv.GetClockInfo) nv.GetClockInfo(nv.dev, 1, &mhz);
    return mhz;
}

int main() {
#ifdef _WIN32
    SetConsoleCtrlHandler(on_console, TRUE);
#endif
    std::atexit(release_all);  // also on CK()'s exit(2): no GPU wait is left queued
    std::printf("{\"test\":\"system\",\"probe\":\"wait-anatomy-4\",\"unix_time\":%lld,\"cpu\":%s,%s}\n",
                (long long)std::time(nullptr), jstr(cpu_brand()).c_str(), os_json().c_str());
    std::fflush(stdout);
    if (!load_driver() || !cu.StreamWaitValue32 || !cu.StreamWriteValue32) {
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
    CUfunction f_poll, f_read, f_tiny;
    CK(cu.ModuleGetFunction(&f_poll, mod, "poll_kernel"));
    CK(cu.ModuleGetFunction(&f_read, mod, "gpu_read_kernel"));
    CK(cu.ModuleGetFunction(&f_tiny, mod, "tiny_kernel"));
    CUstream st;
    CK(cu.StreamCreate(&st, 1));
    void* box = nullptr;
    CK(cu.MemHostAlloc(&box, 4096, 0x01 | 0x02));
    std::memset(box, 0, 4096);
    g_box = static_cast<volatile uint32_t*>(box);
    CUdeviceptr dbox;
    CK(cu.MemHostGetDevicePointer(&dbox, box, 0));
    CUdeviceptr dflag = dbox, ddone = dbox + 64, dstop = dbox + 128, dtrips = dbox + 192, dcount = dbox + 256;
    volatile float* g_count = reinterpret_cast<volatile float*>(g_box + 64);
    CUdeviceptr big, out;
    CK(cu.MemAlloc(&big, (size_t)64 << 20));
    CK(cu.MemAlloc(&out, 4));
    int sm = 46;
    cu.DeviceGetAttribute(&sm, 16, dev);
    Lp0Counters pc;
    pc.init();
    if (!pin_to(2)) die("could not pin the main thread to LP 2");

    auto flush = [&](const char* where) {  // WDDM: hand the queued work to the GPU now
        CUresult q = cu.StreamQuery(st);
        if (q != 0 && q != kNotReady) die(where);
    };
    auto drain = [&](const char* where) {
        double t0 = now_us();
        CUresult q;
        while ((q = cu.StreamQuery(st)) == kNotReady)
            if (now_us() - t0 > 1e6) die(where);
        if (q != 0) die(where);
    };
    auto warm = [&](double ms) {  // keep the GPU in its working power state (P2)
        unsigned long long n = ((size_t)64 << 20) / 16;
        void* a[] = {&big, &n, &out};
        double t0 = now_us();
        while (now_us() - t0 < ms * 1000) {
            CK(cu.LaunchKernel(f_read, (unsigned)sm * 8, 1, 1, 256, 1, 1, 0, st, a, nullptr));
            drain("warm");
        }
    };
    // Waits until host memory word `w` reaches `want` (wrap-safe); dies after `limit_us`.
    auto wait_word = [&](int w, uint32_t want, double limit_us, const char* where) {
        double t0 = now_us();
        while ((int32_t)(g_box[w] - want) < 0)
            if (now_us() - t0 > limit_us) die(where);
    };

    uint32_t seq = 1;  // the value the next wait waits for and the next write writes
    g_box[0] = 0;
    g_box[16] = 0;

    // ---- W1: delay sweep (shuffled order, two passes, warmed before each delay)
    {
        std::vector<int> delays = {0,  5,  10, 15, 20, 25, 30,  35,  40,  45,  50,  55,  60,  65,
                                   70, 75, 80, 90, 100, 120, 150, 200, 250, 300, 400, 500, 750, 1000};
        const int kBin = 2, kBins = 150;  // histograms: 2 us bins up to 300 us, the last one open
        std::mt19937 rng(7);
        gpu_state("w1_start");
        warm(1500);
        for (int pass = 1; pass <= 2; ++pass) {
            std::shuffle(delays.begin(), delays.end(), rng);
            for (int d : delays) {
                warm(80);
                for (double w0 = now_us(); sm_mhz_now() < 2000 && now_us() - w0 < 1e6;) warm(50);
                unsigned mhz_start = sm_mhz_now();
                std::vector<double> ans;
                ans.reserve(1 << 16);
                std::vector<long> hist(kBins, 0);
                long ops = 0;
                double c[3];
                pc.start();
                double s0 = now_us();
                while ((now_us() - s0 < 150000 || ans.size() < 150) && now_us() - s0 < 5e6) {
                    for (int i = 0; i < 64; ++i) {
                        CK(cu.StreamWaitValue32(st, ddone, seq + i, 0x0));  // 0x0: wait until >= value
                        CK(cu.StreamWriteValue32(st, dflag, seq + i, 0));
                    }
                    flush("w1 flush");
                    double seen = now_us();  // the GPU starts waiting for the first value about now
                    for (int i = 0; i < 64; ++i, ++seq) {
                        while (now_us() < seen + d) {
                        }
                        double tw = now_us();
                        g_box[16] = seq;
                        wait_word(0, seq, 50000, "w1 trip");
                        double ts = now_us();
                        if (i > 0) {  // trip 0 also holds the batch's start
                            ans.push_back(ts - tw);
                            int b = (int)((ts - tw) / kBin);
                            ++hist[std::min(b, kBins - 1)];
                        }
                        seen = ts;  // the GPU began waiting for the next value when it wrote this one
                        ++ops;
                    }
                    drain("w1 batch");
                }
                double el = (now_us() - s0) / 1e6;
                pc.stop(c);
                unsigned mhz_end = sm_mhz_now();
                Stats s = stats(ans);
                std::printf("{\"test\":\"w1_delay\",\"pass\":%d,\"delay_us\":%d,\"trips\":%zu,\"answer_median_us\":%.2f,"
                            "\"answer_p10_us\":%.2f,\"answer_p90_us\":%.2f,\"answer_min_us\":%.2f,\"answer_max_us\":%.2f,"
                            "\"sm_mhz_start\":%u,\"sm_mhz_end\":%u,\"cold\":%s,%s}\n",
                            pass, d, ans.size(), s.median, s.p10, s.p90, s.min, s.max, mhz_start, mhz_end,
                            mhz_start < 2000 ? "true" : "false",
                            lp0_json(c, (double)ops, el).c_str());
                if (pass == 1 && (d == 0 || d == 30 || d == 100 || d == 300)) {
                    std::string h;
                    for (int i = 0; i < kBins; ++i) h += (i ? "," : "") + std::to_string(hist[i]);
                    std::printf("{\"test\":\"w1_hist\",\"delay_us\":%d,\"bin_us\":%d,\"counts\":[%s]}\n", d, kBin,
                                h.c_str());
                }
                std::fflush(stdout);
            }
        }
        gpu_state("w1_end");
    }

    // ---- W1b: what follows a blocked wait: a write (as in W1) or a tiny kernel (the mailbox's case,
    // E15c-hags left it untested). The kernel adds 1 to a float in host memory; the count is reset
    // before each batch, while the GPU is idle.
    {
        std::vector<int> delays = {0, 30, 100};
        std::mt19937 rng(11);
        gpu_state("w1b_start");
        warm(500);
        for (int pass = 1; pass <= 2; ++pass) {
            std::shuffle(delays.begin(), delays.end(), rng);
            for (int d : delays)
                for (int after_kernel = 0; after_kernel <= 1; ++after_kernel) {
                    warm(80);
                    for (double w0 = now_us(); sm_mhz_now() < 2000 && now_us() - w0 < 1e6;) warm(50);
                    unsigned mhz_start = sm_mhz_now();
                    std::vector<double> ans;
                    ans.reserve(1 << 14);
                    long ops = 0;
                    double c[3];
                    pc.start();
                    double s0 = now_us();
                    while ((now_us() - s0 < 150000 || ans.size() < 150) && now_us() - s0 < 5e6) {
                        *g_count = 0.0f;
                        std::atomic_thread_fence(std::memory_order_seq_cst);
                        for (int i = 0; i < 64; ++i) {
                            CK(cu.StreamWaitValue32(st, ddone, seq + i, 0x0));
                            if (after_kernel) {
                                void* a[] = {&dcount};
                                CK(cu.LaunchKernel(f_tiny, 1, 1, 1, 32, 1, 1, 0, st, a, nullptr));
                            } else {
                                CK(cu.StreamWriteValue32(st, dflag, seq + i, 0));
                            }
                        }
                        flush("w1b flush");
                        double seen = now_us();
                        for (int i = 0; i < 64; ++i) {
                            while (now_us() < seen + d) {
                            }
                            double tw = now_us();
                            g_box[16] = seq + i;
                            if (after_kernel) {
                                double t0 = now_us();
                                while (*g_count < (float)(i + 1))
                                    if (now_us() - t0 > 50000) die("w1b trip (kernel)");
                            } else {
                                wait_word(0, seq + i, 50000, "w1b trip (write)");
                            }
                            double ts = now_us();
                            if (i > 0) ans.push_back(ts - tw);
                            seen = ts;
                            ++ops;
                        }
                        seq += 64;
                        drain("w1b batch");
                    }
                    double el = (now_us() - s0) / 1e6;
                    pc.stop(c);
                    unsigned mhz_end = sm_mhz_now();
                    Stats st1 = stats(ans);
                    std::printf("{\"test\":\"w1b\",\"after_wait\":\"%s\",\"pass\":%d,\"delay_us\":%d,\"trips\":%zu,"
                                "\"answer_median_us\":%.2f,\"answer_p10_us\":%.2f,\"answer_p90_us\":%.2f,"
                                "\"sm_mhz_start\":%u,\"sm_mhz_end\":%u,\"cold\":%s,%s}\n",
                                after_kernel ? "kernel" : "write", pass, d, ans.size(), st1.median, st1.p10, st1.p90,
                                mhz_start, mhz_end, mhz_start < 2000 ? "true" : "false",
                                lp0_json(c, (double)ops, el).c_str());
                    std::fflush(stdout);
                }
        }
        gpu_state("w1b_end");
    }

    // ---- W2: waits that never block (the value is in memory before the GPU reaches the wait)
    {
        const char* kinds[] = {"writes_only", "satisfied_wait_then_write", "satisfied_waits_then_one_write"};
        for (const char* kind : kinds) {
            warm(300);
            std::vector<double> per_op, per_op_enq;
            long ops = 0;
            double c[3];
            pc.start();
            double s0 = now_us();
            while (now_us() - s0 < 300000) {
                bool waits = std::strcmp(kind, "writes_only") != 0;
                bool one_write = std::strcmp(kind, "satisfied_waits_then_one_write") == 0;
                if (waits) g_box[16] = seq + 63;  // every wait below is already satisfied
                double te = now_us();
                for (int i = 0; i < 64; ++i) {
                    if (waits) CK(cu.StreamWaitValue32(st, ddone, seq + i, 0x0));
                    if (!one_write || i == 63) CK(cu.StreamWriteValue32(st, dflag, seq + i, 0));
                }
                double t0 = now_us();
                flush("w2 flush");
                wait_word(0, seq + 63, 100000, "w2 batch");
                double t1 = now_us();
                per_op.push_back((t1 - t0) / 64);
                per_op_enq.push_back((t1 - te) / 64);
                drain("w2 drain");
                seq += 64;
                ops += 64;
            }
            double el = (now_us() - s0) / 1e6;
            pc.stop(c);
            Stats s = stats(per_op), se = stats(per_op_enq);
            std::printf("{\"test\":\"w2_no_block\",\"kind\":\"%s\",\"batches\":%zu,\"per_op_from_flush_median_us\":%.2f,"
                        "\"per_op_from_flush_p10_us\":%.2f,\"per_op_from_flush_p90_us\":%.2f,"
                        "\"per_op_from_first_enqueue_median_us\":%.2f,%s}\n",
                        kind, per_op.size(), s.median, s.p10, s.p90, se.median, lp0_json(c, (double)ops, el).c_str());
            std::fflush(stdout);
        }
        gpu_state("w2_end");
    }

    // ---- W3: trains. Each step's effect: a stream write sets the flag to its value; a tiny kernel
    // adds 1 to a float in host memory. A watcher thread on LP 4 spins on both from before the
    // first enqueue and notes when each step shows.
    {
        struct Watch {
            std::atomic<int> gen{0}, done{0};
            std::atomic<bool> quit{false};
            int n = 0;
            uint32_t want_flag[64];
            int want_count[64];
            double at[64];
        };
        Watch wt;
        std::atomic<int> watcher_pinned{-1};
        std::thread watcher([&] {
            watcher_pinned = pin_to(4) ? 1 : 0;
            int seen = 0;
            while (!wt.quit.load(std::memory_order_acquire)) {
                int g = wt.gen.load(std::memory_order_acquire);
                if (g == seen) {
                    _mm_pause();
                    continue;
                }
                seen = g;
                int next = 0;
                double w0 = now_us();
                while (next < wt.n) {
                    uint32_t f = g_box[0];
                    float cnt = *g_count;
                    double t = now_us();
                    while (next < wt.n && ((wt.want_count[next] && cnt >= (float)wt.want_count[next]) ||
                                           (!wt.want_count[next] && (int32_t)(f - wt.want_flag[next]) >= 0)))
                        wt.at[next++] = t;
                    if (t - w0 > 100000) break;  // the main thread finds the step missing and dies
                }
                wt.done.store(g, std::memory_order_release);
            }
        });
        while (watcher_pinned.load() < 0) _mm_pause();
        if (watcher_pinned.load() != 1) die("could not pin the watcher thread to LP 4");
        struct Kind {
            const char* name;
            const char* steps;  // w = stream write, k = tiny kernel, s = satisfied wait then write,
                                // e = event record (not watched)
            bool lp0_busy;
            bool graph;  // recorded once as a CUDA graph, started by one call per repetition
        };
        const std::string k64(64, 'k');
        const Kind kinds[] = {{"writes", "wwwwwwww", false, false},
                              {"kernels", "kkkkkkkk", false, false},
                              {"kernel_write", "kwkwkwkw", false, false},
                              {"wait_write", "ssssssss", false, false},
                              {"kernels64", k64.c_str(), false, false},
                              {"writes", "wwwwwwww", true, false},
                              {"kernel_write", "kwkwkwkw", true, false},
                              {"kernel_event", "kekekekekekekeke", false, false},
                              {"writes", "wwwwwwww", false, true},
                              {"kernels", "kkkkkkkk", false, true},
                              {"kernel_write", "kwkwkwkw", false, true},
                              {"wait_write", "ssssssss", false, true},
                              {"kernels64", k64.c_str(), false, true}};
        CUevent ev_step;
        CK(cu.EventCreate(&ev_step, 0x2));  // CU_EVENT_DISABLE_TIMING
        // Queues one train starting at value v0; returns the value after its last write.
        auto enqueue_steps = [&](const char* steps, uint32_t v0) {
            uint32_t v = v0;
            for (const char* p = steps; *p; ++p) {
                if (*p == 'k') {
                    void* a[] = {&dcount};
                    CK(cu.LaunchKernel(f_tiny, 1, 1, 1, 32, 1, 1, 0, st, a, nullptr));
                } else if (*p == 'e') {
                    CK(cu.EventRecord(ev_step, st));
                } else {
                    if (*p == 's') CK(cu.StreamWaitValue32(st, ddone, v, 0x0));
                    CK(cu.StreamWriteValue32(st, dflag, v, 0));
                    ++v;
                }
            }
            return v;
        };
        int gen = 0;
        for (const Kind& kd : kinds) {
            std::atomic<bool> spin_stop{false};
            std::atomic<int> spin_pinned{-1};
            std::thread spinner;
            if (kd.lp0_busy) {
                spinner = std::thread([&] {
                    spin_pinned = pin_to(0) ? 1 : 0;
                    if (spin_pinned.load() != 1) return;
                    while (!spin_stop.load(std::memory_order_relaxed)) _mm_pause();
                });
                while (spin_pinned.load() < 0) _mm_pause();
                if (spin_pinned.load() != 1) die("could not pin the spinner thread to LP 0");
            }
            CUgraphExec gx = nullptr;
            if (kd.graph) {
                if (!cu.StreamBeginCapture || cu.StreamBeginCapture(st, 2) != 0) die("w3: graph capture");
                enqueue_steps(kd.steps, 1);
                CUgraph gr = nullptr;
                if (cu.StreamEndCapture(st, &gr) != 0 || !gr) die("w3: graph capture end");
                if (cu.GraphInstantiateWithFlags(&gx, gr, 0) != 0) die("w3: graph instantiate");
                cu.GraphDestroy(gr);
                // one launch outside the measurement: the first launch also uploads the graph
                g_box[0] = 0;
                if (std::strchr(kd.steps, 's')) g_box[16] = 0x40000000u;
                std::atomic_thread_fence(std::memory_order_seq_cst);
                CK(cu.GraphLaunch(gx, st));
                flush("w3 graph warm-up");
                drain("w3 graph warm-up");
            }
            warm(300);
            std::string vis;  // the watched steps
            for (const char* p = kd.steps; *p; ++p)
                if (*p != 'e') vis += *p;
            const int n = (int)vis.size();
            std::vector<std::vector<double>> from_enq(n), from_flush(n);
            std::vector<double> enq;
            double c[3];
            long ops = 0;
            pc.start();
            double s0 = now_us();
            while (now_us() - s0 < 300000) {
                *g_count = 0.0f;
                const uint32_t base = kd.graph ? 1 : seq;
                if (kd.graph) g_box[0] = 0;  // the graph writes the same values every time
                uint32_t v = base;
                wt.n = n;
                {
                    uint32_t vv = base;
                    int kc = 0;
                    for (int i = 0; i < n; ++i) {
                        wt.at[i] = -1;
                        if (vis[i] == 'k') {
                            wt.want_count[i] = ++kc;
                            wt.want_flag[i] = 0;
                        } else {
                            wt.want_count[i] = 0;
                            wt.want_flag[i] = vv++;
                        }
                    }
                }
                if (std::strchr(kd.steps, 's')) g_box[16] = kd.graph ? 0x40000000u : seq + 2 * n;  // every wait is already met
                std::atomic_thread_fence(std::memory_order_seq_cst);
                wt.gen.store(++gen, std::memory_order_release);  // the watcher starts watching now
                double te = now_us();
                if (kd.graph)
                    CK(cu.GraphLaunch(gx, st));
                else
                    v = enqueue_steps(kd.steps, seq);
                double tf = now_us();
                flush("w3 flush");
                double w0 = now_us();
                while (wt.done.load(std::memory_order_acquire) != gen)
                    if (now_us() - w0 > 200000) die("w3 watcher");
                for (int i = 0; i < n; ++i)
                    if (wt.at[i] < 0) die("w3 train: a step never showed");
                drain("w3 drain");
                for (int i = 0; i < n; ++i) {
                    from_enq[i].push_back(wt.at[i] - te);
                    from_flush[i].push_back(wt.at[i] - tf);
                }
                enq.push_back(tf - te);
                if (!kd.graph) seq = v;
                ops += n;  // per watched step: event records are not counted; a graph launch counts its steps
            }
            double el = (now_us() - s0) / 1e6;
            pc.stop(c);
            spin_stop = true;
            if (spinner.joinable()) spinner.join();
            if (gx && cu.GraphExecDestroy) cu.GraphExecDestroy(gx);
            std::string a, b, g;
            for (int i = 0; i < n; ++i) {
                a += (i ? "," : "") + num(stats(from_enq[i]).median, 2);
                b += (i ? "," : "") + num(stats(from_flush[i]).median, 2);
                // the median gap between this step and the one before it, over the repetitions
                std::vector<double> gap;
                for (size_t r = 0; r < from_enq[i].size(); ++r) gap.push_back(from_enq[i][r] - from_enq[i ? i - 1 : 0][r]);
                g += (i ? "," : "") + (i ? num(stats(gap).median, 2) : std::string("null"));
            }
            Stats se = stats(enq);
            std::printf("{\"test\":\"w3_train\",\"kind\":\"%s\",\"steps\":%d,\"lp0_busy\":%s,\"graph\":%s,\"reps\":%zu,"
                        "\"enqueue_median_us\":%.2f,\"per_op\":\"per watched step\",\"visible_from_first_enqueue_us\":[%s],"
                        "\"visible_from_flush_call_us\":[%s],\"gap_median_us\":[%s],%s}\n",
                        kd.name, n, kd.lp0_busy ? "true" : "false", kd.graph ? "true" : "false", enq.size(), se.median, a.c_str(), b.c_str(),
                        g.c_str(), lp0_json(c, (double)ops, el).c_str());
            std::fflush(stdout);
        }
        wt.quit = true;
        watcher.join();
        g_box[16] = 0;  // the satisfied-wait value must not carry into a later part
        gpu_state("w3_end");
    }

    // ---- REF: the round trip through a kernel that polls host memory
    {
        warm(300);
        std::vector<double> trips;
        long ops = 0;
        double c[3];
        pc.start();
        double s0 = now_us();
        g_box[0] = seq - 1;
        g_box[16] = seq - 1;
        g_box[32] = 0;
        g_box[48] = 0;
        std::atomic_thread_fence(std::memory_order_seq_cst);
        uint32_t base = seq;
        void* a[] = {&ddone, &dflag, &dstop, &base, &dtrips};
        CK(cu.LaunchKernel(f_poll, 1, 1, 1, 32, 1, 1, 0, st, a, nullptr));
        flush("ref launch");
        uint32_t i = 0;
        while (now_us() - s0 < 300000) {  // the kernel itself stops after 400 ms
            uint32_t want = base + i;
            double a0 = now_us();
            g_box[16] = want;
            wait_word(0, want, i == 0 ? 200000 : 20000, "ref trip");
            if (i > 0) trips.push_back(now_us() - a0);  // the first trip includes the kernel's start
            ++i;
            ++ops;
        }
        g_box[32] = 1;
        drain("ref end");
        if (g_box[48] != i) die("polling kernel's trip count differs from the CPU's");
        seq = base + i;
        double el = (now_us() - s0) / 1e6;
        pc.stop(c);
        Stats s = stats(trips);
        std::printf("{\"test\":\"ref_poll_kernel\",\"trips\":%zu,\"median_us\":%.2f,\"p10_us\":%.2f,\"p90_us\":%.2f,%s}\n",
                    trips.size(), s.median, s.p10, s.p90, lp0_json(c, (double)ops, el).c_str());
        gpu_state("ref_end");
    }
    std::printf("{\"test\":\"done\"}\n");
    std::fflush(stdout);
    return 0;
}

// E15c: cheaper CPU-GPU hand-offs.
//
// A hybrid MoE engine hands the hidden state from the GPU to the CPU and back at every
// layer whose experts live in RAM. E15a measured that hand-off at 100 to 120 us when the
// CPU waits through the driver. This probe measures the alternatives. No model is loaded.
//
// Run: e15c [--run N]   N (1, 2, 3, ...) rotates the order of the tests, so that three
//                       runs do not always test the same thing first.
//
// Lines (JSON Lines), in order:
//   system / background_cpu / gpu_info / gpu_state   the conditions
//   rtt          mailbox round trip (CPU flag -> GPU stream wait -> GPU write -> CPU sees it)
//                with the CPU thread pinned to each logical processor in turn, and not
//                pinned; first from the GPU's idle state ("from_idle": the clock rises
//                during the sweep), then warm; then not pinned with core 0 taken away
//                from the whole process
//   cpu_pingpong the same kind of round trip between two CPU threads, no GPU: a control
//                for the per-processor sweep
//   placement    the main thread's and the worker threads' logical processors; both
//                placements use the same workers, none on core 0. "no_core0" also takes
//                core 0 away from the whole process, the driver's own threads included
//   token        21 layers of hand-offs, one simulated token, for each
//     mechanism (how the CPU learns the GPU is done, and the GPU that the CPU is done):
//       driver_sync       the CPU waits on the driver each layer, then queues the next part
//       host_func         the whole token queued at once; the GPU stream calls a CPU
//                         function at each hand-off (cuLaunchHostFunc; KTransformers' way).
//                         That function runs on a driver thread ("cpu_layer_lps")
//       host_func_graph   the same, captured once as a CUDA graph and replayed
//       mailbox           the whole token queued at once; the GPU writes a flag in pinned
//                         host memory and waits on one there (cuStreamWrite/WaitValue32);
//                         the main thread spins on the flag
//       mailbox_graph     the same, captured once as a CUDA graph and replayed
//     transport (how the 8 KiB hidden state moves):
//       copy_engine       cuMemcpyAsync on the GPU's copy engines
//       zero_copy         a small kernel reads or writes the pinned host memory directly
//     setting:
//       signal_only       almost no work: a one-thread GPU kernel and the transport
//       layer_like        the GPU reads 64 MiB and 10 worker threads read 12 MiB per layer
//   Each token line carries its own baselines, measured just before it (GPU warmed for
//   150 ms first) and the GPU baseline again just after it, and two derived columns:
//     token_minus_work_us_per_layer    (token - 21 x (GPU work + CPU work)) / 21:
//                                      transport + signalling + queuing + clock changes
//     token_minus_chain_us_per_layer   (token - 21 x (GPU chain + CPU work)) / 21, where the
//                                      chain is GPU work + transport queued back to back:
//                                      signalling + queuing + clock changes
//   Every hop checks all 8 KiB of the hidden state ("data_ok"), and the last state is
//   read back and checked at the end ("final_check_ok").
//
// Safety: every CPU wait has a deadline far below the Windows 2 s GPU timeout, and any
// timeout or CUDA error ends the probe after releasing every GPU wait (the "done" flag
// is set to its highest value, which releases any "at least" wait). Ctrl-C and normal
// exit release it too.

#include <csignal>
#include <ctime>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "kernels_ptx.h"
#include "probe_common.h"

using namespace probe;

static const char* kProbeVersion = "e15c-4";
static const int kLayers = 21;  // layers whose experts are in RAM today (R05, E01)
static const unsigned kHiddenBytes = 8192;
static const unsigned kHiddenFloats = kHiddenBytes / 4;
static const int kTokens = 110, kWarmTokens = 10;

// ======================================================================= GPU state, safety

struct Gpu {
    CUstream st;
    CUfunction f_read, f_tiny, f_copy;
    CUevent e0, e1;
    CUdeviceptr out;
    int sm = 0;
    // mailbox: flag = GPU -> CPU, done = CPU -> GPU, on separate cache lines
    volatile uint32_t* flag;
    volatile uint32_t* done;
    CUdeviceptr dflag, ddone;
};

static volatile uint32_t* g_done_box = nullptr;
static Gpu* g_gpu = nullptr;

static void release_box() {
    if (g_done_box) *g_done_box = 0x7FFFFFFFu;
}
#ifdef _WIN32
static BOOL WINAPI on_console(DWORD) {
    release_box();
    return FALSE;  // let Windows end the process as usual
}
#else
static void on_signal(int) {
    release_box();
    _exit(130);
}
#endif

[[noreturn]] static void fatal(const std::string& why) {
    release_box();
    if (g_gpu) {
        double t0 = now_us();
        while (cu.StreamQuery(g_gpu->st) == kNotReady && now_us() - t0 < 500000) {
        }
    }
    std::printf("{\"test\":\"done\",\"error\":%s}\n", jstr(why).c_str());
    std::fflush(stdout);
    std::exit(3);
}

// Sends queued work to the GPU (Windows holds it back until a query or a sync).
static void flush(Gpu& g) {
    CUresult r = cu.StreamQuery(g.st);
    if (r != 0 && r != kNotReady) fatal(std::string("stream query: ") + cuerr(r));
}
static void drain_or_die(Gpu& g, double timeout_us, const char* where) {
    double t0 = now_us();
    CUresult q;
    while ((q = cu.StreamQuery(g.st)) == kNotReady)
        if (now_us() - t0 > timeout_us) fatal(std::string("GPU did not finish: ") + where);
    if (q != 0) fatal(std::string("stream error at ") + where + ": " + cuerr(q));
}
static bool wait_geq(volatile uint32_t* p, uint32_t v, double timeout_us) {
    double t0 = now_us();
    while ((int32_t)(*p - v) < 0)
        if (now_us() - t0 > timeout_us) return false;
    std::atomic_thread_fence(std::memory_order_acquire);
    return true;
}
static void wait_or_die(volatile uint32_t* p, uint32_t v, double timeout_us, const char* where) {
    if (!wait_geq(p, v, timeout_us)) fatal(std::string("timeout: ") + where);
}

// ======================================================================= worker pool

// CPU threads that stay awake (spinning) between jobs, as an engine's expert threads would.
struct Pool {
    std::vector<std::thread> th;
    int n = 0;
    std::atomic<uint64_t> gen{0};
    std::atomic<int> finished{0};
    std::atomic<bool> quit{false};
    const __m256i* buf = nullptr;
    size_t buf_bytes = 0, job_off = 0, job_bytes = 0, next_off = 0;

    void start(const std::vector<int>& lps, const void* b, size_t bb) {
        buf = static_cast<const __m256i*>(b);
        buf_bytes = bb;
        n = (int)lps.size();
        quit = false;
        for (int i = 0; i < n; ++i)
            th.emplace_back([this, i, lp = lps[i]] {
                pin_to(lp);
                uint64_t seen = gen.load(std::memory_order_acquire);
                for (;;) {
                    uint64_t g = gen.load(std::memory_order_acquire);
                    if (g == seen) {
                        if (quit.load(std::memory_order_relaxed)) return;
                        _mm_pause();
                        continue;
                    }
                    seen = g;
                    size_t per = (job_bytes / 32 / n) & ~(size_t)3;
                    g_sink.fetch_add(read_avx2(buf + job_off / 32 + per * i, per),
                                     std::memory_order_relaxed);
                    finished.fetch_add(1, std::memory_order_release);
                }
            });
    }
    // Every worker reads its share of `bytes` (a new place in the buffer each call, so the
    // reads come from RAM, not cache); returns when all are done.
    void run(size_t bytes) {
        if (!bytes || !n) return;
        job_bytes = bytes;
        job_off = next_off;
        next_off += bytes;
        if (next_off + bytes > buf_bytes) next_off = 0;
        finished.store(0, std::memory_order_relaxed);
        gen.fetch_add(1, std::memory_order_release);
        double t0 = now_us();
        while (finished.load(std::memory_order_acquire) < n)
            if (now_us() - t0 > 2e6) fatal("worker threads did not finish");
    }
    void stop() {
        quit = true;  // workers see it while idle; no new job is published
        for (auto& t : th) t.join();
        th.clear();
        n = 0;
    }
};

// ======================================================================= round trips

// The CPU writes n; the GPU stream, already waiting for "at least n", writes n back; the
// CPU sees it. Batches of 64, queued ahead, so the timed loop makes no driver call.
// Not counted: the first batch, and the first trip of each batch.
static Stats rtt_run(Gpu& g, size_t* n_out) {
    std::vector<double> rtt;
    *g.flag = 0;
    *g.done = 0;
    uint32_t seq = 1;
    for (int batch = 0; batch < 17; ++batch) {
        for (int i = 0; i < 64; ++i) {
            CK(cu.StreamWaitValue32(g.st, g.ddone, seq + i, 0x0));
            CK(cu.StreamWriteValue32(g.st, g.dflag, seq + i, 0));
        }
        flush(g);
        for (int i = 0; i < 64; ++i, ++seq) {
            double t0 = now_us();
            *g.done = seq;
            wait_or_die(g.flag, seq, 50000, "rtt");
            if (batch > 0 && i > 0) rtt.push_back(now_us() - t0);
        }
        drain_or_die(g, 100000, "rtt batch");
    }
    *n_out = rtt.size();
    return stats(rtt);
}

static void rtt_one(Gpu& g, const char* phase, int lp, int rep) {
    pin_to(lp);
    size_t n = 0;
    Stats s = rtt_run(g, &n);
    emit("rtt",
         std::string("\"gpu\":\"") + phase + "\",\"cpu_lp\":" + std::to_string(lp) +
             ",\"rep\":" + std::to_string(rep),
         "us", s, n);
}

// Two CPU threads pass a number back and forth through one cache line. Each sample is the
// average of 20 round trips (the clock's step is 0.1 us on Windows).
static void cpu_pingpong(int lp, int partner) {
    struct alignas(64) Line {
        std::atomic<uint32_t> v{0};
    };
    static Line ping, pong;
    static std::atomic<bool> stop;
    ping.v = 0;
    pong.v = 0;
    stop = false;
    std::thread t([partner] {
        pin_to(partner);
        uint32_t k = 0;
        while (!stop.load(std::memory_order_relaxed)) {
            uint32_t p = ping.v.load(std::memory_order_acquire);
            if (p != k) {
                k = p;
                pong.v.store(k, std::memory_order_release);
            }
        }
    });
    pin_to(lp);
    std::vector<double> v;
    uint32_t k = 0;
    bool ok = true;
    for (int s = 0; s < 220 && ok; ++s) {
        double t0 = now_us();
        for (int j = 0; j < 20; ++j) {
            ping.v.store(++k, std::memory_order_release);
            double w0 = now_us();
            while (pong.v.load(std::memory_order_acquire) != k)
                if (now_us() - w0 > 100000) {
                    ok = false;
                    break;
                }
            if (!ok) break;
        }
        if (ok && s >= 20) v.push_back((now_us() - t0) / 20.0);
    }
    stop = true;
    t.join();
    std::string p = "\"cpu_lp\":" + std::to_string(lp) + ",\"partner_lp\":" + std::to_string(partner);
    if (!ok) {
        std::printf("{\"test\":\"cpu_pingpong\",%s,\"error\":\"timeout\"}\n", p.c_str());
        std::fflush(stdout);
        return;
    }
    emit("cpu_pingpong", p, "us", stats(v), v.size());
}

// ======================================================================= simulated token

struct Sim {
    Gpu* g;
    Pool* pool;
    size_t gpu_bytes = 0, cpu_bytes = 0;
    bool zero_copy = false;
    CUdeviceptr d_big = 0, d_hidden = 0;
    size_t big_bytes = 0;
    float* h_in = nullptr;   // hidden state, GPU -> CPU (pinned, mapped)
    float* h_out = nullptr;  // hidden state, CPU -> GPU (pinned, mapped)
    CUdeviceptr dh_in = 0, dh_out = 0;
    // the check: element 0 counts hops (+1 on the GPU, +1 on the CPU); elements 1..2047
    // carry a pattern the CPU changes every hop
    float last = 0;
    uint32_t seed = 0;
    long mismatches = 0;
    long hops = 0;
    uint64_t lps_seen = 0;  // where cpu_layer ran
};

static inline float pat(uint32_t seed, unsigned i) {
    return (float)((seed * 7919u + i * 31u) & 0xFFFFFu);  // exact in a float
}

#define TRY(x)                   \
    do {                         \
        CUresult r_ = (x);       \
        if (r_ != 0) return r_;  \
    } while (0)

// One layer's GPU work: optionally read gpu_bytes of GPU memory, then add 1 to hidden[0].
static CUresult gpu_layer(Sim& s, int l) {
    Gpu& g = *s.g;
    if (s.gpu_bytes) {
        size_t off = ((size_t)l * s.gpu_bytes) % (s.big_bytes - s.gpu_bytes);
        CUdeviceptr p = s.d_big + (off & ~(size_t)255);
        unsigned long long n = s.gpu_bytes / 16;
        void* a[] = {&p, &n, &g.out};
        TRY(cu.LaunchKernel(g.f_read, (unsigned)g.sm * 8, 1, 1, 256, 1, 1, 0, g.st, a, nullptr));
    }
    void* a2[] = {&s.d_hidden};
    return cu.LaunchKernel(g.f_tiny, 1, 1, 1, 32, 1, 1, 0, g.st, a2, nullptr);
}

static CUresult copy_by_kernel(Sim& s, CUdeviceptr src, CUdeviceptr dst) {
    unsigned n = kHiddenBytes / 16;
    void* a[] = {&src, &dst, &n};
    return cu.LaunchKernel(s.g->f_copy, 1, 1, 1, n, 1, 1, 0, s.g->st, a, nullptr);
}
static CUresult to_host(Sim& s) {
    return s.zero_copy ? copy_by_kernel(s, s.d_hidden, s.dh_in)
                       : cu.MemcpyDtoHAsync(s.h_in, s.d_hidden, kHiddenBytes, s.g->st);
}
static CUresult from_host(Sim& s) {
    return s.zero_copy ? copy_by_kernel(s, s.dh_out, s.d_hidden)
                       : cu.MemcpyHtoDAsync(s.d_hidden, s.h_out, kHiddenBytes, s.g->st);
}

// One layer's CPU work: check all 8 KiB came back as expected, write the next state, and
// (layer_like) read cpu_bytes of "experts" with the worker threads.
static void cpu_layer(Sim& s) {
    int lp = current_lp();
    if (lp >= 0 && lp < 64) s.lps_seen |= 1ull << lp;
    bool bad = s.h_in[0] != s.last + 1.0f;
    for (unsigned i = 1; i < kHiddenFloats; ++i) bad |= s.h_in[i] != pat(s.seed, i);
    if (bad) ++s.mismatches;
    ++s.seed;
    s.h_out[0] = s.h_in[0] + 1.0f;
    for (unsigned i = 1; i < kHiddenFloats; ++i) s.h_out[i] = pat(s.seed, i);
    s.last = s.h_out[0];
    ++s.hops;
    s.pool->run(s.cpu_bytes);
}
static void CUDA_CB cpu_layer_cb(void* p) { cpu_layer(*static_cast<Sim*>(p)); }
static void CUDA_CB token_done_cb(void* p) {
    std::atomic_thread_fence(std::memory_order_release);
    *static_cast<Sim*>(p)->g->flag = 1;
}

static CUresult enqueue_host_func_token(Sim& s) {
    Gpu& g = *s.g;
    for (int l = 0; l < kLayers; ++l) {
        TRY(gpu_layer(s, l));
        TRY(to_host(s));
        TRY(cu.LaunchHostFunc(g.st, cpu_layer_cb, &s));
        TRY(from_host(s));
    }
    return cu.LaunchHostFunc(g.st, token_done_cb, &s);
}

// Flag values: layer l is l+1; the end of the token is kLayers+1.
static CUresult enqueue_mailbox_token(Sim& s) {
    Gpu& g = *s.g;
    for (int l = 0; l < kLayers; ++l) {
        TRY(gpu_layer(s, l));
        TRY(to_host(s));
        TRY(cu.StreamWriteValue32(g.st, g.dflag, (uint32_t)l + 1, 0));
        TRY(cu.StreamWaitValue32(g.st, g.ddone, (uint32_t)l + 1, 0x0));
        TRY(from_host(s));
    }
    return cu.StreamWriteValue32(g.st, g.dflag, kLayers + 1, 0);
}

static void mailbox_cpu(Sim& s) {
    Gpu& g = *s.g;
    for (int l = 0; l < kLayers; ++l) {
        wait_or_die(g.flag, (uint32_t)l + 1, 200000, "mailbox layer");
        cpu_layer(s);
        std::atomic_thread_fence(std::memory_order_release);
        *g.done = (uint32_t)l + 1;
    }
    wait_or_die(g.flag, kLayers + 1, 200000, "mailbox end");
}

enum Mech { DRIVER_SYNC, HOST_FUNC, HOST_FUNC_GRAPH, MAILBOX, MAILBOX_GRAPH };
static const char* kMechName[] = {"driver_sync", "host_func", "host_func_graph", "mailbox",
                                  "mailbox_graph"};

// Captures one token as a CUDA graph. Returns null and an error text if this driver cannot.
// Nothing runs during a capture, so a failed capture leaves no GPU wait behind.
static CUgraphExec capture(Sim& s, Mech m, std::string* why) {
    Gpu& g = *s.g;
    if (!cu.StreamBeginCapture || !cu.StreamEndCapture || !cu.GraphInstantiateWithFlags) {
        *why = "driver has no graph capture";
        return nullptr;
    }
    CUresult r = cu.StreamBeginCapture(g.st, 2);  // relaxed capture mode
    if (r) {
        *why = std::string("begin capture: ") + cuerr(r);
        return nullptr;
    }
    CUresult r1 = m == HOST_FUNC_GRAPH ? enqueue_host_func_token(s) : enqueue_mailbox_token(s);
    CUgraph graph = nullptr;
    CUresult r2 = cu.StreamEndCapture(g.st, &graph);
    if (r1 || r2) {
        *why = std::string("capture: ") + cuerr(r1 ? r1 : r2);
        if (graph) cu.GraphDestroy(graph);
        return nullptr;
    }
    CUgraphExec ex = nullptr;
    r = cu.GraphInstantiateWithFlags(&ex, graph, 0);
    cu.GraphDestroy(graph);
    if (r) {
        *why = std::string("instantiate: ") + cuerr(r);
        return nullptr;
    }
    return ex;
}

// One simulated token: wall time, and the time spent queuing and flushing the whole token
// (the mechanisms that queue it at once; -1 for driver_sync, which queues layer by layer).
struct TokenTime {
    double total, enqueue;
};
static TokenTime run_token(Sim& s, Mech m, CUgraphExec ex) {
    Gpu& g = *s.g;
    *g.flag = 0;  // the previous token was drained: nothing still waits on these
    *g.done = 0;
    double t0 = now_us(), te = -1;
    switch (m) {
        case DRIVER_SYNC:
            // The driver's own wait is the mechanism under test. It cannot hang on a
            // stale stream wait: any earlier timeout ended the probe.
            for (int l = 0; l < kLayers; ++l) {
                CK(gpu_layer(s, l));
                CK(to_host(s));
                CK(cu.StreamSynchronize(g.st));
                cpu_layer(s);
                CK(from_host(s));
            }
            CK(cu.StreamSynchronize(g.st));
            break;
        case HOST_FUNC:
        case HOST_FUNC_GRAPH:
            if (m == HOST_FUNC)
                CK(enqueue_host_func_token(s));
            else
                CK(cu.GraphLaunch(ex, g.st));
            flush(g);
            te = now_us() - t0;
            wait_or_die(g.flag, 1, 500000, "host_func token");
            break;
        case MAILBOX:
        case MAILBOX_GRAPH:
            if (m == MAILBOX)
                CK(enqueue_mailbox_token(s));
            else
                CK(cu.GraphLaunch(ex, g.st));
            flush(g);
            te = now_us() - t0;
            mailbox_cpu(s);
            break;
    }
    double t = now_us() - t0;
    drain_or_die(g, 200000, "token end");
    return {t, te};
}

// Puts a known state (counter 0, pattern 0) on the GPU and resets the check.
static void reset_hidden(Sim& s) {
    s.last = 0;
    s.seed = 0;
    s.mismatches = 0;
    s.hops = 0;
    s.lps_seen = 0;
    s.h_out[0] = 0;
    for (unsigned i = 1; i < kHiddenFloats; ++i) s.h_out[i] = pat(0, i);
    CK(cu.MemcpyHtoDAsync(s.d_hidden, s.h_out, kHiddenBytes, s.g->st));
    drain_or_die(*s.g, 100000, "reset");
}
// After the last token the GPU holds what the CPU sent last.
static bool final_check(Sim& s) {
    CK(cu.MemcpyDtoHAsync(s.h_in, s.d_hidden, kHiddenBytes, s.g->st));
    drain_or_die(*s.g, 100000, "final check");
    bool ok = s.h_in[0] == s.last;
    for (unsigned i = 1; i < kHiddenFloats; ++i) ok &= s.h_in[i] == pat(s.seed, i);
    return ok;
}

// The GPU lowers its clock during light tests; reads for `ms` bring it back up.
static void gpu_warm(Sim& s, double ms) {
    Gpu& g = *s.g;
    unsigned long long n = ((size_t)64 << 20) / 16;
    void* a[] = {&s.d_big, &n, &g.out};
    double t0 = now_us();
    while (now_us() - t0 < ms * 1e3) {
        CK(cu.LaunchKernel(g.f_read, (unsigned)g.sm * 8, 1, 1, 256, 1, 1, 0, g.st, a, nullptr));
        drain_or_die(g, 100000, "warm-up");
    }
}

// GPU time per layer for 21 layers queued back to back (GPU events). The chain is flushed
// once after queuing, so it is sent to the GPU in one piece where the driver allows.
static Stats gpu_chain(Sim& s, bool with_transport) {
    Gpu& g = *s.g;
    std::vector<double> v;
    for (int i = 0; i < 20; ++i) {
        CK(cu.EventRecord(g.e0, g.st));
        for (int l = 0; l < kLayers; ++l) {
            CK(gpu_layer(s, l));
            if (with_transport) {
                CK(to_host(s));
                CK(from_host(s));
            }
        }
        CK(cu.EventRecord(g.e1, g.st));
        drain_or_die(g, 200000, "gpu chain");
        float ms = 0;
        CK(cu.EventElapsedTime(&ms, g.e0, g.e1));
        if (i >= 5) v.push_back(ms * 1e3 / kLayers);
    }
    return stats(v);
}
static Stats cpu_work(Sim& s) {
    std::vector<double> v;
    for (int i = 0; i < 120; ++i) {
        double t0 = now_us();
        s.pool->run(s.cpu_bytes);
        if (i >= 20) v.push_back(now_us() - t0);
    }
    return stats(v);
}
static unsigned sm_clock() {
    unsigned mhz = 0;
    if (nv.dev && nv.GetClockInfo) nv.GetClockInfo(nv.dev, 1, &mhz);
    return mhz;
}

static void token_tests(Sim& s, const char* placement, const char* setting, int rot) {
    std::string base = std::string("\"placement\":\"") + placement + "\",\"setting\":\"" +
                       setting + "\",\"gpu_bytes\":" + std::to_string(s.gpu_bytes) +
                       ",\"cpu_bytes\":" + std::to_string(s.cpu_bytes) +
                       ",\"cpu_threads\":" + std::to_string(s.pool->n);
    for (int k = 0; k < 10; ++k) {
        int cell = (k + rot) % 10;
        bool zc = cell >= 5;
        Mech m = (Mech)(cell % 5);
        s.zero_copy = zc;
        std::string p = base + ",\"mechanism\":\"" + kMechName[m] + "\",\"transport\":\"" +
                        (zc ? "zero_copy" : "copy_engine") +
                        "\",\"layers\":" + std::to_string(kLayers) + ",\"order\":" + std::to_string(k);
        bool needs_memops = m == MAILBOX || m == MAILBOX_GRAPH;
        bool needs_hostfn = m == HOST_FUNC || m == HOST_FUNC_GRAPH;
        if ((needs_memops && (!cu.StreamWaitValue32 || !cu.StreamWriteValue32)) ||
            (needs_hostfn && !cu.LaunchHostFunc)) {
            std::printf("{\"test\":\"token\",%s,\"error\":\"driver lacks the needed call\"}\n", p.c_str());
            std::fflush(stdout);
            continue;
        }
        CUgraphExec ex = nullptr;
        if (m == HOST_FUNC_GRAPH || m == MAILBOX_GRAPH) {
            std::string why;
            ex = capture(s, m, &why);
            if (!ex) {
                std::printf("{\"test\":\"token\",%s,\"error\":%s}\n", p.c_str(), jstr(why).c_str());
                std::fflush(stdout);
                continue;
            }
        }
        // Baselines, just before this cell.
        gpu_warm(s, 150);
        Stats work = gpu_chain(s, false);
        Stats chain = gpu_chain(s, true);
        double cpu_us = s.cpu_bytes ? cpu_work(s).median : 0.0;

        reset_hidden(s);
        std::vector<double> t, te;
        for (int i = 0; i < kTokens; ++i) {
            TokenTime tt = run_token(s, m, ex);
            if (i >= kWarmTokens) {
                t.push_back(tt.total);
                if (tt.enqueue >= 0) te.push_back(tt.enqueue);
            }
        }
        unsigned sm_after = sm_clock();
        bool final_ok = final_check(s);
        Stats work_after = gpu_chain(s, false);
        if (ex && cu.GraphExecDestroy) cu.GraphExecDestroy(ex);

        Stats st = stats(t);
        double ratio = work_after.median / work.median;
        bool data_ok = s.mismatches == 0 && s.hops == (long)kTokens * kLayers;
        std::string lps = "[";
        for (int i = 0; i < 64; ++i)
            if (s.lps_seen & (1ull << i)) lps += (lps.size() > 1 ? "," : "") + std::to_string(i);
        lps += "]";
        std::string extra =
            "\"enqueue_us\":" + (te.empty() ? std::string("null") : num(stats(te).median)) +
            ",\"gpu_work_us\":" + num(work.median) + ",\"gpu_chain_us\":" + num(chain.median) +
            ",\"cpu_work_us\":" + num(cpu_us) + ",\"gpu_work_after_us\":" + num(work_after.median) +
            ",\"baseline_ratio\":" + num(ratio, 3) +
            ",\"baseline_stable\":" + (ratio > 0.9 && ratio < 1.1 ? "true" : "false") +
            ",\"token_minus_work_us_per_layer\":" +
            num((st.median - kLayers * (work.median + cpu_us)) / kLayers) +
            ",\"token_minus_chain_us_per_layer\":" +
            num((st.median - kLayers * (chain.median + cpu_us)) / kLayers) +
            ",\"sm_mhz_after\":" + std::to_string(sm_after) +
            ",\"data_ok\":" + (data_ok ? "true" : "false") +
            ",\"final_check_ok\":" + (final_ok ? "true" : "false") +
            ",\"tokens_run\":" + std::to_string(kTokens) + ",\"hops_checked\":" + std::to_string(s.hops) +
            ",\"cpu_layer_lps\":" + lps;
        emit("token", p, "us", st, t.size(), extra);
    }
    s.zero_copy = false;
}

// Limits the whole process (driver threads included) to these logical processors;
// an empty list gives every logical processor back.
static bool restrict_process(const std::vector<int>& lps) {
#ifdef _WIN32
    DWORD_PTR proc, sys;
    GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys);
    DWORD_PTR mask = 0;
    for (int lp : lps) mask |= (DWORD_PTR)1 << lp;
    return SetProcessAffinityMask(GetCurrentProcess(), lps.empty() ? sys : mask) != 0;
#else
    (void)lps;
    return false;
#endif
}
static std::string thread_mask_hex() {
#ifdef _WIN32
    GROUP_AFFINITY ga{};
    if (!GetThreadGroupAffinity(GetCurrentThread(), &ga)) return "\"?\"";
    char b[32];
    std::snprintf(b, sizeof(b), "\"0x%llx\"", (unsigned long long)ga.Mask);
    return b;
#else
    return "null";
#endif
}

// ======================================================================= main

int main(int argc, char** argv) {
    int run = 1;
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string(argv[i]) == "--run") run = std::max(1, std::atoi(argv[i + 1]));
    std::atexit(release_box);
#ifdef _WIN32
    SetConsoleCtrlHandler(on_console, TRUE);
#else
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
#endif

    std::printf("{\"test\":\"system\",\"probe\":\"%s\",\"run\":%d,\"unix_time\":%lld,\"cpu\":%s,"
                "\"logical_processors\":%u,%s}\n",
                kProbeVersion, run, (long long)std::time(nullptr), jstr(cpu_brand()).c_str(),
                std::thread::hardware_concurrency(), os_json().c_str());
    std::fflush(stdout);
    background_cpu("start", 2.0);
    Topology topo = read_topology();
    int n_lp = (int)std::thread::hardware_concurrency();
    const Core* core0 = nullptr;
    for (auto& c : topo.cores)
        if (std::find(c.lps.begin(), c.lps.end(), 0) != c.lps.end()) core0 = &c;
    if (topo.cores.size() < 4 || !core0) {
        std::printf("{\"test\":\"done\",\"error\":\"needs 4+ cores and a readable topology\"}\n");
        return 0;
    }
    if (!load_driver()) {
        std::printf("{\"test\":\"done\",\"error\":\"no usable NVIDIA driver\"}\n");
        return 0;
    }
    CK(cu.Init(0));
    CUdevice dev;
    CK(cu.DeviceGet(&dev, 0));
    load_nvml(dev);
    char name[256] = {0}, nvdrv[96] = "?";
    CK(cu.DeviceGetName(name, sizeof(name), dev));
    int drv = 0;
    cu.DriverGetVersion(&drv);
    if (nv.SystemGetDriverVersion) nv.SystemGetDriverVersion(nvdrv, sizeof(nvdrv));
    Gpu g{};
    cu.DeviceGetAttribute(&g.sm, 16, dev);
    if (!cu.StreamWaitValue32 || !cu.StreamWriteValue32) {
        std::printf("{\"test\":\"done\",\"error\":\"no stream memory operations\"}\n");
        return 0;
    }

    CUcontext ctx;
    CK(cu.PrimaryCtxRetain(&ctx, dev));
    CK(cu.CtxSetCurrent(ctx));
    unsigned ctx_flags = 0xFFFFFFFFu;
    if (cu.CtxGetFlags) cu.CtxGetFlags(&ctx_flags);
    std::printf("{\"test\":\"gpu_info\",\"name\":%s,\"sm\":%d,\"cuda_driver_api\":%d,\"driver\":%s,"
                "\"has_host_func\":%s,\"has_graphs\":%s,\"ctx_flags\":%u,"
                "\"ctx_sched\":\"%s\"}\n",
                jstr(name).c_str(), g.sm, drv, jstr(nvdrv).c_str(),
                cu.LaunchHostFunc ? "true" : "false", cu.StreamBeginCapture ? "true" : "false",
                ctx_flags,
                ctx_flags == 0xFFFFFFFFu ? "?"
                : (ctx_flags & 7) == 0   ? "auto"
                : (ctx_flags & 7) == 1   ? "spin"
                : (ctx_flags & 7) == 2   ? "yield"
                : (ctx_flags & 7) == 4   ? "blocking"
                                         : "other");
    std::fflush(stdout);
    CUmodule mod;
    CK(cu.ModuleLoadData(&mod, kKernelsPtx));
    CK(cu.ModuleGetFunction(&g.f_read, mod, "gpu_read_kernel"));
    CK(cu.ModuleGetFunction(&g.f_tiny, mod, "tiny_kernel"));
    CK(cu.ModuleGetFunction(&g.f_copy, mod, "copy_kernel"));
    CK(cu.StreamCreate(&g.st, 1));
    CK(cu.EventCreate(&g.e0, 0));
    CK(cu.EventCreate(&g.e1, 0));
    CK(cu.MemAlloc(&g.out, 4));
    g_gpu = &g;

    void* box = nullptr;
    CK(cu.MemHostAlloc(&box, 4096, 0x01 | 0x02));  // portable, mapped into the GPU
    g.flag = static_cast<volatile uint32_t*>(box);
    g.done = static_cast<volatile uint32_t*>(box) + 16;  // 64 bytes apart
    g_done_box = g.done;
    CUdeviceptr dbox;
    CK(cu.MemHostGetDevicePointer(&dbox, box, 0));
    g.dflag = dbox;
    g.ddone = dbox + 64;

    // 1. Round trip per logical processor, from the GPU's idle state, then warm. The
    //    order of the processors rotates with the run number.
    int lp_rot = ((run - 1) * 8) % n_lp;
    gpu_state("idle");
    for (int rep = 0; rep < 3; ++rep) rtt_one(g, "from_idle", -1, rep);
    for (int k = 0; k < n_lp; ++k)
        for (int rep = 0; rep < 2; ++rep) rtt_one(g, "from_idle", (k + lp_rot) % n_lp, rep);
    pin_to(-1);
    gpu_state("after_from_idle_rtt");

    Sim s;
    s.g = &g;
    s.big_bytes = (size_t)1 << 30;
    CK(cu.MemAlloc(&s.d_big, s.big_bytes));
    CK(cu.MemsetD8(s.d_big, 1, s.big_bytes));
    CK(cu.MemAlloc(&s.d_hidden, kHiddenBytes));
    void* hin = nullptr;
    void* hout = nullptr;
    CK(cu.MemHostAlloc(&hin, kHiddenBytes, 0x01 | 0x02));
    CK(cu.MemHostAlloc(&hout, kHiddenBytes, 0x01 | 0x02));
    s.h_in = static_cast<float*>(hin);
    s.h_out = static_cast<float*>(hout);
    CK(cu.MemHostGetDevicePointer(&s.dh_in, hin, 0));
    CK(cu.MemHostGetDevicePointer(&s.dh_out, hout, 0));

    gpu_warm(s, 2000);
    gpu_state("warm");
    for (int rep = 0; rep < 3; ++rep) rtt_one(g, "warm", -1, rep);
    for (int k = 0; k < n_lp; ++k) {
        int lp = (k + lp_rot) % n_lp;
        for (int rep = 0; rep < 2; ++rep) rtt_one(g, "warm", lp, rep);
    }
    pin_to(-1);
    gpu_state("after_warm_rtt");

    // CPU-only control: every logical processor against a partner on another core
    // (a partner on core 2, or core 3 when testing core 2).
    for (int k = 0; k < n_lp; ++k) {
        int lp = (k + lp_rot) % n_lp;
        int partner = (lp == 4 || lp == 5) ? 6 : 4;
        cpu_pingpong(lp, partner);
    }
    pin_to(-1);

    // Every logical processor but core 0's, then not pinned.
    std::vector<int> not_core0;
    for (auto& c : topo.cores)
        if (&c != core0)
            for (int lp : c.lps) not_core0.push_back(lp);
    if (restrict_process(not_core0)) {
        pin_to(-1);
        for (int rep = 0; rep < 3; ++rep) rtt_one(g, "warm_process_no_core0", -1, rep);
        restrict_process({});
        pin_to(-1);
    }

    // 2. Simulated tokens in two placements, order rotating with the run number. The main
    //    thread gets one core (not core 0); 10 workers get one logical processor on each
    //    other core but core 0, in both placements.
    const size_t ram_bytes = (size_t)1 << 30;
    void* ram = std::malloc(ram_bytes + 64);
    auto* ram_al = reinterpret_cast<void*>(((uintptr_t)ram + 63) & ~(uintptr_t)63);
    fill_random(ram_al, ram_bytes, 0x2545f4914f6cdd1dull);
    int main_lp = topo.spread[0];
    std::vector<int> workers;
    for (auto& c : topo.cores)
        if (&c != core0 && c.lps[0] != main_lp) workers.push_back(c.lps[0]);

    for (int i = 0; i < 2; ++i) {
        int pl = (run % 2 == 1) ? i : 1 - i;
        const char* pname = pl == 0 ? "all_cores" : "no_core0";
        bool restricted = false;
        if (pl == 1) {
            restricted = restrict_process(not_core0);
            if (!restricted) {
                std::printf("{\"test\":\"placement\",\"name\":\"%s\",\"error\":\"cannot restrict "
                            "the process on this OS\"}\n",
                            pname);
                std::fflush(stdout);
                continue;
            }
        }
        std::printf("{\"test\":\"placement\",\"name\":\"%s\",\"main_lp\":%d,\"process_restricted\":%s,"
                    "\"main_thread_mask_before_pinning\":%s,\"worker_lps\":[",
                    pname, main_lp, restricted ? "true" : "false", thread_mask_hex().c_str());
        for (size_t w = 0; w < workers.size(); ++w) std::printf("%s%d", w ? "," : "", workers[w]);
        std::printf("]}\n");
        std::fflush(stdout);
        Pool pool;
        pool.start(workers, ram_al, ram_bytes);
        s.pool = &pool;
        pin_to(main_lp);

        int rot = ((run - 1) * 3) % 10;
        s.gpu_bytes = 0;
        s.cpu_bytes = 0;
        token_tests(s, pname, "signal_only", rot);
        gpu_state(pl == 0 ? "after_all_cores_signal_only" : "after_no_core0_signal_only");
        s.gpu_bytes = (size_t)64 << 20;
        s.cpu_bytes = (size_t)12 << 20;
        token_tests(s, pname, "layer_like", rot);
        gpu_state(pl == 0 ? "after_all_cores_layer_like" : "after_no_core0_layer_like");

        pin_to(-1);
        pool.stop();
        if (restricted) restrict_process({});
    }
    std::free(ram);
    background_cpu("end", 1.0);
    std::printf("{\"test\":\"done\",\"sink\":%llu}\n", (unsigned long long)g_sink.load());
    return 0;
}

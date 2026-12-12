// E15c-diag: finding the causes of what E15c left unexplained. No model is loaded.
//
// Part A  "lp0"    Why is a GPU round trip slow from logical processor 0? Round trips
//                  run for 2 s pinned to one logical processor at a time (and 2 s idle),
//                  while Windows' own per-processor counters are read over the same
//                  window: interrupts/s, DPCs queued/s, % DPC time, % interrupt time.
//                  Plus a histogram of the trip times.
// Part A2 "which"  Which kind of GPU work raises LP 0's interrupts (a GPU wait held, polling,
//                  writes, tiny kernels, copies, long kernels).
// Part C  "chain"  Why do two 8 KiB copies cost 115 to 185 us per layer in a stream with
//                  kernels? GPU events between every single operation of a 21-layer
//                  chain, for five kinds of chain; then each chain repeated for 2 s
//                  while the interrupt counters are read.
// Part B  "tail"   Why are some tokens 2 to 5 times slower? Every token of a simulated
//                  21-layer token run is recorded layer by layer: GPU timestamps from the
//                  GPU's own clock (end of the layer's GPU work; GPU resumed after the
//                  CPU), when the CPU learned the GPU was done, when the CPU finished,
//                  and each worker thread's start and end. For every slow token the
//                  probe names the part of which layer that took the extra time.
//                  Three variants test the main suspect (one of our threads is paused
//                  by Windows): base, our threads at high priority, fewer workers.
//                  Optional background load: CPU threads (--noise) and a second GPU
//                  program drawing frames (--gpu-noise).
// Part D  "dose"   (--only-d) extra GPU completions at set rates (a failed design: see NOTES.md).
// Part E  "clock"  (--only-e) round trips in 100 ms slices with the GPU's power state.
// Part F  "stream2" (--only-f) does work on one stream hold up a second stream, in the same
//                  context, at the highest priority, or in a second context?
//
// E15d (version 15) adds hand-offs without stream memory operations, which cost about 24 us each
// with hardware GPU scheduling on (E15c-hags), and C2's side-by-side layout:
//   km / kg   kernel mailbox (kg: in a CUDA graph). The GPU tells the CPU by a kernel's own write
//             into pinned memory (copy_signal_kernel) and waits for the CPU inside a kernel that
//             polls pinned memory (wait_copy_kernel), which then copies the CPU's output in.
//   fm / fg   the same, with the fused write: the layer's work kernel itself bumps the hidden state,
//             copies it into pinned memory and raises the flag (read_signal_kernel).
//   kgs, fgs, mgs, dss   side by side: per layer the GPU reads 16 MiB (attention + router), tells
//             the CPU, then reads the other 48 MiB (its own experts) while the CPU works, and waits
//             only before the add. In these cells the phase "up" includes any GPU work still
//             running when the CPU finished. The layer's two reads are one 64 MiB window split.
//             dss records the event, launches the 48 MiB read and flushes before it waits, so its
//             signal phase holds those calls (reported: side_calls_before_wait_*); it also waits
//             on an event, not the stream. Compare dss with ds by whole tokens.
// In km/kg/fm/fg "resumed" is stamped when the polling kernel sees the CPU's word, before the
// copy-in, as copy_stamp_kernel stamps at its start after a stream wait; the copy-in is in the gpu
// phase (as in mb/mg) and is reported on its own (copy_in_after_wait_*, from a second stamp).
// Every cell now lines up the clocks with a polling kernel (cal_kernel, no queue operation per
// round); the old stream-wait calibration still runs and is reported beside it. The keys say which:
// clock_offset_err_poll_us and clock_offset_change_poll_us replace version 14's clock_offset_err_us
// and clock_offset_change_us (stream calibration), so old and new tables cannot be mixed unnoticed.
// The 200 poll rounds run just after the stream calibration and before the warm-up tokens.
//
// Safety as in e15c.cpp: every wait has a deadline below the Windows 2 s GPU timeout;
// any timeout or CUDA error releases every GPU wait and ends the probe.

#include <csignal>
#include <map>
#include <ctime>
#ifdef _WIN32
#include <pdh.h>
#else
#include <unistd.h>
#endif

#include "kernels_ptx.h"
#include "probe_common.h"

using namespace probe;

static const char* kProbeVersion = "e15c-diag-16";
static const int kLayers = 21;
static const unsigned kHiddenBytes = 8192;
static const unsigned kHiddenFloats = kHiddenBytes / 4;
static int kTailTokens = 500;
static int g_nvml_every = 25;  // read the GPU clock after every Nth token (0: never)
// Stall loop (E15d-stall): local clock times in the records, to line them up with Windows' logs.
static double g_wall_us0 = 0;  // now_us() and the wall clock, read together at start
static std::chrono::system_clock::time_point g_wall0;
static std::string local_time(double us) {
    auto tp = g_wall0 + std::chrono::duration_cast<std::chrono::system_clock::duration>(
                            std::chrono::duration<double, std::micro>(us - g_wall_us0));
    std::time_t tt = std::chrono::system_clock::to_time_t(tp);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &tt);
#else
    localtime_r(&tt, &tm);
#endif
    long ms = (long)(std::chrono::duration_cast<std::chrono::milliseconds>(tp.time_since_epoch()).count() % 1000);
    char b[32];
    std::snprintf(b, sizeof b, "%02d:%02d:%02d.%03ld", tm.tm_hour, tm.tm_min, tm.tm_sec, ms);
    return b;
}
static int g_test_stall_ms = 0;  // --test-stall-ms N: one CPU layer sleeps N ms, once (checks the stall records)
static const int kWarmTokens = 10;
static const int kCalSlot = 3 * kLayers;  // stamp slot used to line up the clocks

// ======================================================================= GPU, safety

struct Gpu {
    CUstream st;
    CUfunction f_read, f_tiny, f_copy, f_tiny_stamp, f_copy_stamp, f_stamp, f_copy_stamp_end;
    CUevent ev[72];
    CUdeviceptr out;
    int sm = 0;
    volatile uint32_t* flag;
    volatile uint32_t* done;
    CUdeviceptr dflag, ddone;
    CUcontext ctx = nullptr;
    volatile uint32_t* load_flag = nullptr;  // Part D: the load thread's own flag and stream
    CUdeviceptr dload = 0;
    CUstream st2 = nullptr;
    // E15d
    CUfunction f_copy_signal = nullptr, f_wait_copy = nullptr, f_signal = nullptr, f_read_signal = nullptr,
               f_cal = nullptr;
    volatile uint32_t* timed_out = nullptr;  // a GPU-side wait gave up: the layer it waited for
    CUdeviceptr dtimed_out = 0;
    CUdeviceptr counter = 0;  // read_signal_kernel's count of finished blocks
    CUevent ev_side = nullptr;  // driver sync, side by side: the CPU waits for this, not the stream
};

static std::string g_chain_tag;  // appended to chain kinds (Part D)

static volatile uint32_t* g_done_box = nullptr;
static Gpu* g_gpu = nullptr;
static void release_box() {
    if (g_done_box) *g_done_box = 0x7FFFFFFFu;
}
#ifdef _WIN32
static BOOL WINAPI on_console(DWORD) {
    release_box();
    return FALSE;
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
    std::printf("{\"test\":\"done\",\"error\":%s,\"local_time\":\"%s\"}\n", jstr(why).c_str(),
                local_time(now_us()).c_str());
    std::fflush(stdout);
    std::_Exit(3);  // not exit(): other threads may be inside the driver (review m3)
}
static void pin(int lp) {
    if (!pin_to(lp)) fatal("could not pin a thread to LP " + std::to_string(lp));
}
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

// ======================================================================= Windows counters

static const char* kCounterNames[4] = {"interrupts_per_s", "dpcs_queued_per_s", "dpc_time_pct",
                                       "interrupt_time_pct"};
struct Counters {
    bool ok = false;
    std::vector<double> v[4];  // per logical processor
};

#ifdef _WIN32
struct Pdh {
    typedef LONG(WINAPI* OpenQ)(LPCWSTR, DWORD_PTR, PDH_HQUERY*);
    typedef LONG(WINAPI* AddC)(PDH_HQUERY, LPCWSTR, DWORD_PTR, PDH_HCOUNTER*);
    typedef LONG(WINAPI* Collect)(PDH_HQUERY);
    typedef LONG(WINAPI* GetArr)(PDH_HCOUNTER, DWORD, LPDWORD, LPDWORD, PPDH_FMT_COUNTERVALUE_ITEM_W);
    OpenQ open = nullptr;
    AddC add = nullptr;
    Collect collect = nullptr;
    GetArr get = nullptr;
    PDH_HQUERY q = nullptr;
    PDH_HCOUNTER c[4] = {};
    bool ok = false;
    void init() {
        HMODULE h = LoadLibraryA("pdh.dll");
        if (!h) return;
        open = (OpenQ)(void*)GetProcAddress(h, "PdhOpenQueryW");
        add = (AddC)(void*)GetProcAddress(h, "PdhAddEnglishCounterW");
        collect = (Collect)(void*)GetProcAddress(h, "PdhCollectQueryData");
        get = (GetArr)(void*)GetProcAddress(h, "PdhGetFormattedCounterArrayW");
        if (!open || !add || !collect || !get || open(nullptr, 0, &q) != 0) return;
        const wchar_t* paths[4] = {L"\\Processor(*)\\Interrupts/sec", L"\\Processor(*)\\DPCs Queued/sec",
                                   L"\\Processor(*)\\% DPC Time", L"\\Processor(*)\\% Interrupt Time"};
        for (int i = 0; i < 4; ++i)
            if (add(q, paths[i], 0, &c[i]) != 0) return;
        ok = true;
    }
    void start() {
        if (ok) collect(q);
    }
    Counters stop(int n) {
        Counters out;
        if (!ok || collect(q) != 0) return out;
        for (int i = 0; i < 4; ++i) {
            out.v[i].assign(n, -1.0);
            DWORD size = 0, count = 0;
            LONG r = get(c[i], PDH_FMT_DOUBLE, &size, &count, nullptr);
            if ((DWORD)r != 0x800007D2u || size == 0) return out;  // PDH_MORE_DATA
            std::vector<char> buf(size);
            auto* items = reinterpret_cast<PPDH_FMT_COUNTERVALUE_ITEM_W>(buf.data());
            if (get(c[i], PDH_FMT_DOUBLE, &size, &count, items) != 0) return out;
            for (DWORD k = 0; k < count; ++k) {
                const wchar_t* nm = items[k].szName;
                if (!nm || nm[0] < L'0' || nm[0] > L'9') continue;  // skip _Total
                int lp = _wtoi(nm);
                if (lp >= 0 && lp < n) out.v[i][lp] = items[k].FmtValue.doubleValue;
            }
        }
        out.ok = true;
        return out;
    }
};
#else
struct Pdh {
    bool ok = false;
    void init() {}
    void start() {}
    Counters stop(int) { return {}; }
};
#endif
static Pdh g_pdh;

static std::string arr(const std::vector<double>& v, int prec) {
    std::string s = "[";
    for (size_t i = 0; i < v.size(); ++i) s += (i ? "," : "") + num(v[i], prec);
    return s + "]";
}
static std::string counters_json(const Counters& c) {
    if (!c.ok) return "\"counters\":null";
    std::string s = "\"counters\":{";
    for (int i = 0; i < 4; ++i) s += std::string(i ? "," : "") + "\"" + kCounterNames[i] + "\":" + arr(c.v[i], 1);
    return s + "}";
}
static double sum(const std::vector<double>& v) {
    double t = 0;
    for (double x : v) t += x > 0 ? x : 0;
    return t;
}

// ======================================================================= Part A: LP 0

static unsigned sm_clock();

// Round trips pinned to `lp` for `seconds` (lp == -2: stay idle), with the counters.
static void lp_window(Gpu& g, int n_lp, const char* cond, int lp, double seconds) {
    std::vector<double> trips;
    trips.reserve(1 << 20);
    long all_trips = 0;  // every trip; the first of each 64 is not timed
    g_pdh.start();
    double t0 = now_us();
    if (lp >= -1) {
        pin(lp);
        *g.flag = 0;
        *g.done = 0;
        uint32_t seq = 1;
        while (now_us() - t0 < seconds * 1e6) {
            for (int i = 0; i < 64; ++i) {
                CK(cu.StreamWaitValue32(g.st, g.ddone, seq + i, 0x0));
                CK(cu.StreamWriteValue32(g.st, g.dflag, seq + i, 0));
            }
            flush(g);
            for (int i = 0; i < 64; ++i, ++seq) {
                double a = now_us();
                *g.done = seq;
                wait_or_die(g.flag, seq, 50000, "lp0 trip");
                if (i > 0) trips.push_back(now_us() - a);
                ++all_trips;
            }
            drain_or_die(g, 100000, "lp0 batch");
        }
        pin(-1);
    } else {
        std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    }
    double el = (now_us() - t0) / 1e6;
    Counters c = g_pdh.stop(n_lp);
    unsigned mhz = sm_clock();
    static const double edges[] = {0, 5, 10, 15, 20, 25, 30, 40, 60, 100, 1e12};
    std::vector<double> hist(10, 0);
    for (double t : trips)
        for (int b = 0; b < 10; ++b)
            if (t >= edges[b] && t < edges[b + 1]) hist[b] += 1;
    Stats s = stats(trips);
    std::printf("{\"test\":\"lp0\",\"cond\":\"%s\",\"cpu_lp\":%d,\"seconds\":%.2f,\"trips\":%zu,"
                "\"trips_per_s\":%.0f,\"median_us\":%.2f,\"p10_us\":%.2f,\"p90_us\":%.2f,\"sm_mhz_end\":%u,"
                "\"hist_edges_us\":[0,5,10,15,20,25,30,40,60,100],\"hist\":%s,"
                "\"interrupts_per_s_all_lps\":%.0f,\"dpcs_per_s_all_lps\":%.0f,%s}\n",
                cond, lp, el, trips.size(), all_trips / el, s.median, s.p10, s.p90, mhz,
                arr(hist, 0).c_str(), c.ok ? sum(c.v[0]) : -1.0, c.ok ? sum(c.v[1]) : -1.0,
                counters_json(c).c_str());
    std::fflush(stdout);
}

// ======================================================================= Part A2: which work

// One kind of GPU work, alone, for `seconds`, with the counters. The calling thread is
// pinned to LP 4, so LP 0 has nothing of ours.
static void a2_window(Gpu& g, CUdeviceptr big, CUdeviceptr hidden, float* h_buf, int n_lp,
                      const std::string& cond, double seconds) {
    long ops = 0;
    pin(4);
    g_pdh.start();
    double t0 = now_us();
    auto more = [&] { return now_us() - t0 < seconds * 1e6; };
    if (cond == "idle") {
        std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    } else if (cond == "hold_one_wait") {
        // one stream wait pending, the CPU holding it for 0.3 s at a time
        *g.flag = 0;
        *g.done = 0;
        uint32_t seq = 1;
        while (more()) {
            CK(cu.StreamWaitValue32(g.st, g.ddone, seq, 0x0));
            CK(cu.StreamWriteValue32(g.st, g.dflag, seq, 0));
            flush(g);
            double h0 = now_us();
            while (now_us() - h0 < 300000) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            *g.done = seq;
            wait_or_die(g.flag, seq, 50000, "hold");
            drain_or_die(g, 100000, "hold");
            ++seq;
            ++ops;
        }
    } else if (cond == "query_spin") {
        // nothing queued: only the CPU asking the driver "is the stream done?"
        while (more()) {
            flush(g);
            ++ops;
        }
    } else if (cond == "write_values") {
        // 64 writes, then the CPU polls cuStreamQuery until they are done
        uint32_t v = 1;
        while (more()) {
            for (int i = 0; i < 64; ++i) CK(cu.StreamWriteValue32(g.st, g.dflag, v++, 0));
            drain_or_die(g, 100000, "writes");
            ops += 64;
        }
    } else if (cond == "write_values_flagwait" || cond == "write_1_flagwait") {
        // the same writes, but the CPU calls cuStreamQuery once (the WDDM flush) and then
        // only watches host memory for the last value
        int per = cond == "write_values_flagwait" ? 64 : 1;
        *g.flag = 0;
        uint32_t v = 1;
        while (more()) {
            for (int i = 0; i < per; ++i) CK(cu.StreamWriteValue32(g.st, g.dflag, v++, 0));
            flush(g);
            wait_or_die(g.flag, v - 1, 100000, "write flagwait");
            ops += per;
        }
        drain_or_die(g, 100000, "write flagwait end");
    } else if (cond == "tiny_kernels_flagwait") {
        *g.flag = 0;
        uint32_t v = 1;
        while (more()) {
            for (int i = 0; i < 64; ++i) {
                void* a[] = {&hidden};
                CK(cu.LaunchKernel(g.f_tiny, 1, 1, 1, 32, 1, 1, 0, g.st, a, nullptr));
            }
            CK(cu.StreamWriteValue32(g.st, g.dflag, v, 0));
            flush(g);
            wait_or_die(g.flag, v, 100000, "tiny flagwait");
            ++v;
            ops += 64;
        }
        drain_or_die(g, 100000, "tiny flagwait end");
    } else if (cond == "tiny_kernels") {
        while (more()) {
            for (int i = 0; i < 64; ++i) {
                void* a[] = {&hidden};
                CK(cu.LaunchKernel(g.f_tiny, 1, 1, 1, 32, 1, 1, 0, g.st, a, nullptr));
            }
            drain_or_die(g, 100000, "tiny");
            ops += 64;
        }
    } else if (cond == "copy_engine_copies") {
        while (more()) {
            for (int i = 0; i < 32; ++i) {
                CK(cu.MemcpyDtoHAsync(h_buf, hidden, kHiddenBytes, g.st));
                CK(cu.MemcpyHtoDAsync(hidden, h_buf, kHiddenBytes, g.st));
            }
            drain_or_die(g, 100000, "copies");
            ops += 64;
        }
    } else if (cond == "long_kernels") {
        unsigned long long n = ((size_t)1 << 30) / 16;
        void* a[] = {&big, &n, &g.out};
        while (more()) {
            CK(cu.LaunchKernel(g.f_read, (unsigned)g.sm * 8, 1, 1, 256, 1, 1, 0, g.st, a, nullptr));
            drain_or_die(g, 100000, "long");
            ++ops;
        }
    } else if (cond == "rtt" || cond == "rtt_slow_release") {
        unsigned fl = 0;
        bool slow = cond == "rtt_slow_release";
        *g.flag = 0;
        *g.done = 0;
        uint32_t seq = 1;
        while (more()) {
            for (int i = 0; i < 64; ++i) {
                CK(cu.StreamWaitValue32(g.st, g.ddone, seq + i, 0x0));
                CK(cu.StreamWriteValue32(g.st, g.dflag, seq + i, fl));
            }
            flush(g);
            for (int i = 0; i < 64; ++i, ++seq) {
                if (slow) {
                    double w = now_us();
                    while (now_us() - w < 20) {
                    }
                }
                *g.done = seq;
                wait_or_die(g.flag, seq, 50000, "a2 rtt");
            }
            drain_or_die(g, 100000, "a2 rtt");
            ops += 64;
        }
    }
    double el = (now_us() - t0) / 1e6;
    Counters c = g_pdh.stop(n_lp);
    unsigned mhz = sm_clock();
    pin(-1);
    std::printf("{\"test\":\"a2\",\"cond\":\"%s\",\"seconds\":%.2f,\"ops\":%ld,\"ops_per_s\":%.0f,"
                "\"sm_mhz_end\":%u,\"lp0_interrupts_per_s\":%.0f,\"lp0_interrupt_time_pct\":%.1f,"
                "\"lp0_dpcs_per_s\":%.0f,\"lp0_dpc_time_pct\":%.1f,\"interrupts_per_s_all_lps\":%.0f,%s}\n",
                cond.c_str(), el, ops, ops / el, mhz, c.ok ? c.v[0][0] : -1.0, c.ok ? c.v[3][0] : -1.0,
                c.ok ? c.v[1][0] : -1.0, c.ok ? c.v[2][0] : -1.0, c.ok ? sum(c.v[0]) : -1.0,
                counters_json(c).c_str());
    std::fflush(stdout);
}

// ======================================================================= off-CPU time

// A thread's own CPU time only grows while it runs, so (wall time - CPU time) over a span
// is the time the thread was off the CPU: preempted, waiting, or interrupted.
static double g_cyc_per_us = 1, g_cyc_min = 0, g_cyc_max = 0;
static double thread_cpu_us() {
#ifdef _WIN32
    ULONG64 c = 0;
    QueryThreadCycleTime(GetCurrentThread(), &c);
    return (double)c / g_cyc_per_us;
#else
    timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
#endif
}
static void calibrate_cycles() {
#ifdef _WIN32
    double best = 0, lo = 1e18;
    for (int i = 0; i < 5; ++i) {  // the largest rate: a run that was not preempted
        ULONG64 c0 = 0, c1 = 0;
        QueryThreadCycleTime(GetCurrentThread(), &c0);
        double t0 = now_us();
        while (now_us() - t0 < 20000) {
        }
        QueryThreadCycleTime(GetCurrentThread(), &c1);
        double r = (double)(c1 - c0) / (now_us() - t0);
        best = std::max(best, r);
        lo = std::min(lo, r);
    }
    g_cyc_per_us = best;
    g_cyc_min = lo;
    g_cyc_max = best;
#endif
}

// Background load like other programs': unpinned, normal priority threads. Light: wake every
// 1 ms and run for 100 us. Heavy: run 30 ms, sleep 30 ms (a compile, a busy browser tab).
struct Noise {
    bool heavy = false;
    std::vector<std::thread> th;
    std::atomic<bool> quit{false};
    std::atomic<long> wakes{0};
    std::atomic<bool> no_hr_timer{false};  // light mode would sleep a whole 15.6 ms tick
    void start(int n) {
        quit = false;
        wakes = 0;
        for (int i = 0; i < n; ++i)
            th.emplace_back([this] {
#ifdef _WIN32
                HANDLE t = CreateWaitableTimerExW(nullptr, nullptr, 0x2, TIMER_ALL_ACCESS);  // high resolution
                if (!t) {
                    no_hr_timer = true;
                    t = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
                }
#endif
                while (!quit.load(std::memory_order_relaxed)) {
                    if (heavy) {
                        double h0 = now_us();
                        while (now_us() - h0 < 30000) {
                        }
                        wakes.fetch_add(1, std::memory_order_relaxed);
                        std::this_thread::sleep_for(std::chrono::milliseconds(30));
                        continue;
                    }
#ifdef _WIN32
                    LARGE_INTEGER due;
                    due.QuadPart = -10000;  // 1 ms from now
                    SetWaitableTimer(t, &due, 0, nullptr, nullptr, FALSE);
                    WaitForSingleObject(t, 100);
#else
                    usleep(1000);
#endif
                    double t0 = now_us();
                    while (now_us() - t0 < 100) {
                    }
                    wakes.fetch_add(1, std::memory_order_relaxed);
                }
#ifdef _WIN32
                CloseHandle(t);
#endif
            });
    }
    void stop() {
        quit = true;
        for (auto& t : th) t.join();
        th.clear();
    }
};

// Another program drawing on the GPU, like the desktop compositor: a second CUDA context,
// driven from LP 23 (not core 0, which takes the GPU's interrupts, and not one of our LPs),
// that every 16.7 ms runs `reads` kernels each reading 64 MiB (~146 us each).
// start() returns once the first frame is done (its setup is not inside a measured cell).
struct GpuNoise {
    std::thread th;
    std::atomic<bool> quit{false}, failed{false};
    std::atomic<int> state{0};  // 0 starting, 1 running, -1 failed
    std::atomic<long> frames{0};
    double max_frame_us = 0, sum_frame_us = 0;
    int lp = 23;
    void start(CUdevice dev, int reads, int sm) {
        quit = false;
        frames = 0;
        state = 0;
        max_frame_us = sum_frame_us = 0;
        if (reads <= 0) return;
        th = std::thread([this, dev, reads, sm] {
            auto fail = [this] {
                failed = true;
                state = -1;
            };
            if (!pin_to(lp)) return fail();
            CUcontext c2;
            CUmodule m2;
            CUfunction f;
            CUstream st;
            CUdeviceptr buf, out;
            if (!cu.CtxCreate || cu.CtxCreate(&c2, 0, dev) != 0 || cu.ModuleLoadDataOpt(&m2, kKernelsPtx) != 0 ||
                cu.ModuleGetFunction(&f, m2, "gpu_read_kernel") != 0 || cu.StreamCreate(&st, 1) != 0 ||
                cu.MemAlloc(&buf, (size_t)64 << 20) != 0 || cu.MemAlloc(&out, 4) != 0)
                return fail();
            unsigned long long n = ((size_t)64 << 20) / 16;
#ifdef _WIN32
            HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x2, TIMER_ALL_ACCESS);  // high resolution
            if (!timer) return fail();  // a plain timer sleeps a whole 15.6 ms tick
#endif
            double next = now_us();
            while (!quit.load(std::memory_order_relaxed)) {
                double f0 = now_us();
                for (int i = 0; i < reads; ++i) {
                    void* a[] = {&buf, &n, &out};
                    if (cu.LaunchKernel(f, (unsigned)sm * 8, 1, 1, 256, 1, 1, 0, st, a, nullptr) != 0) return fail();
                }
                CUresult q;
                // spin, do not sleep: a Windows sleep lasts a whole 15.6 ms timer tick
                while ((q = cu.StreamQuery(st)) == kNotReady) {
                    if (now_us() - f0 > 1.5e6) return fail();
                }
                if (q != 0) return fail();
                double fu = now_us() - f0;
                if (state.load() == 0) {
                    state = 1;  // the first frame (setup, JIT, first launch) is not counted
                    next = now_us();
                    continue;
                }
                sum_frame_us += fu;
                max_frame_us = std::max(max_frame_us, fu);
                frames.fetch_add(1, std::memory_order_relaxed);
                next += 16667;
                double w = next - now_us();
                if (w > 0) {
#ifdef _WIN32
                    LARGE_INTEGER due;
                    due.QuadPart = -(LONGLONG)(w * 10);  // 100 ns units, relative
                    SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
                    WaitForSingleObject(timer, 100);
#else
                    usleep((useconds_t)w);
#endif
                } else {
                    next = now_us();
                }
            }
#ifdef _WIN32
            CloseHandle(timer);
#endif
            cu.CtxDestroy ? (void)cu.CtxDestroy(c2) : (void)0;
        });
        double t0 = now_us();
        while (state.load() == 0)
            if (now_us() - t0 > 10e6) fatal("gpu noise did not start in 10 s");
        if (state.load() < 0) fatal("gpu noise failed to start");
    }
    void stop() {
        quit = true;
        if (th.joinable()) th.join();
    }
};

// ======================================================================= worker pool

// As in e15c.cpp, plus each worker's start and end time for the last job.
struct Pool {
    std::vector<std::thread> th;
    int n = 0;
    std::vector<int> lps;
    std::atomic<uint64_t> gen{0};
    std::atomic<int> finished{0};
    std::atomic<bool> quit{false};
    const __m256i* buf = nullptr;
    size_t buf_bytes = 0, job_off = 0, job_bytes = 0, next_off = 0;
    std::vector<double> ws, we, wpre, woff;  // start, end, gap before start, off-CPU during the job
    double dispatched = 0, posted = 0, run_gap = 0;  // posted: after the job was published; run_gap: largest gap in the waiting loop

    void start(const std::vector<int>& lp_list, const void* b, size_t bb, bool high) {
        if (lp_list.size() > 64) fatal("more than 64 workers");  // cpu_layer uses fixed arrays of 64
        buf = static_cast<const __m256i*>(b);
        buf_bytes = bb;
        lps = lp_list;
        n = (int)lps.size();
        ws.assign(n, 0);
        we.assign(n, 0);
        wpre.assign(n, 0);
        woff.assign(n, 0);
        quit = false;
        for (int i = 0; i < n; ++i)
            th.emplace_back([this, i, high] {
                pin(lps[i]);
#ifdef _WIN32
                if (high) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#else
                (void)high;
#endif
                uint64_t seen = gen.load(std::memory_order_acquire);
                double last = now_us();
                for (;;) {
                    // The time is taken BEFORE the read (e15c-diag-10 took it after, so a pause
                    // between a read that still saw the old job and the time was invisible).
                    double t = now_us();
                    uint64_t g = gen.load(std::memory_order_acquire);
                    if (g == seen) {
                        if (quit.load(std::memory_order_relaxed)) return;
                        last = t;
                        _mm_pause();
                        continue;
                    }
                    seen = g;
                    ws[i] = now_us();
                    // from the last check that saw no job to the start: large if this worker was
                    // paused at any point after that check
                    wpre[i] = ws[i] - last;
                    double c0 = thread_cpu_us();
                    size_t per = (job_bytes / 32 / n) & ~(size_t)3;
                    g_sink.fetch_add(read_avx2(buf + job_off / 32 + per * i, per),
                                     std::memory_order_relaxed);
                    we[i] = now_us();
                    woff[i] = (we[i] - ws[i]) - (thread_cpu_us() - c0);
                    finished.fetch_add(1, std::memory_order_release);
                }
            });
    }
    void run(size_t bytes) {
        if (!bytes || !n) return;
        job_bytes = bytes;
        job_off = next_off;
        next_off += bytes;
        if (next_off + bytes > buf_bytes) next_off = 0;
        finished.store(0, std::memory_order_relaxed);
        dispatched = now_us();
        gen.fetch_add(1, std::memory_order_release);
        posted = now_us();  // large posted - dispatched: the dispatcher was paused while posting
        double last = posted;
        run_gap = 0;
        while (finished.load(std::memory_order_acquire) < n) {
            double t = now_us();
            run_gap = std::max(run_gap, t - last);
            last = t;
            // 300 ms: a mailbox GPU wait is pending meanwhile; stay well below the 2 s GPU timeout
            if (t - dispatched > 300000) {  // say which: a paused dispatcher, workers not started, or stuck
                std::string m = "worker threads did not finish in 300 ms: " + std::to_string(finished.load()) + " of " +
                                std::to_string(n) + " finished; the dispatcher's largest gap " + num(run_gap / 1000, 1) + " ms;";
                for (int i = 0; i < n; ++i)
                    m += " LP " + std::to_string(lps[i]) +
                         (ws[i] >= dispatched ? (we[i] >= ws[i] ? " done" : " started " + num((t - ws[i]) / 1000, 1) + " ms ago")
                                              : std::string(" not started"));
                fatal(m);
            }
        }
    }
    void stop() {
        quit = true;
        for (auto& t : th) t.join();
        th.clear();
        n = 0;
    }
};

// ======================================================================= simulated token

struct LayerRec {
    double seen = 0, cpu_end = 0;  // CPU clock, us
    float wmax = 0, wmed = 0, wskew = 0;
    float late_pre = 0;  // the latest-starting worker's gap before its start
    float run_gap = 0;   // the dispatching thread's largest gap while waiting for the workers
    float wait_gap = 0;  // mailbox: the main thread's largest gap while waiting for the GPU
    float wait_off = 0;  // the main thread's off-CPU time while waiting for the GPU (mailbox, driver_sync)
    float cpu_off = 0;   // off-CPU time of the thread running this CPU layer, during it
    float wk_off = 0;    // the largest worker off-CPU time during its job
    float post_gap = 0;  // the dispatcher's time to publish the job (large: it was paused)
    float store_lag = 0; // mailbox: CPU done -> just after the store that releases the GPU
    float launch_off = 0; // driver_sync: main thread off the CPU from CPU done to its next sync (launch calls)
    float side_enq = -1;  // driver_sync side by side: the event record, gpu_hot launch and flush before the wait, us
    double cpu_end_cpu = 0;  // the CPU-layer thread's own CPU time at cpu_end
    int wid = -1, lp = -1, late_lp = -1, wk_off_lp = -1, ideal = -1, prio = -99;
};
struct TokenRec {
    double t0 = 0, total = 0, enqueue = -1;
    LayerRec L[kLayers];
    uint64_t gdone[kLayers] = {}, gdown[kLayers] = {}, gres[kLayers] = {};
    uint64_t gcopied[kLayers] = {};  // kernel mailbox cells: the CPU's output copied in (after gres)
    unsigned sm_mhz = 0;     // the last NVML reading (up to nvml_every - 1 tokens old)
    bool after_nvml = false; // an NVML call ran just before this token
};

struct Sim;
struct CbArg {
    Sim* s;
    int l;
};
struct Sim {
    Gpu* g;
    Pool* pool;
    size_t gpu_bytes = (size_t)64 << 20, cpu_bytes = (size_t)12 << 20;
    bool zero_copy = true;
    CUdeviceptr d_big = 0, d_hidden = 0;
    size_t big_bytes = 0;
    float* h_in = nullptr;
    float* h_out = nullptr;
    CUdeviceptr dh_in = 0, dh_out = 0;
    volatile uint64_t* gst = nullptr;  // GPU stamps: [3l] work done, [3l+1] copy to host done, [3l+2] resumed
    CUdeviceptr dgst = 0;
    float last = 0;
    uint32_t seed = 0;
    long mismatches = 0, hops = 0;
    TokenRec* cur = nullptr;
    CbArg cb[kLayers];
    bool read_ideal = false;  // host_func only: the driver thread's ideal processor, per layer
    uint64_t confine_mask = 0;  // variant confine_callback: LPs none of our threads use
    int cb_ideal = -1;          // variants callback_ideal_N: set the callback thread's ideal LP to N
    bool confine_cb = false;    // this cell (host_func): apply confine_mask or cb_ideal to the callback thread
    bool side = false;          // E15d: side-by-side layout (this cell)
    size_t pre_bytes = (size_t)16 << 20;  // side by side: what the GPU reads before telling the CPU
    volatile uint64_t* cal = nullptr;     // calibrate_poll's GPU stamps
    CUdeviceptr dcal = 0;
    std::string cell;    // this cell's name, token index and clock offset (GPU us - CPU us) at its start:
    int k = -1;          // for the record written when a GPU-side wait gives up
    double cal_off = 0;
};

static inline float pat(uint32_t seed, unsigned i) { return (float)((seed * 7919u + i * 31u) & 0xFFFFFu); }

#define TRY(x)                   \
    do {                         \
        CUresult r_ = (x);       \
        if (r_ != 0) return r_;  \
    } while (0)

// The part of the layer's 64 MiB read before the hand-off: all of it, or side by side the first 16 MiB.
static size_t first_bytes(const Sim& s) { return s.side ? std::min(s.pre_bytes, s.gpu_bytes) : s.gpu_bytes; }
// Layer l reads one window of gpu_bytes (as in E15c); side by side, its two parts are the window's
// first 16 MiB and the rest (`shift` = 0 or 16 MiB, both 256-byte aligned).
static CUdeviceptr read_at(const Sim& s, int l, size_t shift) {
    size_t off = ((size_t)l * s.gpu_bytes) % (s.big_bytes - s.gpu_bytes);
    return s.d_big + (off & ~(size_t)255) + shift;
}
static CUresult gpu_layer(Sim& s, int l) {
    Gpu& g = *s.g;
    size_t bytes = first_bytes(s);
    if (bytes) {
        CUdeviceptr p = read_at(s, l, 0);
        unsigned long long n = bytes / 16;
        void* a[] = {&p, &n, &g.out};
        TRY(cu.LaunchKernel(g.f_read, (unsigned)g.sm * 8, 1, 1, 256, 1, 1, 0, g.st, a, nullptr));
    }
    CUdeviceptr st = s.dgst + (CUdeviceptr)(3 * l) * 8;
    void* a2[] = {&s.d_hidden, &st};
    return cu.LaunchKernel(g.f_tiny_stamp, 1, 1, 1, 32, 1, 1, 0, g.st, a2, nullptr);
}
static CUresult to_host(Sim& s, int l) {
    if (!s.zero_copy) return cu.MemcpyDtoHAsync(s.h_in, s.d_hidden, kHiddenBytes, s.g->st);
    unsigned n = kHiddenBytes / 16;
    CUdeviceptr st = s.dgst + (CUdeviceptr)(3 * l + 1) * 8;
    void* a[] = {&s.d_hidden, &s.dh_in, &n, &st};
    return cu.LaunchKernel(s.g->f_copy_stamp_end, 1, 1, 1, n, 1, 1, 0, s.g->st, a, nullptr);
}
// the plain zero-copy kernel, for the chain test
static CUresult to_host_plain(Sim& s) {
    if (!s.zero_copy) return cu.MemcpyDtoHAsync(s.h_in, s.d_hidden, kHiddenBytes, s.g->st);
    unsigned n = kHiddenBytes / 16;
    void* a[] = {&s.d_hidden, &s.dh_in, &n};
    return cu.LaunchKernel(s.g->f_copy, 1, 1, 1, n, 1, 1, 0, s.g->st, a, nullptr);
}
// E15d. Side by side: the rest of the layer's GPU read (its own experts), queued after the CPU was told.
static CUresult gpu_hot(Sim& s, int l) {
    if (!s.side || s.gpu_bytes <= first_bytes(s)) return (CUresult)0;
    Gpu& g = *s.g;
    size_t bytes = s.gpu_bytes - first_bytes(s);
    CUdeviceptr p = read_at(s, l, first_bytes(s));
    unsigned long long n = bytes / 16;
    void* a[] = {&p, &n, &g.out};
    return cu.LaunchKernel(g.f_read, (unsigned)g.sm * 8, 1, 1, 256, 1, 1, 0, g.st, a, nullptr);
}
// The copy to pinned memory, then the flag, from the same kernel (no stream write).
static CUresult to_host_signal(Sim& s, int l) {
    unsigned n = kHiddenBytes / 16, seq = (unsigned)l + 1;
    CUdeviceptr st = s.dgst + (CUdeviceptr)(3 * l + 1) * 8;
    void* a[] = {&s.d_hidden, &s.dh_in, &n, &st, &s.g->dflag, &seq};
    return cu.LaunchKernel(s.g->f_copy_signal, 1, 1, 1, n, 1, 1, 0, s.g->st, a, nullptr);
}
// The fused write: gpu_layer + to_host_signal in one kernel.
static CUresult read_signal(Sim& s, int l) {
    Gpu& g = *s.g;
    size_t bytes = first_bytes(s);
    CUdeviceptr p = read_at(s, l, 0);
    unsigned long long n = bytes / 16;
    unsigned nh = kHiddenBytes / 16, seq = (unsigned)l + 1;
    CUdeviceptr sw = s.dgst + (CUdeviceptr)(3 * l) * 8, ss = s.dgst + (CUdeviceptr)(3 * l + 1) * 8;
    void* a[] = {&p, &n, &g.out, &s.d_hidden, &s.dh_in, &nh, &g.counter, &sw, &ss, &g.dflag, &seq};
    return cu.LaunchKernel(g.f_read_signal, (unsigned)g.sm * 8, 1, 1, 256, 1, 1, 0, g.st, a, nullptr);
}
// The GPU waits for the CPU inside a kernel (no stream wait), then copies the CPU's output in.
// 50 ms, far below the ~2 s timeout; after one wait gives up, the token's later waits return at once.
static const unsigned long long kGpuWaitLimitNs = 50000000ull;
static const int kCopiedSlot = 64;  // gst[64 + l]: the CPU's output copied in (wait_copy_kernel)
static CUresult wait_copy(Sim& s, int l) {
    unsigned n = kHiddenBytes / 16, want = (unsigned)l + 1;
    unsigned long long limit = kGpuWaitLimitNs;
    CUdeviceptr st = s.dgst + (CUdeviceptr)(3 * l + 2) * 8, stc = s.dgst + (CUdeviceptr)(kCopiedSlot + l) * 8;
    void* a[] = {&s.g->ddone, &want, &s.dh_out, &s.d_hidden, &n, &st, &stc, &s.g->dtimed_out, &limit};
    return cu.LaunchKernel(s.g->f_wait_copy, 1, 1, 1, n, 1, 1, 0, s.g->st, a, nullptr);
}
static CUresult signal_end(Sim& s) {
    unsigned seq = kLayers + 1;
    void* a[] = {&s.g->dflag, &seq};
    return cu.LaunchKernel(s.g->f_signal, 1, 1, 1, 32, 1, 1, 0, s.g->st, a, nullptr);
}

static CUresult from_host(Sim& s, int l) {
    if (!s.zero_copy) return cu.MemcpyHtoDAsync(s.d_hidden, s.h_out, kHiddenBytes, s.g->st);
    unsigned n = kHiddenBytes / 16;
    CUdeviceptr st = s.dgst + (CUdeviceptr)(3 * l + 2) * 8;
    void* a[] = {&s.dh_out, &s.d_hidden, &n, &st};
    return cu.LaunchKernel(s.g->f_copy_stamp, 1, 1, 1, n, 1, 1, 0, s.g->st, a, nullptr);
}

static void cpu_layer(Sim& s, int l) {
    LayerRec& r = s.cur->L[l];
    r.seen = now_us();
    double c0 = thread_cpu_us();
    r.lp = current_lp();
    if (g_test_stall_ms > 0 && l == 2 && s.k == kWarmTokens + 10) {  // once: layer 2 of the 11th timed token
        int ms = g_test_stall_ms;
        g_test_stall_ms = -ms;
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    }
#ifdef _WIN32
    if (s.confine_cb) {  // the interventions on the driver's callback thread, once per thread
        static thread_local bool done_once = false;
        if (!done_once) {
            if (s.confine_mask && !SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)s.confine_mask))
                fatal("could not confine the callback thread");
            if (s.cb_ideal >= 0 && SetThreadIdealProcessor(GetCurrentThread(), (DWORD)s.cb_ideal) == (DWORD)-1)
                fatal("could not set the callback thread's ideal processor");
            done_once = true;
        }
    }
    if (s.read_ideal) {
        PROCESSOR_NUMBER ip{};
        if (GetThreadIdealProcessorEx(GetCurrentThread(), &ip)) r.ideal = ip.Number;
        r.prio = GetThreadPriority(GetCurrentThread());
    }
#endif
    bool bad = s.h_in[0] != s.last + 1.0f;
    for (unsigned i = 1; i < kHiddenFloats; ++i) bad |= s.h_in[i] != pat(s.seed, i);
    if (bad) ++s.mismatches;
    ++s.seed;
    s.h_out[0] = s.h_in[0] + 1.0f;
    for (unsigned i = 1; i < kHiddenFloats; ++i) s.h_out[i] = pat(s.seed, i);
    s.last = s.h_out[0];
    ++s.hops;
    Pool& p = *s.pool;
    p.run(s.cpu_bytes);
    if (p.n) {
        double d[64], c[64];  // no heap in the timed part (review M2); n <= 24 here
        int arg = 0, late = 0;
        double skew = -1e18;
        for (int i = 0; i < p.n; ++i) {
            d[i] = p.we[i] - p.ws[i];
            if (d[i] > d[arg]) arg = i;
            if (p.ws[i] - p.dispatched > skew) {
                skew = p.ws[i] - p.dispatched;
                late = i;
            }
        }
        r.late_lp = p.lps[late];
        r.late_pre = (float)p.wpre[late];
        r.run_gap = (float)p.run_gap;
        r.wid = arg;
        r.wmax = (float)d[arg];
        r.post_gap = (float)(p.posted - p.dispatched);
        std::copy(d, d + p.n, c);
        std::nth_element(c, c + p.n / 2, c + p.n);
        r.wmed = (float)c[p.n / 2];
        r.wskew = (float)skew;
        int wo = 0;
        for (int i = 1; i < p.n; ++i)
            if (p.woff[i] > p.woff[wo]) wo = i;
        r.wk_off = (float)p.woff[wo];
        r.wk_off_lp = p.lps[wo];
    }
    r.cpu_end = now_us();
    r.cpu_end_cpu = thread_cpu_us();
    r.cpu_off = (float)((r.cpu_end - r.seen) - (r.cpu_end_cpu - c0));
}
static void CUDA_CB cpu_layer_cb(void* p) {
    auto* a = static_cast<CbArg*>(p);
    cpu_layer(*a->s, a->l);
}
static void CUDA_CB token_done_cb(void* p) {
    std::atomic_thread_fence(std::memory_order_release);
    *static_cast<Sim*>(p)->g->flag = 1;
}

enum Mech { DRIVER_SYNC, HOST_FUNC, MAILBOX, MAILBOX_GRAPH, KMAILBOX, KMAILBOX_GRAPH, FUSED, FUSED_GRAPH };
static const char* kMechName[] = {"driver_sync",    "host_func",            "mailbox",       "mailbox_graph",
                                  "kernel_mailbox", "kernel_mailbox_graph", "fused_mailbox", "fused_mailbox_graph"};
static bool is_mailbox(Mech m) { return m != DRIVER_SYNC && m != HOST_FUNC; }  // the CPU side is mailbox_cpu
static bool is_graph(Mech m) { return m == MAILBOX_GRAPH || m == KMAILBOX_GRAPH || m == FUSED_GRAPH; }

static CUresult enqueue_host_func_token(Sim& s) {
    for (int l = 0; l < kLayers; ++l) {
        TRY(gpu_layer(s, l));
        TRY(to_host(s, l));
        TRY(cu.LaunchHostFunc(s.g->st, cpu_layer_cb, &s.cb[l]));
        TRY(from_host(s, l));
    }
    return cu.LaunchHostFunc(s.g->st, token_done_cb, &s);
}
static CUresult enqueue_mailbox_token(Sim& s) {
    Gpu& g = *s.g;
    for (int l = 0; l < kLayers; ++l) {
        TRY(gpu_layer(s, l));
        TRY(to_host(s, l));
        TRY(cu.StreamWriteValue32(g.st, g.dflag, (uint32_t)l + 1, 0));
        TRY(gpu_hot(s, l));
        TRY(cu.StreamWaitValue32(g.st, g.ddone, (uint32_t)l + 1, 0x0));
        TRY(from_host(s, l));
    }
    return cu.StreamWriteValue32(g.st, g.dflag, kLayers + 1, 0);
}
// E15d: the same token without stream memory operations.
static CUresult enqueue_kmailbox_token(Sim& s, bool fused) {
    for (int l = 0; l < kLayers; ++l) {
        if (fused) {
            TRY(read_signal(s, l));
        } else {
            TRY(gpu_layer(s, l));
            TRY(to_host_signal(s, l));
        }
        TRY(gpu_hot(s, l));
        TRY(wait_copy(s, l));
    }
    return signal_end(s);
}
static void mailbox_cpu(Sim& s) {
    Gpu& g = *s.g;
    double w0 = now_us(), wc0 = thread_cpu_us();
    for (int l = 0; l < kLayers; ++l) {
        double t0 = now_us(), last = t0, gap = 0;
        while ((int32_t)(*g.flag - (uint32_t)(l + 1)) < 0) {
            double t = now_us();
            gap = std::max(gap, t - last);
            last = t;
            if (t - t0 > 200000) fatal("timeout: mailbox layer");
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        float woff = (float)((now_us() - w0) - (thread_cpu_us() - wc0));
        cpu_layer(s, l);
        s.cur->L[l].wait_gap = (float)gap;
        s.cur->L[l].wait_off = woff;
        std::atomic_thread_fence(std::memory_order_release);
        *g.done = (uint32_t)l + 1;
        w0 = now_us();
        s.cur->L[l].store_lag = (float)(w0 - s.cur->L[l].cpu_end);
        wc0 = thread_cpu_us();
    }
    wait_or_die(g.flag, kLayers + 1, 200000, "mailbox end");
}
static CUgraphExec capture_mailbox(Sim& s, Mech m) {
    Gpu& g = *s.g;
    if (!cu.StreamBeginCapture || cu.StreamBeginCapture(g.st, 2) != 0) return nullptr;
    CUresult r1 = m == MAILBOX_GRAPH ? enqueue_mailbox_token(s) : enqueue_kmailbox_token(s, m == FUSED_GRAPH);
    CUgraph graph = nullptr;
    CUresult r2 = cu.StreamEndCapture(g.st, &graph);
    if (r1 || r2) {
        if (graph) cu.GraphDestroy(graph);
        return nullptr;
    }
    CUgraphExec ex = nullptr;
    CUresult r = cu.GraphInstantiateWithFlags(&ex, graph, 0);
    cu.GraphDestroy(graph);
    return r ? nullptr : ex;
}

// A GPU-side wait gave up (it waited 50 ms for the CPU's release): the token's whole record, times in us
// from the token's start on the CPU clock, so it shows whether the CPU released late (and why) or the
// GPU did not see a release made in time (the GPU's timer runs on while its work is off the GPU).
static void dump_gave_up(Sim& s) {
    const TokenRec& t = *s.cur;
    auto G = [&](uint64_t ns) { return ns ? num((double)ns / 1000.0 - s.cal_off - t.t0, 1) : std::string("null"); };
    auto C = [&](double us) { return us > 0 ? num(us - t.t0, 1) : std::string("null"); };
    const Pool& p = *s.pool;
    std::string L = "[";
    for (int l = 0; l < kLayers; ++l) {
        const LayerRec& r = t.L[l];
        L += std::string(l ? "," : "") + "{\"l\":" + std::to_string(l) + ",\"gpu_work_done\":" + G(s.gst[3 * l]) +
             ",\"gpu_signalled\":" + G(s.gst[3 * l + 1]) + ",\"cpu_saw_signal\":" + C(r.seen) +
             ",\"cpu_done\":" + C(r.cpu_end) +
             // store_lag is set by mailbox_cpu; a GPU-side wait exists only in the kernel mailbox cells, which use it
             ",\"cpu_released\":" + (r.cpu_end > 0 ? num(r.cpu_end + r.store_lag - t.t0, 1) : std::string("null")) +
             ",\"gpu_saw_release\":" + G(s.gst[3 * l + 2]) + ",\"gpu_copied_in\":" + G(s.gst[kCopiedSlot + l]) +
             ",\"cpu_lp\":" + std::to_string(r.lp) + ",\"main_wait_gap\":" + num(r.wait_gap, 1) +
             ",\"main_wait_off_cpu\":" + num(r.wait_off, 1) + ",\"cpu_thread_off_cpu\":" + num(r.cpu_off, 1) +
             ",\"worker_max\":" + num(r.wmax, 1) + ",\"worker_start_skew\":" + num(r.wskew, 1) +
             ",\"late_worker_lp\":" + std::to_string(r.late_lp) + ",\"late_worker_gap_before\":" + num(r.late_pre, 1) +
             ",\"dispatcher_wait_gap\":" + num(r.run_gap, 1) + ",\"dispatcher_post\":" + num(r.post_gap, 1) +
             ",\"worker_off_cpu_max\":" + num(r.wk_off, 1) + ",\"worker_off_cpu_lp\":" + std::to_string(r.wk_off_lp) +
             ",\"release_store_lag\":" + num(r.store_lag, 1) + "}";
    }
    L += "]";
    std::string lps = "[";
    for (size_t i = 0; i < p.lps.size(); ++i) lps += (i ? "," : "") + std::to_string(p.lps[i]);
    lps += "]";
    std::printf("{\"test\":\"gpu_wait_gave_up\",\"cell\":\"%s\",\"k\":%d,\"local_time\":\"%s\",\"layer\":%u,"
                "\"limit_ms\":%.0f,\"token_us\":%.1f,\"enqueue_us\":%.1f,\"worker_lps\":%s,\"layers\":%s}\n",
                s.cell.c_str(), s.k - kWarmTokens, local_time(t.t0).c_str(), (unsigned)*s.g->timed_out,
                kGpuWaitLimitNs / 1e6, t.total, t.enqueue, lps.c_str(), L.c_str());
    std::fflush(stdout);
}

static void run_token(Sim& s, Mech m, CUgraphExec ex) {
    Gpu& g = *s.g;
    TokenRec& t = *s.cur;
    for (int i = 0; i < 3 * kLayers; ++i) s.gst[i] = 0;
    for (int i = 0; i < kLayers; ++i) s.gst[kCopiedSlot + i] = 0;
    *g.flag = 0;
    *g.done = 0;
    t.t0 = now_us();
    switch (m) {
        case DRIVER_SYNC:
            for (int l = 0; l < kLayers; ++l) {
                CK(gpu_layer(s, l));
                CK(to_host(s, l));
                double w0 = now_us(), wc0 = thread_cpu_us();
                if (l > 0) {
                    LayerRec& pr = s.cur->L[l - 1];
                    pr.launch_off = (float)((w0 - pr.cpu_end) - (wc0 - pr.cpu_end_cpu));
                }
                if (s.side) {  // E15d: the GPU goes on with its own experts while the CPU works
                    double e0 = now_us();
                    CK(cu.EventRecord(g.ev_side, g.st));
                    CK(gpu_hot(s, l));
                    flush(g);
                    s.cur->L[l].side_enq = (float)(now_us() - e0);  // inside this layer's signal phase
                    CK(cu.EventSynchronize(g.ev_side));
                } else {
                    CK(cu.StreamSynchronize(g.st));
                }
                float woff = (float)((now_us() - w0) - (thread_cpu_us() - wc0));
                cpu_layer(s, l);
                s.cur->L[l].wait_off = woff;
                CK(from_host(s, l));
            }
            {
                LayerRec& pr = s.cur->L[kLayers - 1];
                pr.launch_off = (float)((now_us() - pr.cpu_end) - (thread_cpu_us() - pr.cpu_end_cpu));
            }
            CK(cu.StreamSynchronize(g.st));
            break;
        case HOST_FUNC:
            CK(enqueue_host_func_token(s));
            flush(g);
            t.enqueue = now_us() - t.t0;
            wait_or_die(g.flag, 1, 500000, "host_func token");
            break;
        case MAILBOX:
        case MAILBOX_GRAPH:
            if (m == MAILBOX)
                CK(enqueue_mailbox_token(s));
            else
                CK(cu.GraphLaunch(ex, g.st));
            flush(g);
            t.enqueue = now_us() - t.t0;
            mailbox_cpu(s);
            break;
        case KMAILBOX:
        case FUSED:
        case KMAILBOX_GRAPH:
        case FUSED_GRAPH:
            if (m == KMAILBOX || m == FUSED)
                CK(enqueue_kmailbox_token(s, m == FUSED));
            else
                CK(cu.GraphLaunch(ex, g.st));
            flush(g);
            t.enqueue = now_us() - t.t0;
            mailbox_cpu(s);
            break;
    }
    t.total = now_us() - t.t0;
    drain_or_die(g, 200000, "token end");
    if (*g.timed_out) {
        dump_gave_up(s);
        fatal("a GPU-side wait gave up (layer " + std::to_string(*g.timed_out) + ")");
    }
    for (int l = 0; l < kLayers; ++l) {
        t.gdone[l] = s.gst[3 * l];
        t.gdown[l] = s.gst[3 * l + 1];
        t.gres[l] = s.gst[3 * l + 2];
        t.gcopied[l] = s.gst[kCopiedSlot + l];
    }
}

static void reset_hidden(Sim& s) {
    s.last = 0;
    s.seed = 0;
    s.mismatches = 0;
    s.hops = 0;
    s.h_out[0] = 0;
    for (unsigned i = 1; i < kHiddenFloats; ++i) s.h_out[i] = pat(0, i);
    CK(cu.MemcpyHtoDAsync(s.d_hidden, s.h_out, kHiddenBytes, s.g->st));
    drain_or_die(*s.g, 100000, "reset");
}

// Lines up the GPU clock with the CPU's: the CPU releases a stream wait at t0, the GPU
// stamps its clock and writes a flag, the CPU sees the flag at t1. The stamp happened in
// [t0, t1]; the shortest window gives the offset (GPU us minus CPU us) and its error.
struct Cal {
    double off = 0, err = 0, t = 0;  // offset (GPU us - CPU us), its bound, and when (CPU us)
};
static Cal calibrate(Sim& s) {
    Gpu& g = *s.g;
    *g.flag = 0;
    *g.done = 0;
    uint32_t seq = 1;
    double best = 1e18, off = 0, when = 0;
    CUdeviceptr dcal = s.dgst + (CUdeviceptr)kCalSlot * 8;
    for (int b = 0; b < 4; ++b) {
        for (int i = 0; i < 50; ++i) {
            CK(cu.StreamWaitValue32(g.st, g.ddone, seq + i, 0x0));
            void* a[] = {&dcal};
            CK(cu.LaunchKernel(g.f_stamp, 1, 1, 1, 32, 1, 1, 0, g.st, a, nullptr));
            CK(cu.StreamWriteValue32(g.st, g.dflag, seq + i, 0));
        }
        flush(g);
        for (int i = 0; i < 50; ++i, ++seq) {
            s.gst[kCalSlot] = 0;  // the GPU is held before this round's stamp, so this is safe
            double t0 = now_us();
            *g.done = seq;
            wait_or_die(g.flag, seq, 50000, "calibrate");
            double t1 = now_us();
            double w0 = now_us();
            while (s.gst[kCalSlot] == 0)  // the stamp could land after the flag
                if (now_us() - w0 > 50000) fatal("calibrate: stamp missing");
            double gus = (double)s.gst[kCalSlot] / 1000.0;
            if (t1 - t0 < best) {
                best = t1 - t0;
                off = gus - (t0 + t1) / 2;
                when = (t0 + t1) / 2;
            }
        }
        drain_or_die(g, 100000, "calibrate");
    }
    return {off, best / 2, when};
}
// E15d: the same without the command queue. One polling kernel answers 200 rounds; round i: the
// CPU writes done = i + 1 at t0, the GPU stamps its clock and sets flag = i + 1, the CPU sees it at
// t1. The stamp is written before the flag. With hardware GPU scheduling on, a stream round trip
// takes about 50 us, so calibrate()'s bound grew to 16 to 26 us (E15c-hags); this one stays small.
static Cal calibrate_poll(Sim& s) {
    Gpu& g = *s.g;
    unsigned rounds = 200;
    *g.flag = 0;
    *g.done = 0;
    for (unsigned i = 0; i < rounds; ++i) s.cal[i] = 0;
    void* a[] = {&g.ddone, &g.dflag, &s.dcal, &rounds};
    CK(cu.LaunchKernel(g.f_cal, 1, 1, 1, 32, 1, 1, 0, g.st, a, nullptr));
    flush(g);
    double best = 1e18, off = 0, when = 0;
    for (unsigned i = 0; i < rounds; ++i) {
        double t0 = now_us();
        *g.done = i + 1;
        wait_or_die(g.flag, i + 1, 50000, "calibrate_poll");
        double t1 = now_us();
        std::atomic_thread_fence(std::memory_order_acquire);
        double gus = (double)s.cal[i] / 1000.0;
        if (gus == 0) fatal("calibrate_poll: stamp missing");
        if (t1 - t0 < best) {
            best = t1 - t0;
            off = gus - (t0 + t1) / 2;
            when = (t0 + t1) / 2;
        }
    }
    drain_or_die(g, 100000, "calibrate_poll");
    *g.flag = 0;
    *g.done = 0;
    return {off, best / 2, when};
}
// The offset changes slowly (two clocks): measured before and after a cell, used as a line.
struct Clk {
    double off0 = 0, slope = 0, t0 = 0;
    double at(double cpu_us) const { return off0 + slope * (cpu_us - t0); }
};

// ---- analysis of one cell
enum Phase { P_START, P_DOWN, P_GDOWN, P_SIG, P_CPU, P_UP, P_GPU, P_UP_GPU, P_END, P_N };
static const char* kPhaseName[P_N] = {"start", "down", "gpu_down", "signal", "cpu", "up", "gpu", "up_gpu", "end"};
// start:  token start -> layer 0's GPU work done (queuing + first GPU work)
// down:   layer's GPU work done -> the CPU knows (copy engines: no stamp in between)
// gpu_down: layer's GPU work done -> the copy to the host is done (zero copy, GPU clock)
// signal: the copy to the host is done -> the CPU knows (flag write, visibility, wake-up)
// cpu:    the CPU knows -> its work for the layer is done (check + worker threads)
// up:     CPU done -> GPU resumed (signal + transport up; zero copy only)
// gpu:    GPU resumed -> next layer's GPU work done (zero copy only)
// up_gpu: CPU done -> next layer's GPU work done (copy engines: no resume stamp)
// end:    last layer's CPU done (or GPU resume) -> the token is complete
struct PhaseVal {
    Phase p;
    int l;
    double v;
};

static std::vector<PhaseVal> phases(const TokenRec& t, const Clk& k) {
    std::vector<PhaseVal> o;
    auto G = [&](uint64_t ns) {
        double x = (double)ns / 1000.0;
        return x - k.at(x - k.off0);  // CPU time of a GPU stamp
    };
    double tend = t.t0 + t.total;
    if (t.gdone[0]) o.push_back({P_START, 0, G(t.gdone[0]) - t.t0});
    for (int l = 0; l < kLayers; ++l) {
        const LayerRec& r = t.L[l];
        if (t.gdone[l] && t.gdown[l]) {
            o.push_back({P_GDOWN, l, (double)(int64_t)(t.gdown[l] - t.gdone[l]) / 1000.0});
            o.push_back({P_SIG, l, r.seen - G(t.gdown[l])});
        } else if (t.gdone[l]) {
            o.push_back({P_DOWN, l, r.seen - G(t.gdone[l])});
        }
        o.push_back({P_CPU, l, r.cpu_end - r.seen});
        if (t.gres[l]) {
            o.push_back({P_UP, l, G(t.gres[l]) - r.cpu_end});
            if (l + 1 < kLayers && t.gdone[l + 1])
                o.push_back({P_GPU, l + 1, (double)(int64_t)(t.gdone[l + 1] - t.gres[l]) / 1000.0});
            else if (l + 1 == kLayers)
                o.push_back({P_END, l, tend - G(t.gres[l])});
        } else {
            if (l + 1 < kLayers && t.gdone[l + 1])
                o.push_back({P_UP_GPU, l, G(t.gdone[l + 1]) - r.cpu_end});
            else if (l + 1 == kLayers)
                o.push_back({P_END, l, tend - r.cpu_end});
        }
    }
    return o;
}

static double median_of(std::vector<double> v) {
    if (v.empty()) return 0;
    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
    return v[v.size() / 2];
}
static double pct_of(std::vector<double> v, double q) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[(size_t)(q * (v.size() - 1) + 0.5)];
}

struct CellInfo {
    Mech m;
    bool zc;
    Cal c0, c1;    // polling-kernel calibration (E15d), used for the clock line
    Cal c0s, c1s;  // the stream-wait calibration of versions 1 to 14, for comparison
    Clk clk;
    int nvml_every;
    double nvml_med_us, nvml_max_us;
};
static void analyse(const std::string& cell, const std::vector<TokenRec>& toks, const CellInfo& ci,
                    const Pool& pool, bool data_ok, const Counters& c) {
    std::vector<double> tot;
    for (auto& t : toks) tot.push_back(t.total);
    double med = median_of(tot);
    std::vector<double> pv[P_N];
    std::vector<std::vector<PhaseVal>> ph;
    for (auto& t : toks) {
        ph.push_back(phases(t, ci.clk));
        for (auto& x : ph.back()) pv[x.p].push_back(x.v);
    }
    double pmed[P_N];
    for (int p = 0; p < P_N; ++p) pmed[p] = median_of(pv[p]);
    double cell_t0 = toks.empty() ? 0 : toks[0].t0;
    int slow = 0;
    int by_phase[P_N] = {};
    std::map<std::string, int> causes;
    std::string slow_times = "[";
    for (size_t k = 0; k < toks.size(); ++k) {
        const TokenRec& t = toks[k];
        std::printf("{\"test\":\"tok\",\"cell\":\"%s\",\"k\":%zu,\"t_ms\":%.2f,\"us\":%.1f,\"sm_mhz_last\":%u,"
                    "\"after_nvml\":%s}\n",
                    cell.c_str(), k, (t.t0 - cell_t0) / 1000, t.total, t.sm_mhz, t.after_nvml ? "true" : "false");
        if (t.total < 1.5 * med) continue;
        ++slow;
        slow_times += (slow > 1 ? "," : "") + num((t.t0 - cell_t0) / 1000, 1);
        double ex[P_N] = {};
        double lex[kLayers] = {};  // excess by layer, all phases of the layer
        const PhaseVal* worst = nullptr;
        double wx = -1e18;
        for (auto& x : ph[k]) {
            double e = x.v - pmed[x.p];
            ex[x.p] += e;
            lex[x.l] += e;
            if (e > wx) {
                wx = e;
                worst = &x;
            }
        }
        if (worst) ++by_phase[worst->p];
        // name the cause: the measurement that accounts for over half of the worst excess
        std::string cause = "unexplained";
        // the worst layer's share of the token's excess (review M4; per layer: fix check Y1)
        double share = worst && t.total > med ? lex[worst->l] / (t.total - med) : 0;
        if (worst) {
            const LayerRec& r = t.L[worst->l];
            double h = 0.5 * wx;
            switch (worst->p) {
                case P_CPU:
                    if (r.late_pre > h) cause = "worker_off_cpu_before_its_job";
                    else if (r.post_gap > h) cause = "dispatcher_paused_while_posting";
                    else if (r.wk_off > h) cause = "worker_off_cpu_during_its_job";
                    else if (r.cpu_off > h) cause = "cpu_layer_thread_off_cpu";
                    else cause = "cpu_layer_slow_while_running";
                    break;
                case P_SIG:
                case P_DOWN:
                    if (ci.m == HOST_FUNC) cause = "callback_thread_late";  // the driver's thread, not ours (W4)
                    else if (r.wait_off > h) cause = "main_thread_off_cpu_while_waiting";
                    else cause = worst->p == P_SIG ? "signal_late_main_thread_running" : "down_late_main_thread_running";
                    break;
                case P_GDOWN:
                case P_GPU:
                    cause = "gpu_side";
                    break;
                case P_START:
                    if (ci.m == DRIVER_SYNC) cause = "launch_or_gpu_start";  // start = launches + sync there (W4)
                    else cause = t.enqueue > h ? "enqueue" : "gpu_start";
                    break;
                case P_UP:
                case P_UP_GPU:
                    if (is_mailbox(ci.m) && r.store_lag > h)
                        cause = "main_thread_paused_before_release";
                    else if (ci.m == DRIVER_SYNC && r.launch_off > h)
                        cause = "main_thread_off_cpu_while_launching";
                    else
                        cause = "up_late";
                    break;
                default:
                    if (ci.m == DRIVER_SYNC && r.launch_off > h) cause = "main_thread_off_cpu_while_launching";
                    else cause = "end_late";
            }
        }
        std::string phase_cause = cause;
        if (worst && share < 0.5) cause = "spread_over_layers";
        causes[cause]++;
        std::string exs = "{";
        for (int p = 0; p < P_N; ++p) exs += std::string(p ? "," : "") + "\"" + kPhaseName[p] + "\":" + num(ex[p], 1);
        exs += "}";
        std::string wdet;
        if (worst) {
            const LayerRec& r = t.L[worst->l];
            wdet = ",\"worst_phase\":\"" + std::string(kPhaseName[worst->p]) + "\",\"worst_layer\":" +
                   std::to_string(worst->l) + ",\"worst_us\":" + num(worst->v, 1) + ",\"worst_excess_us\":" +
                   num(wx, 1) + ",\"layer_cpu_lp\":" + std::to_string(r.lp) + ",\"layer_worker_max_us\":" +
                   num(r.wmax, 1) + ",\"layer_worker_median_us\":" + num(r.wmed, 1) +
                   ",\"layer_worker_start_skew_us\":" + num(r.wskew, 1) + ",\"layer_worker_longest_lp\":" +
                   std::to_string(r.wid >= 0 && r.wid < (int)pool.lps.size() ? pool.lps[r.wid] : -1) +
                   ",\"layer_late_worker_lp\":" + std::to_string(r.late_lp) +
                   ",\"layer_late_worker_gap_before_us\":" + num(r.late_pre, 1) +
                   ",\"layer_dispatcher_wait_gap_us\":" + num(r.run_gap, 1) +
                   ",\"layer_main_gpu_wait_gap_us\":" + num(r.wait_gap, 1) +
                   ",\"layer_main_wait_off_cpu_us\":" + num(r.wait_off, 1) +
                   ",\"layer_cpu_thread_off_cpu_us\":" + num(r.cpu_off, 1) +
                   ",\"layer_worker_off_cpu_max_us\":" + num(r.wk_off, 1) +
                   ",\"layer_worker_off_cpu_lp\":" + std::to_string(r.wk_off_lp) +
                   ",\"layer_dispatcher_post_us\":" + num(r.post_gap, 1) +
                   ",\"layer_release_store_lag_us\":" + num(r.store_lag, 1) +
                   ",\"layer_launch_off_cpu_us\":" + num(r.launch_off, 1) + ",\"worst_layer_share\":" + num(share, 2) +
                   ",\"worst_phase_cause\":\"" + phase_cause + "\",\"cause\":\"" + cause + "\"";
        }
        std::printf("{\"test\":\"slow_token\",\"cell\":\"%s\",\"k\":%zu,\"local_time\":\"%s\",\"t_ms\":%.2f,\"us\":%.1f,"
                    "\"excess_us\":%.1f,\"sm_mhz\":%u,\"after_nvml\":%s,\"enqueue_us\":%.1f%s,\"excess_by_phase_us\":%s}\n",
                    cell.c_str(), k, local_time(t.t0).c_str(), (t.t0 - cell_t0) / 1000, t.total, t.total - med, t.sm_mhz,
                    t.after_nvml ? "true" : "false", t.enqueue, wdet.c_str(), exs.c_str());
    }
    slow_times += "]";
    std::map<int, int> at_lp, late_at_lp;  // layers by the LP the CPU layer ran on; >1 ms late starts by late LP
    std::map<int, int> ideal_lp;           // layers by the ideal processor of the thread running the CPU layer
    std::map<int, int> prio_n;             // host_func: layers by the callback thread's priority
    std::map<int, int> late_cb_same;       // >1 ms late starts where the late worker's LP == CPU layer's LP
    long late_n = 0, late_preempted = 0;   // >1 ms late starts; of them, late worker idle-gap > half the skew
    long late_post = 0, late_other = 0;    // ... dispatcher paused while posting; neither
    long stamps_missing = 0;               // tokens with an expected GPU stamp missing (m7)
    for (auto& t : toks) {
        bool miss = false;
        for (int l = 0; l < kLayers; ++l) {
            const LayerRec& r = t.L[l];
            if (!t.gdone[l] || (ci.zc && (!t.gdown[l] || !t.gres[l]))) miss = true;
            at_lp[r.lp]++;
            if (ci.m == HOST_FUNC) {
                ideal_lp[r.ideal]++;
                prio_n[r.prio]++;
            }
            if (r.wskew > 1000) {
                ++late_n;
                late_at_lp[r.late_lp]++;
                if (r.late_lp == r.lp) late_cb_same[r.lp]++;
                if (r.late_pre > 0.5 * r.wskew) ++late_preempted;
                else if (r.post_gap > 0.5 * r.wskew) ++late_post;
                else ++late_other;
            }
        }
        stamps_missing += miss;
    }
    auto mj = [](const std::map<int, int>& m) {
        std::string o = "{";
        for (auto& kv : m) o += (o.size() > 1 ? "," : "") + std::string("\"") + std::to_string(kv.first) + "\":" + std::to_string(kv.second);
        return o + "}";
    };
    double sum_wait_off = 0, sum_cpu_off = 0, sum_late = 0;
    for (auto& t : toks)
        for (int l = 0; l < kLayers; ++l) {
            sum_wait_off += std::max(0.f, t.L[l].wait_off);
            sum_cpu_off += std::max(0.f, t.L[l].cpu_off);
            sum_late += std::max(0.f, t.L[l].wskew);
        }
    {  // E15d: the copy-in after a kernel wait (gpu phase), and dss's calls before its wait (signal phase)
        std::vector<double> cin, senq;
        std::map<uint64_t, int> raw;  // the GPU clock's step shows in the raw differences
        for (auto& t : toks)
            for (int l = 0; l < kLayers; ++l) {
                if (t.gcopied[l] && t.gres[l] && t.gcopied[l] >= t.gres[l]) {
                    cin.push_back((t.gcopied[l] - t.gres[l]) / 1000.0);
                    raw[t.gcopied[l] - t.gres[l]]++;
                }
                if (t.L[l].side_enq >= 0) senq.push_back(t.L[l].side_enq);
            }
        std::vector<std::pair<int, uint64_t>> top;
        for (auto& kv : raw) top.push_back({kv.second, kv.first});
        std::sort(top.rbegin(), top.rend());
        std::string tj = "[";
        for (size_t i = 0; i < top.size() && i < 6; ++i)
            tj += (i ? "," : "") + std::string("[") + std::to_string(top[i].second) + "," + std::to_string(top[i].first) + "]";
        tj += "]";
        std::string oj = "[";  // every copy-in over 20 us (a pause of our kernel), up to 100
        int on = 0;
        for (auto& kv : raw)
            if (kv.first > 20000)
                for (int r = 0; r < kv.second && on < 100; ++r, ++on) oj += (on ? "," : "") + std::to_string(kv.first);
        oj += "]";
        std::printf("{\"test\":\"cell_e15d\",\"copy_in_over_20us_ns\":%s,", oj.c_str());
        std::printf("\"cell\":\"%s\",\"copy_in_after_wait_median_us\":%s,"
                    "\"copy_in_after_wait_p99_us\":%s,\"copy_in_ns_most_common\":%s,\"copy_in_distinct_values\":%zu,"
                    "\"side_calls_before_wait_median_us\":%s,\"side_calls_before_wait_p99_us\":%s}\n",
                    cell.c_str(), cin.empty() ? "null" : num(median_of(cin), 2).c_str(),
                    cin.empty() ? "null" : num(pct_of(cin, 0.99), 2).c_str(), tj.c_str(), raw.size(),
                    senq.empty() ? "null" : num(median_of(senq), 2).c_str(),
                    senq.empty() ? "null" : num(pct_of(senq, 0.99), 2).c_str());
    }
    std::printf("{\"test\":\"cell_off_cpu\",\"cell\":\"%s\",\"main_wait_off_cpu_ms_total\":%.2f,"
                "\"cpu_layer_thread_off_cpu_ms_total\":%.2f,\"worker_late_start_ms_total\":%.2f,\"cycles_per_us\":%.1f,"
                "\"cycles_per_us_min\":%.1f}\n",
                cell.c_str(), sum_wait_off / 1000, sum_cpu_off / 1000, sum_late / 1000, g_cyc_per_us, g_cyc_min);
    std::printf("{\"test\":\"cell_lps\",\"cell\":\"%s\",\"cpu_layer_lp_counts\":%s,\"late_starts_over_1ms\":%ld,"
                "\"late_starts_worker_was_off_cpu\":%ld,\"late_starts_dispatcher_paused\":%ld,"
                "\"late_starts_neither\":%ld,\"late_starts_by_late_lp\":%s,"
                "\"late_starts_on_cpu_layer_lp\":%s,\"cpu_layer_thread_ideal_lp_counts\":%s,"
                "\"cpu_layer_thread_priority_counts\":%s}\n",
                cell.c_str(), mj(at_lp).c_str(), late_n, late_preempted, late_post, late_other, mj(late_at_lp).c_str(),
                mj(late_cb_same).c_str(), mj(ideal_lp).c_str(), mj(prio_n).c_str());
    std::string cz = "{";
    for (auto& kv : causes) cz += (cz.size() > 1 ? "," : "") + std::string("\"") + kv.first + "\":" + std::to_string(kv.second);
    cz += "}";
    std::string pm = "{", p99 = "{", bp = "{";
    for (int p = 0; p < P_N; ++p) {
        pm += std::string(p ? "," : "") + "\"" + kPhaseName[p] + "\":" + num(pmed[p], 1);
        p99 += std::string(p ? "," : "") + "\"" + kPhaseName[p] + "\":" + num(pct_of(pv[p], 0.99), 1);
        bp += std::string(p ? "," : "") + "\"" + kPhaseName[p] + "\":" + std::to_string(by_phase[p]);
    }
    pm += "}";
    p99 += "}";
    bp += "}";
    std::printf("{\"test\":\"tail_cell\",\"cell\":\"%s\",\"tokens\":%zu,\"median_us\":%.1f,\"p90_us\":%.1f,"
                "\"p99_us\":%.1f,\"max_us\":%.1f,\"slow_tokens\":%d,\"slow_rule\":\"over 1.5 x median\","
                "\"slow_token_t_ms\":%s,\"slow_by_worst_phase\":%s,\"slow_by_cause\":%s,\"phase_median_us\":%s,"
                "\"phase_p99_us\":%s,\"clock_cal\":\"poll_kernel\",\"clock_offset_err_poll_us\":%.2f,"
                "\"clock_offset_err_stream_us\":%.2f,\"clock_offset_poll_minus_stream_us\":%.2f,"
                "\"clock_offset_change_poll_us\":%.2f,"
                "\"clock_drift_ppm\":%.2f,\"stamps_missing_tokens\":%ld,\"nvml_every\":%d,"
                "\"nvml_call_median_us\":%.1f,\"nvml_call_max_us\":%.1f,\"data_ok\":%s,"
                "\"interrupts_per_s_all_lps\":%.0f,\"dpcs_per_s_all_lps\":%.0f,%s}\n",
                cell.c_str(), toks.size(), med, pct_of(tot, 0.9), pct_of(tot, 0.99), pct_of(tot, 1.0), slow,
                slow_times.c_str(), bp.c_str(), cz.c_str(), pm.c_str(), p99.c_str(), std::max(ci.c0.err, ci.c1.err),
                std::max(ci.c0s.err, ci.c1s.err), ci.c0.off - ci.c0s.off, ci.c1.off - ci.c0.off, ci.clk.slope * 1e6, stamps_missing, ci.nvml_every, ci.nvml_med_us,
                ci.nvml_max_us, data_ok ? "true" : "false",
                c.ok ? sum(c.v[0]) : -1.0, c.ok ? sum(c.v[1]) : -1.0, counters_json(c).c_str());
    std::fflush(stdout);
}

static unsigned sm_clock() {
    unsigned mhz = 0;
    if (nv.dev && nv.GetClockInfo) nv.GetClockInfo(nv.dev, 1, &mhz);
    return mhz;
}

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

static void tail_cell(Sim& s, int n_lp, const std::string& variant, Mech m, bool zc) {
    s.zero_copy = zc;
    if (!zc && (m != DRIVER_SYNC || s.side)) fatal("copy engines: driver sync, in turns, only");
    if (s.side && m == HOST_FUNC) fatal("host_func has no side-by-side cell");
    std::string cell = variant + "/" + (zc ? "zero_copy" : "copy_engine") + "/" + kMechName[m] + (s.side ? "+side" : "");
    CUgraphExec ex = nullptr;
    if (is_graph(m)) {
        ex = capture_mailbox(s, m);
        if (!ex) {
            std::printf("{\"test\":\"tail_cell\",\"cell\":\"%s\",\"error\":\"graph capture failed\"}\n", cell.c_str());
            std::fflush(stdout);
            return;
        }
    }
    gpu_warm(s, 150);
    CellInfo ci{};
    ci.m = m;
    ci.zc = zc;
    ci.nvml_every = g_nvml_every;
    ci.c0s = calibrate(s);
    ci.c0 = calibrate_poll(s);
    s.cell = cell;
    s.cal_off = ci.c0.off;
    reset_hidden(s);
    s.read_ideal = m == HOST_FUNC;
    s.confine_cb = m == HOST_FUNC && (s.confine_mask != 0 || s.cb_ideal >= 0);
    std::vector<TokenRec> toks(kTailTokens + kWarmTokens);
    std::vector<double> nvml_us;
    unsigned mhz = 0;
    g_pdh.start();
    for (int k = 0; k < kTailTokens + kWarmTokens; ++k) {
        s.cur = &toks[k];
        s.k = k;
        run_token(s, m, ex);
        // NVML goes through the kernel driver: only every Nth token, and its cost is kept (review M1)
        if (g_nvml_every > 0 && k % g_nvml_every == 0) {
            double n0 = now_us();
            mhz = sm_clock();
            nvml_us.push_back(now_us() - n0);
            if (k + 1 < (int)toks.size()) toks[k + 1].after_nvml = true;
        }
        toks[k].sm_mhz = mhz;  // the last reading
    }
    s.k = -1;  // outside the timed tokens (calibration, other parts): no token index
    Counters c = g_pdh.stop(n_lp);
    ci.c1 = calibrate_poll(s);
    ci.c1s = calibrate(s);
    s.read_ideal = false;
    s.confine_cb = false;
    ci.clk.off0 = ci.c0.off;
    ci.clk.t0 = ci.c0.t;
    ci.clk.slope = ci.c1.t > ci.c0.t ? (ci.c1.off - ci.c0.off) / (ci.c1.t - ci.c0.t) : 0;
    ci.nvml_med_us = median_of(nvml_us);
    ci.nvml_max_us = pct_of(nvml_us, 1.0);
    if (ex && cu.GraphExecDestroy) cu.GraphExecDestroy(ex);
    bool data_ok = s.mismatches == 0 && s.hops == (long)(kTailTokens + kWarmTokens) * kLayers;
    toks.erase(toks.begin(), toks.begin() + kWarmTokens);
    analyse(cell, toks, ci, *s.pool, data_ok, c);
}

// ======================================================================= Part C: chains

enum Chain { C_COPY_ENGINE, C_COPIES_ONLY, C_ZERO_COPY, C_KERNEL_D2H, C_KERNEL_H2D, C_D2H_D2H, C_H2D_H2D,
             C_KERNEL_KERNEL, C_N };
static const char* kChainName[] = {"kernel_d2h_h2d", "d2h_h2d_only", "kernel_zero_copy_both",
                                   "kernel_d2h", "kernel_h2d", "d2h_d2h", "h2d_h2d", "kernel_kernel"};

static int chain_ops(Sim& s, Chain k, int l, bool with_events, int* ev_i) {
    Gpu& g = *s.g;
    auto rec = [&] {
        if (with_events) CK(cu.EventRecord(g.ev[(*ev_i)++], g.st));
    };
    s.zero_copy = (k == C_ZERO_COPY);
    int ops = 0;
    if (k == C_D2H_D2H || k == C_H2D_H2D || k == C_KERNEL_KERNEL) {
        // two operations on the same engine, back to back
        for (int i = 0; i < 2; ++i) {
            if (k == C_D2H_D2H) {
                CK(cu.MemcpyDtoHAsync(s.h_in, s.d_hidden, kHiddenBytes, g.st));
            } else if (k == C_H2D_H2D) {
                CK(cu.MemcpyHtoDAsync(s.d_hidden, s.h_out, kHiddenBytes, g.st));
            } else {
                void* a[] = {&s.d_hidden};
                CK(cu.LaunchKernel(g.f_tiny, 1, 1, 1, 32, 1, 1, 0, g.st, a, nullptr));
            }
            rec();
            ++ops;
        }
        return ops;
    }
    if (k != C_COPIES_ONLY) {
        void* a[] = {&s.d_hidden};
        CK(cu.LaunchKernel(g.f_tiny, 1, 1, 1, 32, 1, 1, 0, g.st, a, nullptr));
        rec();
        ++ops;
    }
    if (k != C_KERNEL_H2D) {
        CK(to_host_plain(s));
        rec();
        ++ops;
    }
    if (k != C_KERNEL_D2H) {
        if (k == C_ZERO_COPY) {
            unsigned n = kHiddenBytes / 16;
            void* a[] = {&s.dh_out, &s.d_hidden, &n};
            CK(cu.LaunchKernel(g.f_copy, 1, 1, 1, n, 1, 1, 0, g.st, a, nullptr));
        } else {
            CK(cu.MemcpyHtoDAsync(s.d_hidden, s.h_out, kHiddenBytes, g.st));
        }
        rec();
        ++ops;
    }
    (void)l;
    return ops;
}

static void chain_test(Sim& s, int n_lp, Chain k) {
    Gpu& g = *s.g;
    const int L = 21;
    int ops_per_layer = 0;
    std::vector<std::vector<double>> per_op(3);
    std::vector<double> with_ev, without_ev;
    for (int rep = 0; rep < 14; ++rep) {
        int ev_i = 0;
        CK(cu.EventRecord(g.ev[ev_i++], g.st));
        for (int l = 0; l < L; ++l) ops_per_layer = chain_ops(s, k, l, true, &ev_i);
        drain_or_die(g, 200000, "chain");
        if (rep < 4) continue;
        for (int e = 1; e < ev_i; ++e) {
            float ms = 0;
            CK(cu.EventElapsedTime(&ms, g.ev[e - 1], g.ev[e]));
            per_op[(e - 1) % ops_per_layer].push_back(ms * 1e3);
        }
        float ms = 0;
        CK(cu.EventElapsedTime(&ms, g.ev[0], g.ev[ev_i - 1]));
        with_ev.push_back(ms * 1e3 / L);
    }
    for (int rep = 0; rep < 14; ++rep) {
        int ev_i = 0;
        CK(cu.EventRecord(g.ev[0], g.st));
        for (int l = 0; l < L; ++l) chain_ops(s, k, l, false, &ev_i);
        CK(cu.EventRecord(g.ev[1], g.st));
        drain_or_die(g, 200000, "chain");
        if (rep < 4) continue;
        float ms = 0;
        CK(cu.EventElapsedTime(&ms, g.ev[0], g.ev[1]));
        without_ev.push_back(ms * 1e3 / L);
    }
    // 2 s of the chain with the interrupt counters
    g_pdh.start();
    double t0 = now_us();
    long layers = 0;
    while (now_us() - t0 < 2e6) {
        int ev_i = 0;
        for (int l = 0; l < L; ++l) chain_ops(s, k, l, false, &ev_i);
        drain_or_die(g, 200000, "chain loop");
        layers += L;
    }
    double el = (now_us() - t0) / 1e6;
    Counters c = g_pdh.stop(n_lp);
    std::string names = "[", med = "[", p90 = "[";
    const char* opn[C_N][3] = {{"kernel", "d2h", "h2d"},
                               {"d2h", "h2d", ""},
                               {"kernel", "copy_kernel_down", "copy_kernel_up"},
                               {"kernel", "d2h", ""},
                               {"kernel", "h2d", ""},
                               {"d2h", "d2h", ""},
                               {"h2d", "h2d", ""},
                               {"kernel", "kernel", ""}};
    for (int o = 0; o < ops_per_layer; ++o) {
        names += std::string(o ? "," : "") + "\"" + opn[k][o] + "\"";
        Stats st = stats(per_op[o]);
        med += (o ? "," : "") + num(st.median, 2);
        p90 += (o ? "," : "") + num(st.p90, 2);
    }
    names += "]";
    med += "]";
    p90 += "]";
    std::printf("{\"test\":\"chain\",\"kind\":\"%s\",\"ops\":%s,\"op_us_median\":%s,\"op_us_p90\":%s,"
                "\"per_layer_with_events_us\":%.2f,\"per_layer_without_events_us\":%.2f,"
                "\"loop_layers_per_s\":%.0f,\"interrupts_per_s_all_lps\":%.0f,\"dpcs_per_s_all_lps\":%.0f,%s}\n",
                (kChainName[k] + g_chain_tag).c_str(), names.c_str(), med.c_str(), p90.c_str(),
                stats(with_ev).median, stats(without_ev).median, layers / el, c.ok ? sum(c.v[0]) : -1.0,
                c.ok ? sum(c.v[1]) : -1.0, counters_json(c).c_str());
    std::fflush(stdout);
    s.zero_copy = true;
}

// ======================================================================= Part D: dose-response

// Extra GPU completions at a set rate, from a second stream driven by a thread on LP 6: each
// one is a single stream write that the thread waits for, so each raises about one interrupt.
struct Load {
    std::thread th;
    std::atomic<bool> quit{false};
    std::atomic<long> ops{0};
    std::atomic<bool> failed{false};
    double max_lat = 0, sum_lat = 0;
    void start(Gpu& g, double interval_us) {
        quit = false;
        ops = 0;
        max_lat = sum_lat = 0;
        th = std::thread([this, &g, interval_us] {
            pin(6);
            if (cu.CtxSetCurrent(g.ctx) != 0) {
                failed = true;
                return;
            }
            uint32_t v = *g.load_flag;
            double next = now_us();
            while (!quit.load(std::memory_order_relaxed)) {
                ++v;
                double t0 = now_us();  // from before the submit call, as in Load2 (review M8)
                if (cu.StreamWriteValue32(g.st2, g.dload, v, 0) != 0) {
                    failed = true;
                    return;
                }
                CUresult q = cu.StreamQuery(g.st2);
                if (q != 0 && q != kNotReady) {
                    failed = true;
                    return;
                }
                while ((int32_t)(*g.load_flag - v) < 0)
                    if (now_us() - t0 > 1500000) {
                        failed = true;
                        return;
                    }
                double lat = now_us() - t0;
                max_lat = std::max(max_lat, lat);
                sum_lat += lat;
                ops.fetch_add(1, std::memory_order_relaxed);
                next += interval_us;
                while (now_us() < next) {
                }
                if (now_us() - next > 1000) next = now_us();  // do not bunch up after a stall
            }
        });
    }
    void stop() {
        quit = true;
        if (th.joinable()) th.join();
    }
};

// ---- Part E: round trips in 100 ms slices, with the GPU's clocks and link at each slice's end
static void clock_trace(Gpu& g, const char* cond, int lp, double seconds) {
    pin(lp);
    *g.flag = 0;
    *g.done = 0;
    uint32_t seq = 1;
    double t0 = now_us();
    while (now_us() - t0 < seconds * 1e6) {
        std::vector<double> trips;
        trips.reserve(1 << 16);
        double s0 = now_us();
        while (now_us() - s0 < 100000) {
            for (int i = 0; i < 64; ++i) {
                CK(cu.StreamWaitValue32(g.st, g.ddone, seq + i, 0x0));
                CK(cu.StreamWriteValue32(g.st, g.dflag, seq + i, 0));
            }
            flush(g);
            for (int i = 0; i < 64; ++i, ++seq) {
                double a = now_us();
                *g.done = seq;
                wait_or_die(g.flag, seq, 50000, "clock trace");
                if (i > 0) trips.push_back(now_us() - a);
            }
            drain_or_die(g, 100000, "clock trace");
        }
        unsigned sm = 0, mem = 0, gen = 0;
        int ps = -1;
        if (nv.dev) {
            if (nv.GetClockInfo) nv.GetClockInfo(nv.dev, 1, &sm);
            if (nv.GetClockInfo) nv.GetClockInfo(nv.dev, 2, &mem);
            if (nv.GetPerformanceState) nv.GetPerformanceState(nv.dev, &ps);
            if (nv.GetCurrPcieLinkGeneration) nv.GetCurrPcieLinkGeneration(nv.dev, &gen);
        }
        Stats st = stats(trips);
        std::printf("{\"test\":\"clock_slice\",\"cond\":\"%s\",\"cpu_lp\":%d,\"t_ms\":%.0f,\"trips\":%zu,"
                    "\"median_us\":%.2f,\"p90_us\":%.2f,\"sm_mhz\":%u,\"mem_mhz\":%u,\"pstate\":%d,\"pcie_gen\":%u}\n",
                    cond, lp, (now_us() - t0) / 1000, trips.size(), st.median, st.p90, sm, mem, ps, gen);
    }
    std::fflush(stdout);
    pin(-1);
}

// ---- Part F: does work on one stream hold up a second stream's tiny operations?
static void stream2_test(Sim& s, Gpu& g) {
    const char* conds[] = {"alone", "stream1_holds_a_wait", "stream1_round_trips", "stream1_big_kernels", "alone"};
    for (const char* cond : conds) {
        gpu_warm(s, 300);
        Load load;
        std::string c = cond;
        load.start(g, 0);
        double t0 = now_us();
        long s1_ops = 0;
        pin(2);
        *g.flag = 0;
        *g.done = 0;
        uint32_t seq = 1;
        while (now_us() - t0 < 1.5e6) {
            if (c == "alone") {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            } else if (c == "stream1_holds_a_wait") {
                CK(cu.StreamWaitValue32(g.st, g.ddone, seq, 0x0));
                CK(cu.StreamWriteValue32(g.st, g.dflag, seq, 0));
                flush(g);
                double h0 = now_us();
                while (now_us() - h0 < 300000) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                *g.done = seq;
                wait_or_die(g.flag, seq, 50000, "stream2 hold");
                drain_or_die(g, 100000, "stream2 hold");
                ++seq;
                ++s1_ops;
            } else if (c == "stream1_round_trips") {
                for (int i = 0; i < 64; ++i) {
                    CK(cu.StreamWaitValue32(g.st, g.ddone, seq + i, 0x0));
                    CK(cu.StreamWriteValue32(g.st, g.dflag, seq + i, 0));
                }
                flush(g);
                for (int i = 0; i < 64; ++i, ++seq) {
                    *g.done = seq;
                    wait_or_die(g.flag, seq, 50000, "stream2 rtt");
                }
                drain_or_die(g, 100000, "stream2 rtt");
                s1_ops += 64;
            } else {
                // the main thread waits on host memory (a flag written after the kernel), not in the
                // driver, so it holds no driver lock that stream 2's thread could wait for (review M8)
                unsigned long long n = ((size_t)64 << 20) / 16;
                void* a[] = {&s.d_big, &n, &g.out};
                CK(cu.LaunchKernel(g.f_read, (unsigned)g.sm * 8, 1, 1, 256, 1, 1, 0, g.st, a, nullptr));
                CK(cu.StreamWriteValue32(g.st, g.dflag, seq, 0));
                flush(g);
                wait_or_die(g.flag, seq, 100000, "stream2 big");
                ++seq;
                ++s1_ops;
            }
        }
        double el = (now_us() - t0) / 1e6;
        unsigned mhz = sm_clock();  // the GPU clock as the condition ends (review M9)
        drain_or_die(g, 100000, "stream2 end");
        pin(-1);
        load.stop();
        if (load.failed) fatal(std::string("stream 2 op did not finish in 1.5 s: ") + cond);
        long n = load.ops.load();
        std::printf("{\"test\":\"stream2\",\"cond\":\"%s\",\"stream2_ops_per_s\":%.0f,\"stream2_op_mean_us\":%.1f,"
                    "\"stream2_op_max_us\":%.1f,\"stream1_ops_per_s\":%.0f,\"sm_mhz_end\":%u}\n",
                    cond, n / el, n ? load.sum_lat / n : 0.0, load.max_lat, s1_ops / el, mhz);
        std::fflush(stdout);
    }
}

// ---- Part F2: the same, with the second stream's op as a write or a tiny kernel, and the
// second stream as a normal stream, a highest-priority stream, or a stream in a second context.
struct Peer {
    CUcontext ctx;
    CUstream st;
    CUfunction tiny;
    CUdeviceptr dflag, dscratch;
};
struct Load2 {
    std::thread th;
    std::atomic<bool> quit{false}, failed{false};
    std::atomic<long> ops{0};
    double sum_lat = 0, max_lat = 0;
    void start(const Peer& p, volatile uint32_t* hflag, bool kernel) {
        quit = false;
        ops = 0;
        sum_lat = max_lat = 0;
        th = std::thread([this, p, hflag, kernel] {
            pin(6);
            if (cu.CtxSetCurrent(p.ctx) != 0) {
                failed = true;
                return;
            }
            uint32_t v = *hflag;
            while (!quit.load(std::memory_order_relaxed)) {
                double t0 = now_us();
                CUresult r;
                if (kernel) {
                    void* a[] = {(void*)&p.dscratch};
                    r = cu.LaunchKernel(p.tiny, 1, 1, 1, 32, 1, 1, 0, p.st, a, nullptr);
                    if (r == 0) {
                        CUresult q;
                        while ((q = cu.StreamQuery(p.st)) == kNotReady)
                            if (now_us() - t0 > 1500000) {
                                failed = true;
                                return;
                            }
                        r = q;
                    }
                } else {
                    ++v;
                    r = cu.StreamWriteValue32(p.st, p.dflag, v, 0);
                    if (r == 0) {
                        CUresult q = cu.StreamQuery(p.st);
                        if (q != 0 && q != kNotReady) r = q;
                    }
                    if (r == 0)
                        while ((int32_t)(*hflag - v) < 0)
                            if (now_us() - t0 > 1500000) {
                                failed = true;
                                return;
                            }
                }
                if (r != 0) {
                    failed = true;
                    return;
                }
                double lat = now_us() - t0;
                sum_lat += lat;
                max_lat = std::max(max_lat, lat);
                ops.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    void stop() {
        quit = true;
        if (th.joinable()) th.join();
    }
};

static void stream2b_test(Sim& s, Gpu& g, CUdevice dev) {
    // three ways to make the second stream
    Peer same{g.ctx, g.st2, g.f_tiny, g.dload, s.d_hidden};
    Peer high = same;
    int least = 0, greatest = 0;
    bool have_high = cu.StreamCreateWithPriority && cu.CtxGetStreamPriorityRange &&
                     cu.CtxGetStreamPriorityRange(&least, &greatest) == 0 &&
                     cu.StreamCreateWithPriority(&high.st, 1, greatest) == 0;
    Peer other{};
    bool have_other = false;
    if (cu.CtxCreate && cu.ModuleLoadDataOpt && cu.CtxCreate(&other.ctx, 0, dev) == 0) {
        CUmodule m2;
        CK(cu.ModuleLoadDataOpt(&m2, kKernelsPtx));
        CK(cu.ModuleGetFunction(&other.tiny, m2, "tiny_kernel"));
        CK(cu.StreamCreate(&other.st, 1));
        CK(cu.MemAlloc(&other.dscratch, 256));
        CK(cu.MemHostGetDevicePointer(&other.dflag, (void*)g.load_flag, 0));
        have_other = true;
        CK(cu.CtxSetCurrent(g.ctx));
    }
    std::printf("{\"test\":\"stream2b_setup\",\"priority_range\":[%d,%d],\"have_high\":%s,\"have_second_context\":%s}\n",
                least, greatest, have_high ? "true" : "false", have_other ? "true" : "false");
    struct Setup {
        const char* name;
        const Peer* p;
        bool ok;
    };
    const Setup setups[] = {{"same_context", &same, true}, {"same_context_high_priority", &high, have_high},
                            {"second_context", &other, have_other}};
    const char* s1conds[] = {"alone", "stream1_holds_a_wait", "stream1_big_kernels"};
    for (auto& su : setups) {
        if (!su.ok) continue;
        for (int kernel = 0; kernel < 2; ++kernel)
            for (const char* cond : s1conds) {
                gpu_warm(s, 200);
                std::string c = cond;
                Load2 load;
                load.start(*su.p, g.load_flag, kernel == 1);
                double t0 = now_us();
                long s1_ops = 0;
                pin(2);
                *g.flag = 0;
                *g.done = 0;
                uint32_t seq = 1;
                while (now_us() - t0 < 1.2e6) {
                    if (c == "alone") {
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    } else if (c == "stream1_holds_a_wait") {
                        CK(cu.StreamWaitValue32(g.st, g.ddone, seq, 0x0));
                        CK(cu.StreamWriteValue32(g.st, g.dflag, seq, 0));
                        flush(g);
                        double h0 = now_us();
                        while (now_us() - h0 < 200000) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                        *g.done = seq;
                        wait_or_die(g.flag, seq, 50000, "stream2b hold");
                        drain_or_die(g, 100000, "stream2b hold");
                        ++seq;
                        ++s1_ops;
                    } else {  // waits on host memory, not in the driver (review M8)
                        unsigned long long n = ((size_t)64 << 20) / 16;
                        void* a[] = {&s.d_big, &n, &g.out};
                        CK(cu.LaunchKernel(g.f_read, (unsigned)g.sm * 8, 1, 1, 256, 1, 1, 0, g.st, a, nullptr));
                        CK(cu.StreamWriteValue32(g.st, g.dflag, seq, 0));
                        flush(g);
                        wait_or_die(g.flag, seq, 100000, "stream2b big");
                        ++seq;
                        ++s1_ops;
                    }
                }
                double el = (now_us() - t0) / 1e6;
                unsigned mhz = sm_clock();  // review M9
                drain_or_die(g, 100000, "stream2b end");
                pin(-1);
                load.stop();
                if (load.failed) fatal(std::string("stream 2 op did not finish: ") + su.name + " " + cond);
                long n = load.ops.load();
                std::printf("{\"test\":\"stream2b\",\"setup\":\"%s\",\"op\":\"%s\",\"cond\":\"%s\","
                            "\"stream2_ops_per_s\":%.0f,\"stream2_op_mean_us\":%.1f,\"stream2_op_max_us\":%.1f,"
                            "\"stream1_ops_per_s\":%.0f,\"sm_mhz_end\":%u}\n",
                            su.name, kernel ? "tiny_kernel" : "write_value", cond, n / el, n ? load.sum_lat / n : 0.0,
                            load.max_lat, s1_ops / el, mhz);
                std::fflush(stdout);
            }
    }
}

static void dose_test(Sim& s, Gpu& g, int n_lp) {
    struct Level {
        const char* name;
        double interval_us;  // < 0: no load
    };
    const Level levels[] = {{"none", -1}, {"10k", 100}, {"20k", 50}, {"40k", 25}, {"max", 0}, {"none", -1}};
    for (auto& lv : levels) {
        Load load;
        double t0 = now_us();
        if (lv.interval_us >= 0) load.start(g, lv.interval_us);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        std::string tag = std::string("_load_") + lv.name;
        lp_window(g, n_lp, ("rtt" + tag).c_str(), 0, 1.5);
        lp_window(g, n_lp, ("rtt" + tag).c_str(), 2, 1.5);
        g_chain_tag = tag;
        pin(2);
        chain_test(s, n_lp, C_COPY_ENGINE);
        chain_test(s, n_lp, C_KERNEL_KERNEL);
        pin(-1);
        g_chain_tag.clear();
        double el = (now_us() - t0) / 1e6;
        load.stop();
        if (load.failed) fatal("load thread failed");
        std::printf("{\"test\":\"load\",\"level\":\"%s\",\"load_ops_per_s\":%.0f}\n", lv.name, load.ops.load() / el);
        std::fflush(stdout);
    }
}

// ======================================================================= main

int main(int argc, char** argv) {
    g_wall_us0 = now_us();
    g_wall0 = std::chrono::system_clock::now();
    bool do_a = true, do_b = true, do_c = true, do_a2 = true, do_d = false, do_e = false, do_f = false;
    std::string cells_arg = "mg,mb,hf,ds,ce", variants_arg = "base,high_priority,six_workers", noise_arg = "0";
    std::string gpu_noise_arg = "0";
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--cells" && i + 1 < argc) cells_arg = argv[++i];
        if (a == "--variants" && i + 1 < argc) variants_arg = argv[++i];
        if (a == "--noise" && i + 1 < argc) noise_arg = argv[++i];
        if (a == "--gpu-noise" && i + 1 < argc) gpu_noise_arg = argv[++i];
        if (a == "--tokens" && i + 1 < argc) kTailTokens = std::max(10, std::atoi(argv[++i]));
        if (a == "--nvml-every" && i + 1 < argc) g_nvml_every = std::max(0, std::atoi(argv[++i]));
        if (a == "--test-stall-ms" && i + 1 < argc) g_test_stall_ms = std::max(0, std::atoi(argv[++i]));
        if (a == "--only-a") do_b = do_c = do_a2 = false;
        if (a == "--only-a2") do_a = do_b = do_c = false;
        if (a == "--only-b") do_a = do_c = do_a2 = false;
        if (a == "--only-c") do_a = do_b = do_a2 = false;
        if (a == "--only-f") {
            do_a = do_b = do_c = do_a2 = false;
            do_f = true;
        }
        if (a == "--only-e") {
            do_a = do_b = do_c = do_a2 = false;
            do_e = true;
        }
        if (a == "--only-d") {
            do_a = do_b = do_c = do_a2 = false;
            do_d = true;
        }
    }
    std::atexit(release_box);
#ifdef _WIN32
    SetConsoleCtrlHandler(on_console, TRUE);
#else
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
#endif
    std::printf("{\"test\":\"system\",\"probe\":\"%s\",\"unix_time\":%lld,\"cpu\":%s,\"logical_processors\":%u,%s}\n",
                kProbeVersion, (long long)std::time(nullptr), jstr(cpu_brand()).c_str(),
                std::thread::hardware_concurrency(), os_json().c_str());
    std::fflush(stdout);
    background_cpu("start", 2.0);
    Topology topo = read_topology();
    int n_lp = (int)std::thread::hardware_concurrency();
    const Core* core0 = nullptr;
    for (auto& c : topo.cores)
        if (std::find(c.lps.begin(), c.lps.end(), 0) != c.lps.end()) core0 = &c;
    if (topo.cores.size() < 8 || !core0 || n_lp < 8) {
        std::printf("{\"test\":\"done\",\"error\":\"needs 8+ cores and a readable topology\"}\n");
        return 0;
    }
    if (!load_driver() || !cu.StreamWaitValue32 || !cu.LaunchHostFunc || !cu.StreamBeginCapture) {
        std::printf("{\"test\":\"done\",\"error\":\"driver lacks a needed call\"}\n");
        return 0;
    }
    CK(cu.Init(0));
    CUdevice dev;
    CK(cu.DeviceGet(&dev, 0));
    load_nvml(dev);
    g_pdh.init();
    Gpu g{};
    cu.DeviceGetAttribute(&g.sm, 16, dev);
    CUcontext ctx;
    CK(cu.PrimaryCtxRetain(&ctx, dev));
    CK(cu.CtxSetCurrent(ctx));
    g.ctx = ctx;
    CUmodule mod;
    CK(cu.ModuleLoadData(&mod, kKernelsPtx));
    CK(cu.ModuleGetFunction(&g.f_read, mod, "gpu_read_kernel"));
    CK(cu.ModuleGetFunction(&g.f_tiny, mod, "tiny_kernel"));
    CK(cu.ModuleGetFunction(&g.f_copy, mod, "copy_kernel"));
    CK(cu.ModuleGetFunction(&g.f_tiny_stamp, mod, "tiny_stamp_kernel"));
    CK(cu.ModuleGetFunction(&g.f_copy_stamp, mod, "copy_stamp_kernel"));
    CK(cu.ModuleGetFunction(&g.f_stamp, mod, "stamp_kernel"));
    CK(cu.ModuleGetFunction(&g.f_copy_stamp_end, mod, "copy_stamp_end_kernel"));
    CK(cu.ModuleGetFunction(&g.f_copy_signal, mod, "copy_signal_kernel"));
    CK(cu.ModuleGetFunction(&g.f_wait_copy, mod, "wait_copy_kernel"));
    CK(cu.ModuleGetFunction(&g.f_signal, mod, "signal_kernel"));
    CK(cu.ModuleGetFunction(&g.f_read_signal, mod, "read_signal_kernel"));
    CK(cu.ModuleGetFunction(&g.f_cal, mod, "cal_kernel"));
    CK(cu.MemAlloc(&g.counter, 4));
    CK(cu.MemsetD8(g.counter, 0, 4));
    CK(cu.EventCreate(&g.ev_side, 0x2));  // CU_EVENT_DISABLE_TIMING
    CK(cu.StreamCreate(&g.st, 1));
    for (auto& e : g.ev) CK(cu.EventCreate(&e, 0));
    CK(cu.MemAlloc(&g.out, 4));
    g_gpu = &g;
    std::printf("{\"test\":\"gpu_info\",\"sm\":%d,\"counters\":%s}\n", g.sm, g_pdh.ok ? "true" : "false");

    void* box = nullptr;
    CK(cu.MemHostAlloc(&box, 4096, 0x01 | 0x02));
    g.flag = static_cast<volatile uint32_t*>(box);
    g.done = static_cast<volatile uint32_t*>(box) + 16;
    g_done_box = g.done;
    CUdeviceptr dbox;
    CK(cu.MemHostGetDevicePointer(&dbox, box, 0));
    g.dflag = dbox;
    g.ddone = dbox + 64;
    g.load_flag = static_cast<volatile uint32_t*>(box) + 32;
    *g.load_flag = 0;
    g.dload = dbox + 128;
    g.timed_out = static_cast<volatile uint32_t*>(box) + 48;
    *g.timed_out = 0;
    g.dtimed_out = dbox + 192;
    CK(cu.StreamCreate(&g.st2, 1));

    Sim s;
    s.g = &g;
    s.big_bytes = (size_t)1 << 30;
    CK(cu.MemAlloc(&s.d_big, s.big_bytes));
    CK(cu.MemsetD8(s.d_big, 1, s.big_bytes));
    CK(cu.MemAlloc(&s.d_hidden, kHiddenBytes));
    void* hin = nullptr;
    void* hout = nullptr;
    void* hst = nullptr;
    CK(cu.MemHostAlloc(&hin, kHiddenBytes, 0x01 | 0x02));
    CK(cu.MemHostAlloc(&hout, kHiddenBytes, 0x01 | 0x02));
    CK(cu.MemHostAlloc(&hst, 4096, 0x01 | 0x02));
    s.h_in = static_cast<float*>(hin);
    s.h_out = static_cast<float*>(hout);
    s.gst = static_cast<volatile uint64_t*>(hst);
    CK(cu.MemHostGetDevicePointer(&s.dh_in, hin, 0));
    CK(cu.MemHostGetDevicePointer(&s.dh_out, hout, 0));
    CK(cu.MemHostGetDevicePointer(&s.dgst, hst, 0));
    void* hcal = nullptr;
    CK(cu.MemHostAlloc(&hcal, 4096, 0x01 | 0x02));
    s.cal = static_cast<volatile uint64_t*>(hcal);
    CK(cu.MemHostGetDevicePointer(&s.dcal, hcal, 0));
    for (int l = 0; l < kLayers; ++l) s.cb[l] = {&s, l};

    calibrate_cycles();
    std::printf("{\"test\":\"cycles\",\"thread_cycles_per_us\":%.2f,\"min_of_5\":%.2f,\"max_of_5\":%.2f}\n",
                g_cyc_per_us, g_cyc_min, g_cyc_max);
    gpu_warm(s, 2000);
    gpu_state("warm");

    if (do_a) {
        lp_window(g, n_lp, "idle", -2, 2.0);
        const int lps[] = {0, 1, 2, 4, 13, 0, 3};
        for (int lp : lps) lp_window(g, n_lp, "rtt", lp, 2.0);
        lp_window(g, n_lp, "idle", -2, 2.0);
        gpu_state("after_lp0");
    }
    if (do_a2) {
        const char* conds[] = {"idle", "hold_one_wait", "query_spin", "write_values",
                               "write_values_flagwait", "write_1_flagwait", "tiny_kernels",
                               "tiny_kernels_flagwait", "copy_engine_copies", "long_kernels", "rtt",
                               "rtt_slow_release", "idle"};
        for (const char* c : conds) {
            gpu_warm(s, 300);
            a2_window(g, s.d_big, s.d_hidden, s.h_out, n_lp, c, 1.6);
        }
        gpu_state("after_a2");
    }
    if (do_e) {  // Part E only
        gpu_warm(s, 1000);
        clock_trace(g, "after_warm_up", 2, 5.0);
        std::this_thread::sleep_for(std::chrono::seconds(4));  // let the GPU drop to idle clocks
        gpu_state("idle_before_trace");
        clock_trace(g, "from_idle", 2, 5.0);
        gpu_warm(s, 1000);
        clock_trace(g, "after_warm_up_lp0", 0, 3.0);
        gpu_state("after_e");
    }
    if (do_f) {  // Part F: F1 (write ops, same context), then F2 (three kinds of second stream)
        stream2_test(s, g);
        stream2b_test(s, g, dev);
        gpu_state("after_f");
    }
    if (do_d) {
        dose_test(s, g, n_lp);
        gpu_state("after_dose");
    }
    if (do_c) {
        int main_lp = topo.spread[0];
        pin(main_lp);
        gpu_warm(s, 300);
        for (int k = 0; k < C_N; ++k) chain_test(s, n_lp, (Chain)k);
        pin(-1);
        gpu_state("after_chains");
    }
    if (do_b) {
        const size_t ram_bytes = (size_t)1 << 30;
        void* ram = std::malloc(ram_bytes + 64);
        auto* ram_al = reinterpret_cast<void*>(((uintptr_t)ram + 63) & ~(uintptr_t)63);
        fill_random(ram_al, ram_bytes, 0x2545f4914f6cdd1dull);
        int main_lp = topo.spread[0];
        std::vector<int> workers;
        for (auto& c : topo.cores)
            if (&c != core0 && c.lps[0] != main_lp) workers.push_back(c.lps[0]);
        struct Variant {
            const char* name;
            bool high;
            int n_workers;
            bool confine;  // the driver's host_func callback thread kept off our threads' LPs
            int cb_ideal;  // >= 0: the callback thread's ideal LP is set to this
        };
        const Variant all_vars[] = {{"base", false, (int)workers.size(), false, -1},
                                    {"high_priority", true, (int)workers.size(), false, -1},
                                    {"six_workers", false, 6, false, -1},
                                    {"confine_callback", false, (int)workers.size(), true, -1},
                                    // the cause test: put the callback's ideal LP on a worker's LP (14),
                                    // on a worker's SMT sibling (15), or on the main thread's sibling (3)
                                    {"callback_ideal_14", false, (int)workers.size(), false, 14},
                                    {"callback_ideal_15", false, (int)workers.size(), false, 15},
                                    {"callback_ideal_3", false, (int)workers.size(), false, 3},
                                    // does high priority protect the workers from the callback placed on
                                    // a worker's LP? (results check: never tried before)
                                    {"high_priority_callback_ideal_14", true, (int)workers.size(), false, 14},
                                    {"high_priority_callback_ideal_15", true, (int)workers.size(), false, 15}};
        auto split = [](const std::string& t) {
            std::vector<std::string> o;
            size_t a = 0;
            for (;;) {
                size_t b = t.find(',', a);
                o.push_back(t.substr(a, b == std::string::npos ? std::string::npos : b - a));
                if (b == std::string::npos) return o;
                a = b + 1;
            }
        };
        std::vector<std::string> cells = split(cells_arg);
        // a changed callback thread stays changed for the rest of the process: run such a variant alone
        if ((variants_arg.find("confine_callback") != std::string::npos ||
             variants_arg.find("callback_ideal_") != std::string::npos) &&
            variants_arg.find(',') != std::string::npos)
            fatal("run --variants confine_callback or callback_ideal_N on its own");
        for (const std::string& vn : split(variants_arg)) {
            const Variant* vp = nullptr;
            for (auto& v : all_vars)
                if (vn == v.name) vp = &v;
            if (!vp) fatal("unknown variant " + vn);
            const Variant& v = *vp;
            std::vector<int> w(workers.begin(), workers.begin() + std::min<size_t>(v.n_workers, workers.size()));
            std::printf("{\"test\":\"variant\",\"name\":\"%s\",\"main_lp\":%d,\"high_priority\":%s,\"worker_lps\":%s}\n",
                        v.name, main_lp, v.high ? "true" : "false",
                        arr(std::vector<double>(w.begin(), w.end()), 0).c_str());
            std::fflush(stdout);
            s.confine_mask = 0;
            s.cb_ideal = v.cb_ideal;
            if (v.cb_ideal >= n_lp) fatal("callback ideal LP out of range");
            if (v.confine) {  // every LP except core 0's, the main thread's and the workers'
                for (int lp = 0; lp < n_lp && lp < 64; ++lp) {
                    bool ours = lp == main_lp || std::find(w.begin(), w.end(), lp) != w.end() ||
                                std::find(core0->lps.begin(), core0->lps.end(), lp) != core0->lps.end();
                    if (!ours) s.confine_mask |= (uint64_t)1 << lp;
                }
                std::printf("{\"test\":\"confine\",\"callback_lps_mask\":\"0x%llx\"}\n",
                            (unsigned long long)s.confine_mask);
                if (!s.confine_mask) fatal("no LP left for the callback thread");
            }
            Pool pool;
            pool.start(w, ram_al, ram_bytes, v.high);
            s.pool = &pool;
            pin(main_lp);
#ifdef _WIN32
            if (v.high) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#endif
            for (const std::string& gns : split(gpu_noise_arg))
            for (const std::string& ns : split(noise_arg)) {
                int nn = std::atoi(ns.c_str());
                int gn = std::atoi(gns.c_str());
                Noise noise;
                noise.heavy = !ns.empty() && ns.back() == 'h';
                noise.start(nn);
                if (nn && !noise.heavy) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));  // the threads have made their timers
                    if (noise.no_hr_timer) fatal("light noise has no high-resolution timer");
                }
                GpuNoise gnoise;
                gnoise.start(dev, gn, g.sm);
                double nt0 = now_us();
                std::string vname = std::string(v.name) + (nn ? "+noise" + ns : "") + (gn ? "+gpu" + gns : "");
                for (const std::string& c0 : cells) {
                    // E15d: a trailing "s" on a mechanism's code means side by side (kgs, fgs, mgs, dss)
                    s.side = c0.size() == 3 && c0.back() == 's';
                    std::string c = s.side ? c0.substr(0, 2) : c0;
                    if (s.side && c != "kg" && c != "fg" && c != "mg" && c != "ds" && c != "km" && c != "fm" && c != "mb")
                        fatal("no side-by-side cell " + c0);
                    if (c == "km") tail_cell(s, n_lp, vname, KMAILBOX, true);
                    else if (c == "kg") tail_cell(s, n_lp, vname, KMAILBOX_GRAPH, true);
                    else if (c == "fm") tail_cell(s, n_lp, vname, FUSED, true);
                    else if (c == "fg") tail_cell(s, n_lp, vname, FUSED_GRAPH, true);
                    else if (c == "mg") tail_cell(s, n_lp, vname, MAILBOX_GRAPH, true);
                    else if (c == "mb") tail_cell(s, n_lp, vname, MAILBOX, true);
                    else if (c == "hf") tail_cell(s, n_lp, vname, HOST_FUNC, true);
                    else if (c == "ds") tail_cell(s, n_lp, vname, DRIVER_SYNC, true);
                    else if (c == "ce") tail_cell(s, n_lp, vname, DRIVER_SYNC, false);
                    else if (c == "idle") std::this_thread::sleep_for(std::chrono::seconds(3));
                    else if (c == "bigk") gpu_warm(s, 3000);  // back-to-back 64 MiB reads, like decoding
                    else fatal("unknown cell " + c);
                    s.side = false;
                    if (gnoise.failed) fatal("gpu noise failed during cell " + c);  // fix check n1
                }
                noise.stop();
                gnoise.stop();
                if (gnoise.failed) fatal("gpu noise failed");
                if (nn && !noise.heavy && noise.no_hr_timer) fatal("light noise had no high-resolution timer");
                long fr = gnoise.frames.load();
                std::printf("{\"test\":\"noise\",\"variant\":\"%s\",\"threads\":%d,\"wakes_per_s\":%.0f,"
                            "\"gpu_frames_per_s\":%.1f,\"gpu_frame_mean_us\":%.0f,\"gpu_frame_max_us\":%.0f}\n",
                            vname.c_str(), nn, noise.wakes.load() / ((now_us() - nt0) / 1e6),
                            fr / ((now_us() - nt0) / 1e6), fr ? gnoise.sum_frame_us / fr : 0.0, gnoise.max_frame_us);
                std::fflush(stdout);
            }
#ifdef _WIN32
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
#endif
            pin(-1);
            pool.stop();
        }
        std::free(ram);
        gpu_state("after_tails");
    }
    background_cpu("end", 1.0);
    if (g_test_stall_ms > 0)  // it fires at layer 2 of the 11th timed token of the first cell that has one
        std::printf("{\"test\":\"note\",\"warning\":\"--test-stall-ms did not fire (no cell ran 11 timed tokens)\"}\n");
    std::printf("{\"test\":\"done\",\"sink\":%llu}\n", (unsigned long long)g_sink.load());
    return 0;
}

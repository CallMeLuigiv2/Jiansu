// E15c-diag (k-1): who is woken for each GPU completion? No model is loaded.
//
// Seen in a-1, a2-2 and c-2 (never looked at until now): per-operation GPU work puts about one
// interrupt per operation on LP 0, together with all the DPCs, and in some kinds of work a second
// stream of interrupts on ONE other LP (LP 3, 10 or 11; up to 32,634/s), with no DPCs there.
// Hypothesis: the DPC on LP 0 wakes a thread for each completion, and waking a thread on another
// LP costs an inter-processor interrupt there. Which thread? (a) Windows' GPU scheduler (System
// process; with HAGS off it sends queued work to the GPU from the CPU); (b) a CUDA driver thread
// in our own process; (c) neither (the second interrupts are something else).
// Test: every thread on the PC is read from the system's process list (NtQuerySystemInformation,
// the source Task Manager uses) before and after each 2 s window, keyed by process id, thread id
// and creation time, and the context switches and CPU time are subtracted per thread; meanwhile one
// kind of GPU work runs from a thread pinned to LP 4. Plus the module each of our own threads
// started in. A thread woken once per operation shows about one context switch per operation.
// (who-wakes-1 used Windows' per-thread PDH counters; their instance names, "process#k/index",
// are renumbered while a window runs, so PDH subtracted one thread's count from another's and
// printed impossible values, e.g. 1,426% CPU for one thread. Those rows were not used.)
// Privacy: other programs' names are never printed: only Windows' own processes by name, this
// probe as "probe", and everything else as "other".
//
// Safety: every wait has a deadline below the Windows 2 s GPU timeout; exit, Ctrl-C and any
// failure release the stream wait and stop the polling kernel.

#include <algorithm>
#include <map>
#include <string>
#include <tuple>
#include <ctime>
#ifdef _WIN32
#include <pdh.h>
#include <tlhelp32.h>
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
    std::_Exit(3);
}

#ifdef _WIN32
// ---- counters: per-LP interrupts and DPCs, and every thread on the PC
struct Pdh {
    typedef LONG(WINAPI* OpenQ)(LPCWSTR, DWORD_PTR, PDH_HQUERY*);
    typedef LONG(WINAPI* AddC)(PDH_HQUERY, LPCWSTR, DWORD_PTR, PDH_HCOUNTER*);
    typedef LONG(WINAPI* Collect)(PDH_HQUERY);
    typedef LONG(WINAPI* GetArr)(PDH_HCOUNTER, DWORD, LPDWORD, LPDWORD, PPDH_FMT_COUNTERVALUE_ITEM_W);
    Collect collect = nullptr;
    GetArr get = nullptr;
    PDH_HQUERY q = nullptr;
    enum { P_INT, P_DPC, N };
    PDH_HCOUNTER c[N] = {};
    bool ok = false;
    void init() {
        HMODULE h = LoadLibraryA("pdh.dll");
        if (!h) return;
        auto open = (OpenQ)(void*)GetProcAddress(h, "PdhOpenQueryW");
        auto add = (AddC)(void*)GetProcAddress(h, "PdhAddEnglishCounterW");
        collect = (Collect)(void*)GetProcAddress(h, "PdhCollectQueryData");
        get = (GetArr)(void*)GetProcAddress(h, "PdhGetFormattedCounterArrayW");
        if (!open || !add || !collect || !get || open(nullptr, 0, &q) != 0) return;
        const wchar_t* paths[N] = {L"\\Processor(*)\\Interrupts/sec", L"\\Processor(*)\\DPCs Queued/sec"};
        for (int i = 0; i < N; ++i)
            if (add(q, paths[i], 0, &c[i]) != 0) return;
        ok = true;
    }
    // instance name -> value (processor instances "0".."23" and "_Total" are unique)
    std::map<std::wstring, double> arr(int i) {
        std::map<std::wstring, double> out;
        DWORD size = 0, count = 0;
        LONG r = get(c[i], PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &count, nullptr);
        if (r != (LONG)0x800007D2 || !size) return out;  // PDH_MORE_DATA
        std::vector<BYTE> buf(size);
        auto* it = reinterpret_cast<PPDH_FMT_COUNTERVALUE_ITEM_W>(buf.data());
        if (get(c[i], PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &count, it) != 0) return out;
        std::map<std::wstring, int> seen;
        for (DWORD k = 0; k < count; ++k) {
            if (it[k].FmtValue.CStatus != 0) continue;
            std::wstring n = it[k].szName;
            int rep = seen[n]++;
            if (rep) n += L"#" + std::to_wstring(rep);
            out[n] = it[k].FmtValue.doubleValue;
        }
        return out;
    }
};
static Pdh g_pdh;

// privacy: only Windows' own processes by name, this probe as "probe", everything else "other"
static std::string category(const std::wstring& image, DWORD pid) {
    if (pid == GetCurrentProcessId()) return "probe";
    if (pid == 4) return "System";
    std::wstring p = image;
    if (p.size() > 4 && _wcsicmp(p.c_str() + p.size() - 4, L".exe") == 0) p.resize(p.size() - 4);
    static const wchar_t* windows[] = {L"dwm", L"csrss", L"svchost", L"audiodg", L"explorer", L"Registry",
                                       L"lsass", L"services", L"wininit", L"winlogon", L"smss",
                                       L"Memory Compression", L"fontdrvhost", L"conhost", L"NVDisplay.Container"};
    for (auto* w : windows)
        if (_wcsicmp(p.c_str(), w) == 0) return std::string(p.begin(), p.end());
    return "other";
}

// ---- every thread on the PC from the system's process list (no admin needed)
struct ThreadRow {
    std::wstring image;
    DWORD pid = 0, tid = 0;
    uint32_t cs = 0;               // context switches since the thread started
    long long cpu100ns = 0;        // kernel + user time
    int prio = 0, base = 0;        // current and base priority
    uint32_t state = 0, wait = 0;  // thread state, wait reason
};
typedef std::tuple<DWORD, DWORD, long long> ThreadKey;  // pid, tid, creation time
static std::map<ThreadKey, ThreadRow> snap_threads() {
    typedef LONG(NTAPI * NtQSI)(int, PVOID, ULONG, PULONG);
    static auto nqsi = (NtQSI)(void*)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQuerySystemInformation");
    if (!nqsi) die("NtQuerySystemInformation missing");
    static std::vector<unsigned char> buf(4 << 20);
    ULONG need = 0;
    LONG r;
    while ((r = nqsi(5 /* SystemProcessInformation */, buf.data(), (ULONG)buf.size(), &need)) == (LONG)0xC0000004)
        buf.resize(std::max<size_t>(buf.size() * 2, (size_t)need + (1 << 20)));
    if (r != 0) die("process list");
    // x64 layout: a process entry is 0x100 bytes, then NumberOfThreads entries of 0x50 bytes each;
    // checked below: every thread's own process id must match its entry's, and this thread must be found
    std::map<ThreadKey, ThreadRow> out;
    bool found_self = false;
    size_t off = 0;
    for (;;) {
        const unsigned char* e = buf.data() + off;
        uint32_t next = *(const uint32_t*)(e + 0x00), nthreads = *(const uint32_t*)(e + 0x04);
        uint16_t name_len = *(const uint16_t*)(e + 0x38);
        const wchar_t* name_ptr = *(const wchar_t* const*)(e + 0x40);
        DWORD pid = (DWORD)(uintptr_t) * (void* const*)(e + 0x50);
        std::wstring image = name_ptr && name_len ? std::wstring(name_ptr, name_len / 2) : (pid ? L"System" : L"Idle");
        for (uint32_t i = 0; i < nthreads; ++i) {
            const unsigned char* t = e + 0x100 + (size_t)i * 0x50;
            ThreadRow row;
            row.image = image;
            row.pid = (DWORD)(uintptr_t) * (void* const*)(t + 0x28);
            row.tid = (DWORD)(uintptr_t) * (void* const*)(t + 0x30);
            if (row.pid != pid) die("process list layout (thread's process id)");
            row.cpu100ns = *(const long long*)(t + 0x00) + *(const long long*)(t + 0x08);
            long long created = *(const long long*)(t + 0x10);
            row.prio = *(const int32_t*)(t + 0x38);
            row.base = *(const int32_t*)(t + 0x3C);
            row.cs = *(const uint32_t*)(t + 0x40);
            row.state = *(const uint32_t*)(t + 0x44);
            row.wait = *(const uint32_t*)(t + 0x48);
            if (pid == GetCurrentProcessId() && row.tid == GetCurrentThreadId()) found_self = true;
            out[ThreadKey(pid, row.tid, created)] = row;
        }
        if (!next) break;
        off += next;
    }
    if (!found_self) die("process list layout (own thread not found)");
    return out;
}

// privacy: a module name is printed only if it is this probe, the NVIDIA driver's, or Windows' own;
// anything else (e.g. a DLL another program injects into every process) is printed as "other"
static std::string safe_module(const std::string& m) {
    std::string l = m;
    for (auto& c : l) c = (char)tolower((unsigned char)c);
    if (l == "who_wakes.exe") return m;
    if (l.rfind("nvcuda", 0) == 0) return m;
    static const char* windows[] = {"ntdll.dll", "kernel32.dll", "kernelbase.dll", "ucrtbase.dll", "msvcrt.dll",
                                    "combase.dll", "rpcrt4.dll", "user32.dll", "win32u.dll", "gdi32.dll",
                                    "advapi32.dll", "sechost.dll", "pdh.dll", "?", "(no module)"};
    for (auto* w : windows)
        if (l == w) return m;
    return "other";
}

// the module a thread of this process started in (e.g. the CUDA driver's DLL)
static std::map<DWORD, std::string> own_thread_modules() {
    std::map<DWORD, std::string> out;
    typedef LONG(NTAPI * NtQIT)(HANDLE, int, PVOID, ULONG, PULONG);
    auto nqit = (NtQIT)(void*)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryInformationThread");
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE || !nqit) return out;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != GetCurrentProcessId()) continue;
        HANDLE h = OpenThread(THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
        std::string mod = "?";
        if (h) {
            void* start = nullptr;
            if (nqit(h, 9 /* ThreadQuerySetWin32StartAddress */, &start, sizeof(start), nullptr) == 0 && start) {
                HMODULE m = nullptr;
                char name[MAX_PATH] = {};
                if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       (LPCSTR)start, &m) &&
                    GetModuleFileNameA(m, name, MAX_PATH)) {
                    std::string s = name;
                    mod = safe_module(s.substr(s.find_last_of("\\/") + 1));
                } else {
                    mod = "(no module)";
                }
            }
            CloseHandle(h);
        }
        out[te.th32ThreadID] = mod;
    }
    CloseHandle(snap);
    return out;
}
#endif

int main() {
    std::atexit(release_all);
#ifdef _WIN32
    SetConsoleCtrlHandler(on_console, TRUE);
#endif
    std::printf("{\"test\":\"system\",\"probe\":\"who-wakes-3\",\"unix_time\":%lld,\"cpu\":%s,%s}\n",
                (long long)std::time(nullptr), jstr(cpu_brand()).c_str(), os_json().c_str());
#ifndef _WIN32
    std::printf("{\"test\":\"done\",\"error\":\"Windows only\"}\n");
    return 0;
#else
    if (!load_driver() || !cu.StreamWaitValue32) {
        std::printf("{\"test\":\"done\",\"error\":\"driver lacks a needed call\"}\n");
        return 0;
    }
    g_pdh.init();
    if (!g_pdh.ok) {
        std::printf("{\"test\":\"done\",\"error\":\"thread counters not readable\"}\n");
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
    CUfunction f_tiny, f_poll, f_read;
    CK(cu.ModuleGetFunction(&f_tiny, mod, "tiny_kernel"));
    CK(cu.ModuleGetFunction(&f_poll, mod, "poll_kernel"));
    CK(cu.ModuleGetFunction(&f_read, mod, "gpu_read_kernel"));
    CUstream st;
    CK(cu.StreamCreate(&st, 1));
    CUevent ev;
    CK(cu.EventCreate(&ev, 0x2));  // timing off
    void* box = nullptr;
    CK(cu.MemHostAlloc(&box, 4096, 0x01 | 0x02));
    g_box = static_cast<volatile uint32_t*>(box);
    CUdeviceptr d;
    CK(cu.MemHostGetDevicePointer(&d, box, 0));
    CUdeviceptr dflag = d, ddone = d + 64, dstop = d + 128, dtrips = d + 192;
    CUdeviceptr scratch, big, out;
    CK(cu.MemAlloc(&scratch, 8192));
    CK(cu.MemAlloc(&big, (size_t)64 << 20));
    CK(cu.MemAlloc(&out, 4));
    void* hbuf = nullptr;
    CK(cu.MemHostAlloc(&hbuf, 8192, 0x01 | 0x02));
    int sm = 46;
    cu.DeviceGetAttribute(&sm, 16, dev);

    auto drain = [&](const char* where) {
        double t0 = now_us();
        CUresult q;
        while ((q = cu.StreamQuery(st)) == kNotReady)
            if (now_us() - t0 > 1e6) die(where);
        if (q != 0) die(where);
    };
    auto flush = [&] {
        CUresult q = cu.StreamQuery(st);
        if (q != 0 && q != kNotReady) die("flush");
    };
    auto wait_flag = [&](uint32_t v, const char* where) {
        double t0 = now_us();
        while ((int32_t)(g_box[0] - v) < 0)
            if (now_us() - t0 > 100000) die(where);
    };
    auto warm = [&](double ms) {
        unsigned long long n = ((size_t)64 << 20) / 16;
        void* a[] = {&big, &n, &out};
        double t0 = now_us();
        while (now_us() - t0 < ms * 1000) {
            CK(cu.LaunchKernel(f_read, (unsigned)sm * 8, 1, 1, 256, 1, 1, 0, st, a, nullptr));
            drain("warm");
        }
    };

    // one window: 2 s of one kind of work from LP 4, counters around it
    auto window = [&](const char* kind) {
        std::string k = kind;
        warm(300);
        if (!pin_to(4)) die("pin");
        g_box[0] = 0;
        g_box[16] = 0;
        g_box[32] = 0;
        uint32_t seq = 1;
        long ops = 0, subs = 0;
        auto before = snap_threads();
        g_pdh.collect(g_pdh.q);
        double t0 = now_us();
        while (now_us() - t0 < 2e6) {
            if (k == "idle") {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            } else if (k == "round_trips") {  // stream wait + stream write, 64 queued at a time
                for (int i = 0; i < 64; ++i) {
                    CK(cu.StreamWaitValue32(st, ddone, seq + i, 0x0));
                    CK(cu.StreamWriteValue32(st, dflag, seq + i, 0));
                }
                flush();
                ++subs;
                for (int i = 0; i < 64; ++i, ++seq) {
                    g_box[16] = seq;
                    wait_flag(seq, "round trip");
                    ++ops;
                }
                drain("rtt batch");
            } else if (k == "write_each_submitted") {  // one write per hand-over, wait for it
                CK(cu.StreamWriteValue32(st, dflag, seq, 0));
                flush();
                wait_flag(seq++, "write");
                ++ops;
                ++subs;
            } else if (k == "kernel_each_submitted") {  // one tiny kernel + flag per hand-over
                void* a[] = {&scratch};
                CK(cu.LaunchKernel(f_tiny, 1, 1, 1, 32, 1, 1, 0, st, a, nullptr));
                CK(cu.StreamWriteValue32(st, dflag, seq, 0));
                flush();
                wait_flag(seq++, "kernel");
                ops += 2;
                ++subs;
            } else if (k == "kernels_64_batched" || k == "kernels_64_batched_events") {
                void* a[] = {&scratch};
                for (int i = 0; i < 64; ++i) {
                    CK(cu.LaunchKernel(f_tiny, 1, 1, 1, 32, 1, 1, 0, st, a, nullptr));
                    if (k == "kernels_64_batched_events") CK(cu.EventRecord(ev, st));
                }
                CK(cu.StreamWriteValue32(st, dflag, seq, 0));
                flush();
                wait_flag(seq++, "kernel batch");
                ops += k == "kernels_64_batched_events" ? 129 : 65;  // 64 kernels (+ 64 events) + 1 write
                ++subs;
            } else if (k == "copies_64_batched_d2h_h2d") {  // engine switch at every op
                for (int i = 0; i < 32; ++i) {
                    CK(cu.MemcpyDtoHAsync(hbuf, scratch, 8192, st));
                    CK(cu.MemcpyHtoDAsync(scratch, hbuf, 8192, st));
                }
                CK(cu.StreamWriteValue32(st, dflag, seq, 0));
                flush();
                wait_flag(seq++, "copy batch");
                ops += 65;
                ++subs;
            } else if (k == "copies_64_batched_d2h_only") {  // one engine
                for (int i = 0; i < 64; ++i) CK(cu.MemcpyDtoHAsync(hbuf, scratch, 8192, st));
                CK(cu.StreamWriteValue32(st, dflag, seq, 0));
                flush();
                wait_flag(seq++, "copy batch");
                ops += 65;
                ++subs;
            } else if (k == "poll_kernel_trips") {  // round trips with no queue operation at all
                g_box[32] = 0;
                unsigned first = 1;
                void* ap[] = {&ddone, &dflag, &dstop, &first, &dtrips};
                g_box[16] = 0;
                g_box[0] = 0;
                CK(cu.LaunchKernel(f_poll, 1, 1, 1, 32, 1, 1, 0, st, ap, nullptr));
                flush();
                ++subs;
                double r0 = now_us();
                for (uint32_t i = 0; now_us() - r0 < 300000; ++i) {
                    g_box[16] = 1 + i;
                    double w0 = now_us();
                    while ((int32_t)(g_box[0] - (1 + i)) < 0)
                        if (now_us() - w0 > 200000) die("poll kernel stopped answering");
                    ++ops;
                }
                g_box[32] = 1;
                drain("poll end");
            }
        }
        double el = (now_us() - t0) / 1e6;
        drain("window end");
        if (g_pdh.collect(g_pdh.q) != 0) die("counters");
        auto after = snap_threads();
        pin_to(-1);
        auto ints = g_pdh.arr(Pdh::P_INT), dpcs = g_pdh.arr(Pdh::P_DPC);
        std::string li = "{", ld = "{";
        for (auto& kv : ints)
            if (kv.first != L"_Total") li += (li.size() > 1 ? ",\"" : "\"") + std::string(kv.first.begin(), kv.first.end()) + "\":" + num(kv.second, 0);
        for (auto& kv : dpcs)
            if (kv.first != L"_Total") ld += (ld.size() > 1 ? ",\"" : "\"") + std::string(kv.first.begin(), kv.first.end()) + "\":" + num(kv.second, 0);
        li += "}";
        ld += "}";
        // per thread: context switches and CPU time during the window (a thread that started in the
        // window counts from 0; one that ended in it is not seen)
        struct D {
            ThreadRow r;
            double cs_s, cpu_pct;
            bool fresh;
        };
        std::vector<D> ds;
        for (auto& kv : after) {
            if (std::get<0>(kv.first) == 0) continue;  // Idle's per-LP threads
            auto b = before.find(kv.first);
            uint32_t c0 = b == before.end() ? 0 : b->second.cs;
            long long u0 = b == before.end() ? 0 : b->second.cpu100ns;
            ds.push_back({kv.second, (double)(uint32_t)(kv.second.cs - c0) / el, (kv.second.cpu100ns - u0) / 1e5 / el,
                          b == before.end()});
        }
        std::sort(ds.begin(), ds.end(), [](const D& a, const D& b) { return a.cs_s > b.cs_s; });
        auto mods = own_thread_modules();
        auto row = [&](const D& x) {
            std::string cat = category(x.r.image, x.r.pid);
            std::string m = cat == "probe" ? (mods.count(x.r.tid) ? mods[x.r.tid] : "?") : "";
            return std::string("{\"process\":\"") + cat + "\",\"thread_id\":" + std::to_string(x.r.tid) +
                   (m.empty() ? "" : ",\"start_module\":" + jstr(m)) + ",\"cs_per_s\":" + num(x.cs_s, 0) +
                   ",\"cs_per_op\":" + num(ops ? x.cs_s / (ops / el) : 0, 3) +
                   ",\"cs_per_submission\":" + num(subs ? x.cs_s / (subs / el) : 0, 3) +
                   ",\"cpu_pct\":" + num(x.cpu_pct, 1) + ",\"priority\":" + std::to_string(x.r.prio) +
                   ",\"priority_base\":" + std::to_string(x.r.base) +
                   ",\"wait_reason_at_end\":" + std::to_string(x.r.wait) +
                   (x.fresh ? ",\"started_in_window\":true" : "") + "}";
        };
        std::string th = "[";
        for (size_t i = 0; i < ds.size() && i < 10; ++i) th += std::string(i ? "," : "") + row(ds[i]);
        th += "]";
        std::string own = "[";  // all of this probe's threads, whatever their rate
        for (auto& x : ds)
            if (x.r.pid == GetCurrentProcessId()) own += std::string(own.size() > 1 ? "," : "") + row(x);
        own += "]";
        double all_cs = 0;
        for (auto& x : ds) all_cs += x.cs_s;
        std::printf("{\"test\":\"who_wakes\",\"kind\":\"%s\",\"cpu_lp\":4,\"seconds\":%.2f,\"ops_per_s\":%.0f,"
                    "\"submissions_per_s\":%.0f,\"interrupts_per_s\":%s,\"dpcs_per_s\":%s,\"top_threads\":%s,"
                    "\"probe_threads\":%s,\"all_threads_cs_per_s\":%.0f}\n",
                    kind, el, ops / el, subs / el, li.c_str(), ld.c_str(), th.c_str(), own.c_str(), all_cs);
        std::fflush(stdout);
    };
    warm(1500);
    const char* kinds[] = {"idle", "round_trips", "write_each_submitted", "kernel_each_submitted",
                           "kernels_64_batched", "kernels_64_batched_events", "copies_64_batched_d2h_only",
                           "copies_64_batched_d2h_h2d", "poll_kernel_trips", "write_each_submitted", "idle"};
    for (const char* k : kinds) window(k);
    std::printf("{\"test\":\"done\"}\n");
    return 0;
#endif
}

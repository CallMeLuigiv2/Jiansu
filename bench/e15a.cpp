// E15a: what this PC's RAM, GPU memory and PCIe link really do.
//
// One program, no model. Prints one JSON object per line (JSON Lines) on stdout.
// Units: GB/s means 1e9 bytes per second; times are microseconds (us).
// Percentiles are nearest-rank: with 21 trials, p10 is the 3rd smallest value.
//
// The GPU part talks to the NVIDIA driver directly (nvcuda.dll / libcuda.so),
// loaded at run time, and its kernels are PTX built into this file
// (bench/kernels_ptx.h). So the probe needs only the driver: no CUDA toolkit,
// no particular C++ compiler on the user's PC.
//
// Lines, in order:
//   system          CPU, OS, RAM modules and speed, GPU scheduling mode, power plan
//   background_cpu  how busy the PC is while the probe only sleeps (start and end)
//   gpu_state       GPU power state, clocks, load, temperature, PCIe link, at each stage
//   topology        which logical processors share a core and an L3 cache
//   ram_read        AVX2 reads of a 1 GiB buffer: one core at a time, then N threads
//                   (one per core, alternating L3 groups), all logical processors,
//                   and N threads inside one L3 group
//   gpu_info        GPU name, memory, bus width, clocks, driver
//   gpu_read        a kernel reading a 1 GiB buffer in GPU memory
//   gpu_d2d         the driver's GPU-to-GPU copy (counts read + write)
//   pcie_copy       one host<->GPU copy, pinned and pageable, 8 KiB to 256 MiB, timed two
//                   ways: "wall" = from the call until the CPU knows it finished;
//                   "gpu" = the copy on the GPU's own clock (excludes host-side work)
//   contention      RAM reads by the CPU and pinned host-to-GPU copies, alone and at
//                   the same time: both draw on the same RAM
//   handoff         8 KiB up, a tiny kernel, 8 KiB down, then wait: one layer's hand-off
//   launch_and_wait one empty kernel, then wait for it
//   launch_throughput how fast the CPU can submit empty kernels back to back
//
// Wait modes: "spin" = cuStreamSynchronize on the default context (the CPU busy-waits);
// "blocking" = an event made with CU_EVENT_BLOCKING_SYNC (the CPU thread sleeps).

#include <immintrin.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#include <pthread.h>
#include <sched.h>
#include <sys/utsname.h>
#endif
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#else
#include <cpuid.h>
#endif

#include "kernels_ptx.h"

static const char* kProbeVersion = "e15a-2";

// ======================================================================= helpers

using Clock = std::chrono::steady_clock;
static const Clock::time_point g_epoch = Clock::now();
static double now_us() {
    return std::chrono::duration<double, std::micro>(Clock::now() - g_epoch).count();
}

struct Stats {
    double median, min, max, p10, p90;
};
static Stats stats(std::vector<double> v) {
    if (v.empty()) return {0, 0, 0, 0, 0};
    std::sort(v.begin(), v.end());
    auto at = [&](double q) { return v[(size_t)(q * (v.size() - 1) + 0.5)]; };
    return {at(0.5), v.front(), v.back(), at(0.1), at(0.9)};
}
static void emit(const char* test, const std::string& params, const char* unit, const Stats& s,
                 size_t n, const std::string& extra = "") {
    std::printf(
        "{\"test\":\"%s\",%s,\"unit\":\"%s\",\"median\":%.4f,\"min\":%.4f,\"max\":%.4f,"
        "\"p10\":%.4f,\"p90\":%.4f,\"trials\":%zu%s%s}\n",
        test, params.c_str(), unit, s.median, s.min, s.max, s.p10, s.p90, n,
        extra.empty() ? "" : ",", extra.c_str());
    std::fflush(stdout);
}
static std::string jstr(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') {
            o += '\\';
            o += (char)c;
        } else if (c < 0x20) {
            char b[8];
            std::snprintf(b, sizeof(b), "\\u%04x", c);
            o += b;
        } else {
            o += (char)c;
        }
    }
    return o + "\"";
}
static std::string num(double v, int prec = 2) {
    char b[64];
    std::snprintf(b, sizeof(b), "%.*f", prec, v);
    return b;
}
// Real weights look random to the memory system; a constant fill can behave differently.
static void fill_random(void* p, size_t bytes, uint64_t seed) {
    auto* q = static_cast<uint64_t*>(p);
    uint64_t x = seed | 1;
    for (size_t i = 0; i < bytes / 8; ++i) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        q[i] = x;
    }
}
static void* big_alloc(size_t bytes) {
#ifdef _WIN32
    return _aligned_malloc(bytes, 4096);
#else
    return std::aligned_alloc(4096, bytes);
#endif
}
static void big_free(void* p) {
#ifdef _WIN32
    _aligned_free(p);
#else
    std::free(p);
#endif
}

// ======================================================================= the PC

static void cpuid(unsigned leaf, unsigned r[4]) {
#if defined(_MSC_VER) && !defined(__clang__)
    int x[4];
    __cpuid(x, (int)leaf);
    for (int i = 0; i < 4; ++i) r[i] = (unsigned)x[i];
#else
    __get_cpuid(leaf, &r[0], &r[1], &r[2], &r[3]);
#endif
}
static std::string cpu_brand() {
    unsigned r[12] = {0};
    for (unsigned i = 0; i < 3; ++i) cpuid(0x80000002u + i, r + 4 * i);
    std::string s(reinterpret_cast<char*>(r), 48);
    s = s.c_str();
    while (!s.empty() && s.back() == ' ') s.pop_back();
    while (!s.empty() && s.front() == ' ') s.erase(s.begin());
    return s;
}
static bool has_avx2() {
#if defined(__GNUC__) || defined(__clang__)
    __builtin_cpu_init();
    return __builtin_cpu_supports("avx2");
#else
    return false;  // MSVC build: add an xgetbv check before trusting AVX2
#endif
}

#ifdef _WIN32
static std::string wide_to_utf8(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    return s;
}
#endif

// RAM modules from the firmware's SMBIOS table (type 17 = one memory device). Only
// generic fields: size, type, speeds, width and slot names. No serial or part numbers.
static std::string dram_json() {
#ifdef _WIN32
    UINT size = GetSystemFirmwareTable('RSMB', 0, nullptr, 0);
    if (!size) return "\"dram_error\":\"no SMBIOS table\"";
    std::vector<uint8_t> raw(size);
    if (GetSystemFirmwareTable('RSMB', 0, raw.data(), size) != size)
        return "\"dram_error\":\"SMBIOS read failed\"";
    uint32_t len;
    std::memcpy(&len, raw.data() + 4, 4);
    const uint8_t* t = raw.data() + 8;
    const uint8_t* end = t + std::min<size_t>(len, size - 8);
    int populated = 0, width = 0, mtype = 0;
    uint64_t total_mb = 0;
    std::vector<int> rated, configured;
    std::vector<std::string> banks, slots;
    while (t + 4 <= end) {
        uint8_t type = t[0], flen = t[1];
        if (flen < 4 || t + flen > end) break;
        std::vector<std::string> strs;
        const uint8_t* s = t + flen;
        while (s < end && *s) {
            size_t n = strnlen(reinterpret_cast<const char*>(s), (size_t)(end - s));
            strs.emplace_back(reinterpret_cast<const char*>(s), n);
            s += n + 1;
        }
        const uint8_t* next = strs.empty() ? t + flen + 2 : s + 1;
        auto w16 = [&](int off) { return off + 2 <= flen ? (int)(t[off] | (t[off + 1] << 8)) : 0; };
        auto w32 = [&](int off) {
            uint32_t v = 0;
            if (off + 4 <= flen) std::memcpy(&v, t + off, 4);
            return v;
        };
        auto str = [&](int off) -> std::string {
            if (off >= flen) return "";
            int i = t[off];
            return (i >= 1 && i <= (int)strs.size()) ? strs[i - 1] : "";
        };
        if (type == 17) {
            int sz = w16(0x0C);
            if (sz != 0 && sz != 0xFFFF) {
                uint64_t mb = sz == 0x7FFF ? w32(0x1C)
                              : (sz & 0x8000) ? (uint64_t)(sz & 0x7FFF) / 1024
                                              : (uint64_t)sz;
                ++populated;
                total_mb += mb;
                width = w16(0x0A);
                if (flen > 0x12) mtype = t[0x12];
                rated.push_back(w16(0x15));
                configured.push_back(w16(0x20));
                slots.push_back(str(0x10));
                banks.push_back(str(0x11));
            }
        }
        if (type == 127) break;
        t = next;
    }
    const char* tname = mtype == 0x18 ? "DDR3" : mtype == 0x1A ? "DDR4" : mtype == 0x1E ? "LPDDR4"
                        : mtype == 0x22 ? "DDR5" : mtype == 0x23 ? "LPDDR5" : "other";
    auto list = [](const std::vector<int>& v) {
        std::string o = "[";
        for (size_t i = 0; i < v.size(); ++i) o += (i ? "," : "") + std::to_string(v[i]);
        return o + "]";
    };
    auto slist = [](const std::vector<std::string>& v) {
        std::string o = "[";
        for (size_t i = 0; i < v.size(); ++i) o += (i ? "," : "") + jstr(v[i]);
        return o + "]";
    };
    std::set<std::string> distinct(banks.begin(), banks.end());
    int channels = (int)distinct.size();
    int mts = configured.empty() ? 0 : *std::min_element(configured.begin(), configured.end());
    // Peak = channels x bytes per transfer x transfers per second. The channel count is a
    // GUESS from the bank names in the firmware table; check it against the board manual.
    double peak = channels * (width / 8.0) * mts / 1000.0;
    return "\"dram_modules\":" + std::to_string(populated) +
           ",\"dram_total_mib\":" + std::to_string(total_mb) + ",\"dram_type\":\"" + tname +
           "\",\"dram_rated_mts\":" + list(rated) + ",\"dram_configured_mts\":" + list(configured) +
           ",\"dram_data_width_bits\":" + std::to_string(width) + ",\"dram_slots\":" + slist(slots) +
           ",\"dram_banks\":" + slist(banks) + ",\"dram_channels_guess\":" +
           std::to_string(channels) + ",\"dram_peak_gbs_guess\":" + num(peak, 1);
#else
    return "\"dram_error\":\"not read on this OS yet\"";
#endif
}

static void system_line() {
    std::string os, hags = "null", plan = "\"?\"";
#ifdef _WIN32
    typedef LONG(WINAPI * RtlGetVersionFn)(OSVERSIONINFOW*);
    OSVERSIONINFOW vi{};
    vi.dwOSVersionInfoSize = sizeof(vi);
    auto rgv = (RtlGetVersionFn)(void*)GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlGetVersion");
    if (rgv) rgv(&vi);
    os = "Windows " + std::to_string(vi.dwMajorVersion) + "." + std::to_string(vi.dwMinorVersion) +
         " build " + std::to_string(vi.dwBuildNumber);
    HKEY k;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers", 0,
                      KEY_READ, &k) == ERROR_SUCCESS) {
        DWORD v = 0, sz = sizeof(v);
        if (RegQueryValueExA(k, "HwSchMode", nullptr, nullptr, (LPBYTE)&v, &sz) == ERROR_SUCCESS)
            hags = std::to_string(v);
        RegCloseKey(k);
    }
    typedef DWORD(WINAPI * GasFn)(HKEY, GUID**);
    typedef DWORD(WINAPI * RfnFn)(HKEY, const GUID*, const GUID*, const GUID*, UCHAR*, DWORD*);
    if (HMODULE pp = LoadLibraryA("powrprof.dll")) {
        auto gas = (GasFn)(void*)GetProcAddress(pp, "PowerGetActiveScheme");
        auto rfn = (RfnFn)(void*)GetProcAddress(pp, "PowerReadFriendlyName");
        GUID* g = nullptr;
        if (gas && rfn && gas(nullptr, &g) == 0 && g) {
            DWORD sz = 0;
            rfn(nullptr, g, nullptr, nullptr, nullptr, &sz);
            std::vector<UCHAR> b(sz + 2, 0);
            if (rfn(nullptr, g, nullptr, nullptr, b.data(), &sz) == 0)
                plan = jstr(wide_to_utf8(reinterpret_cast<wchar_t*>(b.data())));
            LocalFree(g);
        }
    }
#else
    utsname u{};
    uname(&u);
    os = std::string(u.sysname) + " " + u.release;
#endif
    std::printf(
        "{\"test\":\"system\",\"probe\":\"%s\",\"cpu\":%s,\"logical_processors\":%u,\"avx2\":%s,"
        "\"os\":%s,\"hags_hwschmode\":%s,\"power_plan\":%s,%s}\n",
        kProbeVersion, jstr(cpu_brand()).c_str(), std::thread::hardware_concurrency(),
        has_avx2() ? "true" : "false", jstr(os).c_str(), hags.c_str(), plan.c_str(),
        dram_json().c_str());
    std::fflush(stdout);
}

// How busy the whole PC is while the probe only sleeps: the background load.
static void background_cpu(const char* when, double seconds) {
#ifdef _WIN32
    FILETIME i0, k0, u0, i1, k1, u1;
    auto v = [](FILETIME f) { return ((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime; };
    GetSystemTimes(&i0, &k0, &u0);
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    GetSystemTimes(&i1, &k1, &u1);
    double idle = (double)(v(i1) - v(i0));
    double total = (double)(v(k1) - v(k0) + v(u1) - v(u0));  // kernel time includes idle
    std::printf("{\"test\":\"background_cpu\",\"when\":\"%s\",\"seconds\":%.1f,\"busy_pct\":%.2f}\n",
                when, seconds, total > 0 ? 100.0 * (1.0 - idle / total) : -1.0);
#else
    (void)seconds;
    std::printf("{\"test\":\"background_cpu\",\"when\":\"%s\",\"error\":\"not measured on this OS yet\"}\n",
                when);
#endif
    std::fflush(stdout);
}

// ======================================================================= topology

struct Core {
    std::vector<int> lps;  // logical processors of this core (SMT siblings)
    int l3 = 0;            // which L3 cache it uses
};
static std::vector<Core> g_cores;
static std::vector<std::vector<int>> g_by_l3;  // first LP of each core, per L3 group
static std::vector<int> g_spread;              // one LP per core, alternating L3 groups

static void read_topology() {
#ifdef _WIN32
    // Known limit: only processor group 0 (the first 64 logical processors) is used.
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationAll, nullptr, &len);
    std::vector<char> buf(len);
    auto* base = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data());
    if (GetLogicalProcessorInformationEx(RelationAll, base, &len)) {
        std::vector<KAFFINITY> l3masks;
        for (char* p = buf.data(); p < buf.data() + len;) {
            auto* e = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(p);
            if (e->Relationship == RelationProcessorCore && e->Processor.GroupMask[0].Group == 0) {
                Core c;
                KAFFINITY m = e->Processor.GroupMask[0].Mask;
                for (int i = 0; i < 64; ++i)
                    if (m & ((KAFFINITY)1 << i)) c.lps.push_back(i);
                g_cores.push_back(c);
            } else if (e->Relationship == RelationCache && e->Cache.Level == 3 &&
                       e->Cache.GroupMask.Group == 0) {
                l3masks.push_back(e->Cache.GroupMask.Mask);
            }
            p += e->Size;
        }
        for (auto& c : g_cores)
            for (size_t k = 0; k < l3masks.size(); ++k)
                if (l3masks[k] & ((KAFFINITY)1 << c.lps[0])) c.l3 = (int)k;
    }
#else
    // Known limit: Linux topology not read yet; every logical CPU counts as a core.
    unsigned n = std::thread::hardware_concurrency();
    for (unsigned i = 0; i < n; ++i) g_cores.push_back({{(int)i}, 0});
#endif
    int n_l3 = 1;
    for (auto& c : g_cores) n_l3 = std::max(n_l3, c.l3 + 1);
    g_by_l3.assign(n_l3, {});
    for (auto& c : g_cores) g_by_l3[c.l3].push_back(c.lps[0]);
    // Logical processor 0 takes most interrupts and system work: put its core last.
    for (auto& g : g_by_l3) {
        auto it = std::find(g.begin(), g.end(), 0);
        if (it != g.end()) std::rotate(it, it + 1, g.end());
    }
    for (size_t i = 0;; ++i) {
        bool any = false;
        for (auto& g : g_by_l3)
            if (i < g.size()) g_spread.push_back(g[i]), any = true;
        if (!any) break;
    }
    std::string topo = "{\"test\":\"topology\",\"cores\":" + std::to_string(g_cores.size()) +
                       ",\"l3_groups\":[";
    for (size_t g = 0; g < g_by_l3.size(); ++g) {
        topo += g ? ",[" : "[";
        for (size_t i = 0; i < g_by_l3[g].size(); ++i)
            topo += (i ? "," : "") + std::to_string(g_by_l3[g][i]);
        topo += "]";
    }
    topo += "],\"smt_siblings\":[";
    for (size_t i = 0; i < g_cores.size(); ++i) {
        topo += i ? ",[" : "[";
        for (size_t j = 0; j < g_cores[i].lps.size(); ++j)
            topo += (j ? "," : "") + std::to_string(g_cores[i].lps[j]);
        topo += "]";
    }
    std::printf("%s]}\n", topo.c_str());
    std::fflush(stdout);
}

// lp < 0: let the thread run anywhere again.
static void pin_to(int lp) {
#ifdef _WIN32
    DWORD_PTR mask;
    if (lp >= 0) {
        mask = (DWORD_PTR)1 << lp;
    } else {
        DWORD_PTR sys;
        GetProcessAffinityMask(GetCurrentProcess(), &mask, &sys);
    }
    SetThreadAffinityMask(GetCurrentThread(), mask);
#else
    cpu_set_t s;
    CPU_ZERO(&s);
    if (lp >= 0) {
        CPU_SET(lp, &s);
    } else {
        for (unsigned i = 0; i < std::thread::hardware_concurrency(); ++i) CPU_SET(i, &s);
    }
    pthread_setaffinity_np(pthread_self(), sizeof(s), &s);
#endif
}

// A logical processor on a core that none of `used` touch, or -1 if every core is busy.
static int free_lp(const std::vector<int>& used, const std::vector<int>& also_used = {}) {
    for (auto& c : g_cores) {
        bool taken = false;
        for (int lp : c.lps)
            if (std::count(used.begin(), used.end(), lp) || std::count(also_used.begin(), also_used.end(), lp))
                taken = true;
        if (!taken && c.lps[0] != 0) return c.lps[0];
    }
    return -1;
}

// ======================================================================= RAM

__attribute__((target("avx2"))) static uint64_t read_avx2(const __m256i* p, size_t n_vec) {
    __m256i a0 = _mm256_setzero_si256(), a1 = a0, a2 = a0, a3 = a0;
    for (size_t i = 0; i + 4 <= n_vec; i += 4) {
        a0 = _mm256_add_epi64(a0, _mm256_load_si256(p + i));
        a1 = _mm256_add_epi64(a1, _mm256_load_si256(p + i + 1));
        a2 = _mm256_add_epi64(a2, _mm256_load_si256(p + i + 2));
        a3 = _mm256_add_epi64(a3, _mm256_load_si256(p + i + 3));
    }
    __m256i s = _mm256_add_epi64(_mm256_add_epi64(a0, a1), _mm256_add_epi64(a2, a3));
    alignas(32) uint64_t o[4];
    _mm256_store_si256(reinterpret_cast<__m256i*>(o), s);
    return o[0] + o[1] + o[2] + o[3];
}

static std::atomic<uint64_t> g_sink{0};
static __m256i* g_ram = nullptr;
static const size_t kRamBytes = (size_t)1 << 30;  // 1 GiB, far larger than any L3

// One timed pass: each worker reads its slice once and stamps its own start and end.
// Rate = all bytes / (latest end - earliest start). The main thread does not spin while
// the workers run: it waits in join(). skew_us = latest start - earliest start.
static double ram_pass(const std::vector<int>& lps, double* skew_us) {
    const int n = (int)lps.size();
    const size_t n_vec = kRamBytes / 32;
    const size_t per = (n_vec / n) & ~(size_t)3;
    std::vector<double> start(n), end(n);
    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    std::vector<std::thread> th;
    for (int t = 0; t < n; ++t) {
        th.emplace_back([&, t] {
            pin_to(lps[t]);
            ready.fetch_add(1);
            while (!go.load(std::memory_order_acquire)) _mm_pause();
            start[t] = now_us();
            uint64_t s = read_avx2(g_ram + per * t, per);
            end[t] = now_us();
            g_sink.fetch_add(s, std::memory_order_relaxed);
        });
    }
    while (ready.load() < n) std::this_thread::yield();
    go.store(true, std::memory_order_release);
    for (auto& x : th) x.join();
    double t0 = *std::min_element(start.begin(), start.end());
    double t1 = *std::max_element(end.begin(), end.end());
    if (skew_us) *skew_us = *std::max_element(start.begin(), start.end()) - t0;
    return (double)(per * n * 32) / ((t1 - t0) * 1e-6) / 1e9;
}

// Runs one row: a warm-up pass, then `passes` timed passes. Returns the per-pass GB/s.
// main_lp: where the main thread waits; -2 = any core not under test.
static std::vector<double> ram_row(const std::vector<int>& lps, int passes, double* skew_median,
                                   int main_lp = -2) {
    pin_to(main_lp == -2 ? free_lp(lps) : main_lp);  // keep it off the cores under test
    std::vector<double> v, skew;
    double sk;
    ram_pass(lps, &sk);
    for (int i = 0; i < passes; ++i) {
        v.push_back(ram_pass(lps, &sk));
        skew.push_back(sk);
    }
    pin_to(-1);
    if (skew_median) *skew_median = stats(skew).median;
    return v;
}

static std::string lp_list(const std::vector<int>& lps) {
    std::string s = "[";
    for (size_t i = 0; i < lps.size(); ++i) s += (i ? "," : "") + std::to_string(lps[i]);
    return s + "]";
}

static void ram_tests() {
    const int passes = 21;
    auto run = [&](const std::string& place, const std::vector<int>& lps, int n_passes) {
        double sk;
        auto v = ram_row(lps, n_passes, &sk);
        emit("ram_read",
             "\"placement\":\"" + place + "\",\"threads\":" + std::to_string(lps.size()) +
                 ",\"lps\":" + lp_list(lps),
             "GB/s", stats(v), v.size(), "\"start_skew_us\":" + num(sk));
    };
    // One core at a time: shows whether some cores are slower (busy, or farther away).
    for (auto& c : g_cores) run("one_core", {c.lps[0]}, 11);
    for (int n : {1, 2, 3, 4, 6, 8, 10, 12, 16})
        if (n <= (int)g_spread.size())
            run("spread_one_per_core", std::vector<int>(g_spread.begin(), g_spread.begin() + n),
                passes);
    std::vector<int> all = g_spread;
    for (auto& c : g_cores)
        for (size_t j = 1; j < c.lps.size(); ++j) all.push_back(c.lps[j]);
    if (all.size() > g_spread.size()) run("all_logical", all, passes);
    if (g_by_l3.size() > 1)
        for (size_t g = 0; g < g_by_l3.size(); ++g)
            for (size_t n = 1; n <= g_by_l3[g].size(); ++n)
                run("one_l3_group_" + std::to_string(g),
                    std::vector<int>(g_by_l3[g].begin(), g_by_l3[g].begin() + n), passes);
}

// ======================================================================= CUDA driver API

typedef int CUresult;
typedef int CUdevice;
typedef struct CUctx_st* CUcontext;
typedef struct CUmod_st* CUmodule;
typedef struct CUfunc_st* CUfunction;
typedef struct CUstream_st* CUstream;
typedef struct CUevent_st* CUevent;
typedef unsigned long long CUdeviceptr;

struct Cu {
    CUresult (*Init)(unsigned);
    CUresult (*DriverGetVersion)(int*);
    CUresult (*DeviceGet)(CUdevice*, int);
    CUresult (*DeviceGetName)(char*, int, CUdevice);
    CUresult (*DeviceGetAttribute)(int*, int, CUdevice);
    CUresult (*DeviceTotalMem)(size_t*, CUdevice);
    CUresult (*PrimaryCtxRetain)(CUcontext*, CUdevice);
    CUresult (*CtxSetCurrent)(CUcontext);
    CUresult (*MemGetInfo)(size_t*, size_t*);
    CUresult (*ModuleLoadData)(CUmodule*, const void*);
    CUresult (*ModuleGetFunction)(CUfunction*, CUmodule, const char*);
    CUresult (*MemAlloc)(CUdeviceptr*, size_t);
    CUresult (*MemFree)(CUdeviceptr);
    CUresult (*MemAllocHost)(void**, size_t);
    CUresult (*MemFreeHost)(void*);
    CUresult (*MemcpyHtoDAsync)(CUdeviceptr, const void*, size_t, CUstream);
    CUresult (*MemcpyDtoHAsync)(void*, CUdeviceptr, size_t, CUstream);
    CUresult (*MemcpyDtoDAsync)(CUdeviceptr, CUdeviceptr, size_t, CUstream);
    CUresult (*StreamCreate)(CUstream*, unsigned);
    CUresult (*StreamDestroy)(CUstream);
    CUresult (*StreamSynchronize)(CUstream);
    CUresult (*EventCreate)(CUevent*, unsigned);
    CUresult (*EventRecord)(CUevent, CUstream);
    CUresult (*EventSynchronize)(CUevent);
    CUresult (*EventElapsedTime)(float*, CUevent, CUevent);
    CUresult (*LaunchKernel)(CUfunction, unsigned, unsigned, unsigned, unsigned, unsigned,
                             unsigned, unsigned, CUstream, void**, void**);
    CUresult (*GetErrorString)(CUresult, const char**);
};
static Cu cu;

static void* sym(void* lib, const char* name) {
#ifdef _WIN32
    return (void*)GetProcAddress((HMODULE)lib, name);
#else
    return dlsym(lib, name);
#endif
}
static void* need(void* lib, const char* a, const char* b = nullptr) {
    void* f = sym(lib, a);
    if (!f && b) f = sym(lib, b);
    if (!f) {
        std::fprintf(stderr, "driver has no %s\n", a);
        std::exit(3);
    }
    return f;
}

static bool load_driver() {
#ifdef _WIN32
    void* lib = (void*)LoadLibraryA("nvcuda.dll");
#else
    void* lib = dlopen("libcuda.so.1", RTLD_NOW);
#endif
    if (!lib) return false;
#define SYM(field, ...) *(void**)&cu.field = need(lib, __VA_ARGS__)
    SYM(Init, "cuInit");
    SYM(DriverGetVersion, "cuDriverGetVersion");
    SYM(DeviceGet, "cuDeviceGet");
    SYM(DeviceGetName, "cuDeviceGetName");
    SYM(DeviceGetAttribute, "cuDeviceGetAttribute");
    SYM(DeviceTotalMem, "cuDeviceTotalMem_v2");
    SYM(PrimaryCtxRetain, "cuDevicePrimaryCtxRetain");
    SYM(CtxSetCurrent, "cuCtxSetCurrent");
    SYM(MemGetInfo, "cuMemGetInfo_v2");
    SYM(ModuleLoadData, "cuModuleLoadData");
    SYM(ModuleGetFunction, "cuModuleGetFunction");
    SYM(MemAlloc, "cuMemAlloc_v2");
    SYM(MemFree, "cuMemFree_v2");
    SYM(MemAllocHost, "cuMemAllocHost_v2");
    SYM(MemFreeHost, "cuMemFreeHost");
    SYM(MemcpyHtoDAsync, "cuMemcpyHtoDAsync_v2");
    SYM(MemcpyDtoHAsync, "cuMemcpyDtoHAsync_v2");
    SYM(MemcpyDtoDAsync, "cuMemcpyDtoDAsync_v2");
    SYM(StreamCreate, "cuStreamCreate");
    SYM(StreamDestroy, "cuStreamDestroy_v2", "cuStreamDestroy");
    SYM(StreamSynchronize, "cuStreamSynchronize");
    SYM(EventCreate, "cuEventCreate");
    SYM(EventRecord, "cuEventRecord");
    SYM(EventSynchronize, "cuEventSynchronize");
    SYM(EventElapsedTime, "cuEventElapsedTime_v2", "cuEventElapsedTime");
    SYM(LaunchKernel, "cuLaunchKernel");
    SYM(GetErrorString, "cuGetErrorString");
#undef SYM
    return true;
}

// Known limit: any CUDA error ends the probe (exit code 2) instead of skipping one test.
#define CK(x)                                                                          \
    do {                                                                               \
        CUresult r_ = (x);                                                             \
        if (r_ != 0) {                                                                 \
            const char* s_ = "?";                                                      \
            cu.GetErrorString(r_, &s_);                                                \
            std::fprintf(stderr, "CUDA error %d (%s) at line %d\n", r_, s_, __LINE__); \
            std::exit(2);                                                              \
        }                                                                              \
    } while (0)

static float elapsed_ms(CUevent a, CUevent b) {
    float ms = 0;
    CK(cu.EventSynchronize(b));
    CK(cu.EventElapsedTime(&ms, a, b));
    return ms;
}

// ======================================================================= NVML

// NVML ships with the NVIDIA driver (nvml.dll / libnvidia-ml.so.1). Optional.
typedef struct nvmlDevice_st* nvmlDevice_t;
struct NvmlUtil {
    unsigned gpu, memory;
};
struct Nvml {
    int (*Init)();
    int (*SystemGetDriverVersion)(char*, unsigned);
    int (*GetHandleByIndex)(unsigned, nvmlDevice_t*);
    int (*GetHandleByPciBusId)(const char*, nvmlDevice_t*);
    int (*GetClockInfo)(nvmlDevice_t, int, unsigned*);
    int (*GetMaxClockInfo)(nvmlDevice_t, int, unsigned*);
    int (*GetPerformanceState)(nvmlDevice_t, int*);
    int (*GetUtilizationRates)(nvmlDevice_t, NvmlUtil*);
    int (*GetCurrPcieLinkGeneration)(nvmlDevice_t, unsigned*);
    int (*GetCurrPcieLinkWidth)(nvmlDevice_t, unsigned*);
    int (*GetTemperature)(nvmlDevice_t, int, unsigned*);
    int (*GetPowerUsage)(nvmlDevice_t, unsigned*);
    int (*GetClocksEventReasons)(nvmlDevice_t, unsigned long long*);
    nvmlDevice_t dev = nullptr;
};
static Nvml nv;

// Finds the NVML handle of the same GPU as CUDA device `dev`, by PCI address.
static void load_nvml(CUdevice dev) {
#ifdef _WIN32
    void* lib = (void*)LoadLibraryA("nvml.dll");
    if (!lib) lib = (void*)LoadLibraryA("C:\\Program Files\\NVIDIA Corporation\\NVSMI\\nvml.dll");
#else
    void* lib = dlopen("libnvidia-ml.so.1", RTLD_NOW);
#endif
    if (!lib) return;
    *(void**)&nv.Init = sym(lib, "nvmlInit_v2");
    *(void**)&nv.SystemGetDriverVersion = sym(lib, "nvmlSystemGetDriverVersion");
    *(void**)&nv.GetHandleByIndex = sym(lib, "nvmlDeviceGetHandleByIndex_v2");
    *(void**)&nv.GetHandleByPciBusId = sym(lib, "nvmlDeviceGetHandleByPciBusId_v2");
    *(void**)&nv.GetClockInfo = sym(lib, "nvmlDeviceGetClockInfo");
    *(void**)&nv.GetMaxClockInfo = sym(lib, "nvmlDeviceGetMaxClockInfo");
    *(void**)&nv.GetPerformanceState = sym(lib, "nvmlDeviceGetPerformanceState");
    *(void**)&nv.GetUtilizationRates = sym(lib, "nvmlDeviceGetUtilizationRates");
    *(void**)&nv.GetCurrPcieLinkGeneration = sym(lib, "nvmlDeviceGetCurrPcieLinkGeneration");
    *(void**)&nv.GetCurrPcieLinkWidth = sym(lib, "nvmlDeviceGetCurrPcieLinkWidth");
    *(void**)&nv.GetTemperature = sym(lib, "nvmlDeviceGetTemperature");
    *(void**)&nv.GetPowerUsage = sym(lib, "nvmlDeviceGetPowerUsage");
    *(void**)&nv.GetClocksEventReasons = sym(lib, "nvmlDeviceGetCurrentClocksEventReasons");
    if (!nv.GetClocksEventReasons)
        *(void**)&nv.GetClocksEventReasons = sym(lib, "nvmlDeviceGetCurrentClocksThrottleReasons");
    if (!nv.Init || nv.Init() != 0) return;
    int bus = 0, device = 0, domain = 0;
    cu.DeviceGetAttribute(&bus, 33, dev);     // PCI bus
    cu.DeviceGetAttribute(&device, 34, dev);  // PCI device
    cu.DeviceGetAttribute(&domain, 50, dev);  // PCI domain
    char id[64];
    std::snprintf(id, sizeof(id), "%x:%x:%x.0", domain, bus, device);
    if (!nv.GetHandleByPciBusId || nv.GetHandleByPciBusId(id, &nv.dev) != 0) {
        nv.dev = nullptr;
        if (nv.GetHandleByIndex && nv.GetHandleByIndex(0, &nv.dev) != 0) nv.dev = nullptr;
    }
}

// GPU state right now. An idle card sits in a low power state (P8) with low clocks and
// may run its PCIe link at a slower generation until work arrives.
static void gpu_state(const char* when) {
    if (!nv.dev) {
        std::printf("{\"test\":\"gpu_state\",\"when\":\"%s\",\"error\":\"no NVML\"}\n", when);
        std::fflush(stdout);
        return;
    }
    unsigned sm = 0, mem = 0, gen = 0, width = 0, temp = 0, mw = 0;
    int pstate = -1;
    unsigned long long reasons = 0;
    NvmlUtil u{0, 0};
    if (nv.GetClockInfo) nv.GetClockInfo(nv.dev, 1, &sm);   // SM clock
    if (nv.GetClockInfo) nv.GetClockInfo(nv.dev, 2, &mem);  // memory clock
    if (nv.GetPerformanceState) nv.GetPerformanceState(nv.dev, &pstate);
    if (nv.GetUtilizationRates) nv.GetUtilizationRates(nv.dev, &u);
    if (nv.GetCurrPcieLinkGeneration) nv.GetCurrPcieLinkGeneration(nv.dev, &gen);
    if (nv.GetCurrPcieLinkWidth) nv.GetCurrPcieLinkWidth(nv.dev, &width);
    if (nv.GetTemperature) nv.GetTemperature(nv.dev, 0, &temp);
    if (nv.GetPowerUsage) nv.GetPowerUsage(nv.dev, &mw);
    if (nv.GetClocksEventReasons) nv.GetClocksEventReasons(nv.dev, &reasons);
    std::printf(
        "{\"test\":\"gpu_state\",\"when\":\"%s\",\"pstate\":\"P%d\",\"sm_mhz\":%u,"
        "\"mem_mhz\":%u,\"gpu_util_pct\":%u,\"mem_util_pct\":%u,\"pcie_gen\":%u,"
        "\"pcie_width\":%u,\"temp_c\":%u,\"power_w\":%.1f,\"clock_reasons\":\"0x%llx\"}\n",
        when, pstate, sm, mem, u.gpu, u.memory, gen, width, temp, mw / 1000.0, reasons);
    std::fflush(stdout);
}

// ======================================================================= GPU tests

struct Gpu {
    CUcontext ctx;
    CUstream st;
    CUevent e0, e1, eblk;  // eblk: blocking-sync event, no timing
    CUfunction f_read, f_tiny, f_empty;
    CUdeviceptr d, d2, out;
    void* pinned;
    void* pageable;
    int sm;
};

static void gpu_memory_tests(Gpu& g, size_t bytes) {
    unsigned long long n = bytes / 16;
    void* args[] = {&g.d, &n, &g.out};
    const unsigned blocks = (unsigned)g.sm * 8;
    // Warm-up by time, not by count: an idle card needs a moment of steady work
    // before its clocks reach their working level. 2 seconds of memory reads.
    gpu_state("before_warmup");
    double t0 = now_us();
    while (now_us() - t0 < 2e6) {
        CK(cu.LaunchKernel(g.f_read, blocks, 1, 1, 256, 1, 1, 0, g.st, args, nullptr));
        CK(cu.StreamSynchronize(g.st));
    }
    gpu_state("after_warmup");
    {
        // 5 kernels between the two events, so the launch gap is a small share.
        const int k = 5;
        std::vector<double> v;
        for (int i = 0; i < 30; ++i) {
            CK(cu.EventRecord(g.e0, g.st));
            for (int j = 0; j < k; ++j)
                CK(cu.LaunchKernel(g.f_read, blocks, 1, 1, 256, 1, 1, 0, g.st, args, nullptr));
            CK(cu.EventRecord(g.e1, g.st));
            v.push_back((double)k * bytes / (elapsed_ms(g.e0, g.e1) * 1e-3) / 1e9);
        }
        emit("gpu_read", "\"bytes\":" + std::to_string(bytes) + ",\"kernels_per_trial\":5",
             "GB/s", stats(v), v.size());
    }
    {
        const int k = 3;
        std::vector<double> v;
        for (int i = 0; i < 15; ++i) {
            CK(cu.EventRecord(g.e0, g.st));
            for (int j = 0; j < k; ++j) CK(cu.MemcpyDtoDAsync(g.d2, g.d, bytes, g.st));
            CK(cu.EventRecord(g.e1, g.st));
            v.push_back(2.0 * k * bytes / (elapsed_ms(g.e0, g.e1) * 1e-3) / 1e9);
        }
        emit("gpu_d2d",
             "\"bytes\":" + std::to_string(bytes) +
                 ",\"counts\":\"read+write\",\"how\":\"cuMemcpyDtoDAsync\",\"copies_per_trial\":3",
             "GB/s", stats(v), v.size());
    }
    gpu_state("after_gpu_memory");
}

static void pcie_tests(Gpu& g) {
    const size_t sizes[] = {8 << 10, 64 << 10, 1536 << 10, 12 << 20, 64 << 20, 256 << 20};
    for (size_t sz : sizes) {
        int reps = sz <= (64 << 10) ? 2000 : sz <= (12 << 20) ? 200 : 20;
        for (int pin = 1; pin >= 0; --pin) {
            void* h = pin ? g.pinned : g.pageable;
            for (int dir = 0; dir < 2; ++dir) {
                std::vector<double> wall, gpu;
                for (int i = 0; i < reps + 5; ++i) {
                    double t0 = now_us();
                    CK(cu.EventRecord(g.e0, g.st));
                    if (dir == 0)
                        CK(cu.MemcpyHtoDAsync(g.d, h, sz, g.st));
                    else
                        CK(cu.MemcpyDtoHAsync(h, g.d, sz, g.st));
                    CK(cu.EventRecord(g.e1, g.st));
                    CK(cu.StreamSynchronize(g.st));
                    double w = now_us() - t0;
                    float ms;
                    CK(cu.EventElapsedTime(&ms, g.e0, g.e1));
                    if (i >= 5) {
                        wall.push_back(w);
                        gpu.push_back(ms * 1e3);
                    }
                }
                std::string base = std::string("\"dir\":\"") + (dir ? "d2h" : "h2d") +
                                   "\",\"host\":\"" + (pin ? "pinned" : "pageable") +
                                   "\",\"bytes\":" + std::to_string(sz);
                Stats sw = stats(wall), sg = stats(gpu);
                emit("pcie_copy", base + ",\"clock\":\"wall\",\"wait\":\"spin\"", "us", sw,
                     wall.size(), "\"gbs_at_median\":" + num(sz / (sw.median * 1e-6) / 1e9, 3));
                emit("pcie_copy", base + ",\"clock\":\"gpu\"", "us", sg, gpu.size(),
                     "\"gbs_at_median\":" + num(sz / (sg.median * 1e-6) / 1e9, 3));
            }
        }
    }
    gpu_state("after_pcie");
}

// The CPU reads RAM while pinned copies to the GPU run: both draw on the same RAM, as
// they will in a hybrid engine. Each alone, then both at once.
static void contention_test(Gpu& g) {
    if (!g_ram || g_cores.size() < 4) {
        std::printf("{\"test\":\"contention\",\"error\":\"needs AVX2 and 4+ cores\"}\n");
        return;
    }
    const size_t sz = 12 << 20;  // 12 MiB: one layer's routed experts, roughly
    size_t n_ram = std::min<size_t>(8, g_cores.size() - 2);
    std::vector<int> ram_lps(g_spread.begin(), g_spread.begin() + n_ram);
    int copy_lp = free_lp(ram_lps);
    int main_lp = free_lp(ram_lps, {copy_lp});

    std::atomic<bool> stop{false};
    std::vector<double> ends, durs;
    ends.reserve(1 << 16);
    durs.reserve(1 << 16);
    auto copier = [&] {
        pin_to(copy_lp);
        CK(cu.CtxSetCurrent(g.ctx));
        CUstream s;
        CK(cu.StreamCreate(&s, 1));
        while (!stop.load(std::memory_order_relaxed) && ends.size() < (1 << 16)) {
            double t0 = now_us();
            CK(cu.MemcpyHtoDAsync(g.d, g.pinned, sz, s));
            CK(cu.StreamSynchronize(s));
            double t1 = now_us();
            ends.push_back(t1);
            durs.push_back(t1 - t0);
        }
        CK(cu.StreamDestroy(s));
    };
    auto copy_rates = [&](double from, double to) {
        std::vector<double> r;
        for (size_t i = 0; i < ends.size(); ++i)
            if (ends[i] - durs[i] >= from && ends[i] <= to) r.push_back(sz / (durs[i] * 1e-6) / 1e9);
        return r;
    };
    std::string p = "\"ram_threads\":" + std::to_string(n_ram) + ",\"ram_lps\":" + lp_list(ram_lps) +
                    ",\"copy_lp\":" + std::to_string(copy_lp) + ",\"copy_bytes\":" + std::to_string(sz);

    // Copies alone, 1.5 s.
    {
        pin_to(main_lp);
        std::thread c(copier);
        double t0 = now_us();
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        double t1 = now_us();
        stop = true;
        c.join();
        auto r = copy_rates(t0 + 100e3, t1);
        emit("contention", "\"what\":\"copy_alone\"," + p, "GB/s", stats(r), r.size());
    }
    // RAM reads alone.
    {
        auto v = ram_row(ram_lps, 21, nullptr, main_lp);
        emit("contention", "\"what\":\"ram_alone\"," + p, "GB/s", stats(v), v.size());
    }
    // Both at once.
    {
        stop = false;
        ends.clear();
        durs.clear();
        pin_to(main_lp);
        std::thread c(copier);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        double t0 = now_us();
        auto v = ram_row(ram_lps, 21, nullptr, main_lp);
        double t1 = now_us();
        pin_to(main_lp);
        stop = true;
        c.join();
        auto r = copy_rates(t0, t1);
        emit("contention", "\"what\":\"ram_during_copies\"," + p, "GB/s", stats(v), v.size());
        emit("contention", "\"what\":\"copies_during_ram\"," + p, "GB/s", stats(r), r.size());
    }
    pin_to(-1);
    gpu_state("after_contention");
}

static void latency_tests(Gpu& g) {
    void* args[] = {&g.d};
    for (int blocking = 0; blocking < 2; ++blocking) {
        const char* wait = blocking ? "blocking" : "spin";
        std::vector<double> t;
        for (int i = 0; i < 2100; ++i) {
            double t0 = now_us();
            CK(cu.MemcpyHtoDAsync(g.d, g.pinned, 8 << 10, g.st));
            CK(cu.LaunchKernel(g.f_tiny, 1, 1, 1, 32, 1, 1, 0, g.st, args, nullptr));
            CK(cu.MemcpyDtoHAsync(g.pinned, g.d, 8 << 10, g.st));
            if (blocking) {
                CK(cu.EventRecord(g.eblk, g.st));
                CK(cu.EventSynchronize(g.eblk));
            } else {
                CK(cu.StreamSynchronize(g.st));
            }
            if (i >= 100) t.push_back(now_us() - t0);
        }
        emit("handoff", std::string("\"bytes_each_way\":8192,\"host\":\"pinned\",\"wait\":\"") + wait + "\"",
             "us", stats(t), t.size());
    }
    for (int blocking = 0; blocking < 2; ++blocking) {
        const char* wait = blocking ? "blocking" : "spin";
        std::vector<double> t;
        for (int i = 0; i < 2100; ++i) {
            double t0 = now_us();
            CK(cu.LaunchKernel(g.f_empty, 1, 1, 1, 1, 1, 1, 0, g.st, nullptr, nullptr));
            if (blocking) {
                CK(cu.EventRecord(g.eblk, g.st));
                CK(cu.EventSynchronize(g.eblk));
            } else {
                CK(cu.StreamSynchronize(g.st));
            }
            if (i >= 100) t.push_back(now_us() - t0);
        }
        emit("launch_and_wait", std::string("\"kernel\":\"empty\",\"wait\":\"") + wait + "\"", "us",
             stats(t), t.size());
    }
    {
        std::vector<double> per;
        for (int r = 0; r < 12; ++r) {
            double t0 = now_us();
            for (int i = 0; i < 10000; ++i)
                CK(cu.LaunchKernel(g.f_empty, 1, 1, 1, 1, 1, 1, 0, g.st, nullptr, nullptr));
            CK(cu.StreamSynchronize(g.st));
            if (r >= 2) per.push_back((now_us() - t0) / 10000.0);
        }
        emit("launch_throughput", "\"kernel\":\"empty\",\"launches\":10000,\"means\":\"us per launch when submitting back to back\"",
             "us", stats(per), per.size());
    }
    gpu_state("end");
}

static void gpu_tests() {
    if (!load_driver()) {
        std::printf("{\"test\":\"gpu_info\",\"error\":\"no NVIDIA driver found\"}\n");
        return;
    }
    CK(cu.Init(0));
    CUdevice dev;
    CK(cu.DeviceGet(&dev, 0));
    load_nvml(dev);
    Gpu g{};
    char name[256] = {0};
    CK(cu.DeviceGetName(name, sizeof(name), dev));
    int ccmaj = 0, ccmin = 0, l2 = 0, bus = 0, drv = 0;
    cu.DeviceGetAttribute(&g.sm, 16, dev);   // multiprocessors
    cu.DeviceGetAttribute(&ccmaj, 75, dev);  // compute capability
    cu.DeviceGetAttribute(&ccmin, 76, dev);
    cu.DeviceGetAttribute(&l2, 38, dev);     // L2 bytes
    cu.DeviceGetAttribute(&bus, 37, dev);    // memory bus bits
    cu.DriverGetVersion(&drv);
    size_t vram = 0;
    CK(cu.DeviceTotalMem(&vram, dev));
    char nvdrv[96] = "?";
    if (nv.SystemGetDriverVersion) nv.SystemGetDriverVersion(nvdrv, sizeof(nvdrv));
    unsigned max_mem = 0, max_sm = 0;
    if (nv.dev && nv.GetMaxClockInfo) {
        nv.GetMaxClockInfo(nv.dev, 2, &max_mem);
        nv.GetMaxClockInfo(nv.dev, 1, &max_sm);
    }

    CK(cu.PrimaryCtxRetain(&g.ctx, dev));
    CK(cu.CtxSetCurrent(g.ctx));
    size_t vfree = 0, vtotal = 0;
    CK(cu.MemGetInfo(&vfree, &vtotal));
    // NVML reports the memory clock so that bytes/s = clock x 2 x bus width / 8.
    std::printf(
        "{\"test\":\"gpu_info\",\"name\":%s,\"sm\":%d,\"cc\":\"%d.%d\",\"vram_mib\":%zu,"
        "\"vram_free_mib_at_start\":%zu,\"l2_mib\":%.1f,\"bus_bits\":%d,\"max_sm_mhz\":%u,"
        "\"max_mem_mhz\":%u,\"vram_peak_gbs_at_max_clock\":%.1f,\"cuda_driver_api\":%d,"
        "\"driver\":%s}\n",
        jstr(name).c_str(), g.sm, ccmaj, ccmin, vram >> 20, vfree >> 20, l2 / 1048576.0, bus, max_sm,
        max_mem, max_mem * 2.0 * bus / 8 / 1000, drv, jstr(nvdrv).c_str());
    std::fflush(stdout);

    CUmodule mod;
    CK(cu.ModuleLoadData(&mod, kKernelsPtx));
    CK(cu.ModuleGetFunction(&g.f_read, mod, "gpu_read_kernel"));
    CK(cu.ModuleGetFunction(&g.f_tiny, mod, "tiny_kernel"));
    CK(cu.ModuleGetFunction(&g.f_empty, mod, "empty_kernel"));
    CK(cu.StreamCreate(&g.st, 1));  // non-blocking stream
    CK(cu.EventCreate(&g.e0, 0));
    CK(cu.EventCreate(&g.e1, 0));
    CK(cu.EventCreate(&g.eblk, 0x1 | 0x2));  // BLOCKING_SYNC | DISABLE_TIMING

    const size_t bytes = (size_t)1 << 30;
    const size_t host_bytes = (size_t)256 << 20;
    CK(cu.MemAlloc(&g.d, bytes));
    CK(cu.MemAlloc(&g.d2, bytes));
    CK(cu.MemAlloc(&g.out, 4));
    CK(cu.MemAllocHost(&g.pinned, host_bytes));
    fill_random(g.pinned, host_bytes, 0x9e3779b97f4a7c15ull);
    g.pageable = big_alloc(host_bytes);
    fill_random(g.pageable, host_bytes, 0xd1b54a32d192ed03ull);
    for (size_t off = 0; off < bytes; off += host_bytes)  // random data in GPU memory too
        CK(cu.MemcpyHtoDAsync(g.d + off, g.pinned, host_bytes, g.st));
    CK(cu.StreamSynchronize(g.st));

    gpu_memory_tests(g, bytes);
    CK(cu.MemFree(g.d2));
    pcie_tests(g);
    contention_test(g);
    latency_tests(g);

    CK(cu.MemFreeHost(g.pinned));
    big_free(g.pageable);
    CK(cu.MemFree(g.d));
    CK(cu.MemFree(g.out));
}

int main(int argc, char** argv) {
    bool do_ram = true, do_gpu = true;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--ram-only")) do_gpu = false;
        if (!std::strcmp(argv[i], "--gpu-only")) do_ram = false;
    }
    system_line();
    background_cpu("start", 2.0);
    read_topology();
    if (has_avx2()) {
        g_ram = static_cast<__m256i*>(big_alloc(kRamBytes));
        if (g_ram) fill_random(g_ram, kRamBytes, 0x2545f4914f6cdd1dull);
    } else {
        std::printf("{\"test\":\"ram_read\",\"error\":\"no AVX2: RAM tests skipped\"}\n");
    }
    if (do_ram && g_ram) ram_tests();
    if (do_gpu) gpu_tests();
    background_cpu("end", 1.0);
    if (g_ram) big_free(g_ram);
    std::printf("{\"test\":\"done\",\"sink\":%llu}\n", (unsigned long long)g_sink.load());
    return 0;
}

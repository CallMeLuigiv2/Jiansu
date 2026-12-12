// Shared helpers for the Jiansu probes, starting with e15c.cpp.
// e15a.cpp (published as e15a-2) still carries its own copies; they move here in e15a-3.
#pragma once

#include <immintrin.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#define CUDA_CB __stdcall
#else
#include <dlfcn.h>
#include <pthread.h>
#include <sched.h>
#include <sys/utsname.h>
#define CUDA_CB
#endif
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#else
#include <cpuid.h>
#endif

namespace probe {

// ------------------------------------------------------------------ time and output

using Clock = std::chrono::steady_clock;
inline const Clock::time_point g_epoch = Clock::now();
inline double now_us() {
    return std::chrono::duration<double, std::micro>(Clock::now() - g_epoch).count();
}

struct Stats {
    double median, min, max, p10, p90;
};
inline Stats stats(std::vector<double> v) {
    if (v.empty()) return {0, 0, 0, 0, 0};
    std::sort(v.begin(), v.end());
    auto at = [&](double q) { return v[(size_t)(q * (v.size() - 1) + 0.5)]; };
    return {at(0.5), v.front(), v.back(), at(0.1), at(0.9)};
}
inline void emit(const char* test, const std::string& params, const char* unit, const Stats& s,
                 size_t n, const std::string& extra = "") {
    std::printf(
        "{\"test\":\"%s\",%s,\"unit\":\"%s\",\"median\":%.4f,\"min\":%.4f,\"max\":%.4f,"
        "\"p10\":%.4f,\"p90\":%.4f,\"trials\":%zu%s%s}\n",
        test, params.c_str(), unit, s.median, s.min, s.max, s.p10, s.p90, n,
        extra.empty() ? "" : ",", extra.c_str());
    std::fflush(stdout);
}
inline std::string jstr(const std::string& s) {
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
inline std::string num(double v, int prec = 2) {
    char b[64];
    std::snprintf(b, sizeof(b), "%.*f", prec, v);
    return b;
}
inline void fill_random(void* p, size_t bytes, uint64_t seed) {
    auto* q = static_cast<uint64_t*>(p);
    uint64_t x = seed | 1;
    for (size_t i = 0; i < bytes / 8; ++i) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        q[i] = x;
    }
}

// ------------------------------------------------------------------ the PC

inline std::string cpu_brand() {
    unsigned r[12] = {0};
    for (unsigned i = 0; i < 3; ++i) {
#if defined(_MSC_VER) && !defined(__clang__)
        int x[4];
        __cpuid(x, (int)(0x80000002u + i));
        for (int j = 0; j < 4; ++j) r[4 * i + j] = (unsigned)x[j];
#else
        __get_cpuid(0x80000002u + i, &r[4 * i], &r[4 * i + 1], &r[4 * i + 2], &r[4 * i + 3]);
#endif
    }
    std::string s(reinterpret_cast<char*>(r), 48);
    s = s.c_str();
    while (!s.empty() && s.back() == ' ') s.pop_back();
    while (!s.empty() && s.front() == ' ') s.erase(s.begin());
    return s;
}

// OS build, GPU scheduling mode (HwSchMode: 2 = on, 1 = off) and power plan name.
inline std::string os_json() {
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
            if (rfn(nullptr, g, nullptr, nullptr, b.data(), &sz) == 0) {
                const wchar_t* w = reinterpret_cast<wchar_t*>(b.data());
                int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
                std::string u(n > 0 ? n - 1 : 0, '\0');
                if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, &u[0], n, nullptr, nullptr);
                plan = jstr(u);
            }
            LocalFree(g);
        }
    }
#else
    utsname u{};
    uname(&u);
    os = std::string(u.sysname) + " " + u.release;
#endif
    return "\"os\":" + jstr(os) + ",\"hags_hwschmode\":" + hags + ",\"power_plan\":" + plan;
}

inline void background_cpu(const char* when, double seconds) {
#ifdef _WIN32
    FILETIME i0, k0, u0, i1, k1, u1;
    auto v = [](FILETIME f) { return ((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime; };
    GetSystemTimes(&i0, &k0, &u0);
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    GetSystemTimes(&i1, &k1, &u1);
    double idle = (double)(v(i1) - v(i0));
    double total = (double)(v(k1) - v(k0) + v(u1) - v(u0));
    std::printf("{\"test\":\"background_cpu\",\"when\":\"%s\",\"seconds\":%.1f,\"busy_pct\":%.2f}\n",
                when, seconds, total > 0 ? 100.0 * (1.0 - idle / total) : -1.0);
#else
    (void)seconds;
    std::printf("{\"test\":\"background_cpu\",\"when\":\"%s\",\"error\":\"not measured on this OS yet\"}\n", when);
#endif
    std::fflush(stdout);
}

// ------------------------------------------------------------------ topology

struct Core {
    std::vector<int> lps;
    int l3 = 0;
};
struct Topology {
    std::vector<Core> cores;
    std::vector<int> spread;  // one LP per core, alternating L3 groups, LP 0's core last
};

inline Topology read_topology() {
    Topology t;
#ifdef _WIN32
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationAll, nullptr, &len);
    std::vector<char> buf(len);
    auto* base = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data());
    if (GetLogicalProcessorInformationEx(RelationAll, base, &len)) {
        std::vector<KAFFINITY> l3;
        for (char* p = buf.data(); p < buf.data() + len;) {
            auto* e = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(p);
            if (e->Relationship == RelationProcessorCore && e->Processor.GroupMask[0].Group == 0) {
                Core c;
                for (int i = 0; i < 64; ++i)
                    if (e->Processor.GroupMask[0].Mask & ((KAFFINITY)1 << i)) c.lps.push_back(i);
                t.cores.push_back(c);
            } else if (e->Relationship == RelationCache && e->Cache.Level == 3 &&
                       e->Cache.GroupMask.Group == 0) {
                l3.push_back(e->Cache.GroupMask.Mask);
            }
            p += e->Size;
        }
        for (auto& c : t.cores)
            for (size_t k = 0; k < l3.size(); ++k)
                if (l3[k] & ((KAFFINITY)1 << c.lps[0])) c.l3 = (int)k;
    }
#else
    unsigned n = std::thread::hardware_concurrency();
    for (unsigned i = 0; i < n; ++i) t.cores.push_back({{(int)i}, 0});
#endif
    int n_l3 = 1;
    for (auto& c : t.cores) n_l3 = std::max(n_l3, c.l3 + 1);
    std::vector<std::vector<int>> by(n_l3);
    for (auto& c : t.cores) by[c.l3].push_back(c.lps[0]);
    for (auto& g : by) {
        auto it = std::find(g.begin(), g.end(), 0);
        if (it != g.end()) std::rotate(it, it + 1, g.end());
    }
    for (size_t i = 0;; ++i) {
        bool any = false;
        for (auto& g : by)
            if (i < g.size()) t.spread.push_back(g[i]), any = true;
        if (!any) break;
    }
    return t;
}

inline bool pin_to(int lp) {  // false: the OS refused (e.g. no such LP)
#ifdef _WIN32
    DWORD_PTR mask;
    if (lp >= 0) {
        mask = (DWORD_PTR)1 << lp;
    } else {
        DWORD_PTR sys;
        GetProcessAffinityMask(GetCurrentProcess(), &mask, &sys);
    }
    return SetThreadAffinityMask(GetCurrentThread(), mask) != 0;
#else
    cpu_set_t s;
    CPU_ZERO(&s);
    if (lp >= 0) {
        CPU_SET(lp, &s);
    } else {
        for (unsigned i = 0; i < std::thread::hardware_concurrency(); ++i) CPU_SET(i, &s);
    }
    return pthread_setaffinity_np(pthread_self(), sizeof(s), &s) == 0;
#endif
}

// The logical processor the calling thread is running on right now.
inline int current_lp() {
#ifdef _WIN32
    return (int)GetCurrentProcessorNumber();
#else
    return sched_getcpu();
#endif
}

__attribute__((target("avx2"))) inline uint64_t read_avx2(const __m256i* p, size_t n_vec) {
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
inline std::atomic<uint64_t> g_sink{0};

// ------------------------------------------------------------------ CUDA driver API

typedef int CUresult;
typedef int CUdevice;
typedef struct CUctx_st* CUcontext;
typedef struct CUmod_st* CUmodule;
typedef struct CUfunc_st* CUfunction;
typedef struct CUstream_st* CUstream;
typedef struct CUevent_st* CUevent;
typedef struct CUgraph_st* CUgraph;
typedef struct CUgraphExec_st* CUgraphExec;
typedef unsigned long long CUdeviceptr;
typedef void(CUDA_CB* CUhostFn)(void*);

constexpr CUresult kNotReady = 600;  // CUDA_ERROR_NOT_READY

struct Cu {
    CUresult (*Init)(unsigned);
    CUresult (*DriverGetVersion)(int*);
    CUresult (*DeviceGet)(CUdevice*, int);
    CUresult (*DeviceGetName)(char*, int, CUdevice);
    CUresult (*DeviceGetAttribute)(int*, int, CUdevice);
    CUresult (*PrimaryCtxRetain)(CUcontext*, CUdevice);
    CUresult (*CtxSetCurrent)(CUcontext);
    CUresult (*ModuleLoadData)(CUmodule*, const void*);
    CUresult (*ModuleGetFunction)(CUfunction*, CUmodule, const char*);
    CUresult (*MemAlloc)(CUdeviceptr*, size_t);
    CUresult (*MemFree)(CUdeviceptr);
    CUresult (*MemHostAlloc)(void**, size_t, unsigned);
    CUresult (*MemHostGetDevicePointer)(CUdeviceptr*, void*, unsigned);
    CUresult (*MemFreeHost)(void*);
    CUresult (*MemsetD8)(CUdeviceptr, unsigned char, size_t);
    CUresult (*MemcpyHtoDAsync)(CUdeviceptr, const void*, size_t, CUstream);
    CUresult (*MemcpyDtoHAsync)(void*, CUdeviceptr, size_t, CUstream);
    CUresult (*StreamCreate)(CUstream*, unsigned);
    CUresult (*StreamSynchronize)(CUstream);
    CUresult (*StreamQuery)(CUstream);
    CUresult (*EventCreate)(CUevent*, unsigned);
    CUresult (*EventRecord)(CUevent, CUstream);
    CUresult (*EventSynchronize)(CUevent);
    CUresult (*EventElapsedTime)(float*, CUevent, CUevent);
    CUresult (*LaunchKernel)(CUfunction, unsigned, unsigned, unsigned, unsigned, unsigned,
                             unsigned, unsigned, CUstream, void**, void**);
    CUresult (*GetErrorName)(CUresult, const char**);
    // Optional: missing on old drivers; checked before use.
    CUresult (*StreamWaitValue32)(CUstream, CUdeviceptr, uint32_t, unsigned);
    CUresult (*StreamWriteValue32)(CUstream, CUdeviceptr, uint32_t, unsigned);
    CUresult (*LaunchHostFunc)(CUstream, CUhostFn, void*);
    CUresult (*StreamBeginCapture)(CUstream, int);
    CUresult (*StreamEndCapture)(CUstream, CUgraph*);
    CUresult (*GraphInstantiateWithFlags)(CUgraphExec*, CUgraph, unsigned long long);
    CUresult (*GraphLaunch)(CUgraphExec, CUstream);
    CUresult (*GraphExecDestroy)(CUgraphExec);
    CUresult (*GraphDestroy)(CUgraph);
    CUresult (*CtxGetFlags)(unsigned*);
    CUresult (*StreamCreateWithPriority)(CUstream*, unsigned, int);
    CUresult (*CtxGetStreamPriorityRange)(int*, int*);
    CUresult (*CtxCreate)(CUcontext*, unsigned, CUdevice);
    CUresult (*ModuleLoadDataOpt)(CUmodule*, const void*);  // cuModuleLoadData, for a second context
    CUresult (*CtxDestroy)(CUcontext);
};
inline Cu cu;

inline void* sym(void* lib, const char* name) {
#ifdef _WIN32
    return (void*)GetProcAddress((HMODULE)lib, name);
#else
    return dlsym(lib, name);
#endif
}
inline const char* cuerr(CUresult r) {
    const char* s = "?";
    if (cu.GetErrorName) cu.GetErrorName(r, &s);
    return s;
}

inline bool load_driver() {
#ifdef _WIN32
    void* lib = (void*)LoadLibraryA("nvcuda.dll");
#else
    void* lib = dlopen("libcuda.so.1", RTLD_NOW);
#endif
    if (!lib) return false;
    bool ok = true;
    auto need = [&](void** f, const char* a, const char* b = nullptr) {
        *f = sym(lib, a);
        if (!*f && b) *f = sym(lib, b);
        if (!*f) {
            std::fprintf(stderr, "driver has no %s\n", a);
            ok = false;
        }
    };
    need((void**)&cu.Init, "cuInit");
    need((void**)&cu.DriverGetVersion, "cuDriverGetVersion");
    need((void**)&cu.DeviceGet, "cuDeviceGet");
    need((void**)&cu.DeviceGetName, "cuDeviceGetName");
    need((void**)&cu.DeviceGetAttribute, "cuDeviceGetAttribute");
    need((void**)&cu.PrimaryCtxRetain, "cuDevicePrimaryCtxRetain");
    need((void**)&cu.CtxSetCurrent, "cuCtxSetCurrent");
    need((void**)&cu.ModuleLoadData, "cuModuleLoadData");
    need((void**)&cu.ModuleGetFunction, "cuModuleGetFunction");
    need((void**)&cu.MemAlloc, "cuMemAlloc_v2");
    need((void**)&cu.MemFree, "cuMemFree_v2");
    need((void**)&cu.MemHostAlloc, "cuMemHostAlloc");
    need((void**)&cu.MemHostGetDevicePointer, "cuMemHostGetDevicePointer_v2");
    need((void**)&cu.MemFreeHost, "cuMemFreeHost");
    need((void**)&cu.MemsetD8, "cuMemsetD8_v2");
    need((void**)&cu.MemcpyHtoDAsync, "cuMemcpyHtoDAsync_v2");
    need((void**)&cu.MemcpyDtoHAsync, "cuMemcpyDtoHAsync_v2");
    need((void**)&cu.StreamCreate, "cuStreamCreate");
    need((void**)&cu.StreamSynchronize, "cuStreamSynchronize");
    need((void**)&cu.StreamQuery, "cuStreamQuery");
    need((void**)&cu.EventCreate, "cuEventCreate");
    need((void**)&cu.EventRecord, "cuEventRecord");
    need((void**)&cu.EventSynchronize, "cuEventSynchronize");
    need((void**)&cu.EventElapsedTime, "cuEventElapsedTime_v2", "cuEventElapsedTime");
    need((void**)&cu.LaunchKernel, "cuLaunchKernel");
    need((void**)&cu.GetErrorName, "cuGetErrorName");
    *(void**)&cu.StreamWaitValue32 = sym(lib, "cuStreamWaitValue32_v2");
    *(void**)&cu.StreamWriteValue32 = sym(lib, "cuStreamWriteValue32_v2");
    *(void**)&cu.LaunchHostFunc = sym(lib, "cuLaunchHostFunc");
    *(void**)&cu.StreamBeginCapture = sym(lib, "cuStreamBeginCapture_v2");
    *(void**)&cu.StreamEndCapture = sym(lib, "cuStreamEndCapture");
    *(void**)&cu.GraphInstantiateWithFlags = sym(lib, "cuGraphInstantiateWithFlags");
    *(void**)&cu.GraphLaunch = sym(lib, "cuGraphLaunch");
    *(void**)&cu.GraphExecDestroy = sym(lib, "cuGraphExecDestroy");
    *(void**)&cu.GraphDestroy = sym(lib, "cuGraphDestroy");
    *(void**)&cu.CtxGetFlags = sym(lib, "cuCtxGetFlags");
    *(void**)&cu.StreamCreateWithPriority = sym(lib, "cuStreamCreateWithPriority");
    *(void**)&cu.CtxGetStreamPriorityRange = sym(lib, "cuCtxGetStreamPriorityRange");
    *(void**)&cu.CtxCreate = sym(lib, "cuCtxCreate_v2");
    *(void**)&cu.ModuleLoadDataOpt = sym(lib, "cuModuleLoadData");
    *(void**)&cu.CtxDestroy = sym(lib, "cuCtxDestroy_v2");
    return ok;
}

// Any CUDA error outside the optional features ends the probe (exit code 2).
#define CK(x)                                                                             \
    do {                                                                                  \
        ::probe::CUresult r_ = (x);                                                       \
        if (r_ != 0) {                                                                    \
            std::fprintf(stderr, "CUDA error %d (%s) at line %d\n", r_, ::probe::cuerr(r_), \
                         __LINE__);                                                       \
            std::exit(2);                                                                 \
        }                                                                                 \
    } while (0)

// ------------------------------------------------------------------ NVML

typedef struct nvmlDevice_st* nvmlDevice_t;
struct NvmlUtil {
    unsigned gpu, memory;
};
struct Nvml {
    int (*Init)() = nullptr;
    int (*GetHandleByPciBusId)(const char*, nvmlDevice_t*) = nullptr;
    int (*GetClockInfo)(nvmlDevice_t, int, unsigned*) = nullptr;
    int (*GetPerformanceState)(nvmlDevice_t, int*) = nullptr;
    int (*GetUtilizationRates)(nvmlDevice_t, NvmlUtil*) = nullptr;
    int (*GetCurrPcieLinkGeneration)(nvmlDevice_t, unsigned*) = nullptr;
    int (*GetTemperature)(nvmlDevice_t, int, unsigned*) = nullptr;
    int (*SystemGetDriverVersion)(char*, unsigned) = nullptr;
    nvmlDevice_t dev = nullptr;
};
inline Nvml nv;

inline void load_nvml(CUdevice dev) {
#ifdef _WIN32
    void* lib = (void*)LoadLibraryA("nvml.dll");
#else
    void* lib = dlopen("libnvidia-ml.so.1", RTLD_NOW);
#endif
    if (!lib) return;
    *(void**)&nv.Init = sym(lib, "nvmlInit_v2");
    *(void**)&nv.GetHandleByPciBusId = sym(lib, "nvmlDeviceGetHandleByPciBusId_v2");
    *(void**)&nv.GetClockInfo = sym(lib, "nvmlDeviceGetClockInfo");
    *(void**)&nv.GetPerformanceState = sym(lib, "nvmlDeviceGetPerformanceState");
    *(void**)&nv.GetUtilizationRates = sym(lib, "nvmlDeviceGetUtilizationRates");
    *(void**)&nv.GetCurrPcieLinkGeneration = sym(lib, "nvmlDeviceGetCurrPcieLinkGeneration");
    *(void**)&nv.GetTemperature = sym(lib, "nvmlDeviceGetTemperature");
    *(void**)&nv.SystemGetDriverVersion = sym(lib, "nvmlSystemGetDriverVersion");
    if (!nv.Init || nv.Init() != 0 || !nv.GetHandleByPciBusId) return;
    int bus = 0, device = 0, domain = 0;
    cu.DeviceGetAttribute(&bus, 33, dev);
    cu.DeviceGetAttribute(&device, 34, dev);
    cu.DeviceGetAttribute(&domain, 50, dev);
    char id[64];
    std::snprintf(id, sizeof(id), "%x:%x:%x.0", domain, bus, device);
    if (nv.GetHandleByPciBusId(id, &nv.dev) != 0) nv.dev = nullptr;
}

inline void gpu_state(const char* when) {
    if (!nv.dev) {
        std::printf("{\"test\":\"gpu_state\",\"when\":\"%s\",\"error\":\"no NVML\"}\n", when);
        std::fflush(stdout);
        return;
    }
    unsigned sm = 0, mem = 0, gen = 0, temp = 0;
    int ps = -1;
    NvmlUtil u{0, 0};
    if (nv.GetClockInfo) nv.GetClockInfo(nv.dev, 1, &sm);
    if (nv.GetClockInfo) nv.GetClockInfo(nv.dev, 2, &mem);
    if (nv.GetPerformanceState) nv.GetPerformanceState(nv.dev, &ps);
    if (nv.GetUtilizationRates) nv.GetUtilizationRates(nv.dev, &u);
    if (nv.GetCurrPcieLinkGeneration) nv.GetCurrPcieLinkGeneration(nv.dev, &gen);
    if (nv.GetTemperature) nv.GetTemperature(nv.dev, 0, &temp);
    std::printf(
        "{\"test\":\"gpu_state\",\"when\":\"%s\",\"pstate\":\"P%d\",\"sm_mhz\":%u,\"mem_mhz\":%u,"
        "\"gpu_util_pct\":%u,\"pcie_gen\":%u,\"temp_c\":%u}\n",
        when, ps, sm, mem, u.gpu, gen, temp);
    std::fflush(stdout);
}

}  // namespace probe

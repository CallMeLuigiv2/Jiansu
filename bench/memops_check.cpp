// Can this PC's GPU wait on, and write to, a number in pinned host memory without the
// CPU calling into the driver? (CUDA "stream memory operations": cuStreamWaitValue32 and
// cuStreamWriteValue32.) This is the primitive of the mailbox hand-off (Alexandria P01,
// component C1). Part of E15c. No model, under one second of GPU work.
//
// Prints JSON Lines:
//   memops_attrs   what the driver reports
//   memops_write   the GPU writes a value into pinned host memory: works or not
//   memops_wait    the GPU stream waits for the CPU to write a flag: works or not
//   mailbox_rtt    CPU writes a flag -> the GPU stream sees it and writes back -> the CPU
//                  sees that. No kernel, no CPU-side driver call in the timed loop.
//
// Every wait is bounded: waits use GEQ so one write releases them all, and every
// synchronize polls with a deadline (at most 100 ms), far from the Windows 2 s
// timeout for a display GPU.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif

typedef int CUresult;
typedef int CUdevice;
typedef struct CUctx_st* CUcontext;
typedef struct CUstream_st* CUstream;
typedef unsigned long long CUdeviceptr;

static CUresult (*cuInit)(unsigned);
static CUresult (*cuDeviceGet)(CUdevice*, int);
static CUresult (*cuDeviceGetAttribute)(int*, int, CUdevice);
static CUresult (*cuDevicePrimaryCtxRetain)(CUcontext*, CUdevice);
static CUresult (*cuCtxSetCurrent)(CUcontext);
static CUresult (*cuStreamCreate)(CUstream*, unsigned);
static CUresult (*cuStreamSynchronize)(CUstream);
static CUresult (*cuStreamQuery)(CUstream);
static CUresult (*cuMemHostAlloc)(void**, size_t, unsigned);
static CUresult (*cuMemHostGetDevicePointer)(CUdeviceptr*, void*, unsigned);
static CUresult (*cuStreamWaitValue32)(CUstream, CUdeviceptr, uint32_t, unsigned);
static CUresult (*cuStreamWriteValue32)(CUstream, CUdeviceptr, uint32_t, unsigned);
static CUresult (*cuGetErrorName)(CUresult, const char**);

static const char* err(CUresult r) {
    const char* s = "?";
    if (cuGetErrorName) cuGetErrorName(r, &s);
    return s;
}
static double now_us() {
    using C = std::chrono::steady_clock;
    static const C::time_point t0 = C::now();
    return std::chrono::duration<double, std::micro>(C::now() - t0).count();
}
// Wait (CPU side) until *p == v or the deadline passes. Returns true if seen.
static bool spin_until(volatile uint32_t* p, uint32_t v, double timeout_us) {
    double t0 = now_us();
    while (*p != v)
        if (now_us() - t0 > timeout_us) return false;
    return true;
}

int main() {
#ifdef _WIN32
    HMODULE lib = LoadLibraryA("nvcuda.dll");
    auto get = [&](const char* n) { return (void*)GetProcAddress(lib, n); };
#else
    void* lib = dlopen("libcuda.so.1", RTLD_NOW);
    auto get = [&](const char* n) { return dlsym(lib, n); };
#endif
    if (!lib) {
        std::printf("{\"test\":\"memops_attrs\",\"error\":\"no NVIDIA driver\"}\n");
        return 0;
    }
    *(void**)&cuInit = get("cuInit");
    *(void**)&cuDeviceGet = get("cuDeviceGet");
    *(void**)&cuDeviceGetAttribute = get("cuDeviceGetAttribute");
    *(void**)&cuDevicePrimaryCtxRetain = get("cuDevicePrimaryCtxRetain");
    *(void**)&cuCtxSetCurrent = get("cuCtxSetCurrent");
    *(void**)&cuStreamCreate = get("cuStreamCreate");
    *(void**)&cuStreamSynchronize = get("cuStreamSynchronize");
    *(void**)&cuStreamQuery = get("cuStreamQuery");
    *(void**)&cuMemHostAlloc = get("cuMemHostAlloc");
    *(void**)&cuMemHostGetDevicePointer = get("cuMemHostGetDevicePointer_v2");
    *(void**)&cuStreamWaitValue32 = get("cuStreamWaitValue32_v2");
    *(void**)&cuStreamWriteValue32 = get("cuStreamWriteValue32_v2");
    *(void**)&cuGetErrorName = get("cuGetErrorName");
    if (!cuStreamWaitValue32 || !cuStreamWriteValue32) {
        std::printf("{\"test\":\"memops_attrs\",\"error\":\"driver exports no stream memory operations\"}\n");
        return 0;
    }
    cuInit(0);
    CUdevice dev;
    cuDeviceGet(&dev, 0);
    int a_map = -1, a92 = -1, a93 = -1, a94 = -1, a122 = -1, a123 = -1;
    cuDeviceGetAttribute(&a_map, 19, dev);  // can map host memory
    cuDeviceGetAttribute(&a92, 92, dev);    // CAN_USE_STREAM_MEM_OPS_V1 (deprecated)
    cuDeviceGetAttribute(&a93, 93, dev);    // CAN_USE_64_BIT_STREAM_MEM_OPS_V1
    cuDeviceGetAttribute(&a94, 94, dev);    // CAN_USE_STREAM_WAIT_VALUE_NOR_V1
    cuDeviceGetAttribute(&a122, 122, dev);  // CAN_USE_64_BIT_STREAM_MEM_OPS
    cuDeviceGetAttribute(&a123, 123, dev);  // CAN_USE_STREAM_WAIT_VALUE_NOR
    std::printf(
        "{\"test\":\"memops_attrs\",\"can_map_host_memory\":%d,\"stream_mem_ops_v1\":%d,"
        "\"mem_ops_64bit_v1\":%d,\"wait_nor_v1\":%d,\"mem_ops_64bit\":%d,\"wait_nor\":%d}\n",
        a_map, a92, a93, a94, a122, a123);

    CUcontext ctx;
    cuDevicePrimaryCtxRetain(&ctx, dev);
    cuCtxSetCurrent(ctx);
    CUstream st;
    cuStreamCreate(&st, 1);
    void* host = nullptr;
    CUresult r = cuMemHostAlloc(&host, 4096, 0x01 | 0x02);  // PORTABLE | DEVICEMAP
    if (r) {
        std::printf("{\"test\":\"memops_write\",\"error\":\"cuMemHostAlloc %s\"}\n", err(r));
        return 0;
    }
    auto* box = static_cast<volatile uint32_t*>(host);  // box[0] = GPU -> CPU, box[1] = CPU -> GPU
    box[0] = 0;
    box[1] = 0;
    CUdeviceptr dbox = 0;
    cuMemHostGetDevicePointer(&dbox, host, 0);

    // Waits use GEQ: "until (int32)(box[1] - v) >= 0". So one big write releases every
    // wait still queued, and nothing can stay stuck on the GPU.
    const unsigned kGeq = 0x0;
    auto release_all = [&] { box[1] = 0x7FFFFFFFu; };
    // Synchronize with a deadline: poll the stream instead of blocking without limit.
    auto sync_bounded = [&](double timeout_us) {
        double t0 = now_us();
        CUresult q;
        while ((q = cuStreamQuery(st)) == 600)  // CUDA_ERROR_NOT_READY
            if (now_us() - t0 > timeout_us) return false;
        return q == 0;
    };

    // 1. The GPU writes a value into pinned host memory.
    r = cuStreamWriteValue32(st, dbox, 42, 0);
    bool write_ok = r == 0 && sync_bounded(50000) && box[0] == 42;
    std::printf("{\"test\":\"memops_write\",\"call\":\"%s\",\"works\":%s}\n", err(r),
                write_ok ? "true" : "false");
    if (!write_ok) return 0;

    // 2. The GPU stream waits for the CPU's flag, then writes back. The queue is sent to
    // the GPU first (a stream query), so "held" means the GPU really is waiting.
    box[0] = 0;
    r = cuStreamWaitValue32(st, dbox + 4, 1, kGeq);
    if (r) {
        std::printf("{\"test\":\"memops_wait\",\"call\":\"%s\",\"works\":false}\n", err(r));
        return 0;
    }
    cuStreamWriteValue32(st, dbox, 7, 0);
    cuStreamQuery(st);  // send the queued work to the GPU now
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    bool held = box[0] == 0 && cuStreamQuery(st) == 600;  // sent, and still not done
    box[1] = 1;
    bool released = spin_until(box, 7, 50000);
    if (!released) release_all();
    sync_bounded(50000);
    std::printf("{\"test\":\"memops_wait\",\"call\":\"%s\",\"held_until_flag\":%s,\"released\":%s,\"works\":%s}\n",
                err(r), held ? "true" : "false", released ? "true" : "false",
                held && released ? "true" : "false");
    if (!(held && released)) return 0;

    // 3. Mailbox round trip: the CPU writes flag n; the queued GPU wait sees it and the
    // GPU writes n back; the CPU sees n. All operations are queued ahead of time, so the
    // timed loop makes no driver call. Batches of 64, re-queued between batches. Not
    // counted: the whole first batch (warm-up) and the first trip of every batch (it
    // can include the driver still sending the batch to the GPU).
    std::vector<double> rtt;
    uint32_t seq = 1;
    box[0] = 0;
    box[1] = 0;
    for (int batch = 0; batch < 33; ++batch) {
        for (int i = 0; i < 64; ++i) {
            cuStreamWaitValue32(st, dbox + 4, seq + i, kGeq);
            cuStreamWriteValue32(st, dbox, seq + i, 0);
        }
        // Windows (WDDM) collects queued work and sends it to the GPU only when something
        // forces it. A stream query is the cheap way to force it.
        cuStreamQuery(st);
        for (int i = 0; i < 64; ++i, ++seq) {
            double t0 = now_us();
            box[1] = seq;
            if (!spin_until(box, seq, 50000)) {
                std::printf("{\"test\":\"mailbox_rtt\",\"error\":\"timeout at %u\"}\n", seq);
                release_all();
                sync_bounded(100000);
                return 0;
            }
            if (batch > 0 && i > 0) rtt.push_back(now_us() - t0);
        }
        if (!sync_bounded(100000)) {
            std::printf("{\"test\":\"mailbox_rtt\",\"error\":\"stream did not drain\"}\n");
            release_all();
            return 0;
        }
    }
    std::sort(rtt.begin(), rtt.end());
    auto at = [&](double q) { return rtt[(size_t)(q * (rtt.size() - 1) + 0.5)]; };
    std::printf(
        "{\"test\":\"mailbox_rtt\",\"what\":\"CPU flag -> GPU stream wait -> GPU write -> CPU sees it\","
        "\"unit\":\"us\",\"median\":%.2f,\"min\":%.2f,\"max\":%.2f,\"p10\":%.2f,\"p90\":%.2f,\"trials\":%zu}\n",
        at(0.5), rtt.front(), rtt.back(), at(0.1), at(0.9), rtt.size());
    return 0;
}

// E15c-diag (j-1): what each kind of queued operation costs the CPU to queue. No model.
// E15c measured 0.7 to 1.4 ms to queue one copy-engine token (21 layers) against 0.12 to 0.29
// ms for a zero-copy one. Here: the CPU time of each call, 2,000 calls of a kind in a row,
// the GPU drained between kinds. The calls only queue work; each batch is flushed and drained
// outside the timed part.

#include <ctime>

#include "kernels_ptx.h"
#include "probe_common.h"

using namespace probe;

int main() {
    std::printf("{\"test\":\"system\",\"probe\":\"enqueue-cost-2\",\"unix_time\":%lld,\"cpu\":%s,%s}\n",
                (long long)std::time(nullptr), jstr(cpu_brand()).c_str(), os_json().c_str());
    if (!load_driver() || !cu.StreamWriteValue32) {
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
    CUfunction f_tiny, f_copy;
    CK(cu.ModuleGetFunction(&f_tiny, mod, "tiny_kernel"));
    CK(cu.ModuleGetFunction(&f_copy, mod, "copy_kernel"));
    CUstream st;
    CK(cu.StreamCreate(&st, 1));
    CUdeviceptr d_hidden;
    CK(cu.MemAlloc(&d_hidden, 8192));
    void* h_in = nullptr;
    void* h_out = nullptr;
    void* box = nullptr;
    CK(cu.MemHostAlloc(&h_in, 8192, 0x01 | 0x02));
    CK(cu.MemHostAlloc(&h_out, 8192, 0x01 | 0x02));
    CK(cu.MemHostAlloc(&box, 4096, 0x01 | 0x02));
    CUdeviceptr dh_in, dh_out, dbox;
    CK(cu.MemHostGetDevicePointer(&dh_in, h_in, 0));
    CK(cu.MemHostGetDevicePointer(&dh_out, h_out, 0));
    CK(cu.MemHostGetDevicePointer(&dbox, box, 0));
    pin_to(2);
    auto drain = [&] {
        double t0 = now_us();
        CUresult q;
        while ((q = cu.StreamQuery(st)) == kNotReady)
            if (now_us() - t0 > 1e6) {
                std::printf("{\"test\":\"done\",\"error\":\"drain timeout\"}\n");
                std::exit(3);
            }
        if (q != 0) {
            std::printf("{\"test\":\"done\",\"error\":\"stream error\"}\n");
            std::exit(3);
        }
    };
    const char* kinds[] = {"tiny_kernel", "copy_kernel_8k", "memcpy_dtoh_8k", "memcpy_htod_8k", "write_value",
                           "memcpy_dtoh_8k", "tiny_kernel"};
    for (const char* k : kinds) {
        std::string kind = k;
        std::vector<double> per_call;
        for (int rep = 0; rep < 20; ++rep) {
            const int n = 100;
            double t0 = now_us();
            for (int i = 0; i < n; ++i) {
                if (kind == "tiny_kernel") {
                    void* a[] = {&d_hidden};
                    CK(cu.LaunchKernel(f_tiny, 1, 1, 1, 32, 1, 1, 0, st, a, nullptr));
                } else if (kind == "copy_kernel_8k") {
                    unsigned m = 512;
                    void* a[] = {&d_hidden, &dh_in, &m};
                    CK(cu.LaunchKernel(f_copy, 1, 1, 1, m, 1, 1, 0, st, a, nullptr));
                } else if (kind == "memcpy_dtoh_8k") {
                    CK(cu.MemcpyDtoHAsync(h_in, d_hidden, 8192, st));
                } else if (kind == "memcpy_htod_8k") {
                    CK(cu.MemcpyHtoDAsync(d_hidden, h_out, 8192, st));
                } else {
                    CK(cu.StreamWriteValue32(st, dbox, (uint32_t)i, 0));
                }
            }
            double el = now_us() - t0;
            CUresult q = cu.StreamQuery(st);  // flush, outside the timed part
            (void)q;
            drain();
            if (rep >= 2) per_call.push_back(el / n);
        }
        Stats s = stats(per_call);
        std::printf("{\"test\":\"enqueue_cost\",\"kind\":\"%s\",\"us_per_call_median\":%.2f,\"p10\":%.2f,\"p90\":%.2f}\n",
                    k, s.median, s.p10, s.p90);
        std::fflush(stdout);
    }
    // Mixed sequences, per simulated layer, 21 layers per batch like one token. The stream waits
    // are already satisfied (the value is set first), so the GPU never blocks.
    volatile uint32_t* b = static_cast<volatile uint32_t*>(box);
    b[16] = 0x7FFFFFFFu;
    CUdeviceptr ddone = dbox + 64, dflag = dbox;
    const char* layers[] = {"zero_copy_mailbox_layer", "copy_engine_mailbox_layer", "kernel_d2h_h2d",
                            "kernel_copykernel_copykernel", "kernel_d2h", "d2h_kernel_same_engine_check",
                            "zero_copy_mailbox_layer"};
    for (const char* k : layers) {
        std::string kind = k;
        std::vector<double> per_layer;
        for (int rep = 0; rep < 30; ++rep) {
            double t0 = now_us();
            for (int l = 0; l < 21; ++l) {
                void* at[] = {&d_hidden};
                unsigned m = 512;
                void* adown[] = {&d_hidden, &dh_in, &m};
                void* aup[] = {&dh_out, &d_hidden, &m};
                if (kind == "zero_copy_mailbox_layer") {
                    CK(cu.LaunchKernel(f_tiny, 1, 1, 1, 32, 1, 1, 0, st, at, nullptr));
                    CK(cu.LaunchKernel(f_copy, 1, 1, 1, m, 1, 1, 0, st, adown, nullptr));
                    CK(cu.StreamWriteValue32(st, dflag, (uint32_t)l + 1, 0));
                    CK(cu.StreamWaitValue32(st, ddone, (uint32_t)l + 1, 0x0));
                    CK(cu.LaunchKernel(f_copy, 1, 1, 1, m, 1, 1, 0, st, aup, nullptr));
                } else if (kind == "copy_engine_mailbox_layer") {
                    CK(cu.LaunchKernel(f_tiny, 1, 1, 1, 32, 1, 1, 0, st, at, nullptr));
                    CK(cu.MemcpyDtoHAsync(h_in, d_hidden, 8192, st));
                    CK(cu.StreamWriteValue32(st, dflag, (uint32_t)l + 1, 0));
                    CK(cu.StreamWaitValue32(st, ddone, (uint32_t)l + 1, 0x0));
                    CK(cu.MemcpyHtoDAsync(d_hidden, h_out, 8192, st));
                } else if (kind == "kernel_d2h_h2d") {
                    CK(cu.LaunchKernel(f_tiny, 1, 1, 1, 32, 1, 1, 0, st, at, nullptr));
                    CK(cu.MemcpyDtoHAsync(h_in, d_hidden, 8192, st));
                    CK(cu.MemcpyHtoDAsync(d_hidden, h_out, 8192, st));
                } else if (kind == "kernel_copykernel_copykernel") {
                    CK(cu.LaunchKernel(f_tiny, 1, 1, 1, 32, 1, 1, 0, st, at, nullptr));
                    CK(cu.LaunchKernel(f_copy, 1, 1, 1, m, 1, 1, 0, st, adown, nullptr));
                    CK(cu.LaunchKernel(f_copy, 1, 1, 1, m, 1, 1, 0, st, aup, nullptr));
                } else if (kind == "kernel_d2h") {
                    CK(cu.LaunchKernel(f_tiny, 1, 1, 1, 32, 1, 1, 0, st, at, nullptr));
                    CK(cu.MemcpyDtoHAsync(h_in, d_hidden, 8192, st));
                } else {  // two copies on the same engine, then a kernel: one switch per layer
                    CK(cu.MemcpyDtoHAsync(h_in, d_hidden, 8192, st));
                    CK(cu.MemcpyDtoHAsync(h_in, d_hidden, 8192, st));
                    CK(cu.LaunchKernel(f_tiny, 1, 1, 1, 32, 1, 1, 0, st, at, nullptr));
                }
            }
            double el = now_us() - t0;
            CUresult q = cu.StreamQuery(st);
            (void)q;
            drain();
            if (rep >= 3) per_layer.push_back(el / 21);
        }
        Stats s = stats(per_layer);
        std::printf("{\"test\":\"enqueue_layer\",\"kind\":\"%s\",\"us_per_layer_median\":%.2f,\"p10\":%.2f,"
                    "\"p90\":%.2f,\"us_per_token_of_21\":%.0f}\n",
                    k, s.median, s.p10, s.p90, s.median * 21);
        std::fflush(stdout);
    }
    std::printf("{\"test\":\"done\"}\n");
    return 0;
}

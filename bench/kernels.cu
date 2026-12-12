// GPU kernels for the Jiansu probes (E15a, E15c), compiled to PTX (tools/make_ptx.sh) and loaded by the
// driver at run time, so the probe needs only the NVIDIA driver on a user's PC.

// Reads n 16-byte vectors once. The XOR result is written only if it equals a
// value our data never produces, so the compiler cannot drop the reads.
extern "C" __global__ void gpu_read_kernel(const int4* __restrict__ p, unsigned long long n,
                                           int* out) {
    int4 a = make_int4(0, 0, 0, 0), b = a, c = a, d = a;
    unsigned long long stride = (unsigned long long)gridDim.x * blockDim.x;
    unsigned long long i = (unsigned long long)blockIdx.x * blockDim.x + threadIdx.x;
    for (; i + 3 * stride < n; i += 4 * stride) {
        int4 x = p[i], y = p[i + stride], z = p[i + 2 * stride], w = p[i + 3 * stride];
        a.x ^= x.x; a.y ^= x.y; a.z ^= x.z; a.w ^= x.w;
        b.x ^= y.x; b.y ^= y.y; b.z ^= y.z; b.w ^= y.w;
        c.x ^= z.x; c.y ^= z.y; c.z ^= z.z; c.w ^= z.w;
        d.x ^= w.x; d.y ^= w.y; d.z ^= w.z; d.w ^= w.w;
    }
    for (; i < n; i += stride) {
        int4 x = p[i];
        a.x ^= x.x; a.y ^= x.y; a.z ^= x.z; a.w ^= x.w;
    }
    int r = a.x ^ a.y ^ a.z ^ a.w ^ b.x ^ b.y ^ b.z ^ b.w ^ c.x ^ c.y ^ c.z ^ c.w ^ d.x ^ d.y ^
            d.z ^ d.w;
    if (r == 0x5eed1234) out[0] = r;
}

extern "C" __global__ void tiny_kernel(float* p) {
    if (threadIdx.x == 0) p[0] += 1.0f;
}

extern "C" __global__ void empty_kernel() {}

// Copies n 16-byte vectors. E15c uses it to move the hidden state to and from pinned
// host memory without the copy engines (src or dst is a mapped host pointer).
extern "C" __global__ void copy_kernel(const int4* __restrict__ src, int4* __restrict__ dst,
                                       unsigned n) {
    unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i < n) dst[i] = src[i];
}

// ---- E15c-diag: the same work, with timestamps from the GPU's own clock (%globaltimer,
// nanoseconds) written into pinned host memory, so a slow token can be taken apart.

__device__ __forceinline__ unsigned long long gpu_now_ns() {
    unsigned long long t;
    asm volatile("mov.u64 %0, %%globaltimer;" : "=l"(t));
    return t;
}

// tiny_kernel, then the time at which the layer's GPU work ended.
extern "C" __global__ void tiny_stamp_kernel(float* p, unsigned long long* stamp) {
    if (threadIdx.x == 0) {
        p[0] += 1.0f;
        *stamp = gpu_now_ns();
    }
}

// copy_kernel, with the time at which the GPU started it (it ran because the CPU's
// signal arrived).
extern "C" __global__ void copy_stamp_kernel(const int4* __restrict__ src, int4* __restrict__ dst,
                                             unsigned n, unsigned long long* stamp) {
    unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i == 0) *stamp = gpu_now_ns();
    if (i < n) dst[i] = src[i];
}

// Only the time, for lining up the GPU's clock with the CPU's.
extern "C" __global__ void stamp_kernel(unsigned long long* stamp) {
    if (threadIdx.x == 0) *stamp = gpu_now_ns();
}

// copy_kernel in one block, with the time at which the whole copy was done (the moment
// before the stream's next operation, the flag write, can start).
extern "C" __global__ void copy_stamp_end_kernel(const int4* __restrict__ src, int4* __restrict__ dst,
                                                 unsigned n, unsigned long long* stamp) {
    unsigned i = threadIdx.x;
    if (i < n) dst[i] = src[i];
    __threadfence_system();
    __syncthreads();
    if (i == 0) *stamp = gpu_now_ns();
}

// Busy for `ns` on the GPU's own clock in one thread, touching no memory at all (concur-check: a
// long kernel that leaves every other SM free and does not read host memory). At most 400 ms.
extern "C" __global__ void spin_kernel(unsigned long long ns) {
    if (threadIdx.x != 0 || blockIdx.x != 0) return;
    if (ns > 400000000ull) ns = 400000000ull;
    unsigned long long start = gpu_now_ns();
    while (gpu_now_ns() - start < ns) {
    }
}

// Round trips without the GPU's command queue (E15c-diag, the LP 0 intervention): one thread
// polls host memory for the CPU's value and answers in host memory. No queue operation
// completes per trip. It stops when the CPU sets *stop, after 50 ms without progress, or after
// 400 ms in all: far below the ~2 s Windows GPU timeout.
extern "C" __global__ void poll_kernel(volatile unsigned* done, volatile unsigned* flag, volatile unsigned* stop,
                                       unsigned first, unsigned* trips_done) {
    if (threadIdx.x != 0 || blockIdx.x != 0) return;
    unsigned long long start = gpu_now_ns(), last = start;
    unsigned i = 0;
    for (;; ++i) {
        unsigned want = first + i;
        // checked before every trip too, not only while waiting: if the CPU pre-satisfies `done`
        // (its exit path does), the inner wait never runs (fix check X1)
        if (*stop || gpu_now_ns() - start > 400000000ull) {
            *trips_done = i;
            __threadfence_system();
            return;
        }
        for (;;) {
            if ((int)(*done - want) >= 0) break;
            unsigned long long now = gpu_now_ns();
            if (*stop || now - last > 50000000ull || now - start > 400000000ull) {
                *trips_done = i;
                __threadfence_system();
                return;
            }
        }
        *flag = want;
        __threadfence_system();
        last = gpu_now_ns();
    }
}

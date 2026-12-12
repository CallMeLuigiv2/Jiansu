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

// ---- E15d: the hand-off without stream memory operations (with hardware GPU scheduling on, each
// stream wait or write after other work costs about 24 us: E15c-hags). The GPU tells the CPU by a
// kernel's own write into pinned memory, and waits for the CPU inside a kernel that polls pinned
// memory. Every wait gives up long before the ~2 s Windows GPU timeout.

// copy_stamp_end_kernel, then the signal: the hidden state is in pinned memory before the flag
// changes (fence), so the CPU may read it as soon as it sees the flag. One block of n threads.
extern "C" __global__ void copy_signal_kernel(const int4* __restrict__ src, int4* __restrict__ dst, unsigned n,
                                              unsigned long long* stamp, volatile unsigned* flag, unsigned seq) {
    unsigned i = threadIdx.x;
    if (i < n) dst[i] = src[i];
    __threadfence_system();
    __syncthreads();
    if (i == 0) {
        *stamp = gpu_now_ns();  // no fence before the flag: the stamps are read only after the stream drains
        *flag = seq;
        __threadfence_system();
    }
}

// Waits until *done reaches `want` (wrap-safe) and stamps the moment it saw it (`stamp`, "resumed",
// as copy_stamp_kernel stamps at its start after a stream wait), then copies the CPU's output (n
// 16-byte vectors, one block of at least n threads) and stamps again (`stamp_copied`). The source
// changes while this kernel runs, so it is read with volatile 16-byte loads (no cache, no read-only
// path). After `limit_ns` without the value it writes `want` into *timed_out and returns without
// copying; once *timed_out is set, every later wait returns at once, so a stalled CPU holds the GPU
// for one limit, not one per layer.
// One 16-byte load that is not cached (the CPU may write the data while the kernel runs).
__device__ __forceinline__ int4 ld_volatile_v4(const int4* p) {
    int4 v;
    asm volatile("ld.volatile.global.v4.s32 {%0, %1, %2, %3}, [%4];"
                 : "=r"(v.x), "=r"(v.y), "=r"(v.z), "=r"(v.w)
                 : "l"(p));
    return v;
}

extern "C" __global__ void wait_copy_kernel(volatile unsigned* done, unsigned want, const int4* src, int4* dst,
                                            unsigned n, unsigned long long* stamp,
                                            unsigned long long* stamp_copied, volatile unsigned* timed_out,
                                            unsigned long long limit_ns) {
    __shared__ int ok;
    if (threadIdx.x == 0) {
        ok = 1;
        if (*timed_out != 0) {
            ok = 0;  // an earlier wait gave up: let the rest of the work drain
        } else {
            unsigned long long t0 = gpu_now_ns();
            while ((int)(*done - want) < 0) {
                if (gpu_now_ns() - t0 > limit_ns) {
                    ok = 0;
                    *timed_out = want;
                    __threadfence_system();
                    break;
                }
            }
        }
        __threadfence_system();
        if (ok) *stamp = gpu_now_ns();
    }
    __syncthreads();
    if (!ok) return;
    __threadfence_system();
    unsigned i = threadIdx.x;
    if (i < n) dst[i] = ld_volatile_v4(src + i);
    __syncthreads();
    if (i == 0) *stamp_copied = gpu_now_ns();
}

// Only the signal (the end of a token).
extern "C" __global__ void signal_kernel(volatile unsigned* flag, unsigned seq) {
    if (threadIdx.x == 0 && blockIdx.x == 0) {
        __threadfence_system();
        *flag = seq;
        __threadfence_system();
    }
}

// The fused write (C1): gpu_read_kernel, tiny_stamp_kernel and copy_signal_kernel in one launch.
// Every block reads its share; the last block to finish (a counter in GPU memory, which it resets
// for the next launch) bumps the hidden state, stamps the end of the work, copies the hidden state
// (nh 16-byte vectors) into pinned memory, stamps again and raises the flag.
extern "C" __global__ void read_signal_kernel(const int4* __restrict__ p, unsigned long long n, int* out,
                                              float* hidden, int4* dst, unsigned nh, unsigned* counter,
                                              unsigned long long* stamp_work, unsigned long long* stamp_sig,
                                              volatile unsigned* flag, unsigned seq) {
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
    __shared__ int last;
    __syncthreads();
    if (threadIdx.x == 0) {
        __threadfence();
        last = atomicAdd(counter, 1u) == gridDim.x - 1;
    }
    __syncthreads();
    if (!last) return;
    __threadfence();
    if (threadIdx.x == 0) {
        hidden[0] += 1.0f;
        *stamp_work = gpu_now_ns();
    }
    __syncthreads();
    const int4* h = (const int4*)hidden;
    for (unsigned k = threadIdx.x; k < nh; k += blockDim.x) dst[k] = h[k];
    __threadfence_system();
    __syncthreads();
    if (threadIdx.x == 0) {
        *stamp_sig = gpu_now_ns();
        *flag = seq;
        __threadfence_system();
        *counter = 0;
    }
}

// Lines up the GPU's clock with the CPU's without the command queue: round i waits for
// *done to reach i + 1, stamps the GPU's clock into stamps[i], then sets *flag = i + 1. The
// stamp is written before the flag (fence). Gives up after 50 ms without progress.
extern "C" __global__ void cal_kernel(volatile unsigned* done, volatile unsigned* flag,
                                      volatile unsigned long long* stamps, unsigned rounds) {
    if (threadIdx.x != 0 || blockIdx.x != 0) return;
    unsigned long long last = gpu_now_ns();
    for (unsigned i = 0; i < rounds; ++i) {
        while ((int)(*done - (i + 1)) < 0)
            if (gpu_now_ns() - last > 50000000ull) return;
        stamps[i] = gpu_now_ns();
        __threadfence_system();
        *flag = i + 1;
        __threadfence_system();
        last = gpu_now_ns();
    }
}

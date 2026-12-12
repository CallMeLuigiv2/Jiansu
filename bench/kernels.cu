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

// Shared Same-Source Portable C++17 3-Way Performance Benchmark Core
// Compiled identically across:
//   1. Windows 11 x64 Native Host (host/bench/wsa-bench-host.exe)
//   2. WSA Android 17 Native x86_64 JNI (WsaBenchX86_64.apk -> lib/x86_64/libwsa_bench_jni.so)
//   3. WSA Android 17 Translated arm64-v8a JNI (WsaBenchArm64.apk -> lib/arm64-v8a/libwsa_bench_jni.so)
#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#define WSA_BENCH_ARCH_NAME "arm64-v8a"
#define WSA_BENCH_SIMD_NAME "ARMv8-NEON-128"
#elif defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#define WSA_BENCH_ARCH_NAME "x86_64"
#define WSA_BENCH_SIMD_NAME "x86_64-SSE2-128"
#else
#define WSA_BENCH_ARCH_NAME "generic"
#define WSA_BENCH_SIMD_NAME "scalar-fallback"
#endif

namespace wsa_bench {

struct KernelResult {
    const char* name = "";
    const char* unit = "";
    double cold_first_ms = 0.0;
    double warm_median_ms = 0.0;
    double warm_mean_ms = 0.0;
    double throughput = 0.0;
    uint64_t checksum = 0;
};

struct CpuSuiteResult {
    const char* arch = WSA_BENCH_ARCH_NAME;
    const char* simd = WSA_BENCH_SIMD_NAME;
    KernelResult int_branch;
    KernelResult fp32_gemm;
    KernelResult fp64_gemm;
    KernelResult simd_f32x4;
    KernelResult lz_sha256;
    std::string sha256_hex;
    bool roundtrip_ok = false;
};

inline double ElapsedMs(
    std::chrono::steady_clock::time_point t0,
    std::chrono::steady_clock::time_point t1) {
    return std::chrono::duration<double, std::milli>(t1 - t0).count();
}

// Runtime opaque zero + volatile/memory-clobber sink to prevent DCE, CSE, loop hoisting,
// and clock-read reordering across benchmark timing boundaries.
inline uint32_t BenchOpaqueZero() {
    static volatile uint32_t zero_seed = 0;
    return zero_seed;
}

inline void BenchCompilerBarrier() {
#if defined(__clang__) || defined(__GNUC__)
    asm volatile("" ::: "memory");
#else
    std::atomic_signal_fence(std::memory_order_seq_cst);
#endif
}

inline void BenchDoNotOptimize(uint64_t checksum, double work) {
    static volatile uint64_t sink_u64 = 0;
    static volatile double sink_f64 = 0.0;
    sink_u64 = sink_u64 ^ checksum;
    sink_f64 = sink_f64 + (work * 0.0);
    (void)sink_u64;
    (void)sink_f64;
    BenchCompilerBarrier();
}

// ---------------------------------------------------------------------------
// 1. Scalar Integer Arithmetic & Data-Dependent Branch Mix
// ---------------------------------------------------------------------------
inline uint64_t RunIntBranchOnce(uint32_t outer_rounds, uint64_t* out_ops, uint32_t opaque_zero = 0) {
    constexpr uint32_t kInner = 65536;
    uint64_t acc = 0x9E3779B97F4A7C15ULL ^ static_cast<uint64_t>(opaque_zero);
    uint64_t s0 = 0xD1B54A32D192ED03ULL + static_cast<uint64_t>(opaque_zero);
    uint64_t s1 = 0x94D049BB133111EBULL;

    for (uint32_t r = 0; r < outer_rounds; ++r) {
        uint64_t x = s0 ^ (static_cast<uint64_t>(r) * 0xBF58476D1CE4E5B9ULL);
        for (uint32_t i = 0; i < kInner; ++i) {
            x ^= x >> 12;
            x ^= x << 25;
            x ^= x >> 27;
            uint64_t v = x * 0x2545F4914F6CDD1DULL;
            // Data-dependent multi-way branch mix (exercises branch predictor + DBT basic-block chaining)
            if ((v & 7ULL) == 0ULL) {
                acc = (acc * 1315423911ULL) ^ (v >> 3);
            } else if ((v & 3ULL) == 1ULL) {
                uint64_t c = (v & 0xFFULL) | 1ULL;
                c = (c & 1ULL) ? (3ULL * c + 1ULL) : (c >> 1);
                acc += c ^ (acc >> 17);
            } else if ((v & 1ULL) != 0ULL) {
                uint32_t crc = static_cast<uint32_t>(v ^ acc);
                crc = (crc >> 1) ^ (0x82F63B78U & (0U - (crc & 1U)));
                crc = (crc >> 1) ^ (0x82F63B78U & (0U - (crc & 1U)));
                acc ^= static_cast<uint64_t>(crc) + s1;
            } else {
                acc = ((acc << 7) | (acc >> 57)) + (v ^ i);
            }
        }
        s0 = acc ^ x;
        s1 += 0x517CC1B727220A95ULL;
    }
    // 10 integer/branch logical ops per inner iteration
    *out_ops = static_cast<uint64_t>(outer_rounds) * static_cast<uint64_t>(kInner) * 10ULL;
    return acc;
}

// ---------------------------------------------------------------------------
// 2. Dense Tiled Matrix Multiply (FP32 256x256 & FP64 192x192)
// ---------------------------------------------------------------------------
template <typename Real, int N, int T>
#if defined(__clang__) || defined(__GNUC__)
__attribute__((noinline))
#else
__declspec(noinline)
#endif
inline void RunGemmTileKernel(
    Real* __restrict c,
    const Real* __restrict a,
    const Real* __restrict b,
    Real rep_bias,
    int ii,
    int i_end,
    int kk,
    int k_end,
    int jj) {
    for (int i = ii; i < i_end; ++i) {
        Real* __restrict c_row = c + i * N + jj;
        for (int k = kk; k < k_end; ++k) {
            const Real aik = a[i * N + k] + rep_bias;
            const Real* __restrict b_row = b + k * N + jj;
#if defined(__clang__)
#pragma clang loop vectorize(enable) interleave(enable)
#endif
            for (int j = 0; j < T; ++j) {
                c_row[j] += aik * b_row[j];
            }
        }
    }
}

template <typename Real, int N>
inline uint64_t RunGemmOnce(int repeats, double* out_flops, uint32_t opaque_zero = 0) {
    static_assert(N % 32 == 0, "N must be a multiple of 32");
    std::vector<Real> a(N * N);
    std::vector<Real> b(N * N);
    std::vector<Real> c(N * N, Real(0));

    const int z = static_cast<int>(opaque_zero);
    for (int i = 0; i < N * N; ++i) {
        int u = (((i + z) * 73 + 19) % 97) - 48;
        int v = (((i + z) * 41 + 7) % 89) - 44;
        a[i] = static_cast<Real>(u) * static_cast<Real>(0.03125);
        b[i] = static_cast<Real>(v) * static_cast<Real>(0.03125);
    }

    constexpr int T = 32;
    for (int rep = 0; rep < repeats; ++rep) {
        std::fill(c.begin(), c.end(), Real(0));
        const Real rep_bias = static_cast<Real>(rep) * static_cast<Real>(1e-4);
        for (int ii = 0; ii < N; ii += T) {
            const int i_end = std::min(ii + T, N);
            for (int kk = 0; kk < N; kk += T) {
                const int k_end = std::min(kk + T, N);
                for (int jj = 0; jj < N; jj += T) {
                    RunGemmTileKernel<Real, N, T>(c.data(), a.data(), b.data(), rep_bias, ii, i_end, kk, k_end, jj);
                }
            }
        }
    }

    double trace_sum = 0.0;
    for (int i = 0; i < N; ++i) {
        trace_sum += static_cast<double>(c[i * N + i]) + static_cast<double>(c[i * N + (N - 1 - i)]) * 0.5;
    }
    *out_flops = 2.0 * static_cast<double>(N) * static_cast<double>(N) * static_cast<double>(N) * static_cast<double>(repeats);
    // Quantize to 0.01 to guarantee exact cross-ISA FP associativity checksum agreement
    const int64_t quantized = static_cast<int64_t>(std::llround(trace_sum * 100.0));
    return static_cast<uint64_t>(quantized);
}

// ---------------------------------------------------------------------------
// 3. Explicit 128-bit 4xFP32 SIMD Vector Compute (ARMv8 NEON <-> x86_64 SSE2)
//    Identical lane operations so NEON and SSE2 produce matching checksums!
// ---------------------------------------------------------------------------
inline uint64_t RunSimdF32x4Once(uint32_t passes, double* out_flops, uint32_t opaque_zero = 0) {
    constexpr size_t kFloats = 16384;  // 64 KiB L1/L2 resident vector buffer
    alignas(32) std::array<float, kFloats> x{};
    alignas(32) std::array<float, kFloats> y{};
    const size_t z = static_cast<size_t>(opaque_zero);
    for (size_t i = 0; i < kFloats; ++i) {
        x[i] = static_cast<float>((static_cast<int>((i + z) % 251) - 125)) * 0.0078125f;
        y[i] = static_cast<float>((static_cast<int>(((i + z) * 7) % 241) - 120)) * 0.0078125f;
    }

    const float alpha_s = 0.999755859375f;  // exact binary FP32
    const float beta_s = 0.001953125f;      // 1/512
    const float bias_s = 0.000244140625f;   // 1/4096

#if defined(__aarch64__) || defined(_M_ARM64)
    const float32x4_t v_alpha = vdupq_n_f32(alpha_s);
    const float32x4_t v_beta = vdupq_n_f32(beta_s);
    const float32x4_t v_bias = vdupq_n_f32(bias_s);
    for (uint32_t p = 0; p < passes; ++p) {
        for (size_t i = 0; i < kFloats; i += 16) {
            float32x4_t x0 = vld1q_f32(&x[i + 0]);
            float32x4_t x1 = vld1q_f32(&x[i + 4]);
            float32x4_t x2 = vld1q_f32(&x[i + 8]);
            float32x4_t x3 = vld1q_f32(&x[i + 12]);

            float32x4_t y0 = vld1q_f32(&y[i + 0]);
            float32x4_t y1 = vld1q_f32(&y[i + 4]);
            float32x4_t y2 = vld1q_f32(&y[i + 8]);
            float32x4_t y3 = vld1q_f32(&y[i + 12]);

            // Separate mul + add (matches _mm_mul_ps + _mm_add_ps rounding across NEON & SSE2)
            x0 = vaddq_f32(vmulq_f32(x0, v_alpha), vaddq_f32(vmulq_f32(y0, v_beta), v_bias));
            x1 = vaddq_f32(vmulq_f32(x1, v_alpha), vaddq_f32(vmulq_f32(y1, v_beta), v_bias));
            x2 = vaddq_f32(vmulq_f32(x2, v_alpha), vaddq_f32(vmulq_f32(y2, v_beta), v_bias));
            x3 = vaddq_f32(vmulq_f32(x3, v_alpha), vaddq_f32(vmulq_f32(y3, v_beta), v_bias));

            y0 = vsubq_f32(vmulq_f32(y0, v_alpha), vmulq_f32(x0, v_beta));
            y1 = vsubq_f32(vmulq_f32(y1, v_alpha), vmulq_f32(x1, v_beta));
            y2 = vsubq_f32(vmulq_f32(y2, v_alpha), vmulq_f32(x2, v_beta));
            y3 = vsubq_f32(vmulq_f32(y3, v_alpha), vmulq_f32(x3, v_beta));

            vst1q_f32(&x[i + 0], x0);
            vst1q_f32(&x[i + 4], x1);
            vst1q_f32(&x[i + 8], x2);
            vst1q_f32(&x[i + 12], x3);
            vst1q_f32(&y[i + 0], y0);
            vst1q_f32(&y[i + 4], y1);
            vst1q_f32(&y[i + 8], y2);
            vst1q_f32(&y[i + 12], y3);
        }
    }
#elif defined(__x86_64__) || defined(_M_X64)
    const __m128 v_alpha = _mm_set1_ps(alpha_s);
    const __m128 v_beta = _mm_set1_ps(beta_s);
    const __m128 v_bias = _mm_set1_ps(bias_s);
    for (uint32_t p = 0; p < passes; ++p) {
        for (size_t i = 0; i < kFloats; i += 16) {
            __m128 x0 = _mm_load_ps(&x[i + 0]);
            __m128 x1 = _mm_load_ps(&x[i + 4]);
            __m128 x2 = _mm_load_ps(&x[i + 8]);
            __m128 x3 = _mm_load_ps(&x[i + 12]);

            __m128 y0 = _mm_load_ps(&y[i + 0]);
            __m128 y1 = _mm_load_ps(&y[i + 4]);
            __m128 y2 = _mm_load_ps(&y[i + 8]);
            __m128 y3 = _mm_load_ps(&y[i + 12]);

            x0 = _mm_add_ps(_mm_mul_ps(x0, v_alpha), _mm_add_ps(_mm_mul_ps(y0, v_beta), v_bias));
            x1 = _mm_add_ps(_mm_mul_ps(x1, v_alpha), _mm_add_ps(_mm_mul_ps(y1, v_beta), v_bias));
            x2 = _mm_add_ps(_mm_mul_ps(x2, v_alpha), _mm_add_ps(_mm_mul_ps(y2, v_beta), v_bias));
            x3 = _mm_add_ps(_mm_mul_ps(x3, v_alpha), _mm_add_ps(_mm_mul_ps(y3, v_beta), v_bias));

            y0 = _mm_sub_ps(_mm_mul_ps(y0, v_alpha), _mm_mul_ps(x0, v_beta));
            y1 = _mm_sub_ps(_mm_mul_ps(y1, v_alpha), _mm_mul_ps(x1, v_beta));
            y2 = _mm_sub_ps(_mm_mul_ps(y2, v_alpha), _mm_mul_ps(x2, v_beta));
            y3 = _mm_sub_ps(_mm_mul_ps(y3, v_alpha), _mm_mul_ps(x3, v_beta));

            _mm_store_ps(&x[i + 0], x0);
            _mm_store_ps(&x[i + 4], x1);
            _mm_store_ps(&x[i + 8], x2);
            _mm_store_ps(&x[i + 12], x3);
            _mm_store_ps(&y[i + 0], y0);
            _mm_store_ps(&y[i + 4], y1);
            _mm_store_ps(&y[i + 8], y2);
            _mm_store_ps(&y[i + 12], y3);
        }
    }
#else
    for (uint32_t p = 0; p < passes; ++p) {
        for (size_t i = 0; i < kFloats; ++i) {
            x[i] = (x[i] * alpha_s) + ((y[i] * beta_s) + bias_s);
            y[i] = (y[i] * alpha_s) - (x[i] * beta_s);
        }
    }
#endif

    double sum = 0.0;
    for (size_t i = 0; i < kFloats; i += 8) {
        sum += static_cast<double>(x[i]) + static_cast<double>(y[i]);
    }
    // 7 FP32 ops per element per pass
    *out_flops = static_cast<double>(passes) * static_cast<double>(kFloats) * 7.0;
    return static_cast<uint64_t>(static_cast<int64_t>(std::llround(sum * 1000.0)));
}

// ---------------------------------------------------------------------------
// 4. In-Memory LZ4-Style Block Compression + Decompression + SHA-256 Digest
// ---------------------------------------------------------------------------
namespace detail {

inline uint32_t RotR32(uint32_t v, uint32_t n) {
    return (v >> n) | (v << (32U - n));
}

inline void Sha256Compute(const uint8_t* data, size_t len, uint8_t out[32]) {
    static constexpr uint32_t kK[64] = {
        0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
        0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
        0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
        0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
        0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
        0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
        0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
        0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
    };
    uint32_t h[8] = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U,
    };

    auto process_block = [&](const uint8_t blk[64]) {
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(blk[i * 4 + 0]) << 24) |
                   (static_cast<uint32_t>(blk[i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(blk[i * 4 + 2]) << 8) |
                   (static_cast<uint32_t>(blk[i * 4 + 3]));
        }
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = RotR32(w[i - 15], 7) ^ RotR32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = RotR32(w[i - 2], 17) ^ RotR32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t S1 = RotR32(e, 6) ^ RotR32(e, 11) ^ RotR32(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t temp1 = hh + S1 + ch + kK[i] + w[i];
            uint32_t S0 = RotR32(a, 2) ^ RotR32(a, 13) ^ RotR32(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t temp2 = S0 + maj;
            hh = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    };

    size_t off = 0;
    while (off + 64 <= len) {
        process_block(data + off);
        off += 64;
    }
    uint8_t tail[128]{};
    const size_t rem = len - off;
    if (rem > 0) {
        std::memcpy(tail, data + off, rem);
    }
    tail[rem] = 0x80U;
    const size_t blocks = (rem >= 56) ? 2 : 1;
    const uint64_t bit_len = static_cast<uint64_t>(len) * 8ULL;
    for (int i = 0; i < 8; ++i) {
        tail[blocks * 64 - 1 - i] = static_cast<uint8_t>((bit_len >> (i * 8)) & 0xFFU);
    }
    process_block(tail);
    if (blocks == 2) {
        process_block(tail + 64);
    }
    for (int i = 0; i < 8; ++i) {
        out[i * 4 + 0] = static_cast<uint8_t>((h[i] >> 24) & 0xFFU);
        out[i * 4 + 1] = static_cast<uint8_t>((h[i] >> 16) & 0xFFU);
        out[i * 4 + 2] = static_cast<uint8_t>((h[i] >> 8) & 0xFFU);
        out[i * 4 + 3] = static_cast<uint8_t>(h[i] & 0xFFU);
    }
}

inline uint32_t ReadU32LE(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

// Fast LZ4-style hash-chain compressor + decompressor (endian-neutral byte format)
inline size_t LzCompress(const uint8_t* src, size_t src_len, uint8_t* dst) {
    std::array<int32_t, 4096> htab;
    htab.fill(-1);
    size_t anchor = 0;
    size_t ip = 0;
    size_t op = 0;
    const size_t limit = (src_len > 12) ? (src_len - 12) : 0;

    auto emit_len = [&](size_t l) {
        while (l >= 255) {
            dst[op++] = 255;
            l -= 255;
        }
        dst[op++] = static_cast<uint8_t>(l);
    };

    while (ip < limit) {
        const uint32_t seq = ReadU32LE(src + ip);
        const uint32_t h = (seq * 2654435761U) >> 20;
        const int32_t ref = htab[h];
        htab[h] = static_cast<int32_t>(ip);

        if (ref >= 0 && (ip - static_cast<size_t>(ref)) <= 65535 && ReadU32LE(src + ref) == seq) {
            const size_t lit_len = ip - anchor;
            size_t match_len = 4;
            const size_t max_m = src_len - 5 - ip;
            while (match_len < max_m && src[ref + match_len] == src[ip + match_len]) {
                ++match_len;
            }
            const uint8_t tok_lit = static_cast<uint8_t>(std::min<size_t>(lit_len, 15));
            const uint8_t tok_mat = static_cast<uint8_t>(std::min<size_t>(match_len - 4, 15));
            dst[op++] = static_cast<uint8_t>((tok_lit << 4) | tok_mat);
            if (lit_len >= 15) {
                emit_len(lit_len - 15);
            }
            if (lit_len > 0) {
                std::memcpy(dst + op, src + anchor, lit_len);
                op += lit_len;
            }
            const uint16_t offset = static_cast<uint16_t>(ip - static_cast<size_t>(ref));
            dst[op++] = static_cast<uint8_t>(offset & 0xFFU);
            dst[op++] = static_cast<uint8_t>((offset >> 8) & 0xFFU);
            if (match_len - 4 >= 15) {
                emit_len(match_len - 4 - 15);
            }
            ip += match_len;
            anchor = ip;
        } else {
            ++ip;
        }
    }

    const size_t last_lit = src_len - anchor;
    const uint8_t tok_lit = static_cast<uint8_t>(std::min<size_t>(last_lit, 15));
    dst[op++] = static_cast<uint8_t>(tok_lit << 4);
    if (last_lit >= 15) {
        emit_len(last_lit - 15);
    }
    if (last_lit > 0) {
        std::memcpy(dst + op, src + anchor, last_lit);
        op += last_lit;
    }
    return op;
}

inline size_t LzDecompress(const uint8_t* src, size_t src_len, uint8_t* dst, size_t dst_cap) {
    size_t ip = 0;
    size_t op = 0;
    while (ip < src_len) {
        const uint8_t token = src[ip++];
        size_t lit_len = token >> 4;
        if (lit_len == 15) {
            uint8_t s = 255;
            while (ip < src_len && s == 255) {
                s = src[ip++];
                lit_len += s;
            }
        }
        if (ip + lit_len > src_len || op + lit_len > dst_cap) {
            return 0;
        }
        std::memcpy(dst + op, src + ip, lit_len);
        ip += lit_len;
        op += lit_len;
        if (ip >= src_len) {
            break;
        }
        if (ip + 2 > src_len) {
            return 0;
        }
        const uint16_t offset = static_cast<uint16_t>(src[ip]) | (static_cast<uint16_t>(src[ip + 1]) << 8);
        ip += 2;
        if (offset == 0 || offset > op) {
            return 0;
        }
        size_t match_len = (token & 0x0FU) + 4;
        if ((token & 0x0FU) == 15) {
            uint8_t s = 255;
            while (ip < src_len && s == 255) {
                s = src[ip++];
                match_len += s;
            }
        }
        if (op + match_len > dst_cap) {
            return 0;
        }
        size_t ref = op - offset;
        for (size_t k = 0; k < match_len; ++k) {
            dst[op++] = dst[ref++];
        }
    }
    return op;
}

}  // namespace detail

inline void BuildDeterministicCorpus(std::vector<uint8_t>& buf, size_t size_bytes) {
    buf.resize(size_bytes);
    static constexpr const char* kPhrases[8] = {
        "org.wsa.whp.zerocopy.d3d11.vulkan.ranchu.gfxstream:",
        "android.app.ActivityEmbedding.TaskFragmentBounds:",
        "NativeBridgeCallbacks.libndk_translation.arm64-v8a:",
        "virtio_snd.wasapi.shared_loopback_48000hz_stereo:",
        "PIPE_REJECT_REMOTE_CLIENTS.MediumIntegrity.S-1-16-8192:",
        "SwapChainPanel.IDXGISwapChain3.SharedNtHandleFence:",
        "binfmt_misc:/system/bin/ndk_translation_program_runner:",
        "WsaSharedDocumentsProvider.WindowsShared.ToastBridge:",
    };
    size_t pos = 0;
    uint32_t rng = 0x20261231U;
    while (pos < size_bytes) {
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        if ((rng & 3U) != 0U) {
            const char* p = kPhrases[rng & 7U];
            const size_t l = std::min(std::strlen(p), size_bytes - pos);
            std::memcpy(buf.data() + pos, p, l);
            pos += l;
        } else {
            const size_t run = std::min<size_t>(16 + (rng & 31U), size_bytes - pos);
            for (size_t i = 0; i < run; ++i) {
                rng = rng * 1664525U + 1013904223U;
                buf[pos++] = static_cast<uint8_t>(rng >> 24);
            }
        }
    }
}

inline uint64_t RunLzSha256Once(
    const std::vector<uint8_t>& corpus,
    std::vector<uint8_t>& comp_buf,
    std::vector<uint8_t>& decomp_buf,
    uint32_t rounds,
    double* out_mib,
    std::string* out_hex,
    bool* out_ok) {
    uint8_t digest[32]{};
    bool ok = true;
    size_t comp_len = 0;
    for (uint32_t r = 0; r < rounds; ++r) {
        comp_len = detail::LzCompress(corpus.data(), corpus.size(), comp_buf.data());
        const size_t dec_len = detail::LzDecompress(comp_buf.data(), comp_len, decomp_buf.data(), decomp_buf.size());
        if (dec_len != corpus.size()) {
            ok = false;
        }
        detail::Sha256Compute(decomp_buf.data(), dec_len, digest);
    }
    if (ok && std::memcmp(corpus.data(), decomp_buf.data(), corpus.size()) != 0) {
        ok = false;
    }

    char hex[65]{};
    for (int i = 0; i < 32; ++i) {
        std::snprintf(hex + i * 2, 3, "%02x", digest[i]);
    }
    *out_hex = hex;
    *out_ok = ok;
    // Logical payload processed per round: compress (1x) + decompress (1x) + SHA-256 (1x) = 3x corpus bytes
    *out_mib = (static_cast<double>(corpus.size()) * 3.0 * static_cast<double>(rounds)) / (1024.0 * 1024.0);

    uint64_t csum = 0;
    for (int i = 0; i < 8; ++i) {
        csum = (csum << 8) | digest[i];
    }
    return csum ^ static_cast<uint64_t>(comp_len);
}

// ---------------------------------------------------------------------------
// Generic Cold + Warm Benchmark Harness
// ---------------------------------------------------------------------------
template <typename Fn>
inline KernelResult MeasureKernel(
    const char* name,
    const char* unit,
    int warm_samples,
    double scale_divisor,
    Fn&& fn) {
    KernelResult res;
    res.name = name;
    res.unit = unit;

    double work_amount = 0.0;
    const uint32_t cold_zero = BenchOpaqueZero();
    const auto c0 = std::chrono::steady_clock::now();
    BenchCompilerBarrier();
    const uint64_t cold_cs = fn(cold_zero, &work_amount);
    BenchDoNotOptimize(cold_cs, work_amount);
    const auto c1 = std::chrono::steady_clock::now();
    res.checksum = cold_cs;
    res.cold_first_ms = ElapsedMs(c0, c1);

    std::vector<double> samples;
    samples.reserve(warm_samples);
    double sum_ms = 0.0;
    for (int i = 0; i < warm_samples; ++i) {
        double w = 0.0;
        const uint32_t warm_zero = BenchOpaqueZero();
        const auto t0 = std::chrono::steady_clock::now();
        BenchCompilerBarrier();
        const uint64_t cs = fn(warm_zero, &w);
        BenchDoNotOptimize(cs, w);
        const auto t1 = std::chrono::steady_clock::now();
        res.checksum = cs;
        work_amount = w;
        const double ms = ElapsedMs(t0, t1);
        samples.push_back(ms);
        sum_ms += ms;
    }
    std::sort(samples.begin(), samples.end());
    res.warm_median_ms = samples[samples.size() / 2];
    res.warm_mean_ms = sum_ms / static_cast<double>(samples.size());
    const double sec = std::max(1e-9, res.warm_median_ms / 1000.0);
    res.throughput = (work_amount / scale_divisor) / sec;
    return res;
}

inline CpuSuiteResult RunCpuBenchmarkSuite(int warm_samples = 5) {
    CpuSuiteResult suite;

    suite.int_branch = MeasureKernel(
        "int_branch",
        "Mops/s",
        warm_samples,
        1e6,
        [](uint32_t z, double* work) -> uint64_t {
            uint64_t ops = 0;
            const uint64_t cs = RunIntBranchOnce(48 + z, &ops, z);
            *work = static_cast<double>(ops);
            return cs;
        });

    suite.fp32_gemm = MeasureKernel(
        "fp32_gemm_256",
        "GFLOPS",
        warm_samples,
        1e9,
        [](uint32_t z, double* work) -> uint64_t {
            return RunGemmOnce<float, 256>(3 + static_cast<int>(z), work, z);
        });

    suite.fp64_gemm = MeasureKernel(
        "fp64_gemm_192",
        "GFLOPS",
        warm_samples,
        1e9,
        [](uint32_t z, double* work) -> uint64_t {
            return RunGemmOnce<double, 192>(3 + static_cast<int>(z), work, z);
        });

    suite.simd_f32x4 = MeasureKernel(
        "simd_f32x4",
        "GFLOPS",
        warm_samples,
        1e9,
        [](uint32_t z, double* work) -> uint64_t {
            return RunSimdF32x4Once(768 + z, work, z);
        });

    std::vector<uint8_t> corpus;
    BuildDeterministicCorpus(corpus, 2 * 1024 * 1024);  // 2 MiB deterministic corpus (6 MiB logical work/round * 3 rounds = 18 MiB/sample)
    std::vector<uint8_t> comp_buf(corpus.size() + corpus.size() / 8 + 4096);
    std::vector<uint8_t> decomp_buf(corpus.size());

    suite.lz_sha256 = MeasureKernel(
        "lz_sha256",
        "MiB/s",
        warm_samples,
        1.0,
        [&](uint32_t z, double* work) -> uint64_t {
            return RunLzSha256Once(
                corpus, comp_buf, decomp_buf, 3 + static_cast<int>(z), work, &suite.sha256_hex, &suite.roundtrip_ok);
        });

    return suite;
}

inline std::string FormatKernelJson(const KernelResult& k) {
    char buf[384];
    std::snprintf(
        buf,
        sizeof(buf),
        "{\"unit\":\"%s\",\"cold_first_ms\":%.3f,\"warm_median_ms\":%.3f,\"warm_mean_ms\":%.3f,\"throughput\":%.3f,\"checksum\":\"%016llx\"}",
        k.unit,
        k.cold_first_ms,
        k.warm_median_ms,
        k.warm_mean_ms,
        k.throughput,
        static_cast<unsigned long long>(k.checksum));
    return buf;
}

inline std::string FormatCpuSuiteJson(const CpuSuiteResult& s) {
    std::string out = "{";
    out += "\"arch\":\"" + std::string(s.arch) + "\",";
    out += "\"simd\":\"" + std::string(s.simd) + "\",";
    out += "\"roundtrip_ok\":" + std::string(s.roundtrip_ok ? "true" : "false") + ",";
    out += "\"sha256\":\"" + s.sha256_hex + "\",";
    out += "\"kernels\":{";
    out += "\"int_branch\":" + FormatKernelJson(s.int_branch) + ",";
    out += "\"fp32_gemm_256\":" + FormatKernelJson(s.fp32_gemm) + ",";
    out += "\"fp64_gemm_192\":" + FormatKernelJson(s.fp64_gemm) + ",";
    out += "\"simd_f32x4\":" + FormatKernelJson(s.simd_f32x4) + ",";
    out += "\"lz_sha256\":" + FormatKernelJson(s.lz_sha256);
    out += "}}";
    return out;
}

// ---------------------------------------------------------------------------
// Shared 3D Benchmark Scene Geometry Generator (27 Rotating Lit 3D Cubes)
// Identical 27 * 36 = 972 vertices (xyz + normal + rgb = 9 floats/vertex)
// rendered by Host D3D11 and Guest GLES 3.0 (x86_64 & arm64-v8a)!
// ---------------------------------------------------------------------------
inline std::vector<float> BuildBenchmarkSceneVertices() {
    struct FaceDef {
        float v[6][3];
        float n[3];
        float c[3];
    };
    static constexpr FaceDef kFaces[6] = {
        {{{-1, -1, 1}, {1, -1, 1}, {1, 1, 1}, {-1, -1, 1}, {1, 1, 1}, {-1, 1, 1}}, {0, 0, 1}, {0.95f, 0.36f, 0.22f}},
        {{{1, -1, -1}, {-1, -1, -1}, {-1, 1, -1}, {1, -1, -1}, {-1, 1, -1}, {1, 1, -1}}, {0, 0, -1}, {0.16f, 0.80f, 0.95f}},
        {{{-1, -1, -1}, {-1, -1, 1}, {-1, 1, 1}, {-1, -1, -1}, {-1, 1, 1}, {-1, 1, -1}}, {-1, 0, 0}, {0.22f, 0.88f, 0.46f}},
        {{{1, -1, 1}, {1, -1, -1}, {1, 1, -1}, {1, -1, 1}, {1, 1, -1}, {1, 1, 1}}, {1, 0, 0}, {0.98f, 0.78f, 0.18f}},
        {{{-1, 1, 1}, {1, 1, 1}, {1, 1, -1}, {-1, 1, 1}, {1, 1, -1}, {-1, 1, -1}}, {0, 1, 0}, {0.72f, 0.36f, 0.96f}},
        {{{-1, -1, -1}, {1, -1, -1}, {1, -1, 1}, {-1, -1, -1}, {1, -1, 1}, {-1, -1, 1}}, {0, -1, 0}, {0.24f, 0.50f, 0.98f}},
    };

    std::vector<float> out;
    out.reserve(27 * 36 * 9);
    constexpr float kScale = 0.28f;
    constexpr float kSpacing = 0.86f;
    for (int gz = -1; gz <= 1; ++gz) {
        for (int gy = -1; gy <= 1; ++gy) {
            for (int gx = -1; gx <= 1; ++gx) {
                const float ox = static_cast<float>(gx) * kSpacing;
                const float oy = static_cast<float>(gy) * kSpacing;
                const float oz = static_cast<float>(gz) * kSpacing;
                const float tint = 0.82f + 0.06f * static_cast<float>((gx + 1) + (gy + 1));
                for (const auto& f : kFaces) {
                    for (int k = 0; k < 6; ++k) {
                        out.push_back(ox + f.v[k][0] * kScale);
                        out.push_back(oy + f.v[k][1] * kScale);
                        out.push_back(oz + f.v[k][2] * kScale);
                        out.push_back(f.n[0]);
                        out.push_back(f.n[1]);
                        out.push_back(f.n[2]);
                        out.push_back(std::min(1.0f, f.c[0] * tint));
                        out.push_back(std::min(1.0f, f.c[1] * tint));
                        out.push_back(std::min(1.0f, f.c[2] * tint));
                    }
                }
            }
        }
    }
    return out;
}

inline void Mat4Identity(float m[16]) {
    std::memset(m, 0, 16 * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

inline void Mat4Mul(const float a[16], const float b[16], float out[16]) {
    float r[16]{};
    // Column-major (OpenGL convention; passed column-major to both GLES and HLSL column_major)
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            r[col * 4 + row] =
                a[0 * 4 + row] * b[col * 4 + 0] +
                a[1 * 4 + row] * b[col * 4 + 1] +
                a[2 * 4 + row] * b[col * 4 + 2] +
                a[3 * 4 + row] * b[col * 4 + 3];
        }
    }
    std::memcpy(out, r, sizeof(r));
}

inline void Mat4PerspectiveGL(float fovy_rad, float aspect, float znear, float zfar, float out[16]) {
    std::memset(out, 0, 16 * sizeof(float));
    const float f = 1.0f / std::tan(fovy_rad * 0.5f);
    out[0] = f / aspect;
    out[5] = f;
    out[10] = (zfar + znear) / (znear - zfar);
    out[11] = -1.0f;
    out[14] = (2.0f * zfar * znear) / (znear - zfar);
}

inline void Mat4Translate(float tx, float ty, float tz, float out[16]) {
    Mat4Identity(out);
    out[12] = tx;
    out[13] = ty;
    out[14] = tz;
}

inline void Mat4RotateYX(float yaw_rad, float pitch_rad, float out[16]) {
    const float cy = std::cos(yaw_rad), sy = std::sin(yaw_rad);
    const float cx = std::cos(pitch_rad), sx = std::sin(pitch_rad);
    float ry[16]{};
    Mat4Identity(ry);
    ry[0] = cy;  ry[8] = sy;
    ry[2] = -sy; ry[10] = cy;

    float rx[16]{};
    Mat4Identity(rx);
    rx[5] = cx; rx[9] = -sx;
    rx[6] = sx; rx[10] = cx;
    Mat4Mul(ry, rx, out);
}

inline void ComputeSceneMvp(float time_sec, float aspect, float extra_yaw, float extra_pitch, float zoom_z, float out_mvp[16], float out_model[16]) {
    float proj[16], view[16], mv[16];
    Mat4PerspectiveGL(0.78539816f, std::max(0.2f, aspect), 0.2f, 30.0f, proj);
    Mat4Translate(0.0f, 0.0f, zoom_z, view);
    Mat4RotateYX(time_sec * 1.15f + extra_yaw, time_sec * 0.72f + extra_pitch, out_model);
    Mat4Mul(view, out_model, mv);
    Mat4Mul(proj, mv, out_mvp);
}

}  // namespace wsa_bench

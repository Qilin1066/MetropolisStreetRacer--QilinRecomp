// Four registers at once: the host's vectors (SSE2, NEON, or none) with guest.hpp's rules for
// floating point (a denormalised number is zero, NaN is the default one, ftrv's sums in double and
// rounded once), for the ports' native versions of the games' busiest routines
// (wheeler/src/points.cpp, msr/src/scene.cpp). Their tests compile those files a second time with
// QILIN_VECTORS_SCALAR, without vectors, and compare the two.
#pragma once

#include <cstring>

#include "guest.hpp"

#ifdef QILIN_VECTORS_SCALAR
#define QILIN_VECTORS vectors_scalar  // (another name: a test has both)
#else
#define QILIN_VECTORS vectors_host
#endif

namespace qilin::rt::QILIN_VECTORS {

#if defined(QILIN_FTRV_SSE2) && !defined(QILIN_VECTORS_SCALAR)
using Four = __m128;
using Half = __m128d;
inline Four four(const uint32_t* w) { return _mm_castsi128_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(w))); }
inline void store(uint32_t* w, Four v) { _mm_storeu_si128(reinterpret_cast<__m128i*>(w), _mm_castps_si128(v)); }
inline Four flushed(Four v) { return _mm_castsi128_ps(flush4(_mm_castps_si128(v))); }
// A result as the SH-4 leaves it (out).
inline Four result(Four v) {
    const __m128i nan = _mm_castps_si128(_mm_cmpunord_ps(v, v));
    return _mm_castsi128_ps(_mm_or_si128(_mm_andnot_si128(nan, flush4(_mm_castps_si128(v))),
                                         _mm_and_si128(nan, _mm_set1_epi32(static_cast<int>(kDefaultNan)))));
}
inline Half low(Four v) { return _mm_cvtps_pd(v); }
inline Half high(Four v) { return _mm_cvtps_pd(_mm_movehl_ps(v, v)); }
inline Half times(Half a, Half b) { return _mm_mul_pd(a, b); }
inline Half plus(Half a, Half b) { return _mm_add_pd(a, b); }
inline Four rounded(Half lo, Half hi) { return _mm_movelh_ps(_mm_cvtpd_ps(lo), _mm_cvtpd_ps(hi)); }
template <int K>
inline Half lane_twice(Four v) {
    return _mm_cvtps_pd(_mm_shuffle_ps(v, v, _MM_SHUFFLE(K, K, K, K)));
}
// 1 / v[K], in all four; a product. (v, i: results, so not denormalised.)
template <int K = 0>
inline Four inverse(Four v) {
    return result(_mm_div_ps(_mm_set1_ps(1.0f), _mm_shuffle_ps(v, v, _MM_SHUFFLE(K, K, K, K))));
}
inline Four product(Four v, Four i) { return result(_mm_mul_ps(v, i)); }
// v[0], v[1] * i, v[2] * i, i.
inline Four divided(Four v, Four i) {
    const Four p = result(_mm_mul_ps(v, i));
    return _mm_shuffle_ps(_mm_move_ss(p, v), _mm_shuffle_ps(p, i, _MM_SHUFFLE(0, 0, 2, 2)), _MM_SHUFFLE(2, 0, 1, 0));
}
inline Four last_of(Four v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 3, 3, 3)); }
// v[0], v[1], v[2], i.
inline Four with_last(Four v, Four i) { return _mm_shuffle_ps(v, _mm_shuffle_ps(v, i, _MM_SHUFFLE(0, 0, 2, 2)), _MM_SHUFFLE(2, 0, 1, 0)); }
#elif defined(QILIN_FTRV_NEON) && !defined(QILIN_VECTORS_SCALAR)
using Four = float32x4_t;
using Half = float64x2_t;
inline Four four(const uint32_t* w) { return vreinterpretq_f32_u32(vld1q_u32(w)); }
inline void store(uint32_t* w, Four v) { vst1q_u32(w, vreinterpretq_u32_f32(v)); }
inline Four flushed(Four v) { return vreinterpretq_f32_u32(flush4(vreinterpretq_u32_f32(v))); }
inline Four result(Four v) {
    return vreinterpretq_f32_u32(vbslq_u32(vceqq_f32(v, v), flush4(vreinterpretq_u32_f32(v)), vdupq_n_u32(kDefaultNan)));
}
inline Half low(Four v) { return vcvt_f64_f32(vget_low_f32(v)); }
inline Half high(Four v) { return vcvt_high_f64_f32(v); }
inline Half times(Half a, Half b) { return vmulq_f64(a, b); }
inline Half plus(Half a, Half b) { return vaddq_f64(a, b); }
inline Four rounded(Half lo, Half hi) { return vcvt_high_f32_f64(vcvt_f32_f64(lo), hi); }
template <int K>
inline Half lane_twice(Four v) {
    return vcvt_f64_f32(vdup_laneq_f32(v, K));
}
template <int K = 0>
inline Four inverse(Four v) {
    return result(vdivq_f32(vdupq_n_f32(1.0f), vdupq_laneq_f32(v, K)));
}
inline Four product(Four v, Four i) { return result(vmulq_f32(v, i)); }
inline Four last_of(Four v) { return vdupq_laneq_f32(v, 3); }
inline Four with_last(Four v, Four i) { return vcopyq_laneq_f32(v, 3, i, 3); }
inline Four divided(Four v, Four i) { return with_last(vcopyq_laneq_f32(result(vmulq_f32(v, i)), 0, v, 0), i); }
#else
struct Four {
    uint32_t w[4];
};
struct Half {
    double a, b;
};
inline double wide(uint32_t b) { return static_cast<double>(f32(b)); }
inline Four four(const uint32_t* w) { return {{w[0], w[1], w[2], w[3]}}; }
inline void store(uint32_t* w, Four v) { std::memcpy(w, v.w, 16); }
inline Four flushed(Four v) { return {{flush(v.w[0]), flush(v.w[1]), flush(v.w[2]), flush(v.w[3])}}; }
inline Four result(Four v) { return {{out(f32(v.w[0])), out(f32(v.w[1])), out(f32(v.w[2])), out(f32(v.w[3]))}}; }
inline Half low(Four v) { return {wide(v.w[0]), wide(v.w[1])}; }
inline Half high(Four v) { return {wide(v.w[2]), wide(v.w[3])}; }
inline Half times(Half a, Half b) { return {a.a * b.a, a.b * b.b}; }
inline Half plus(Half a, Half b) { return {a.a + b.a, a.b + b.b}; }
inline Four rounded(Half lo, Half hi) {
    const auto single = [](double d) { return b32(static_cast<float>(d)); };
    return {{single(lo.a), single(lo.b), single(hi.a), single(hi.b)}};
}
template <int K>
inline Half lane_twice(Four v) {
    return {wide(v.w[K]), wide(v.w[K])};
}
template <int K = 0>
inline Four inverse(Four v) {
    const uint32_t i = fdiv(0x3F800000u, v.w[K]);
    return {{i, i, i, i}};
}
inline Four product(Four v, Four i) {
    return {{fmul(v.w[0], i.w[0]), fmul(v.w[1], i.w[1]), fmul(v.w[2], i.w[2]), fmul(v.w[3], i.w[3])}};
}
inline Four last_of(Four v) { return {{v.w[3], v.w[3], v.w[3], v.w[3]}}; }
inline Four with_last(Four v, Four i) { return {{v.w[0], v.w[1], v.w[2], i.w[3]}}; }
inline Four divided(Four v, Four i) { return {{v.w[0], fmul(v.w[1], i.w[1]), fmul(v.w[2], i.w[2]), i.w[3]}}; }
#endif

// ftrv's matrix (XF), its elements in double, made ready once for many points.
struct Matrix {
    Half lo[4], hi[4];
    explicit Matrix(const uint32_t* xf) {
        for (unsigned k = 0; k < 4; ++k) {
            const Four column = flushed(four(xf + 4 * k));
            lo[k] = low(column), hi[k] = high(column);
        }
    }
    // ftrv of v.
    Four of(Four v) const {
        v = flushed(v);
        const Half x = lane_twice<0>(v), y = lane_twice<1>(v), z = lane_twice<2>(v), w = lane_twice<3>(v);
        return result(rounded(plus(plus(plus(times(lo[0], x), times(lo[1], y)), times(lo[2], z)), times(lo[3], w)),
                              plus(plus(plus(times(hi[0], x), times(hi[1], y)), times(hi[2], z)), times(hi[3], w))));
    }
    // ftrv of (v[0], v[1], v[2], 1).
    Four operator()(Four v) const {
        v = flushed(v);
        const Half x = lane_twice<0>(v), y = lane_twice<1>(v), z = lane_twice<2>(v);
        return result(rounded(plus(plus(plus(times(lo[0], x), times(lo[1], y)), times(lo[2], z)), lo[3]),
                              plus(plus(plus(times(hi[0], x), times(hi[1], y)), times(hi[2], z)), hi[3])));
    }
};

// ---- one register at a time ----
// (Bits, as the context has them. A `done` operand is a result, so not denormalised: not flushed.)

// A result as the SH-4 leaves it (rt::out).
inline uint32_t clean(float f) {
    const uint32_t b = b32(f);
    if ((((b >> 23) + 1u) & 0xFFu) <= 1u) [[unlikely]] return rt::out(f);  // 0, denormalised, infinite, NaN
    return b;
}
inline uint32_t add_done(uint32_t n, uint32_t m) { return clean(f32(n) + f32(m)); }
inline uint32_t add(uint32_t n, uint32_t m) { return add_done(in(n), in(m)); }
inline uint32_t less_itself(uint32_t n) { return clean(f32(in(n)) - f32(in(n))); }
// fmac with 0 to add: the product, rounded once; one of zeros is 0, and one too small a zero of its
// own sign. (std::fma is a call on x86-64.)
inline uint32_t product_and_0(uint32_t n, uint32_t done) {
    const float a = f32(in(n)), b = f32(done), p = a * b;
    if (p == 0.0f) [[unlikely]] return a == 0.0f || b == 0.0f ? 0u : b32(p);
    return clean(p);
}
inline bool above_0(uint32_t done) { return f32(done) > 0.0f; }

}  // namespace qilin::rt::QILIN_VECTORS

namespace qilin::rt {
namespace vectors = QILIN_VECTORS;
}

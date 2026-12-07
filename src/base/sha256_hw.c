/* Owns the hardware SHA-256 rounds of base/sha256_hw.h: the x86 SHA extensions and the Arm SHA-2 instructions. The
 * processor is asked once, at run time, so one binary runs everywhere. */
#include "base/sha256_hw.h"

#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#include <immintrin.h>
#define MS_SHA256_X86 1
#elif defined(__aarch64__) && (defined(__linux__) || defined(__APPLE__))
#include <arm_neon.h>
#if defined(__linux__)
#include <sys/auxv.h>
#endif
#define MS_SHA256_ARM 1
#endif

#ifdef MS_SHA256_X86

static __m128i load128(const void *p) {
  __m128i v;
  __builtin_memcpy(&v, p, sizeof v);
  return v;
}

static void store128(void *p, __m128i v) {
  __builtin_memcpy(p, &v, sizeof v);
}

__attribute__((target("sha,sse4.1,ssse3"))) static void compress_x86(uint32_t state[8], const uint8_t *blocks,
                                                                       size_t count) {
  const __m128i swap = _mm_set_epi64x(0x0c0d0e0f08090a0bLL, 0x0405060700010203LL);
  /* The instructions keep the state as ABEF and CDGH. */
  __m128i tmp = _mm_shuffle_epi32(load128(&state[0]), 0xB1);
  __m128i s1 = _mm_shuffle_epi32(load128(&state[4]), 0x1B);
  __m128i s0 = _mm_alignr_epi8(tmp, s1, 8);
  s1 = _mm_blend_epi16(s1, tmp, 0xF0);
  for (; count > 0; count--, blocks += 64) {
    const __m128i abef = s0;
    const __m128i cdgh = s1;
    __m128i w[4];
    for (int g = 0; g < 16; g++) {
      if (g < 4) {
        w[g] = _mm_shuffle_epi8(load128(blocks + 16 * g), swap);
      } else {
        /* W[g] from W[g-4] .. W[g-1], which sit in w[g & 3] .. w[(g + 3) & 3]. */
        const __m128i joined = _mm_alignr_epi8(w[(g + 3) & 3], w[(g + 2) & 3], 4);
        w[g & 3] = _mm_sha256msg2_epu32(_mm_add_epi32(_mm_sha256msg1_epu32(w[g & 3], w[(g + 1) & 3]), joined),
                                        w[(g + 3) & 3]);
      }
      __m128i msg = _mm_add_epi32(w[g & 3], load128(&ms_sha256_rounds[4 * g]));
      s1 = _mm_sha256rnds2_epu32(s1, s0, msg);
      msg = _mm_shuffle_epi32(msg, 0x0E);
      s0 = _mm_sha256rnds2_epu32(s0, s1, msg);
    }
    s0 = _mm_add_epi32(s0, abef);
    s1 = _mm_add_epi32(s1, cdgh);
  }
  tmp = _mm_shuffle_epi32(s0, 0x1B);
  s1 = _mm_shuffle_epi32(s1, 0xB1);
  s0 = _mm_blend_epi16(tmp, s1, 0xF0);
  s1 = _mm_alignr_epi8(s1, tmp, 8);
  store128(&state[0], s0);
  store128(&state[4], s1);
}

static bool x86_has_sha(void) {
  unsigned eax = 0, ebx = 0, ecx = 0, edx = 0;
  if (!__get_cpuid(1, &eax, &ebx, &ecx, &edx) || (ecx & (1u << 9)) == 0 || (ecx & (1u << 19)) == 0) {
    return false; /* SSSE3 and SSE4.1 */
  }
  if (__get_cpuid_max(0, NULL) < 7) {
    return false;
  }
  __cpuid_count(7, 0, eax, ebx, ecx, edx);
  return (ebx & (1u << 29)) != 0;
}

MsSha256Compress ms_sha256_hw_compress(void) {
  return x86_has_sha() ? compress_x86 : NULL;
}

#elif defined(MS_SHA256_ARM)

__attribute__((target("sha2"))) static void compress_arm(uint32_t state[8], const uint8_t *blocks, size_t count) {
  uint32x4_t s0 = vld1q_u32(&state[0]);
  uint32x4_t s1 = vld1q_u32(&state[4]);
  for (; count > 0; count--, blocks += 64) {
    const uint32x4_t abcd = s0;
    const uint32x4_t efgh = s1;
    uint32x4_t w[4];
    for (int g = 0; g < 16; g++) {
      if (g < 4) {
        w[g] = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(blocks + 16 * g)));
      } else {
        /* W[g] from W[g-4] .. W[g-1], which sit in w[g & 3] .. w[(g + 3) & 3]. */
        w[g & 3] = vsha256su1q_u32(vsha256su0q_u32(w[g & 3], w[(g + 1) & 3]), w[(g + 2) & 3], w[(g + 3) & 3]);
      }
      const uint32x4_t msg = vaddq_u32(w[g & 3], vld1q_u32(&ms_sha256_rounds[4 * g]));
      const uint32x4_t before = s0;
      s0 = vsha256hq_u32(s0, s1, msg);
      s1 = vsha256h2q_u32(s1, before, msg);
    }
    s0 = vaddq_u32(s0, abcd);
    s1 = vaddq_u32(s1, efgh);
  }
  vst1q_u32(&state[0], s0);
  vst1q_u32(&state[4], s1);
}

MsSha256Compress ms_sha256_hw_compress(void) {
#if defined(__linux__)
  return (getauxval(AT_HWCAP) & (1ul << 6)) != 0 ? compress_arm : NULL; /* HWCAP_SHA2 */
#else
  return compress_arm; /* every Apple silicon core has them */
#endif
}

#else

MsSha256Compress ms_sha256_hw_compress(void) {
  return NULL;
}

#endif

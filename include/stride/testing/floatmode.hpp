/*
    Stride is licensed under the terms of the GNU Affero General Public License
   version 3.

    Copyright (C) 2022-2026 Andres Cabrera
    All rights reserved.
*/

// The floating-point mode of the calling thread, for a domain's
// _FlushDenormals setting: stridetest runs a test's domain in the mode its
// driver would (the Desktop runtime's stride_host_flush_denormals does the
// same for drivers).

#ifndef STRIDE_TESTING_FLOATMODE_HPP
#define STRIDE_TESTING_FLOATMODE_HPP

#include <cstdint>

#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86) ||             \
    (defined(__i386__) && defined(__SSE__))
#include <xmmintrin.h>
#define STRIDE_TEST_FP_X86 1
#elif defined(_M_ARM64) || defined(__aarch64__)
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif
#define STRIDE_TEST_FP_AARCH64 1
#elif defined(__arm__) && defined(__ARM_FP)
#define STRIDE_TEST_FP_ARM32 1
#endif

namespace strd::test {

// The control register as it was before a change
struct FloatMode {
  uint64_t bits{0};
  bool valid{false}; // false when nothing was changed
};

namespace detail {
#if STRIDE_TEST_FP_X86
// MXCSR FTZ (results) and DAZ (inputs)
constexpr uint64_t kFlushBits = 0x8040;
inline uint64_t readFloatControl() { return _mm_getcsr(); }
inline void writeFloatControl(uint64_t bits) {
  _mm_setcsr(static_cast<unsigned int>(bits));
}
#elif STRIDE_TEST_FP_AARCH64
// FPCR FZ
constexpr uint64_t kFlushBits = uint64_t(1) << 24;
#if defined(_MSC_VER) && !defined(__clang__)
inline uint64_t readFloatControl() {
  return _ReadStatusReg(ARM64_SYSREG(3, 3, 4, 4, 0));
}
inline void writeFloatControl(uint64_t bits) {
  _WriteStatusReg(ARM64_SYSREG(3, 3, 4, 4, 0), static_cast<__int64>(bits));
}
#else
inline uint64_t readFloatControl() {
  uint64_t bits;
  __asm__ volatile("mrs %0, fpcr" : "=r"(bits));
  return bits;
}
inline void writeFloatControl(uint64_t bits) {
  __asm__ volatile("msr fpcr, %0" : : "r"(bits));
}
#endif
#elif STRIDE_TEST_FP_ARM32
// FPSCR FZ
constexpr uint64_t kFlushBits = uint64_t(1) << 24;
inline uint64_t readFloatControl() {
  uint32_t bits;
  __asm__ volatile("vmrs %0, fpscr" : "=r"(bits));
  return bits;
}
inline void writeFloatControl(uint64_t bits) {
  uint32_t value = static_cast<uint32_t>(bits);
  __asm__ volatile("vmsr fpscr, %0" : : "r"(value));
}
#endif
} // namespace detail

inline bool canFlushDenormals() {
#if STRIDE_TEST_FP_X86 || STRIDE_TEST_FP_AARCH64 || STRIDE_TEST_FP_ARM32
  return true;
#else
  return false;
#endif
}

// Subnormal numbers are zero (on) or IEEE numbers (off) on this thread.
// Returns the mode it replaced, for restoreFloatMode.
inline FloatMode flushDenormals(bool on) {
  FloatMode previous;
#if STRIDE_TEST_FP_X86 || STRIDE_TEST_FP_AARCH64 || STRIDE_TEST_FP_ARM32
  previous.bits = detail::readFloatControl();
  previous.valid = true;
  detail::writeFloatControl(on ? (previous.bits | detail::kFlushBits)
                               : (previous.bits & ~detail::kFlushBits));
#else
  (void)on;
#endif
  return previous;
}

inline void restoreFloatMode(FloatMode mode) {
#if STRIDE_TEST_FP_X86 || STRIDE_TEST_FP_AARCH64 || STRIDE_TEST_FP_ARM32
  if (mode.valid) {
    detail::writeFloatControl(mode.bits);
  }
#else
  (void)mode;
#endif
}

// Whether this thread treats subnormal numbers as zero now
inline bool flushingDenormals() {
#if STRIDE_TEST_FP_X86 || STRIDE_TEST_FP_AARCH64 || STRIDE_TEST_FP_ARM32
  return (detail::readFloatControl() & detail::kFlushBits) ==
         detail::kFlushBits;
#else
  return false;
#endif
}

} // namespace strd::test

#endif // STRIDE_TESTING_FLOATMODE_HPP

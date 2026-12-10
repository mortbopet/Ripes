#pragma once

#ifdef _MSC_VER
#include <intrin.h>
#endif

#include <cstdint>

#include "VSRTL/interface/vsrtl_defines.h"

namespace Ripes {

// Upper XLEN bits of the 2*XLEN-bit product, as returned by the MULH, MULHU
// and MULHSU instructions. Shared by the ALUs of the RISC-V processor models.

/// MULH: signed * signed.
template <unsigned XLEN>
vsrtl::VSRTL_VT_U mulh(vsrtl::VSRTL_VT_S op1, vsrtl::VSRTL_VT_S op2) {
  if constexpr (XLEN == 32) {
    const auto result = static_cast<int64_t>(op1) * static_cast<int64_t>(op2);
    return vsrtl::VT_U(result >> 32);
  } else {
#ifdef _MSC_VER
    // Windows (MSVC) implementation
    int64_t high;
    _mul128(op1, op2, &high);
    return vsrtl::VT_U(high);
#else
    // Linux/macOS (GCC/Clang) implementation
    const __int128_t result =
        static_cast<__int128_t>(op1) * static_cast<__int128_t>(op2);
    return vsrtl::VT_U(result >> 64);
#endif
  }
}

/// MULHU: unsigned * unsigned.
template <unsigned XLEN>
vsrtl::VSRTL_VT_U mulhu(vsrtl::VSRTL_VT_U op1, vsrtl::VSRTL_VT_U op2) {
  if constexpr (XLEN == 32) {
    const uint64_t result =
        static_cast<uint64_t>(op1) * static_cast<uint64_t>(op2);
    return vsrtl::VT_U(result >> 32);
  } else {
#ifdef _MSC_VER
    // Windows (MSVC) implementation
    unsigned __int64 high;
    _umul128(op1, op2, &high);
    return vsrtl::VT_U(high);
#else
    // Linux/macOS (GCC/Clang) implementation
    const unsigned __int128 result = static_cast<unsigned __int128>(op1) *
                                     static_cast<unsigned __int128>(op2);
    return vsrtl::VT_U(result >> 64);
#endif
  }
}

/// MULHSU: signed * unsigned.
template <unsigned XLEN>
vsrtl::VSRTL_VT_U mulhsu(vsrtl::VSRTL_VT_S op1, vsrtl::VSRTL_VT_U op2) {
  if constexpr (XLEN == 32) {
    const int64_t result =
        static_cast<int64_t>(op1) * static_cast<uint64_t>(op2);
    return vsrtl::VT_U(result >> 32);
  } else {
#ifdef _MSC_VER
    // Windows (MSVC) implementation for Mixed Signed * Unsigned
    unsigned __int64 high;
    _umul128(static_cast<uint64_t>(op1), op2, &high);
    if (op1 < 0) {
      high -= op2;
    }
    return vsrtl::VT_U(high);
#else
    // Linux/macOS (GCC/Clang) implementation
    const __int128_t result =
        static_cast<__int128_t>(op1) *
        static_cast<__int128_t>(static_cast<unsigned __int128>(op2));
    return vsrtl::VT_U(result >> 64);
#endif
  }
}

} // namespace Ripes

// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

namespace idroid::fp16_tramp {

// The longest trampoline emit() writes, in words.
constexpr int kMaxWords = 64;

// Writes at `at` (an address in the guest) ARMv8.0 code that does what the FP16
// instruction `insn` at `site` does, in single (or, for the fused multiply-adds, double)
// precision, then branches back to site + 4; `site` is to become a B to `at`. Returns the
// number of words written to `out` (at most kMaxWords), or 0 for an instruction it does not
// do. It does, of FEAT_FP16:
//   scalar   FCMP/FCMPE (register or #0.0), FMOV (immediate; Hd from Wn; Wd from Hn), FCSEL,
//            FMUL/FDIV/FADD/FSUB/FMAX/FMIN/FNMUL, SCVTF/UCVTF (scalar SIMD, H from H);
//   vector   .4H/.8H three-same FMLA FADD FCMEQ FMAX FMLS FSUB FMIN FMUL FCMGE FDIV FABD
//            FCMGT, the compares with #0.0, and FMLA/FMLS/FMUL by element.
// Not FMAXNM/FMINNM, which would take a signalling NaN for a quiet one and pick the number.
// Each is widened exactly (FCVT/FCVTL), done once in the wider format and narrowed once
// (FCVT/FCVTN, after FCVTXN for the fused ones): for +, -, *, / and FABD one rounding to
// 24 bits and then to 11 gives the 11-bit rounding of the exact result (24 >= 2 * 11 + 2),
// and a fused multiply-add rounded to odd in 24 bits and then to 11 does too. What differs
// from the hardware it stands for: with FPCR.AHP, FZ or DN set (iOS runs with FPCR 0) and,
// for the arithmetic, the NaN chosen when a signalling NaN meets a quiet one (the widening
// quiets every NaN; the NaN's payload and sign come through).
//
// The vector registers it needs are kept below the stack pointer, past Apple's 128-byte red
// zone (sub sp, sp, #128 + 16 per register), and given back before the return; no general register and no
// flag but those an FCMP sets is changed.
int emit(uint32_t insn, uint64_t site, uint64_t at, uint32_t* out);

}  // namespace idroid::fp16_tramp

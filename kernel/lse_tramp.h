// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

namespace idroid::lse_tramp {

// The longest trampoline emit() writes, in words.
constexpr int kMaxWords = 40;

// Writes at `at` (an address in the guest) the ARMv8.0 code that does what the LSE
// instruction `insn` at `site` does, with load/store-exclusive, then branches back to
// site + 4; `site` is to become a B to `at`. Returns the number of words written to `out`
// (at most kMaxWords), or 0 for an instruction it does not do: an encoding with a size
// other than 32 or 64 bits, anything that is not LD<op>, SWP, CAS or CASP.
//
// The scratch registers it needs are kept below the stack pointer, past Apple's 128-byte
// red zone (sub sp, sp, #160), and given back before the return; NZCV, which the
// compare of LD{S,U}{MAX,MIN} changes, is kept and given back too. Rn may be SP.
int emit(uint32_t insn, uint64_t site, uint64_t at, uint32_t* out);

}  // namespace idroid::lse_tramp

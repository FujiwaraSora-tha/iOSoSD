// SPDX-License-Identifier: GPL-3.0-or-later
// LSE atomics as load/store-exclusive loops, for a host without FEAT_LSE (Cortex-A53/A73):
// a hot LSE instruction of the shared cache becomes a B to one of these, which does in
// user space what isa_compat would do behind a SIGILL (some 10 us a time on such a host).

#include "lse_tramp.h"

namespace idroid::lse_tramp {
namespace {

constexpr uint32_t kSp = 31, kZr = 31;

struct Out {
  uint32_t* w;
  int n = 0;
  void operator()(uint32_t x) { w[n++] = x; }
};

uint32_t b(uint64_t from, uint64_t to, bool* ok) {
  const int64_t rel = static_cast<int64_t>(to - from) >> 2;
  if ((to - from) & 3 || rel < -(1LL << 25) || rel >= (1LL << 25)) *ok = false;
  return 0x14000000u | (static_cast<uint32_t>(rel) & 0x03FFFFFFu);
}

}  // namespace

// CASP{A}{L} Xs, Xs+1, Xt, Xt+1, [Xn] (and the W form): the pair is read with LD{A}XP and,
// equal or not, written back with ST{L}XP (the new pair or, when they differ, the old one:
// only a store that succeeds makes the read of a pair single-copy atomic, as for any 128-bit
// load on ARMv8.0); then Xs, Xs+1 take the old pair. Five scratch registers, from x0..x17.
int emit_casp(uint32_t insn, uint64_t site, uint64_t at, uint32_t* words) {
  const uint32_t wide = insn >> 30 & 1, s = insn >> 16 & 31, n = insn >> 5 & 31, t = insn & 31;
  const bool acq = insn >> 22 & 1, rel = insn >> 15 & 1;
  if ((s | t) & 1) return 0;  // unallocated
  const uint32_t sf = wide ? 1u << 31 : 0, s1 = s + 1, t1 = t + 1;
  uint32_t r[5], k = 0;
  for (uint32_t x = 0; x <= 17 && k < 5; ++x)
    if (x != s && x != s1 && x != t && x != t1 && x != n) r[k++] = x;
  const uint32_t A = r[0], A2 = r[1], B = r[2], C = r[3], D = r[4];  // old pair, scratch, status, address
  Out o{words};
  o(0xD10283FFu);                                      // sub sp, sp, #160
  o(0xA9000000u | A2 << 10 | kSp << 5 | A);            // stp xA, xA2, [sp]
  o(0xA9000000u | 2u << 15 | D << 10 | kSp << 5 | C);  // stp xC, xD, [sp, #16]
  o(0xF9000000u | 4u << 10 | kSp << 5 | B);            // str xB, [sp, #32]
  if (n == kSp)
    o(0x91000000u | 160u << 10 | kSp << 5 | D);        // add xD, sp, #160: the guest's sp
  else
    o(0xAA0003E0u | n << 16 | D);                      // mov xD, xn
  const uint32_t ldxp = (wide ? 0xC87F0000u : 0x887F0000u) | (acq ? 1u << 15 : 0) | A2 << 10 | D << 5 | A;
  const uint32_t stxp = (wide ? 0xC8200000u : 0x88200000u) | (rel ? 1u << 15 : 0) | C << 16 | D << 5;
  const int loop = o.n;
  o(ldxp);                                             // ld{a}xp A, A2, [D]
  o(sf | 0x4A000000u | s << 16 | A << 5 | B);          // eor B, A, s
  o(sf | 0x4A000000u | s1 << 16 | A2 << 5 | C);        // eor C, A2, s+1
  o(sf | 0x2A000000u | C << 16 | B << 5 | B);          // orr B, B, C
  o((sf ? 0xB5000000u : 0x35000000u) | 3u << 5 | B);   // cbnz B, +3: differ
  o(stxp | t1 << 10 | t);                              // st{l}xp wC, t, t+1, [D]
  o(0x14000002u);                                      // b +2
  o(stxp | A2 << 10 | A);                              // differ: st{l}xp wC, A, A2, [D]
  o(0x35000000u | (static_cast<uint32_t>(loop - o.n) & 0x7FFFFu) << 5 | C);  // cbnz wC, loop
  if (s != kZr) o(sf | 0x2A0003E0u | A << 16 | s);     // mov s, A
  if (s1 != kZr) o(sf | 0x2A0003E0u | A2 << 16 | s1);  // mov s+1, A2
  o(0xF9400000u | 4u << 10 | kSp << 5 | B);            // ldr xB, [sp, #32]
  o(0xA9400000u | 2u << 15 | D << 10 | kSp << 5 | C);  // ldp xC, xD, [sp, #16]
  o(0xA9400000u | A2 << 10 | kSp << 5 | A);            // ldp xA, xA2, [sp]
  o(0x910283FFu);                                      // add sp, sp, #160
  bool ok = true;
  o(b(at + o.n * 4ull, site + 4, &ok));                // b site + 4
  return ok ? o.n : 0;
}

int emit(uint32_t insn, uint64_t site, uint64_t at, uint32_t* words) {
  if ((insn & 0xBFA07C00u) == 0x08207C00u) return emit_casp(insn, site, at, words);
  const uint32_t size = insn >> 30, s = insn >> 16 & 31, n = insn >> 5 & 31, t = insn & 31;
  if (size < 2) return 0;
  const uint32_t sf = size == 3 ? 1u << 31 : 0;
  bool cas = false, swp = false, acq, rel;
  uint32_t opc = 0;
  if ((insn & 0x3F200C00u) == 0x38200000u) {  // LD<op>, SWP: size 111 0 00 A R 1 Rs o3 opc 00 Rn Rt
    const uint32_t o3 = insn >> 15 & 1;
    opc = insn >> 12 & 7;
    if (o3 && opc) return 0;  // LDAPR and unallocated
    swp = o3;
    acq = insn >> 23 & 1, rel = insn >> 22 & 1;
  } else if ((insn & 0x3FA07C00u) == 0x08A07C00u) {  // CAS: size 001000 1 L 1 Rs o0 11111 Rn Rt
    cas = true;
    acq = insn >> 22 & 1, rel = insn >> 15 & 1;
  } else {
    return 0;
  }
  const bool minmax = !swp && !cas && opc >= 4;

  // Four scratch registers that are none of the operands (x9..x17: any would do, all are
  // given back).
  uint32_t r[4], k = 0;
  for (uint32_t x = 9; x <= 17 && k < 4; ++x)
    if (x != s && x != n && x != t) r[k++] = x;
  const uint32_t A = r[0], B = r[1], C = r[2], D = r[3];  // old value, new value, status, address

  Out o{words};
  o(0xD10283FFu);                                     // sub sp, sp, #160
  o(0xA9000000u | B << 10 | kSp << 5 | A);            // stp xA, xB, [sp]
  o(0xA9000000u | 2u << 15 | D << 10 | kSp << 5 | C); // stp xC, xD, [sp, #16]
  if (n == kSp)
    o(0x91000000u | 160u << 10 | kSp << 5 | D);       // add xD, sp, #160: the guest's sp
  else
    o(0xAA0003E0u | n << 16 | D);                     // mov xD, xn
  if (minmax) {
    o(0xD53B4200u | C);                               // mrs xC, nzcv
    o(0xF9000000u | 4u << 10 | kSp << 5 | C);         // str xC, [sp, #32]
  }
  const uint32_t ldxr = size << 30 | 0x085F7C00u | (acq ? 1u << 15 : 0) | D << 5;
  const uint32_t stxr = size << 30 | 0x08007C00u | (rel ? 1u << 15 : 0) | C << 16 | D << 5;
  const int loop = o.n;
  o(ldxr | A);                                        // ld{a}xr A, [D]
  int fail_at = -1;
  if (cas) {
    o(sf | 0x4A000000u | s << 16 | A << 5 | B);       // eor B, A, s (no flags)
    fail_at = o.n;
    o(0);                                             // cbnz B, fail (below)
    o(stxr | t);                                      // st{l}xr wC, t, [D]
  } else if (swp) {
    o(stxr | s);                                      // st{l}xr wC, s, [D]
  } else {
    switch (opc) {
      case 0: o(sf | 0x0B000000u | s << 16 | A << 5 | B); break;  // add
      case 1: o(sf | 0x0A200000u | s << 16 | A << 5 | B); break;  // bic (LDCLR)
      case 2: o(sf | 0x4A000000u | s << 16 | A << 5 | B); break;  // eor
      case 3: o(sf | 0x2A000000u | s << 16 | A << 5 | B); break;  // orr (LDSET)
      default: {
        static const uint32_t cond[4] = {12, 11, 8, 3};          // gt, lt, hi, lo
        o(sf | 0x6B000000u | s << 16 | A << 5 | kZr);           // cmp A, s
        o(sf | 0x1A800000u | s << 16 | cond[opc - 4] << 12 | A << 5 | B);  // csel B, A, s, cond
      }
    }
    o(stxr | B);                                      // st{l}xr wC, B, [D]
  }
  o(0x35000000u | (static_cast<uint32_t>(loop - o.n) & 0x7FFFFu) << 5 | C);  // cbnz wC, loop
  if (cas) {
    o(0x14000002u);                                   // b done
    const int fail = o.n;
    o(0xD503305Fu);                                   // fail: clrex
    words[fail_at] = (sf ? 0xB5000000u : 0x35000000u) | (static_cast<uint32_t>(fail - fail_at) & 0x7FFFFu) << 5 | B;
    if (s != kZr) o(sf | 0x2A0003E0u | A << 16 | s);  // done: mov s, A (the old value)
  } else if (t != kZr) {
    o(sf | 0x2A0003E0u | A << 16 | t);                // mov t, A (the old value)
  }
  if (minmax) {
    o(0xF9400000u | 4u << 10 | kSp << 5 | C);         // ldr xC, [sp, #32]
    o(0xD51B4200u | C);                               // msr nzcv, xC
  }
  o(0xA9400000u | 2u << 15 | D << 10 | kSp << 5 | C); // ldp xC, xD, [sp, #16]
  o(0xA9400000u | B << 10 | kSp << 5 | A);            // ldp xA, xB, [sp]
  o(0x910283FFu);                                     // add sp, sp, #160
  bool ok = true;
  o(b(at + o.n * 4ull, site + 4, &ok));               // b site + 4
  return ok ? o.n : 0;
}

}  // namespace idroid::lse_tramp

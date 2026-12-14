// SPDX-License-Identifier: GPL-3.0-or-later
// Trampolines for hot FP16 instructions on a host without FEAT_FP16: see fp16_tramp.h.
#include "fp16_tramp.h"

namespace idroid::fp16_tramp {
namespace {

struct Out {
  uint32_t* w;
  int n = 0;
  void operator()(uint32_t x) { w[n++] = x; }
};

uint32_t r5(uint32_t x) { return x & 31; }

// Scalar conversions (all ARMv8.0).
uint32_t fcvt_s_h(int d, int n) { return 0x1EE24000u | r5(n) << 5 | r5(d); }
uint32_t fcvt_h_s(int d, int n) { return 0x1E23C000u | r5(n) << 5 | r5(d); }
// Vector.
uint32_t fcvtl(bool hi, bool to_d, int d, int n) {  // .4S from .4H (to_d: .2D from .2S)
  return (hi ? 0x4E217800u : 0x0E217800u) | (to_d ? 0x00400000u : 0) | r5(n) << 5 | r5(d);
}
uint32_t fcvtn(bool hi, int d, int n) { return (hi ? 0x4E216800u : 0x0E216800u) | r5(n) << 5 | r5(d); }
uint32_t fcvtxn(bool hi, int d, int n) { return (hi ? 0x6E616800u : 0x2E616800u) | r5(n) << 5 | r5(d); }
uint32_t xtn(bool hi, int d, int n) { return (hi ? 0x4E612800u : 0x0E612800u) | r5(n) << 5 | r5(d); }
uint32_t mov16b(int d, int n) { return 0x4EA01C00u | r5(n) << 16 | r5(n) << 5 | r5(d); }

enum Kind { kNone, kFcmp, kFmovImm, kFcsel, kArith2, kScvtf, kVec3, kVecZero, kFmovFromW, kCvtFromInt, kVecToInt };

}  // namespace

int emit(uint32_t w, uint64_t site, uint64_t at, uint32_t* out) {
  const int d = w & 31, n = w >> 5 & 31;
  int m = w >> 16 & 31;
  Kind kind = kNone;
  uint32_t op = 0;         // the single-precision (vector: .4S) instruction, registers clear
  bool cmp = false;        // vector: a compare, whose lanes are masks (narrowed with XTN)
  bool fused = false;      // vector: FMLA/FMLS, done in double
  bool q = w >> 30 & 1;    // vector: .8H
  int elem = -1;           // by element: the index into Vm.H (m is then 0-15)

  if ((w & 0xFFFFFC00u) == 0x1EE60000u) {  // FMOV Wd, Hn: the low 16 bits, zero-extended
    const uint32_t umov = 0x0E023C00u | r5(n) << 5 | r5(d);  // umov wD, vN.h[0]
    const int64_t delta = static_cast<int64_t>(site + 4 - (at + 4));
    if (delta < -(1ll << 27) || delta >= (1ll << 27)) return 0;
    out[0] = umov;
    out[1] = 0x14000000u | (static_cast<uint32_t>(delta >> 2) & 0x03FFFFFFu);
    return 2;
  }
  if ((w & 0xFFFFFC00u) == 0x1EE70000u) {  // FMOV Hd, Wn
    kind = kFmovFromW;
  } else if ((w & 0xFFE0FC07u) == 0x1EE02000u) {  // FCMP/FCMPE Hn, Hm|#0.0
    kind = kFcmp, op = 0x1E202000u | (w & 0x18);
  } else if ((w & 0xFFE01FE0u) == 0x1EE01000u) {  // FMOV Hd, #imm
    kind = kFmovImm, op = 0x1E201000u | (w & 0x001FE000u);
  } else if ((w & 0xFFE00C00u) == 0x1EE00C00u) {  // FCSEL Hd, Hn, Hm, cond
    kind = kFcsel, op = 0x1E200C00u | (w & 0xF000u);
  } else if ((w & 0xFFE00C00u) == 0x1EE00800u) {  // FMUL FDIV FADD FSUB ... FNMUL Hd, Hn, Hm
    const uint32_t o = w >> 12 & 15;
    if (o > 5 && o != 8) return 0;  // FMAXNM/FMINNM: a signalling NaN would be lost
    kind = kArith2, op = 0x1E200800u | o << 12;
  } else if ((w & 0x7FFEFC00u) == 0x1EE20000u) {  // SCVTF/UCVTF Hd, Wn|Xn
    kind = kCvtFromInt;
  } else if ((w & 0x9FFFFC00u) == 0x0EF9B800u) {  // FCVTZS/FCVTZU .4H/.8H
    kind = kVecToInt;
  } else if ((w & 0xDFFFFC00u) == 0x5E79D800u) {  // SCVTF/UCVTF Hd, Hn
    kind = kScvtf, op = w >> 29 & 1;
  } else if ((w & 0x9F60C400u) == 0x0E400400u) {  // three-same, .4H/.8H
    const uint32_t u = w >> 29 & 1, a = w >> 23 & 1, o = w >> 11 & 7, key = u << 4 | a << 3 | o;
    switch (key) {
      case 0x02: case 0x06: case 0x0A: case 0x0E:                        // FADD FMAX FSUB FMIN
      case 0x13: case 0x17: case 0x1A: break;                            // FMUL FDIV FABD
      case 0x04: case 0x14: case 0x1C: cmp = true; break;                // FCMEQ FCMGE FCMGT
      case 0x01: case 0x09: fused = true; break;                         // FMLA FMLS
      default: return 0;
    }
    kind = kVec3, op = 0x4E20C400u | u << 29 | a << 23 | o << 11;
  } else if ((w & 0xBFC0F400u) == 0x0F001000u || (w & 0xBFC0F400u) == 0x0F005000u ||
             (w & 0xBFC0F400u) == 0x0F009000u) {  // FMLA/FMLS/FMUL (by element), .4H/.8H
    const uint32_t o = w >> 12 & 15;
    elem = (w >> 11 & 1) << 2 | (w >> 21 & 1) << 1 | (w >> 20 & 1);
    m = w >> 16 & 15;
    kind = kVec3;
    if (o == 1) fused = true, op = 0x4E20CC00u;       // FMLA .4S (the op of the fused path)
    else if (o == 5) fused = true, op = 0x4EA0CC00u;  // FMLS
    else op = 0x6E20DC00u;                            // FMUL .4S
  } else {
    switch (w & 0xBFFFFC00u) {  // compares with #0.0, .4H/.8H
      case 0x0EF8C800u: case 0x2EF8C800u: case 0x0EF8D800u: case 0x2EF8D800u: case 0x0EF8E800u:
        kind = kVecZero, cmp = true, op = ((w & 0xBFFFFC00u) ^ 0x00580000u) | 0x40000000u;
        break;
      default: return 0;
    }
  }

  // Scratch vector registers: from v31 down, none an operand.
  int need = 0;
  switch (kind) {
    case kFcmp: need = 2; break;
    case kFmovImm: need = 0; break;
    case kFcsel: need = 2; break;
    case kArith2: need = 2; break;
    case kScvtf: need = 1; break;
    case kVecZero: need = 2; break;
    case kFmovFromW: need = 2; break;
    case kCvtFromInt: need = 1; break;
    case kVecToInt: need = 2; break;
    case kVec3: need = (fused ? 8 : 3) + (elem >= 0 ? 1 : 0); break;
    default: return 0;
  }
  int t[9], k = 0;
  for (int r = 31; r >= 0 && k < need; --r)
    if (r != d && (kind == kFmovFromW || kind == kCvtFromInt || (r != n && r != m))) t[k++] = r;
  const uint32_t frame = 128 + 16 * static_cast<uint32_t>(need);  // past the red zone

  Out o{out};
  if (need) {
    o(0xD10003FFu | frame << 10);  // sub sp, sp, #frame
    for (int i = 0; i < need; ++i) o(0x3D800000u | static_cast<uint32_t>(i) << 10 | 31u << 5 | t[i]);  // str q, [sp, #16i]
  }
  switch (kind) {
    case kFcmp:
      o(fcvt_s_h(t[0], n));
      if (w & 8) {
        o(op | r5(t[0]) << 5);
      } else {
        o(fcvt_s_h(t[1], m));
        o(op | r5(t[1]) << 16 | r5(t[0]) << 5);
      }
      break;
    case kFmovImm:
      o(op | r5(d));       // fmov sD, #imm (the same value: every FMOV immediate is exact in H)
      o(fcvt_h_s(d, d));   // hD, upper bits zero
      break;
    case kFcsel:
      o(op | r5(m) << 16 | r5(n) << 5 | r5(t[0]));  // fcsel sT0, sN, sM, cond
      o(0x2F00E400u | r5(t[1]));                     // movi dT1, #0
      o(0x6E020400u | r5(t[0]) << 5 | r5(t[1]));     // mov vT1.h[0], vT0.h[0]
      o(mov16b(d, t[1]));
      break;
    case kFmovFromW:
      o(0x1E270000u | r5(n) << 5 | r5(t[0]));       // fmov sT0, wN
      o(0x2F00E400u | r5(t[1]));                     // movi dT1, #0
      o(0x6E020400u | r5(t[0]) << 5 | r5(t[1]));     // mov vT1.h[0], vT0.h[0]
      o(mov16b(d, t[1]));
      break;
    case kArith2:
      o(fcvt_s_h(t[0], n));
      o(fcvt_s_h(t[1], m));
      o(op | r5(t[1]) << 16 | r5(t[0]) << 5 | r5(t[0]));
      o(fcvt_h_s(d, t[0]));
      break;
    case kScvtf:
      o((op ? 0x2F10A400u : 0x0F10A400u) | r5(n) << 5 | r5(t[0]));    // {u,s}shll vT0.4s, vN.4h, #0
      o((op ? 0x7E21D800u : 0x5E21D800u) | r5(t[0]) << 5 | r5(t[0]));  // {u,s}cvtf sT0, sT0 (exact)
      o(fcvt_h_s(d, t[0]));
      break;
    case kCvtFromInt:
      // In double: a W is exact there, and an X that is not is far past H's range, which
      // rounds to infinity either way. Then one rounding to H.
      o((w & 0x80010000u) | 0x1E620000u | r5(n) << 5 | r5(t[0]));  // {s,u}cvtf dT0, {w,x}N
      o(0x1E63C000u | r5(t[0]) << 5 | r5(d));       // fcvt hD, dT0
      break;
    case kVecToInt: {
      // Every H is exact in S; FCVTZ{S,U} .4S then a saturating narrow saturates as the H form.
      const uint32_t u = w >> 29 & 1;
      for (int hi = 0; hi <= q; ++hi) {
        o(fcvtl(hi, false, t[0], n));
        o(0x4EA1B800u | u << 29 | r5(t[0]) << 5 | r5(t[0]));  // fcvtz{s,u} vT0.4s, vT0.4s
        o((hi ? 0x4E614800u : 0x0E614800u) | u << 29 | r5(t[0]) << 5 | r5(t[1]));  // {s,u}qxtn{2} vT1
      }
      o(mov16b(d, t[1]));
      break;
    }
    case kVecZero:
      for (int hi = 0; hi <= q; ++hi) {
        o(fcvtl(hi, false, t[0], n));
        o(op | r5(t[0]) << 5 | r5(t[0]));
        o(xtn(hi, t[1], t[0]));
      }
      o(mov16b(d, t[1]));
      break;
    case kVec3: {
      int mm = m, x;
      if (elem >= 0) {
        mm = t[need - 1];
        o(0x4E000400u | (static_cast<uint32_t>(elem) << 2 | 2) << 16 | r5(m) << 5 | r5(mm));  // dup vE.8h, vM.h[i]
      }
      if (!fused) {
        x = t[2];
        for (int hi = 0; hi <= q; ++hi) {
          o(fcvtl(hi, false, t[0], n));
          o(fcvtl(hi, false, t[1], mm));
          o(op | r5(t[1]) << 16 | r5(t[0]) << 5 | r5(t[0]));
          o(cmp ? xtn(hi, x, t[0]) : fcvtn(hi, x, t[0]));
        }
      } else {
        // FMLA/FMLS .2D: op is the .4S form's word, its sz bit (22) set for .2D.
        const uint32_t dop = op | 0x00400000u;
        const int a = t[3], b = t[4], c = t[5], r = t[6];
        x = t[7];
        for (int hi = 0; hi <= q; ++hi) {
          o(fcvtl(hi, false, t[0], n));
          o(fcvtl(hi, false, t[1], mm));
          o(fcvtl(hi, false, t[2], d));
          for (int p = 0; p < 2; ++p) {
            o(fcvtl(p, true, a, t[0]));
            o(fcvtl(p, true, b, t[1]));
            o(fcvtl(p, true, c, t[2]));
            o(dop | r5(b) << 16 | r5(a) << 5 | r5(c));
            o(fcvtxn(p, r, c));
          }
          o(fcvtn(hi, x, r));
        }
      }
      o(mov16b(d, x));
      break;
    }
    default: return 0;
  }
  if (need) {
    for (int i = 0; i < need; ++i) o(0x3DC00000u | static_cast<uint32_t>(i) << 10 | 31u << 5 | t[i]);  // ldr q, [sp, #16i]
    o(0x910003FFu | frame << 10);  // add sp, sp, #frame
  }
  const uint64_t pc = at + 4ull * o.n;
  const int64_t delta = static_cast<int64_t>(site + 4 - pc);
  if (delta % 4 || delta < -(1ll << 27) || delta >= (1ll << 27)) return 0;
  o(0x14000000u | (static_cast<uint32_t>(delta >> 2) & 0x03FFFFFFu));
  return o.n;
}

}  // namespace idroid::fp16_tramp

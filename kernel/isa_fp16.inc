// SPDX-License-Identifier: GPL-3.0-or-later
// Included by isa_compat.cpp inside its anonymous namespace (sd680 fork).
//
// FP16 scalar arithmetic (Armv8.2 FEAT_FP16) for hosts without it (Cortex-A53/A73). The
// operands are widened to double (exact), the operation done there with the host's own
// instructions under the guest's rounding mode and default-NaN bit, and the result
// narrowed with FCVT Hd, Dn, which Armv8.0 has. One rounding to double and one to half
// give the correctly rounded half for + - * / sqrt and fused multiply-add (53 >= 2*11+2
// bits, and the product of two halves is exact in double). A signalling NaN operand is
// chosen here, in the guest's operand order, before widening would quiet it. The host's
// cumulative exception flags go into the guest's FPSR. FZ16 flushes subnormal inputs
// (IDC) and outputs (UFC) by hand.

namespace fp16 {

inline uint64_t get_fpcr() { uint64_t v; asm volatile("mrs %0, fpcr" : "=r"(v)); return v; }
inline void set_fpcr(uint64_t v) { asm volatile("msr fpcr, %0" ::"r"(v)); }
inline uint64_t get_fpsr() { uint64_t v; asm volatile("mrs %0, fpsr" : "=r"(v)); return v; }
inline void set_fpsr(uint64_t v) { asm volatile("msr fpsr, %0" ::"r"(v)); }

inline double h2d(uint16_t h) {
  double d;
  asm volatile("fmov s31, %w1\n\tfcvt %d0, h31" : "=w"(d) : "r"(uint32_t{h}) : "v31");
  return d;
}
inline uint16_t d2h(double d) {
  uint32_t h;
  asm volatile("fcvt h31, %d1\n\tfmov %w0, s31" : "=r"(h) : "w"(d) : "v31");
  return static_cast<uint16_t>(h);
}

#define FOP2(name)                                                              \
  inline double name(double a, double b) {                                     \
    double r;                                                                   \
    asm volatile(#name " %d0, %d1, %d2" : "=w"(r) : "w"(a), "w"(b));            \
    return r;                                                                   \
  }
FOP2(fadd) FOP2(fsub) FOP2(fmul) FOP2(fdiv) FOP2(fmax) FOP2(fmin) FOP2(fmaxnm) FOP2(fminnm) FOP2(fnmul)
#undef FOP2
#define FOP1(name)                                                              \
  inline double name(double a) {                                               \
    double r;                                                                   \
    asm volatile(#name " %d0, %d1" : "=w"(r) : "w"(a));                         \
    return r;                                                                   \
  }
FOP1(fsqrt) FOP1(frintn) FOP1(frintp) FOP1(frintm) FOP1(frintz) FOP1(frinta) FOP1(frintx) FOP1(frinti)
#undef FOP1
#define FOP3(name)                                                              \
  inline double name(double n, double m, double a) {                           \
    double r;                                                                   \
    asm volatile(#name " %d0, %d1, %d2, %d3" : "=w"(r) : "w"(n), "w"(m), "w"(a)); \
    return r;                                                                   \
  }
FOP3(fmadd) FOP3(fmsub) FOP3(fnmadd) FOP3(fnmsub)
#undef FOP3

inline uint32_t fcmp(double a, double b, bool e) {
  uint64_t f;
  if (e) asm volatile("fcmpe %d1, %d2\n\tmrs %0, nzcv" : "=r"(f) : "w"(a), "w"(b) : "cc");
  else asm volatile("fcmp %d1, %d2\n\tmrs %0, nzcv" : "=r"(f) : "w"(a), "w"(b) : "cc");
  return static_cast<uint32_t>(f);
}

// FCVT{N,P,M,Z,A}{S,U} from a double to W or X: index mode*4 + x*2 + u.
#define CVT(m, su, reg)                                                         \
  [](double d) -> uint64_t {                                                    \
    uint64_t r;                                                                 \
    asm volatile("fcvt" m su " %" reg "0, %d1" : "=r"(r) : "w"(d));             \
    return r;                                                                   \
  }
using CvtFn = uint64_t (*)(double);
inline const CvtFn kCvt[20] = {
    CVT("n", "s", "w"), CVT("n", "u", "w"), CVT("n", "s", "x"), CVT("n", "u", "x"),
    CVT("p", "s", "w"), CVT("p", "u", "w"), CVT("p", "s", "x"), CVT("p", "u", "x"),
    CVT("m", "s", "w"), CVT("m", "u", "w"), CVT("m", "s", "x"), CVT("m", "u", "x"),
    CVT("z", "s", "w"), CVT("z", "u", "w"), CVT("z", "s", "x"), CVT("z", "u", "x"),
    CVT("a", "s", "w"), CVT("a", "u", "w"), CVT("a", "s", "x"), CVT("a", "u", "x"),
};
#undef CVT
inline double scvtf(int64_t v) { double r; asm volatile("scvtf %d0, %x1" : "=w"(r) : "r"(v)); return r; }
inline double ucvtf(uint64_t v) { double r; asm volatile("ucvtf %d0, %x1" : "=w"(r) : "r"(v)); return r; }

constexpr uint16_t kDefaultNaN = 0x7E00;
constexpr uint32_t kIOC = 1, kUFC = 1 << 3, kIDC = 1 << 7;
inline bool is_nan(uint16_t h) { return (h & 0x7C00) == 0x7C00 && (h & 0x3FF); }
inline bool is_snan(uint16_t h) { return is_nan(h) && !(h & 0x200); }
inline bool is_sub(uint16_t h) { return !(h & 0x7C00) && (h & 0x3FF); }

bool cond_holds(uint64_t pstate, unsigned cond) {
  const bool n = pstate >> 31 & 1, z = pstate >> 30 & 1, c = pstate >> 29 & 1, v = pstate >> 28 & 1;
  bool r;
  switch (cond >> 1) {
    case 0: r = z; break;
    case 1: r = c; break;
    case 2: r = n; break;
    case 3: r = v; break;
    case 4: r = c && !z; break;
    case 5: r = n == v; break;
    case 6: r = n == v && !z; break;
    default: r = true; break;
  }
  return (cond & 1) && cond != 15 ? !r : r;
}

// VFPExpandImm for a half: imm8 = a:b:cdefgh -> sign a, exponent NOT(b):b:b:cd, fraction efgh:000000.
inline uint16_t expand_imm(unsigned imm8) {
  const unsigned a = imm8 >> 7 & 1, b = imm8 >> 6 & 1, cd = imm8 >> 4 & 3, efgh = imm8 & 15;
  const unsigned exp = (!b) << 4 | (b ? 0xC : 0) | cd;
  return static_cast<uint16_t>(a << 15 | exp << 10 | efgh << 6);
}

struct Env {
  fpsimd_context* fp;
  uint64_t host_fpcr, host_fpsr;
  bool fz16, dn;
  uint32_t flags = 0;
  explicit Env(fpsimd_context* f) : fp(f) {
    host_fpcr = get_fpcr(), host_fpsr = get_fpsr();
    fz16 = fp->fpcr >> 19 & 1, dn = fp->fpcr >> 25 & 1;
    set_fpcr(fp->fpcr & (3u << 22 | 1u << 25));  // RMode, DN; no FZ, no traps
    set_fpsr(0);
  }
  uint16_t in(unsigned r) {
    uint16_t h = static_cast<uint16_t>(fp->vregs[r]);
    if (fz16 && is_sub(h)) h &= 0x8000, flags |= kIDC;
    return h;
  }
  uint16_t in_bits(uint16_t h) {
    if (fz16 && is_sub(h)) h &= 0x8000, flags |= kIDC;
    return h;
  }
  uint16_t out(uint16_t h) {
    if (fz16 && is_sub(h)) h &= 0x8000, flags |= kUFC;
    return h;
  }
  void set(unsigned r, uint16_t h) { fp->vregs[r] = h; }  // a scalar write clears the rest
  // FPProcessNaNs in the guest's order, for when an operand is a signalling NaN (a quiet
  // NaN alone is left to the host, which keeps its payload and order).
  bool snan(std::initializer_list<uint16_t> ops, uint16_t* r) {
    for (uint16_t h : ops)
      if (is_snan(h)) {
        flags |= kIOC;
        *r = dn ? kDefaultNaN : static_cast<uint16_t>(h | 0x200);
        return true;
      }
    return false;
  }
  ~Env() {
    fp->fpsr |= (get_fpsr() & 0x9F) | flags;
    set_fpcr(host_fpcr);
    set_fpsr(host_fpsr);
  }
};

bool emulate(mcontext_t& m, fpsimd_context* fp, uint32_t insn) {
  const unsigned rd = insn & 31, rn = insn >> 5 & 31, rm = insn >> 16 & 31;
  // FMADD/FMSUB/FNMADD/FNMSUB Hd, Hn, Hm, Ha
  if ((insn & 0xFFC00000u) == 0x1FC00000u) {
    const unsigned ra = insn >> 10 & 31, o1 = insn >> 21 & 1, o0 = insn >> 15 & 1;
    Env e(fp);
    uint16_t a = e.in(ra), n = e.in(rn), mm = e.in(rm), r;
    // FPMulAdd(addend, op1, op2) with FMSUB negating op1, FNMADD both, FNMSUB the addend.
    const uint16_t an = static_cast<uint16_t>(o1 ? a ^ 0x8000 : a);
    const uint16_t nn = static_cast<uint16_t>(o0 != o1 ? n ^ 0x8000 : n);
    if (!e.snan({an, nn, mm}, &r)) {
      const double da = h2d(a), dn_ = h2d(n), dm = h2d(mm);
      const double v = !o1 ? (!o0 ? fmadd(dn_, dm, da) : fmsub(dn_, dm, da))
                           : (!o0 ? fnmadd(dn_, dm, da) : fnmsub(dn_, dm, da));
      r = e.out(d2h(v));
    }
    e.set(rd, r);
    m.pc += 4;
    return true;
  }
  if ((insn & 0xFFE00000u) != 0x1EE00000u && (insn & 0x7FE0FC00u) != 0x1EE00000u) return false;
  switch (insn >> 10 & 3) {
    case 1: {  // FCCMP/FCCMPE Hn, Hm, #nzcv, cond
      if (insn >> 31) return false;
      Env e(fp);
      const uint16_t n = e.in(rn), mm = e.in(rm);
      const uint32_t nzcv = cond_holds(m.pstate, insn >> 12 & 15)
                                ? fcmp(h2d(n), h2d(mm), insn >> 4 & 1)
                                : (insn & 15) << 28;
      m.pstate = (m.pstate & ~0xF0000000ull) | (nzcv & 0xF0000000u);
      m.pc += 4;
      return true;
    }
    case 2: {  // FMUL FDIV FADD FSUB FMAX FMIN FMAXNM FMINNM FNMUL
      const unsigned op = insn >> 12 & 15;
      if ((insn >> 31) || op > 8) return false;
      Env e(fp);
      const uint16_t n = e.in(rn), mm = e.in(rm);
      uint16_t r;
      if (e.snan({n, mm}, &r)) {
        if (op == 8 && !e.dn) r ^= 0x8000;  // FNMUL negates a propagated NaN; the default NaN stays + (as the host does)
      } else {
        const double a = h2d(n), b = h2d(mm);
        double v;
        switch (op) {
          case 0: v = fmul(a, b); break;
          case 1: v = fdiv(a, b); break;
          case 2: v = fadd(a, b); break;
          case 3: v = fsub(a, b); break;
          case 4: v = fmax(a, b); break;
          case 5: v = fmin(a, b); break;
          case 6: v = fmaxnm(a, b); break;
          case 7: v = fminnm(a, b); break;
          default: v = fnmul(a, b); break;
        }
        r = e.out(d2h(v));
      }
      e.set(rd, r);
      m.pc += 4;
      return true;
    }
    case 3: {  // FCSEL Hd, Hn, Hm, cond
      if (insn >> 31) return false;
      Env e(fp);
      e.set(rd, static_cast<uint16_t>(fp->vregs[cond_holds(m.pstate, insn >> 12 & 15) ? rn : rm]));
      m.pc += 4;
      return true;
    }
    default: break;
  }
  if (insn >> 12 & 1) {  // FMOV Hd, #imm
    if ((insn >> 31) || (insn >> 5 & 31)) return false;
    Env e(fp);
    e.set(rd, expand_imm(insn >> 13 & 0xFF));
    m.pc += 4;
    return true;
  }
  if (insn >> 13 & 1) {  // FCMP/FCMPE Hn, Hm|#0.0
    if ((insn >> 31) || (insn >> 14 & 3) || (insn & 7)) return false;
    Env e(fp);
    const bool zero = insn >> 3 & 1;
    const uint16_t n = e.in(rn), mm = zero ? 0 : e.in(rm);
    const uint32_t nzcv = fcmp(h2d(n), h2d(mm), insn >> 4 & 1);
    m.pstate = (m.pstate & ~0xF0000000ull) | (nzcv & 0xF0000000u);
    m.pc += 4;
    return true;
  }
  if (insn >> 14 & 1) {  // one source
    const unsigned op = insn >> 15 & 63;
    if ((insn >> 31) || op == 4 || op == 5 || op == 13 || (op > 3 && op < 8) || op > 15) return false;
    Env e(fp);
    const uint16_t raw = static_cast<uint16_t>(fp->vregs[rn]);  // FMOV/FABS/FNEG: no FZ16
    uint16_t r;
    if (op == 0) r = raw;                        // FMOV
    else if (op == 1) r = raw & 0x7FFF;          // FABS
    else if (op == 2) r = raw ^ 0x8000;          // FNEG
    else if (const uint16_t n = e.in(rn); !e.snan({n}, &r)) {
      const double a = h2d(n);
      double v;
      switch (op) {
        case 3: v = fsqrt(a); break;
        case 8: v = frintn(a); break;
        case 9: v = frintp(a); break;
        case 10: v = frintm(a); break;
        case 11: v = frintz(a); break;
        case 12: v = frinta(a); break;
        case 14: v = frintx(a); break;
        default: v = frinti(a); break;
      }
      r = e.out(d2h(v));
    }
    e.set(rd, r);
    m.pc += 4;
    return true;
  }
  if ((insn & 0x7FE0FC00u) == 0x1EE00000u) {  // conversions to and from integers
    const bool x = insn >> 31;
    const unsigned rmode = insn >> 19 & 3, opcode = insn >> 16 & 7;
    Env e(fp);
    if (opcode <= 1 || ((opcode == 4 || opcode == 5) && rmode == 0)) {  // FCVT{N,P,M,Z,A}{S,U}
      const unsigned mode = opcode >= 4 ? 4 : (rmode == 0 ? 0 : rmode == 1 ? 1 : rmode == 2 ? 2 : 3);
      const uint64_t v = kCvt[mode * 4 + x * 2 + (opcode & 1)](h2d(e.in(rn)));
      if (rd != 31) m.regs[rd] = x ? v : static_cast<uint32_t>(v);
    } else if ((opcode == 2 || opcode == 3) && rmode == 0) {  // SCVTF/UCVTF Hd, Wn|Xn
      const uint64_t src = rn == 31 ? 0 : m.regs[rn];
      const double d = opcode == 2 ? scvtf(x ? static_cast<int64_t>(src) : static_cast<int32_t>(src))
                                   : ucvtf(x ? src : static_cast<uint32_t>(src));
      e.set(rd, e.out(d2h(d)));
    } else if (opcode == 6 && rmode == 0) {  // FMOV Wd|Xd, Hn
      if (rd != 31) m.regs[rd] = static_cast<uint16_t>(fp->vregs[rn]);
    } else if (opcode == 7 && rmode == 0) {  // FMOV Hd, Wn|Xn
      e.set(rd, rn == 31 ? 0 : static_cast<uint16_t>(m.regs[rn]));
    } else {
      return false;  // Env's destructor restores the host's FP state
    }
    m.pc += 4;
    return true;
  }
  return false;
}

// ---- Advanced SIMD half precision (vector, and the scalar forms of the SIMD groups). Each
// lane is done as the scalar instructions above are; one Env per instruction gathers the
// flags. Not done (left to fault): FCMLA/FCADD,
// FMLAL/FMLSL, fixed-point conversions.

enum Arith { kAddA, kSubA, kMulA, kDivA, kMaxA, kMinA, kMaxNmA, kMinNmA, kMulxA, kAbdA };

uint16_t lane_arith(Env& e, Arith op, uint16_t n, uint16_t mm) {
  n = e.in_bits(n), mm = e.in_bits(mm);
  uint16_t r;
  if (op == kMaxNmA || op == kMinNmA) {
    // A quiet NaN beside a number gives the number (FPMaxNum/FPMinNum).
    const bool qn = is_nan(n) && !is_snan(n), qm = is_nan(mm) && !is_snan(mm);
    if (qn && !is_nan(mm)) n = op == kMaxNmA ? 0xFC00 : 0x7C00;
    else if (qm && !is_nan(n)) mm = op == kMaxNmA ? 0xFC00 : 0x7C00;
  }
  if (e.snan({n, mm}, &r)) return op == kAbdA ? r & 0x7FFF : r;
  const double a = h2d(n), b = h2d(mm);
  double v;
  switch (op) {
    case kAddA: v = fadd(a, b); break;
    case kSubA: case kAbdA: v = fsub(a, b); break;
    case kMulA: v = fmul(a, b); break;
    case kDivA: v = fdiv(a, b); break;
    case kMaxA: v = fmax(a, b); break;
    case kMinA: v = fmin(a, b); break;
    case kMaxNmA: v = fmaxnm(a, b); break;
    case kMinNmA: v = fminnm(a, b); break;
    default: {  // FMULX: 0 x inf is 2.0, signed
      const bool zn = !(n & 0x7FFF), zm = !(mm & 0x7FFF), in = (n & 0x7FFF) == 0x7C00, im = (mm & 0x7FFF) == 0x7C00;
      if ((zn && im) || (in && zm)) return static_cast<uint16_t>(((n ^ mm) & 0x8000) | 0x4000);
      v = fmul(a, b);
    }
  }
  r = e.out(d2h(v));
  return op == kAbdA ? r & 0x7FFF : r;
}

// FPMulAdd(addend, op1, op2), op1 negated for FMLS.
uint16_t lane_fma(Env& e, uint16_t a, uint16_t n, uint16_t mm, bool neg) {
  a = e.in_bits(a), n = e.in_bits(n), mm = e.in_bits(mm);
  uint16_t r;
  const uint16_t nn = static_cast<uint16_t>(neg ? n ^ 0x8000 : n);
  if (e.snan({a, nn, mm}, &r)) return r;
  return e.out(d2h(neg ? fmsub(h2d(n), h2d(mm), h2d(a)) : fmadd(h2d(n), h2d(mm), h2d(a))));
}

enum Cmp { kEq, kGe, kGt, kAcGe, kAcGt };
uint16_t lane_cmp(Env& e, Cmp c, uint16_t n, uint16_t mm) {
  n = e.in_bits(n), mm = e.in_bits(mm);
  if (c == kAcGe || c == kAcGt) n &= 0x7FFF, mm &= 0x7FFF;
  const uint32_t f = fcmp(h2d(n), h2d(mm), c != kEq) >> 28;  // FCMEQ is quiet, the rest signal
  bool r;
  switch (c) {
    case kEq: r = f == 0x6; break;
    case kGe: case kAcGe: r = f == 0x6 || f == 0x2; break;
    default: r = f == 0x2; break;
  }
  return r ? 0xFFFF : 0;
}

uint16_t lane_round(Env& e, unsigned op, uint16_t n) {  // op as the scalar one-source field
  n = e.in_bits(n);
  uint16_t r;
  if (e.snan({n}, &r)) return r;
  const double a = h2d(n);
  double v;
  switch (op) {
    case 3: v = fsqrt(a); break;
    case 8: v = frintn(a); break;
    case 9: v = frintp(a); break;
    case 10: v = frintm(a); break;
    case 11: v = frintz(a); break;
    case 12: v = frinta(a); break;
    case 14: v = frintx(a); break;
    default: v = frinti(a); break;
  }
  return e.out(d2h(v));
}

// Half to a 16-bit integer: through the host's 64-bit conversion (exact for every half),
// then saturated, which is an invalid operation.
uint16_t lane_to_int(Env& e, unsigned mode, bool u, uint16_t n) {
  const uint64_t v = kCvt[mode * 4 + 2 + u](h2d(e.in_bits(n)));
  if (u) {
    if (v > 0xFFFF) { e.flags |= kIOC; return 0xFFFF; }
    return static_cast<uint16_t>(v);
  }
  const int64_t s = static_cast<int64_t>(v);
  if (s > 32767) { e.flags |= kIOC; return 0x7FFF; }
  if (s < -32768) { e.flags |= kIOC; return 0x8000; }
  return static_cast<uint16_t>(s);
}

uint16_t lane(__uint128_t v, unsigned i) { return static_cast<uint16_t>(v >> (16 * i)); }
void put_lane(__uint128_t& v, unsigned i, uint16_t h) {
  v = (v & ~(static_cast<__uint128_t>(0xFFFF) << (16 * i))) | static_cast<__uint128_t>(h) << (16 * i);
}

// FRECPE/FRSQRTE: the single-precision estimate of the same value has the same 8-bit
// estimate (the half's fraction and exponent parity carry over unchanged), and its result
// fits a half exactly where the half instruction does not overflow; overflow then rounds
// as the half instruction's does. Done through the host's single-precision instruction.
inline uint16_t est(uint16_t h, bool rsqrt) {
  uint32_t r;
  if (rsqrt) asm volatile("fmov s31, %w1\n\tfcvt s31, h31\n\tfrsqrte s31, s31\n\tfcvt h31, s31\n\tfmov %w0, s31" : "=r"(r) : "r"(uint32_t{h}) : "v31");
  else asm volatile("fmov s31, %w1\n\tfcvt s31, h31\n\tfrecpe s31, s31\n\tfcvt h31, s31\n\tfmov %w0, s31" : "=r"(r) : "r"(uint32_t{h}) : "v31");
  return static_cast<uint16_t>(r);
}

uint16_t lane_est(Env& e, uint16_t n, bool rsqrt) {
  n = e.in_bits(n);
  uint16_t r;
  if (e.snan({n}, &r)) return r;
  return est(n, rsqrt);
}

// FRECPS: 2 - n*m; FRSQRTS: (3 - n*m) / 2; fused, one rounding. inf x 0 gives 2.0 / 1.5.
uint16_t lane_step(Env& e, uint16_t n, uint16_t mm, bool rsqrt) {
  n = e.in_bits(n), mm = e.in_bits(mm);
  uint16_t r;
  if (e.snan({static_cast<uint16_t>(n ^ 0x8000), mm}, &r)) return r;  // op1 is negated first
  const bool zn = !(n & 0x7FFF), zm = !(mm & 0x7FFF), in = (n & 0x7FFF) == 0x7C00, im = (mm & 0x7FFF) == 0x7C00;
  if (!is_nan(n) && !is_nan(mm) && ((zn && im) || (in && zm))) return rsqrt ? 0x3E00 : 0x4000;
  const double v = fmsub(h2d(n), h2d(mm), rsqrt ? 3.0 : 2.0);
  return e.out(d2h(rsqrt ? fmul(v, 0.5) : v));
}

// FRECPX: the exponent inverted, fraction cleared (zero and subnormal: the largest normal exponent).
uint16_t lane_recpx(Env& e, uint16_t n) {
  n = e.in_bits(n);
  uint16_t r;
  if (e.snan({n}, &r)) return r;
  if (is_nan(n)) return e.dn ? kDefaultNaN : n;
  const unsigned exp = n >> 10 & 31;
  return static_cast<uint16_t>((n & 0x8000) | (exp == 0 ? 0x1E : (~exp & 31)) << 10);
}

bool simd(mcontext_t& m, fpsimd_context* fp, uint32_t insn) {
  const unsigned rd = insn & 31, rn = insn >> 5 & 31, rm = insn >> 16 & 31;
  const bool q = insn >> 30 & 1, u = insn >> 29 & 1, a = insn >> 23 & 1;
  const bool scalar = insn >> 28 & 1;  // the scalar forms of these groups: 01 U 11110 / 11111
  if (scalar && !q) return false;
  const unsigned lanes = scalar ? 1 : q ? 8 : 4;
  const __uint128_t vn = fp->vregs[rn], vm = fp->vregs[rm], vd = fp->vregs[rd];
  __uint128_t out = 0;

  // Three same (FP16): 0 Q U 0111[0] a 1 0 Rm 00 opcode 1 Rn Rd / scalar 01 U 11110 ...
  if ((insn & 0x9F60C400u) == 0x0E400400u || (insn & 0xDF60C400u) == 0x5E400400u) {
    const unsigned op = (u << 4) | (a << 3) | (insn >> 11 & 7);
    Env e(fp);
    const bool pairwise = !scalar && (op == 0x10 || op == 0x12 || op == 0x16 || op == 0x18 || op == 0x1E);
    for (unsigned i = 0; i < lanes; ++i) {
      uint16_t x = lane(vn, i), y = lane(vm, i), r;
      if (pairwise) {  // Vm:Vn concatenated, lanes taken in pairs
        const unsigned j = 2 * i;
        x = j < lanes ? lane(vn, j) : lane(vm, j - lanes);
        y = j + 1 < lanes ? lane(vn, j + 1) : lane(vm, j + 1 - lanes);
      }
      switch (op) {
        case 0x00: if (scalar) return false; r = lane_arith(e, kMaxNmA, x, y); break;  // FMAXNM
        case 0x01: if (scalar) return false; r = lane_fma(e, lane(vd, i), x, y, false); break;  // FMLA
        case 0x02: if (scalar) return false; r = lane_arith(e, kAddA, x, y); break;    // FADD
        case 0x03: r = lane_arith(e, kMulxA, x, y); break;                             // FMULX
        case 0x04: r = lane_cmp(e, kEq, x, y); break;                                  // FCMEQ
        case 0x06: if (scalar) return false; r = lane_arith(e, kMaxA, x, y); break;    // FMAX
        case 0x08: if (scalar) return false; r = lane_arith(e, kMinNmA, x, y); break;  // FMINNM
        case 0x09: if (scalar) return false; r = lane_fma(e, lane(vd, i), x, y, true); break;  // FMLS
        case 0x0A: if (scalar) return false; r = lane_arith(e, kSubA, x, y); break;    // FSUB
        case 0x0E: if (scalar) return false; r = lane_arith(e, kMinA, x, y); break;    // FMIN
        case 0x10: r = lane_arith(e, kMaxNmA, x, y); break;                            // FMAXNMP
        case 0x12: r = lane_arith(e, kAddA, x, y); break;                              // FADDP
        case 0x13: if (scalar) return false; r = lane_arith(e, kMulA, x, y); break;    // FMUL
        case 0x14: r = lane_cmp(e, kGe, x, y); break;                                  // FCMGE
        case 0x15: r = lane_cmp(e, kAcGe, x, y); break;                                // FACGE
        case 0x16: r = lane_arith(e, kMaxA, x, y); break;                              // FMAXP
        case 0x17: if (scalar) return false; r = lane_arith(e, kDivA, x, y); break;    // FDIV
        case 0x18: r = lane_arith(e, kMinNmA, x, y); break;                            // FMINNMP
        case 0x1A: r = lane_arith(e, kAbdA, x, y); break;                              // FABD
        case 0x1C: r = lane_cmp(e, kGt, x, y); break;                                  // FCMGT
        case 0x1D: r = lane_cmp(e, kAcGt, x, y); break;                                // FACGT
        case 0x1E: r = lane_arith(e, kMinA, x, y); break;                              // FMINP
        case 0x07: r = lane_step(e, x, y, false); break;                               // FRECPS
        case 0x0F: r = lane_step(e, x, y, true); break;                                // FRSQRTS
        default: return false;  // unallocated
      }
      put_lane(out, i, r);
    }
    fp->vregs[rd] = out;
    m.pc += 4;
    return true;
  }

  // Two-register misc (FP16): 0 Q U 0111[0] a 1111 00 opcode 10 Rn Rd / scalar 01 U 11110 ...
  if ((insn & 0x9F7E0C00u) == 0x0E780800u || (insn & 0xDF7E0C00u) == 0x5E780800u) {
    const unsigned op = (u << 6) | (a << 5) | (insn >> 12 & 31);
    Env e(fp);
    for (unsigned i = 0; i < lanes; ++i) {
      const uint16_t x = lane(vn, i);
      uint16_t r;
      switch (op) {
        case 0x18: if (scalar) return false; r = lane_round(e, 8, x); break;   // FRINTN
        case 0x19: if (scalar) return false; r = lane_round(e, 10, x); break;  // FRINTM
        case 0x1A: r = lane_to_int(e, 0, false, x); break;                     // FCVTNS
        case 0x1B: r = lane_to_int(e, 2, false, x); break;                     // FCVTMS
        case 0x1C: r = lane_to_int(e, 4, false, x); break;                     // FCVTAS
        case 0x1D: r = e.out(d2h(static_cast<double>(static_cast<int16_t>(x)))); break;  // SCVTF
        case 0x2C: r = lane_cmp(e, kGt, x, 0); break;                           // FCMGT #0
        case 0x2D: r = lane_cmp(e, kEq, x, 0); break;                           // FCMEQ #0
        case 0x2E: r = lane_cmp(e, kGt, 0, x); break;                           // FCMLT #0
        case 0x2F: if (scalar) return false; r = x & 0x7FFF; break;            // FABS
        case 0x38: if (scalar) return false; r = lane_round(e, 9, x); break;   // FRINTP
        case 0x39: if (scalar) return false; r = lane_round(e, 11, x); break;  // FRINTZ
        case 0x3A: r = lane_to_int(e, 1, false, x); break;                     // FCVTPS
        case 0x3B: r = lane_to_int(e, 3, false, x); break;                     // FCVTZS
        case 0x58: if (scalar) return false; r = lane_round(e, 12, x); break;  // FRINTA
        case 0x59: if (scalar) return false; r = lane_round(e, 14, x); break;  // FRINTX
        case 0x5A: r = lane_to_int(e, 0, true, x); break;                      // FCVTNU
        case 0x5B: r = lane_to_int(e, 2, true, x); break;                      // FCVTMU
        case 0x5C: r = lane_to_int(e, 4, true, x); break;                      // FCVTAU
        case 0x5D: r = e.out(d2h(static_cast<double>(x))); break;              // UCVTF
        case 0x6C: r = lane_cmp(e, kGe, x, 0); break;                           // FCMGE #0
        case 0x6D: r = lane_cmp(e, kGe, 0, x); break;                           // FCMLE #0
        case 0x6F: if (scalar) return false; r = x ^ 0x8000; break;            // FNEG
        case 0x79: if (scalar) return false; r = lane_round(e, 15, x); break;  // FRINTI
        case 0x7A: r = lane_to_int(e, 1, true, x); break;                      // FCVTPU
        case 0x7B: r = lane_to_int(e, 3, true, x); break;                      // FCVTZU
        case 0x7F: if (scalar) return false; r = lane_round(e, 3, x); break;   // FSQRT
        case 0x3D: r = lane_est(e, x, false); break;                           // FRECPE
        case 0x7D: r = lane_est(e, x, true); break;                            // FRSQRTE
        case 0x3F: if (!scalar) return false; r = lane_recpx(e, x); break;     // FRECPX
        default: return false;  // unallocated
      }
      put_lane(out, i, r);
    }
    fp->vregs[rd] = out;
    m.pc += 4;
    return true;
  }

  // By element (FP16, size 00): 0 Q U 01111 00 L M Rm opcode H 0 Rn Rd / scalar 01 U 11111 00 ...
  if ((insn & 0x9FC00400u) == 0x0F000000u || (insn & 0xDFC00400u) == 0x5F000000u) {
    const unsigned opcode = insn >> 12 & 15;
    const unsigned idx = (insn >> 11 & 1) << 2 | (insn >> 21 & 1) << 1 | (insn >> 20 & 1);
    const uint16_t y = lane(fp->vregs[rm & 15], idx);
    int kind;  // 0 FMLA, 1 FMLS, 2 FMUL, 3 FMULX
    if (!u && opcode == 1) kind = 0;
    else if (!u && opcode == 5) kind = 1;
    else if (!u && opcode == 9) kind = 2;
    else if (u && opcode == 9) kind = 3;
    else return false;
    Env e(fp);
    for (unsigned i = 0; i < lanes; ++i) {
      const uint16_t x = lane(vn, i);
      const uint16_t r = kind == 0 ? lane_fma(e, lane(vd, i), x, y, false)
                       : kind == 1 ? lane_fma(e, lane(vd, i), x, y, true)
                       : lane_arith(e, kind == 2 ? kMulA : kMulxA, x, y);
      put_lane(out, i, r);
    }
    fp->vregs[rd] = out;
    m.pc += 4;
    return true;
  }

  // Across lanes: FMAXNMV FMINNMV FMAXV FMINV Hd, Vn.4H/8H: 0 Q 0 01110 a 0 11000 opcode 10 Rn Rd
  if ((insn & 0xBF7FFC00u) == 0x0E30C800u || (insn & 0xBF7FFC00u) == 0x0E30F800u) {
    const bool nm = !(insn >> 12 & 1);
    const Arith op = nm ? (a ? kMinNmA : kMaxNmA) : (a ? kMinA : kMaxA);
    Env e(fp);
    uint16_t v[8];
    for (unsigned i = 0; i < lanes; ++i) v[i] = lane(vn, i);
    // Reduce as the architecture does: halves, low op high, recursively.
    for (unsigned w = lanes; w > 1; w /= 2)
      for (unsigned i = 0; i < w / 2; ++i) v[i] = lane_arith(e, op, v[i], v[i + w / 2]);
    fp->vregs[rd] = v[0];
    m.pc += 4;
    return true;
  }

  // Scalar pairwise: FADDP FMAXP FMINP FMAXNMP FMINNMP Hd, Vn.2H: 0101 1110 a011 0000 opcode 10 Rn Rd
  if ((insn & 0xFF7FCC00u) == 0x5E30C800u) {
    const unsigned opc = insn >> 12 & 3;  // 0 MAXNM/MINNM, 1 ADD, 3 MAX/MIN
    Arith op;
    if (opc == 1 && !a) op = kAddA;
    else if (opc == 0) op = a ? kMinNmA : kMaxNmA;
    else if (opc == 3) op = a ? kMinA : kMaxA;
    else return false;
    Env e(fp);
    fp->vregs[rd] = lane_arith(e, op, lane(vn, 0), lane(vn, 1));
    m.pc += 4;
    return true;
  }

  // FMOV Vd.4H/8H, #imm: 0 Q 0 0111100000 abc 1111 11 defgh Rd
  if ((insn & 0xBFF8FC00u) == 0x0F00FC00u) {
    const unsigned imm8 = (insn >> 16 & 7) << 5 | (insn >> 5 & 31);
    const uint16_t h = expand_imm(imm8);
    for (unsigned i = 0; i < lanes; ++i) put_lane(out, i, h);
    fp->vregs[rd] = out;
    m.pc += 4;
    return true;
  }
  return false;
}

}  // namespace fp16

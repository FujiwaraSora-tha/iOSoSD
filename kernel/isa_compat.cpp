// SPDX-License-Identifier: GPL-3.0-or-later

#include "isa_compat.h"

#include <asm/sigcontext.h>
#include <sys/auxv.h>
#include <sys/random.h>
#include <sys/uio.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <new>
#include <initializer_list>

#include "loader.h"
#include "lock.h"
#include "log.h"
#include "pacga.h"
#include "plain_forms.h"
#include "vm.h"

namespace idroid::isa_compat {
namespace {

bool g_jscvt, g_address_pac, g_generic_pac, g_rcpc, g_sha3, g_lse, g_rcpc2, g_fp16;
std::atomic<bool> g_cntpct{false};
// sd680: off. fwprep -pacga makes the cache's PACGA an AND, and the trap below gives the same
// AND; a keyed stub (#2350) would give a code the rewritten cache code does not.
bool g_pacga_stubs = false;
bool g_soft_pacga = false;
std::array<uint64_t, 2> g_generic_key;

fpsimd_context* fp_context(mcontext_t& m) {
  auto* p = m.__reserved;
  auto* end = p + sizeof m.__reserved;
  while (static_cast<size_t>(end - p) >= sizeof(_aarch64_ctx)) {
    auto* header = reinterpret_cast<_aarch64_ctx*>(p);
    if (header->size < sizeof *header || (header->size & 15) || header->size > end - p)
      break;
    if (header->magic == FPSIMD_MAGIC && header->size == sizeof(fpsimd_context))
      return reinterpret_cast<fpsimd_context*>(p);
    p += header->size;
  }
  return nullptr;
}

// FJCVTZS truncates toward zero modulo 2^32. The Z flag records whether the
// signed conversion was exact, with negative zero treated as inexact.
bool jscvt(mcontext_t& m, uint32_t insn) {
  auto* fp = fp_context(m);
  if (!fp || (fp->fpcr & 3)) return false;  // Alternate FP modes (AH/FIZ).
  const uint64_t bits = fp->vregs[(insn >> 5) & 31];
  const unsigned exponent = (bits >> 52) & 0x7ff;
  const uint64_t fraction = bits & ((1ull << 52) - 1);
  const bool negative = bits >> 63;
  constexpr uint32_t kInvalid = 1u, kInexact = 1u << 4, kInputDenormal = 1u << 7;
  uint32_t result = 0, exception = 0;
  bool exact = bits == 0;

  if (exponent == 0x7ff) {
    exception = kInvalid;
  } else if (exponent < 1023) {
    if (exponent || fraction)
      exception = exponent == 0 && (fp->fpcr & (1u << 24)) ? kInputDenormal : kInexact;
  } else {
    const unsigned shift = exponent - 1023;
    const uint64_t significand = (1ull << 52) | fraction;
    uint64_t magnitude = 0;
    bool integral = true;
    if (shift < 52) {
      const unsigned right = 52 - shift;
      magnitude = significand >> right;
      integral = (significand & ((1ull << right) - 1)) == 0;
    } else if (shift < 84) {
      magnitude = significand << (shift - 52);
    }
    result = static_cast<uint32_t>(negative ? 0 - magnitude : magnitude);
    const bool in_range = shift <= 31 && magnitude <= (negative ? 0x80000000ull : 0x7fffffffull);
    exception = !in_range ? kInvalid : !integral ? kInexact : 0;
    exact = exception == 0;
  }
  if (fp->fpcr & (exception << 8)) return false;  // Trapping FP exceptions.
  fp->fpsr |= exception;
  if ((insn & 31) != 31) m.regs[insn & 31] = result;
  m.pstate = (m.pstate & ~0xf0000000ull) | (exact ? 1ull << 30 : 0);
  m.pc += 4;
  return true;
}

// Software PACGA yields a keyed 32-bit code in the upper half of the result
// (kernel/pacga.cpp). Keep the key across guest forks so related processes compute the
// same code; the stubs that replace a trapping PACGA read this same key (patch_pacga).
// sd680: unused while fwprep -pacga rewrites the cache's PACGA as an AND (below).
[[maybe_unused]] uint64_t generic_code(uint64_t pointer, uint64_t modifier) {
  return pacga::code(g_generic_key.data(), pointer, modifier);
}

// PACGA Xd, Xn, Xm|SP.
bool generic_pac(mcontext_t& m, unsigned rm, unsigned rn, unsigned rd) {
  if (rd != 31) m.regs[rd] = generic_code(rn == 31 ? 0 : m.regs[rn], rm == 31 ? m.sp : m.regs[rm]);
  m.pc += 4;
  return true;
}

// ---- traps replaced by plain instructions ----
//
// Each instruction the processor lacks costs a signal and its return, some microseconds, every
// time. The shared cache has its plain forms already (tools/fwprep/cache.go); the programs, their
// frameworks and the GPU's Metal bundle have not, and nearly every function of theirs returns with
// one. So the first trap in a page of such an image rewrites the page: only the pages that run are
// copied, and only what the Mach-O header calls instructions is looked at. PACGA and FJCVTZS have no
// plain form and go on being done in software.
plain_forms::CodeRanges g_ranges;
Lock g_ranges_lock;

plain_forms::Lacks lacks() {
  return {g_address_pac, g_rcpc, g_cntpct.load(std::memory_order_relaxed)};
}

// The trap at pc: true when its page has been rewritten and the instruction is to run again.
bool rewrite_page(uint64_t pc) {
  static uint32_t words[vm::kPage / 4];  // (under the lock)
  const auto l = lacks();
  if (!l.address_pac && !l.rcpc && !l.cntpct) return false;
  Hold hold(g_ranges_lock);
  if (!g_ranges.contains(pc)) return false;
  const uint64_t page = vm::round_down(pc), page_end = page + vm::kPage;
  // Runs of sections are written each for itself: what lies between them may not even be mapped.
  bool done = false;
  for (int i = 0; i < g_ranges.count; ++i) {
    const auto& r = g_ranges.ranges[i];
    const uint64_t lo = r.lo > page ? r.lo : page;
    const uint64_t hi = r.hi < page_end ? r.hi : page_end;
    if (lo >= hi) continue;
    const size_t count = (hi - lo) / 4;
    memcpy(words, reinterpret_cast<const void*>(lo), count * 4);
    bool changed = false;
    for (size_t k = 0; k < count; ++k)
      if (const uint32_t p = plain_forms::plain_form(words[k], l)) words[k] = p, changed = true;
    if (!changed) continue;
    if (!vm::write_code(lo, words, count * 4)) continue;
    if (pc >= lo && pc < hi) done = true;
  }
  return done;
}

// The trap at pc was taken before another thread rewrote its page: the word is plain by now.
bool rewritten_meanwhile(uint64_t pc) {
  const auto l = lacks();
  if (!l.address_pac && !l.rcpc && !l.cntpct) return false;
  Hold hold(g_ranges_lock);
  return g_ranges.contains(pc) && plain_forms::is_plain(*reinterpret_cast<const uint32_t*>(pc));
}

// The cache already contains unsigned addresses and ikernel disables guest
// address-authentication keys on hosts that implement them. The shared cache's
// authenticated branches, PAC/AUT, XPACD and most LDRAA are rewritten to plain forms when
// it is prepared, and XPACI and the stubs' BRAA where fwprep ran on a host without PAuth
// (tools/fwprep/cache.go: rewriteCode); what reaches here is the LDRAA whose offset no LDR
// takes, corecrypto, and code outside the cache (dyld, the programs).
bool address_pac(mcontext_t& m, uint32_t insn) {
  const uint32_t op = insn & 0xffffe000u;
  const uint32_t unary = insn & 0xffffffe0u;
  if (op == 0xdac10000u || (op == 0xdac12000u && ((insn >> 5) & 31) == 31) ||
      unary == 0xdac143e0u || unary == 0xdac147e0u) {
    m.pc += 4;  // PAC/AUT, their zero-modifier variants, and XPAC.
    return true;
  }

  const uint32_t branch = insn & 0xffdff800u;
  const bool reg_branch = branch == 0xd71f0800u ||
      (branch == 0xd61f0800u && (insn & 31) == 31);
  const bool ret = insn == 0xd65f0bffu || insn == 0xd65f0fffu;
  if (reg_branch || ret) {
    const unsigned reg = ret ? 30 : (insn >> 5) & 31;
    if (reg == 31) return false;
    const uint64_t target = m.regs[reg];
    if ((target & 3) || !vm::range_in_guest(target, 4)) return false;
    if (!ret && (insn & (1u << 21))) m.regs[30] = m.pc + 4;
    m.pc = target;
    return true;
  }

  if ((insn & 0xff200400u) != 0xf8200400u) return false;  // LDRAA/LDRAB.
  const unsigned rn = (insn >> 5) & 31;
  const unsigned rt = insn & 31;
  const bool write_back = insn & (1u << 11);
  if (write_back && rn == rt && rn != 31) return false;
  if (rn == 31 && (m.sp & 15)) return false;
  const int imm = static_cast<int>((insn >> 12) & 0x1ff) - static_cast<int>((insn >> 13) & 0x200);
  const uint64_t addr = (rn == 31 ? m.sp : m.regs[rn]) + imm * 8;
  uint64_t value;
  if (!vm::range_in_guest(addr, sizeof value)) return false;
  iovec local{&value, sizeof value};
  iovec remote{reinterpret_cast<void*>(addr), sizeof value};
  // A bad guest operand should fail without faulting in the host signal handler.
  const int saved_errno = errno;
  const auto bytes = process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
  errno = saved_errno;
  if (bytes != sizeof value) return false;
  if (rt != 31) m.regs[rt] = value;
  if (write_back) {
    if (rn == 31) m.sp = addr;
    else m.regs[rn] = addr;
  }
  m.pc += 4;
  return true;
}

// LDAPR{B,H}: a load-acquire, done as LDAR's stronger one. The shared cache's are LDAR
// already where fwprep ran on a host without RCpc (tools/fwprep/cache.go); this is for the
// rest (corecrypto, dyld, the programs).
bool ldapr(mcontext_t& m, uint32_t insn) {
  const unsigned size = 1u << (insn >> 30);
  const unsigned rn = (insn >> 5) & 31;
  const unsigned rt = insn & 31;
  const uint64_t addr = rn == 31 ? m.sp : m.regs[rn];
  // What the hardware would fault on faults here too: unaligned, or not readable (looked at
  // without touching it, so as not to fault in the signal handler).
  if ((addr & (size - 1)) || !vm::range_in_guest(addr, size)) return false;
  uint64_t probe;
  iovec local{&probe, size};
  iovec remote{reinterpret_cast<void*>(addr), size};
  const int saved_errno = errno;
  const auto bytes = process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
  errno = saved_errno;
  if (bytes != static_cast<ssize_t>(size)) return false;
  uint64_t value;
  switch (size) {
    case 1: value = __atomic_load_n(reinterpret_cast<uint8_t*>(addr), __ATOMIC_ACQUIRE); break;
    case 2: value = __atomic_load_n(reinterpret_cast<uint16_t*>(addr), __ATOMIC_ACQUIRE); break;
    case 4: value = __atomic_load_n(reinterpret_cast<uint32_t*>(addr), __ATOMIC_ACQUIRE); break;
    default: value = __atomic_load_n(reinterpret_cast<uint64_t*>(addr), __ATOMIC_ACQUIRE); break;
  }
  if (rt != 31) m.regs[rt] = value;
  m.pc += 4;
  return true;
}

// FEAT_SHA3 (EOR3, BCAX, RAX1, XAR): Apple Silicon arm64e binaries (such as macOS
// Installer Progress and SecurityAgent) emit these without a runtime capability check,
// trapping with SIGILL on ARMv8.2-A CPUs like Cortex-A76/A55.
bool sha3(mcontext_t& m, uint32_t insn) {
  auto* fp = fp_context(m);
  if (!fp) return false;
  const unsigned rd = insn & 31;
  const unsigned rn = (insn >> 5) & 31;
  const unsigned rm = (insn >> 16) & 31;
  if ((insn & 0xffe08000u) == 0xce000000u) {  // EOR3 Vd.16B, Vn.16B, Vm.16B, Va.16B
    const unsigned ra = (insn >> 10) & 31;
    fp->vregs[rd] = fp->vregs[rn] ^ fp->vregs[rm] ^ fp->vregs[ra];
  } else if ((insn & 0xffe08000u) == 0xce200000u) {  // BCAX Vd.16B, Vn.16B, Vm.16B, Va.16B
    const unsigned ra = (insn >> 10) & 31;
    fp->vregs[rd] = fp->vregs[rn] ^ (fp->vregs[rm] & ~fp->vregs[ra]);
  } else if ((insn & 0xffe0fc00u) == 0xce608c00u) {  // RAX1 Vd.2D, Vn.2D, Vm.2D
    uint64_t n[2], b[2], d[2];
    memcpy(n, &fp->vregs[rn], sizeof n);
    memcpy(b, &fp->vregs[rm], sizeof b);
    d[0] = n[0] ^ std::rotl(b[0], 1);
    d[1] = n[1] ^ std::rotl(b[1], 1);
    memcpy(&fp->vregs[rd], d, sizeof d);
  } else if ((insn & 0xffe00000u) == 0xce800000u) {  // XAR Vd.2D, Vn.2D, Vm.2D, #imm6
    const int imm6 = static_cast<int>((insn >> 10) & 63u);
    uint64_t n[2], b[2], d[2];
    memcpy(n, &fp->vregs[rn], sizeof n);
    memcpy(b, &fp->vregs[rm], sizeof b);
    d[0] = std::rotr(n[0] ^ b[0], imm6);
    d[1] = std::rotr(n[1] ^ b[1], imm6);
    memcpy(&fp->vregs[rd], d, sizeof d);
  } else {
    return false;
  }
  m.pc += 4;
  return true;
}

// Whether [addr, addr + size) is guest memory the host can read now, looked at without
// touching it so a bad guest operand fails here and not inside the signal handler.
bool readable(uint64_t addr, unsigned size) {
  if (!vm::range_in_guest(addr, size)) return false;
  uint8_t probe[16];
  iovec local{probe, size};
  iovec remote{reinterpret_cast<void*>(addr), size};
  const int saved_errno = errno;
  const auto bytes = process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
  errno = saved_errno;
  return bytes == static_cast<ssize_t>(size);
}

// ---- LSE (Armv8.1 atomics), for hosts without them (Cortex-A53/A55-class, A73: SD680).
// Each instruction is done with the host's LL/SC atomics at the same or a stronger
// ordering: none -> relaxed, A -> acquire, L -> release, AL -> seq_cst (LDAXR/STLXR); a
// failed CAS is acquire if A. Tested apart from ikernel (decoder, 84480 semantic cases,
// multithreaded counters and message passing on a Snapdragon 680).
enum LseOp { kAdd, kClr, kEor, kSet, kSmax, kSmin, kUmax, kUmin, kSwp, kCas, kCasp };
struct Lse { int op, size, acq, rel, rs, rn, rt; };  // size: bytes (per register for CASP)

bool lse_decode(uint32_t w, Lse* d) {
  d->rs = (w >> 16) & 31, d->rn = (w >> 5) & 31, d->rt = w & 31;
  if ((w & 0x3F200C00u) == 0x38200000u) {  // LD<op>/SWP: size 111 0 00 A R 1 Rs o3 opc 00 Rn Rt
    const unsigned o3 = (w >> 15) & 1, opc = (w >> 12) & 7;
    if (o3 && opc != 0) return false;      // o3=1 opc=100 is LDAPR; the rest unallocated
    d->op = o3 ? kSwp : static_cast<int>(opc);
    d->size = 1 << (w >> 30), d->acq = (w >> 23) & 1, d->rel = (w >> 22) & 1;
    return true;
  }
  if ((w & 0x3FA07C00u) == 0x08A07C00u) {  // CAS: size 001000 1 L 1 Rs o0 11111 Rn Rt
    d->op = kCas, d->size = 1 << (w >> 30), d->acq = (w >> 22) & 1, d->rel = (w >> 15) & 1;
    return true;
  }
  if ((w & 0xBFA07C00u) == 0x08207C00u) {  // CASP: 0 sz 001000 0 L 1 Rs o0 11111 Rn Rt
    if ((d->rs | d->rt) & 1) return false;  // odd register pair: unallocated
    d->op = kCasp, d->size = (w >> 30) & 1 ? 8 : 4, d->acq = (w >> 22) & 1, d->rel = (w >> 15) & 1;
    return true;
  }
  return false;
}

uint64_t reg(const mcontext_t& m, int n) { return n == 31 ? 0 : m.regs[n]; }
void set_reg(mcontext_t& m, int n, uint64_t v) { if (n != 31) m.regs[n] = v; }

template <typename T, typename S, int MO, int FAIL>
__attribute__((noinline)) void lse_op(const Lse& d, mcontext_t& m, uint64_t addr) {
  T* p = reinterpret_cast<T*>(addr);
  const T v = static_cast<T>(reg(m, d.rs));
  T old;
  switch (d.op) {
    case kAdd: old = __atomic_fetch_add(p, v, MO); break;
    case kClr: old = __atomic_fetch_and(p, static_cast<T>(~v), MO); break;
    case kEor: old = __atomic_fetch_xor(p, v, MO); break;
    case kSet: old = __atomic_fetch_or(p, v, MO); break;
    case kSwp: old = __atomic_exchange_n(p, v, MO); break;
    case kCas:
      old = v;
      __atomic_compare_exchange_n(p, &old, static_cast<T>(reg(m, d.rt)), false, MO, FAIL);
      set_reg(m, d.rs, old);
      return;
    default: {
      old = __atomic_load_n(p, __ATOMIC_RELAXED);
      T nv;
      do {
        switch (d.op) {
          case kSmax: nv = static_cast<S>(old) > static_cast<S>(v) ? old : v; break;
          case kSmin: nv = static_cast<S>(old) < static_cast<S>(v) ? old : v; break;
          case kUmax: nv = old > v ? old : v; break;
          default: nv = old < v ? old : v; break;
        }
      } while (!__atomic_compare_exchange_n(p, &old, nv, true, MO, FAIL));
    }
  }
  set_reg(m, d.rt, old);
}

// CASP: a 2x32 pair is one 64-bit CAS, a 2x64 pair one 128-bit CAS; the first register of
// each pair is at the lower address.
template <int MO, int FAIL>
__attribute__((noinline)) void lse_casp(const Lse& d, mcontext_t& m, uint64_t addr) {
  if (d.size == 4) {
    uint64_t old = static_cast<uint32_t>(reg(m, d.rs)) | uint64_t{static_cast<uint32_t>(reg(m, d.rs + 1))} << 32;
    const uint64_t nv = static_cast<uint32_t>(reg(m, d.rt)) | uint64_t{static_cast<uint32_t>(reg(m, d.rt + 1))} << 32;
    __atomic_compare_exchange_n(reinterpret_cast<uint64_t*>(addr), &old, nv, false, MO, FAIL);
    set_reg(m, d.rs, static_cast<uint32_t>(old));
    set_reg(m, d.rs + 1, old >> 32);
  } else {
    unsigned __int128 old = reg(m, d.rs) | static_cast<unsigned __int128>(reg(m, d.rs + 1)) << 64;
    const unsigned __int128 nv = reg(m, d.rt) | static_cast<unsigned __int128>(reg(m, d.rt + 1)) << 64;
    __atomic_compare_exchange_n(reinterpret_cast<unsigned __int128*>(addr), &old, nv, false, MO, FAIL);
    set_reg(m, d.rs, static_cast<uint64_t>(old));
    set_reg(m, d.rs + 1, static_cast<uint64_t>(old >> 64));
  }
}

using LseFn = void (*)(const Lse&, mcontext_t&, uint64_t);
#define IDROID_LSE_WIDTH(T, S)                                                           \
  {lse_op<T, S, __ATOMIC_RELAXED, __ATOMIC_RELAXED>, lse_op<T, S, __ATOMIC_ACQUIRE, __ATOMIC_ACQUIRE>, \
   lse_op<T, S, __ATOMIC_RELEASE, __ATOMIC_RELAXED>, lse_op<T, S, __ATOMIC_SEQ_CST, __ATOMIC_ACQUIRE>}
constexpr LseFn kLse[5][4] = {  // [log2 size, or 4 for CASP][acq | rel << 1]
    IDROID_LSE_WIDTH(uint8_t, int8_t), IDROID_LSE_WIDTH(uint16_t, int16_t),
    IDROID_LSE_WIDTH(uint32_t, int32_t), IDROID_LSE_WIDTH(uint64_t, int64_t),
    {lse_casp<__ATOMIC_RELAXED, __ATOMIC_RELAXED>, lse_casp<__ATOMIC_ACQUIRE, __ATOMIC_ACQUIRE>,
     lse_casp<__ATOMIC_RELEASE, __ATOMIC_RELAXED>, lse_casp<__ATOMIC_SEQ_CST, __ATOMIC_ACQUIRE>}};
#undef IDROID_LSE_WIDTH

// Misaligned or unreadable operands are left to fault as the hardware would (without
// LSE2, an unaligned atomic is an alignment fault). Read-only guest memory is not probed:
// a write there faults in the handler; write-held and copy-on-write snapshot memory is
// let through by the fault handler first (signals.cpp), and the instruction goes again.
// sd680: what the host maps at `addr` (its /proc/self/maps permissions), for the log of an
// atomic left to fault. Read with read(2) in pieces: no stdio, and no allocation.
void host_perms(uint64_t addr, char out[5]) {
  memcpy(out, "none", 5);
  const int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
  if (fd < 0) return;
  char buf[4096];
  size_t have = 0;
  for (;;) {
    const ssize_t n = read(fd, buf + have, sizeof buf - have);
    if (n <= 0) break;
    have += static_cast<size_t>(n);
    size_t start = 0;
    for (size_t i = 0; i < have; ++i) {
      if (buf[i] != '\n') continue;
      uint64_t lo = 0, hi = 0;
      size_t j = start;
      while (j < i && buf[j] != '-') lo = lo * 16 + (buf[j] <= '9' ? buf[j] - '0' : (buf[j] | 32) - 'a' + 10), ++j;
      ++j;
      while (j < i && buf[j] != ' ') hi = hi * 16 + (buf[j] <= '9' ? buf[j] - '0' : (buf[j] | 32) - 'a' + 10), ++j;
      if (addr >= lo && addr < hi && j + 5 <= i) {
        memcpy(out, buf + j + 1, 4);
        out[4] = 0;
        close(fd);
        return;
      }
      start = i + 1;
    }
    memmove(buf, buf + start, have - start);
    have -= start;
    if (have == sizeof buf) have = 0;  // a line longer than the buffer: not one of ours
  }
  close(fd);
}

bool lse(mcontext_t& m, const Lse& d) {
  const uint64_t addr = d.rn == 31 ? m.sp : m.regs[d.rn];
  const unsigned bytes = d.op == kCasp ? 2u * d.size : static_cast<unsigned>(d.size);
  if (!(addr & (bytes - 1)) && !readable(addr, bytes)) {
    // sd680: Safari ended on a CASPAL whose operand could not be read; say what is there.
    char perms[5];
    host_perms(addr, perms);
    // A writable mapping without PROT_READ ("-w-"): process_vm_readv refuses it (no VM_READ),
    // but an arm64 page table has no write-only encoding, so Linux maps it readable and
    // writable (arch/arm64/mm/mmap.c protection_map), as XNU does any VM_PROT_WRITE page.
    // The guest asked iOS for it and reads it; the host atomic's load does too.
    if (perms[1] == 'w') {
      kLse[d.op == kCasp ? 4 : __builtin_ctz(d.size)][d.acq | d.rel << 1](d, m, addr);
      m.pc += 4;
      return true;
    }
    logf("isa_compat: LSE operand %#llx (%u bytes) unreadable at pc %#llx: host %s, %s to the guest",
         (unsigned long long)addr, bytes, (unsigned long long)m.pc, perms,
         vm::is_free(addr & ~0xfffull, 0x1000) ? "free" : "allocated");
    return false;
  }
  if ((addr & (bytes - 1)) || !readable(addr, bytes)) return false;
  kLse[d.op == kCasp ? 4 : __builtin_ctz(d.size)][d.acq | d.rel << 1](d, m, addr);
  m.pc += 4;
  return true;
}

// ---- LDAPUR/STLUR (Armv8.4 RCpc with an unscaled offset): size 011001 opc 0 imm9 00 Rn Rt.
// opc 00 STLUR, 01 LDAPUR, 10 LDAPURS to X, 11 LDAPURS to W. Done as an acquire load or a
// release store; misaligned ones (allowed on Apple's LSE2 cores) as a fenced plain access.
bool rcpc2(mcontext_t& m, uint32_t insn) {
  const unsigned size = 1u << (insn >> 30), opc = (insn >> 22) & 3;
  if (opc >= 2 && (size == 8 || (size == 4 && opc == 3))) return false;  // unallocated
  const unsigned rn = (insn >> 5) & 31, rt = insn & 31;
  const int imm = static_cast<int>((insn >> 12) & 0x1ff) - static_cast<int>((insn >> 12) & 0x100) * 2;
  const uint64_t addr = (rn == 31 ? m.sp : m.regs[rn]) + imm;
  if (!readable(addr, size)) return false;
  const bool aligned = !(addr & (size - 1));
  if (opc == 0) {
    const uint64_t v = reg(m, rt);
    if (!aligned) {
      __atomic_thread_fence(__ATOMIC_RELEASE);
      memcpy(reinterpret_cast<void*>(addr), &v, size);
    } else switch (size) {
      case 1: __atomic_store_n(reinterpret_cast<uint8_t*>(addr), v, __ATOMIC_RELEASE); break;
      case 2: __atomic_store_n(reinterpret_cast<uint16_t*>(addr), v, __ATOMIC_RELEASE); break;
      case 4: __atomic_store_n(reinterpret_cast<uint32_t*>(addr), v, __ATOMIC_RELEASE); break;
      default: __atomic_store_n(reinterpret_cast<uint64_t*>(addr), v, __ATOMIC_RELEASE); break;
    }
  } else {
    uint64_t v = 0;
    if (!aligned) {
      memcpy(&v, reinterpret_cast<void*>(addr), size);
      __atomic_thread_fence(__ATOMIC_ACQUIRE);
    } else switch (size) {
      case 1: v = __atomic_load_n(reinterpret_cast<uint8_t*>(addr), __ATOMIC_ACQUIRE); break;
      case 2: v = __atomic_load_n(reinterpret_cast<uint16_t*>(addr), __ATOMIC_ACQUIRE); break;
      case 4: v = __atomic_load_n(reinterpret_cast<uint32_t*>(addr), __ATOMIC_ACQUIRE); break;
      default: v = __atomic_load_n(reinterpret_cast<uint64_t*>(addr), __ATOMIC_ACQUIRE); break;
    }
    if (opc >= 2) {
      const unsigned shift = 64 - 8 * size;
      v = static_cast<uint64_t>(static_cast<int64_t>(v << shift) >> shift);
      if (opc == 3) v = static_cast<uint32_t>(v);
    }
    set_reg(m, rt, v);
  }
  m.pc += 4;
  return true;
}

// ---- How often the slow path runs: one log line a second at most, per process, while
// emulated instructions are being trapped (the number that decides whether a host without
// LSE is usable: a trap costs some 8-11 us on a Snapdragon 680).
uint64_t g_count_lse, g_count_rcpc2, g_count_fp16, g_count_other, g_next_report_ns;

uint64_t coarse_ns() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC_COARSE, &ts);
  return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
}

// Where the traps are: a small open-addressed table of trapping PCs (kind in the top byte
// of the key's count), its 12 busiest logged and cleared every 10 s. A PC that finds no
// slot in 8 probes is not counted: the table is a sample, not a census.
constexpr int kHotSlots = 4096;
struct Hot { uint64_t pc, n; uint32_t insn; int32_t pid; };
Hot g_hot[kHotSlots];
uint64_t g_next_hot_ns;

// The instruction and the process are kept with the PC when it is entered: a table inherited
// across fork and exec holds PCs of an image the process no longer maps (reading them back
// faulted in ikernel), and the process's own report skips another's entries.
void hot(uint64_t pc, unsigned kind, uint32_t insn) {
  uint64_t h = (pc >> 2) * 0x9E3779B97F4A7C15ull;
  for (int i = 0; i < 8; ++i) {
    Hot& e = g_hot[(h >> 52) + i & (kHotSlots - 1)];
    uint64_t k = __atomic_load_n(&e.pc, __ATOMIC_RELAXED);
    if (k == 0) {
      uint64_t zero = 0;
      if (__atomic_compare_exchange_n(&e.pc, &zero, pc, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
        k = pc;
        __atomic_store_n(&e.insn, insn, __ATOMIC_RELAXED);
        __atomic_store_n(&e.pid, static_cast<int32_t>(getpid()), __ATOMIC_RELAXED);
      } else {
        k = zero;
      }
    }
    if (k == pc) {
      __atomic_fetch_add(&e.n, 1 | static_cast<uint64_t>(kind) << 56, __ATOMIC_RELAXED);
      return;
    }
  }
}

// A site that trapped this often in the 10 s just counted is kept in the device's learned
// sites (loader::g_sites_path), for the next exec to send to a trampoline. Appended with one
// write(2), whole lines, by any process: the reader drops repeats and lines it cannot use.
constexpr uint64_t kLearnTraps = 200;
void learn(uint64_t pc, uint64_t n, uint32_t insn) {
  const unsigned kind = static_cast<unsigned>(n >> 56) & 3;
  if ((kind != 0 && kind != 2) || (n & ((1ull << 56) - 1)) < kLearnTraps || !loader::g_sites_path[0]) return;
  char line[64];
  const int len = snprintf(line, sizeof line, "%u %llx %08x\n", kind, static_cast<unsigned long long>(pc), insn);
  const int fd = open(loader::g_sites_path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
  if (fd < 0) return;
  if (write(fd, line, static_cast<size_t>(len)) != len) {}
  close(fd);
}

void report_hot(uint64_t now) {
  uint64_t due = __atomic_load_n(&g_next_hot_ns, __ATOMIC_RELAXED);
  if (now < due || !__atomic_compare_exchange_n(&g_next_hot_ns, &due, now + 10000000000ull, false,
                                                __ATOMIC_RELAXED, __ATOMIC_RELAXED))
    return;
  Hot top[12] = {};
  const int32_t self = static_cast<int32_t>(getpid());
  for (Hot& e : g_hot) {
    const uint32_t insn = __atomic_load_n(&e.insn, __ATOMIC_RELAXED);
    const int32_t pid = __atomic_load_n(&e.pid, __ATOMIC_RELAXED);
    const uint64_t pc = __atomic_exchange_n(&e.pc, 0, __ATOMIC_RELAXED);
    const uint64_t n = __atomic_exchange_n(&e.n, 0, __ATOMIC_RELAXED);
    if (!pc || !due || pid != self) continue;
    learn(pc, n, insn);
    int at = 12;
    while (at > 0 && (top[at - 1].n & ((1ull << 56) - 1)) < (n & ((1ull << 56) - 1))) --at;
    if (at == 12) continue;
    for (int j = 11; j > at; --j) top[j] = top[j - 1];
    top[at] = {pc, n, insn, pid};
  }
  static const char* const kKind[] = {"lse", "rcpc2", "fp16", "other"};
  for (const Hot& t : top) {
    if (!t.pc) break;
    logf("isa_compat: hot pc %#llx insn %08x %s %llu (pid %d)", static_cast<unsigned long long>(t.pc), t.insn,
         kKind[(t.n >> 56) & 3], static_cast<unsigned long long>(t.n & ((1ull << 56) - 1)), getpid());
  }
}

void count(uint64_t* counter, uint64_t pc, uint32_t insn) {
  __atomic_fetch_add(counter, 1, __ATOMIC_RELAXED);
  hot(pc, counter == &g_count_lse ? 0 : counter == &g_count_rcpc2 ? 1 : counter == &g_count_fp16 ? 2 : 3, insn);
  const uint64_t now = coarse_ns();
  report_hot(now);
  uint64_t due = __atomic_load_n(&g_next_report_ns, __ATOMIC_RELAXED);
  if (now < due) return;
  if (!__atomic_compare_exchange_n(&g_next_report_ns, &due, now + 1000000000ull, false,
                                   __ATOMIC_RELAXED, __ATOMIC_RELAXED))
    return;
  const uint64_t l = __atomic_exchange_n(&g_count_lse, 0, __ATOMIC_RELAXED);
  const uint64_t r = __atomic_exchange_n(&g_count_rcpc2, 0, __ATOMIC_RELAXED);
  const uint64_t f = __atomic_exchange_n(&g_count_fp16, 0, __ATOMIC_RELAXED);
  const uint64_t o = __atomic_exchange_n(&g_count_other, 0, __ATOMIC_RELAXED);
  if (due) logf("isa_compat: traps in %llu ms: lse %llu rcpc2 %llu fp16 %llu other %llu (pid %d)",
                static_cast<unsigned long long>((now - due) / 1000000 + 1000),
                static_cast<unsigned long long>(l), static_cast<unsigned long long>(r),
                static_cast<unsigned long long>(f), static_cast<unsigned long long>(o), getpid());
}

#include "isa_fp16.inc"

// The guest's FPCR as FP16 instructions find it, logged the first time and whenever it changes
// (per process): the stand-ins for QuartzCore's loops (qc_fp16_loop*.S) widen halves with
// FCVT, which FPCR.AHP changes and FP16 arithmetic does not.
uint64_t g_last_fpcr = ~0ull;
void note_fpcr(fpsimd_context* fp) {
  if (!fp || __atomic_load_n(&g_last_fpcr, __ATOMIC_RELAXED) == fp->fpcr) return;
  __atomic_store_n(&g_last_fpcr, static_cast<uint64_t>(fp->fpcr), __ATOMIC_RELAXED);
  logf("isa_compat: guest fpcr %#x at fp16 trap (pid %d)", fp->fpcr, getpid());
}

}  // namespace

bool emulates_address_pac() { return g_address_pac; }
bool emulates_generic_pac() { return g_generic_pac; }
const uint64_t* generic_key() { return g_generic_key.data(); }
void set_pacga_stubs(bool on) { g_pacga_stubs = on; }
void set_soft_pacga(bool on) { g_soft_pacga = on; }
bool pacga_stubs() { return (g_generic_pac || g_soft_pacga) && g_pacga_stubs; }

void init() {
  const unsigned long hwcap = getauxval(AT_HWCAP);
  g_jscvt = !(hwcap & HWCAP_JSCVT);
  g_address_pac = !(hwcap & HWCAP_PACA);
  g_generic_pac = !(hwcap & HWCAP_PACG);
  g_rcpc = !(hwcap & HWCAP_LRCPC);
  g_sha3 = !(hwcap & HWCAP_SHA3);
  g_lse = !(hwcap & HWCAP_ATOMICS);
  g_rcpc2 = !(hwcap & HWCAP_ILRCPC);
  g_fp16 = !(hwcap & HWCAP_FPHP);
  // (also where the processor has PACGA: the shared cache may ask for it all the same, see emulate())
  if (getrandom(g_generic_key.data(), sizeof g_generic_key, 0) != sizeof g_generic_key)
    fatal("cannot initialize software PACGA key");
  if (g_jscvt || g_address_pac || g_generic_pac || g_rcpc || g_sha3 || g_lse || g_rcpc2 || g_fp16)
    ILOG(kLoad, "software ARM64 instructions:%s%s%s%s%s%s%s%s", g_jscvt ? " JSCVT" : "",
         g_address_pac ? " address PAuth" : "", g_generic_pac ? " PACGA" : "", g_rcpc ? " RCpc" : "",
         g_sha3 ? " SHA3" : "", g_lse ? " LSE" : "", g_rcpc2 ? " RCpc2" : "", g_fp16 ? " FP16" : "");
}

// The host lets a guest read these counters only where its kernel enables them at EL0 (CNTKCTL_EL1),
// and Android leaves the physical counter off: a guest that times its frames reads CNTPCT_EL0 and
// takes SIGILL. Both counters count the same ticks at the same rate, so the physical one answers
// with the virtual one's reading, and CNTFRQ_EL0 with the host's rate.
static uint64_t host_counter() {
  uint64_t v;
  asm volatile("isb; mrs %0, cntvct_el0" : "=r"(v));
  return v;
}

static uint64_t host_frequency() {
  uint64_t f;
  asm volatile("mrs %0, cntfrq_el0" : "=r"(f));
  return f;
}

void note_image(uint64_t header, uint64_t len) {
  Hold hold(g_ranges_lock);
  g_ranges.forget(header, header + len);
  plain_forms::each_code_section(header, len, [](uint64_t lo, uint64_t hi) { g_ranges.add(lo, hi); });
}

void note_copy(uint64_t src, uint64_t dst, uint64_t len) {
  Hold hold(g_ranges_lock);
  g_ranges.copy(src, dst, len);
}

void forget(uint64_t addr, uint64_t len) {
  Hold hold(g_ranges_lock);
  g_ranges.forget(addr, addr + len);
}

void reset_after_fork() { new (&g_ranges_lock) Lock(); }  // (the lock may be another thread's, not here)

void forget_all() {
  reset_after_fork();
  g_ranges.count = 0;
}

bool emulate(ucontext_t* uc) {
  auto& m = uc->uc_mcontext;
  uint32_t insn;
  memcpy(&insn, reinterpret_cast<void*>(m.pc), sizeof insn);
  // Before the feature flags: a host that has all of JSCVT, PAuth and RCpc still traps these.
  const uint32_t op = insn & 0xffffffe0u;
  if (op == 0xd53be020u) {  // mrs xN, CNTPCT_EL0
    g_cntpct.store(true, std::memory_order_relaxed);
    if (rewrite_page(m.pc)) return true;
  }
  if (op == 0xd53be000u ||  // mrs xN, CNTFRQ_EL0
      op == 0xd53be020u ||  // mrs xN, CNTPCT_EL0
      op == 0xd53be040u) {  // mrs xN, CNTVCT_EL0
    const unsigned rt = insn & 31;
    if (rt != 31) m.regs[rt] = op == 0xd53be000u ? host_frequency() : host_counter();
    m.pc += 4;
    return true;
  }
  // PACGA where fwprep found the host's cores to disagree on it: UDF #(1<<15 | m<<10 | n<<5 | d), in
  // the shared cache alone (tools/fwprep/cache.go: Options.SoftPacga).
  if (pacga::is_soft_pacga(insn) && m.pc >= vm::kSharedRegionBase && m.pc < vm::kAllocHint)
    return generic_pac(m, (insn >> 10) & 31, (insn >> 5) & 31, insn & 31);
  // Another thread may have rewritten a shared-cache PACGA or SoftPacga UDF to its stub after this thread trapped.
  // sd680: never taken while g_pacga_stubs is false.
  if (pacga_stubs() && loader::is_pacga_branch(m.pc, insn)) return true;
  if (!g_jscvt && !g_address_pac && !g_generic_pac && !g_rcpc && !g_sha3 && !g_lse && !g_rcpc2 && !g_fp16)
    return false;
  if (plain_forms::plain_form(insn, lacks()) && rewrite_page(m.pc)) return true;
  if (g_lse) {
    Lse d;
    if (lse_decode(insn, &d)) {
      count(&g_count_lse, m.pc, insn);
      return lse(m, d);
    }
  }
  if (g_rcpc2 && (insn & 0x3F200C00u) == 0x19000000u) {
    count(&g_count_rcpc2, m.pc, insn);
    return rcpc2(m, insn);
  }
  if (g_fp16 && ((insn & 0xFFE00000u) == 0x1EE00000u || (insn & 0x7FE0FC00u) == 0x1EE00000u ||
                 (insn & 0xFFC00000u) == 0x1FC00000u)) {
    auto* fp = fp_context(m);
    note_fpcr(fp);
    if (fp && fp16::emulate(m, fp, insn)) {
      count(&g_count_fp16, m.pc, insn);
      return true;
    }
  }
  // Advanced SIMD half precision: bits 27:24 0111 (vector, op0 0x0) or 1111 (by element),
  // with bit 28 for the scalar forms.
  if (g_fp16 && (insn & 0x8E000000u) == 0x0E000000u) {
    auto* fp = fp_context(m);
    note_fpcr(fp);
    if (fp && fp16::simd(m, fp, insn)) {
      count(&g_count_fp16, m.pc, insn);
      return true;
    }
  }
  if (g_lse || g_rcpc2 || g_fp16) count(&g_count_other, m.pc, insn);
  if (g_jscvt && (insn & 0xfffffc00u) == 0x1e7e0000u)
    return jscvt(m, insn);
  if (g_sha3 && (insn & 0xff000000u) == 0xce000000u)
    return sha3(m, insn);
  if (g_generic_pac && (insn & 0xffe0fc00u) == 0x9ac03000u) {
    const unsigned rd = insn & 31;
    const unsigned rn = (insn >> 5) & 31;
    const unsigned rm = (insn >> 16) & 31;
    // As fwprep -pacga rewrites the cache's (AND Xd, Xn, #0xFFFFFFFF00000000): a code made
    // here and one made by rewritten cache code must agree. generic_code, the keyed code it
    // gave before, is left unused.
    (void)rm;
    if (rd != 31) m.regs[rd] = (rn == 31 ? 0 : m.regs[rn]) & 0xFFFFFFFF00000000ull;
    m.pc += 4;
    return true;
  }
  if (g_rcpc && (insn & 0x3ffffc00u) == 0x38bfc000u)
    return ldapr(m, insn);
  if (g_address_pac && address_pac(m, insn)) return true;
  return rewritten_meanwhile(m.pc);
}

}  // namespace idroid::isa_compat

// tiramisu/src/trt/x86_32.cpp
// Clean-room x86-32 interpreter. MIT: written from the public instruction
// encoding, no vendor code. Scope: integer guest code + flat memory window;
// anything outside the window is a NAMED trap, never a silent success.
#include "x86_32.h"

#include <string.h>
#include <stdio.h>

namespace {

typedef signed char i8;

const u32 CF = 1u << 0;
const u32 ZF = 1u << 6;
const u32 SF = 1u << 7;
const u32 OF = 1u << 11;
const u32 DF = 1u << 10;
const u32 PF = 1u << 2;

bool parity_even(u32 v) { return (__builtin_popcount(v & 0xffu) & 1) == 0; }

struct decoder {
  trt_x86_ctx* c;
  bool fault = false;
  u32 seg_base = 0;  // active FS/GS prefix base for this instruction
  bool ops16 = false;  // 0x66 operand-size prefix
  int rep = 0;         // 1 = F3 (REP/REPE), 2 = F2 (REPNE)
  u16 i16() { u16 v = 0; for (int i = 0; i < 2; ++i) v |= (u16)byte() << (8 * i); return v; }

  u8 byte() {
    if (trt_x86_mem_read(c, c->eip, 1, &v8)) { fault = true; return 0; }
    ++c->eip;
    return v8;
  }
  u32 d32() {
    u32 v = 0;
    for (int i = 0; i < 4; ++i) v |= (u32)byte() << (8 * i);
    return v;
  }
  u32 i32() { return d32(); }
  u8 v8 = 0;
};

struct modrm_t {
  int mod = 0, reg = 0, rm = 0;
  u32 va = 0;
};

int decode_modrm(decoder& d, modrm_t& m) {
  u8 b = d.byte();
  m.mod = b >> 6;
  m.reg = (b >> 3) & 7;
  m.rm = b & 7;
  u32 disp = 0;
  if (m.mod == 3) return 0;  // register direct
  int base = -1, index = -1, scale = 1;
  if (m.rm == 4) {
    u8 sib = d.byte();
    scale = 1 << (sib >> 6);
    index = ((sib >> 3) & 7);
    base = sib & 7;
    if (base == 5 && m.mod == 0) {
      disp = d.d32();
      base = -1;
    }
  } else {
    base = m.rm;
    // mod=00 rm=101 is disp32 with NO base register (not [ebp]).
    if (m.mod == 0 && m.rm == 5) {
      disp = d.d32();
      base = -1;
    }
  }
  if (m.mod == 1) disp = (u32)(i8)d.byte();
  else if (m.mod == 2) disp = d.d32();
  m.va = disp + d.seg_base;
  if (base >= 0) m.va += d.c->r[base];
  if (index >= 0 && index != 4) m.va += d.c->r[index] * (u32)scale;
  return 0;
}

void set_reg_op(decoder& d, int i, u32 v) {
  if (d.ops16) d.c->r[i] = (d.c->r[i] & 0xffff0000u) | (v & 0xffffu);
  else d.c->r[i] = v;
}

u32 read_rm(decoder& d, const modrm_t& m) {
  if (d.ops16) {
    if (m.mod == 3) return d.c->r[m.rm] & 0xffffu;
    u16 v = 0;
    if (trt_x86_mem_read(d.c, m.va, 2, &v)) d.fault = true;
    return v;
  }
  if (m.mod == 3) return d.c->r[m.rm];
  u32 v = 0;
  if (trt_x86_mem_read(d.c, m.va, 4, &v)) d.fault = true;
  return v;
}

void write_rm(decoder& d, const modrm_t& m, u32 v) {
  if (m.mod == 3) {
    if (d.ops16) d.c->r[m.rm] = (d.c->r[m.rm] & 0xffff0000u) | (v & 0xffffu);
    else d.c->r[m.rm] = v;
    return;
  }
  if (d.ops16) { u16 w = (u16)v; if (trt_x86_mem_write(d.c, m.va, 2, &w)) d.fault = true; }
  else if (trt_x86_mem_write(d.c, m.va, 4, &v)) d.fault = true;
}

// Flag helpers take the operand width (8/16/32). The old 32-bit-only forms
// computed SF from bit 31, so every 8-bit compare looked non-negative, and the
// ADD carry test was inverted whenever a & b was nonzero (0xFFFFFFFF + 1
// reported CF=0).
u32 width_mask(unsigned w) { return w == 32 ? 0xffffffffu : ((1u << w) - 1u); }

void set_szp_flags(trt_x86_ctx* c, u32 v, unsigned w) {
  const u32 m = width_mask(w);
  v &= m;
  c->eflags &= ~(ZF | SF | PF);
  if (!v) c->eflags |= ZF;
  if (v & (1u << (w - 1))) c->eflags |= SF;
  if (parity_even(v)) c->eflags |= PF;
}

void set_logic_flags_w(trt_x86_ctx* c, u32 v, unsigned w) {
  set_szp_flags(c, v, w);
  c->eflags &= ~(OF | CF);
}
void set_logic_flags(trt_x86_ctx* c, u32 v) { set_logic_flags_w(c, v, 32); }

// r = a + b + cin (cin 0/1). r is the truncated result.
void set_add_flags_w(trt_x86_ctx* c, u32 a, u32 b, u32 cin, u32 r, unsigned w) {
  const u32 m = width_mask(w), sign = 1u << (w - 1);
  a &= m; b &= m; r &= m;
  set_szp_flags(c, r, w);
  c->eflags &= ~(CF | OF);
  if ((u64)a + (u64)b + cin > (u64)m) c->eflags |= CF;
  if ((~(a ^ b) & (a ^ r)) & sign) c->eflags |= OF;
}
void set_add_flags(trt_x86_ctx* c, u32 a, u32 b, u32 r) { set_add_flags_w(c, a, b, 0, r, 32); }

// r = a - b - bin (bin 0/1).
void set_sub_flags_w(trt_x86_ctx* c, u32 a, u32 b, u32 bin, u32 r, unsigned w) {
  const u32 m = width_mask(w), sign = 1u << (w - 1);
  a &= m; b &= m; r &= m;
  set_szp_flags(c, r, w);
  c->eflags &= ~(CF | OF);
  if ((u64)a < (u64)b + bin) c->eflags |= CF;
  if (((a ^ b) & (a ^ r)) & sign) c->eflags |= OF;
}
void set_sub_flags(trt_x86_ctx* c, u32 a, u32 b, u32 r) { set_sub_flags_w(c, a, b, 0, r, 32); }

// INC/DEC update OF/SF/ZF/PF but never CF.
void set_incdec_flags(trt_x86_ctx* c, u32 before, u32 r, unsigned w, bool dec) {
  const u32 cf = c->eflags & CF;
  if (dec) set_sub_flags_w(c, before, 1, 0, r, w);
  else set_add_flags_w(c, before, 1, 0, r, w);
  c->eflags = (c->eflags & ~CF) | cf;
}

u8 get_reg8(trt_x86_ctx* c, int i) {
  const u8* p = (const u8*)&c->r[i & 3];
  return (i & 4) ? p[1] : p[0];
}
void set_reg8(trt_x86_ctx* c, int i, u8 v) {
  u8* p = (u8*)&c->r[i & 3];
  if (i & 4) p[1] = v; else p[0] = v;
}
u8 read_rm8(decoder& d, const modrm_t& m) {
  if (m.mod == 3) return get_reg8(d.c, m.rm);
  u8 v = 0;
  if (trt_x86_mem_read(d.c, m.va, 1, &v)) d.fault = true;
  return v;
}
void write_rm8(decoder& d, const modrm_t& m, u8 v) {
  if (m.mod == 3) set_reg8(d.c, m.rm, v);
  else if (trt_x86_mem_write(d.c, m.va, 1, &v)) d.fault = true;
}

// Rotate/shift one operand of 'width' bits. Counts are reduced modulo the
// operand width for rotates (the old 8-bit path fed a 5-bit count straight
// into a shift by (8 - n), which is out of range and undefined once CL >= 8).
u32 apply_shift_w(int kind, u32 v, unsigned n, unsigned width) {
  const u32 m = width_mask(width);
  v &= m;
  if (kind == 0 || kind == 1) n %= width;
  switch (kind) {
    case 0: return n ? (((v << n) | (v >> (width - n))) & m) : v;          // rol
    case 1: return n ? (((v >> n) | (v << (width - n))) & m) : v;          // ror
    case 4: case 6: return n >= width ? 0 : ((v << n) & m);               // shl
    case 5: return n >= width ? 0 : (v >> n);                              // shr
    case 7: {                                                              // sar
      const bool neg = (v & (1u << (width - 1))) != 0;
      if (n >= width) return neg ? m : 0;
      u32 r = v >> n;
      if (neg && n) r |= m & ~(m >> n);
      return r & m; }
    default: return v;
  }
}

// All 16 conditions. The old table only knew 8 of them and silently treated
// JO/JNO/JBE/JA/JS/JNS/JP/JNP as "not taken".
bool jcc(int cond, u32 flags) {
  const bool cf = (flags & CF) != 0, zf = (flags & ZF) != 0;
  const bool sf = (flags & SF) != 0, of = (flags & OF) != 0;
  const bool pf = (flags & PF) != 0;
  switch (cond & 0xf) {
    case 0x0: return of;
    case 0x1: return !of;
    case 0x2: return cf;
    case 0x3: return !cf;
    case 0x4: return zf;
    case 0x5: return !zf;
    case 0x6: return cf || zf;
    case 0x7: return !cf && !zf;
    case 0x8: return sf;
    case 0x9: return !sf;
    case 0xa: return pf;
    case 0xb: return !pf;
    case 0xc: return sf != of;
    case 0xd: return sf == of;
    case 0xe: return zf || sf != of;
    default:  return !zf && sf == of;
  }
}

}  // namespace

static void (*g_x86_trace)(u32, unsigned, u32) = nullptr;
void trt_x86_set_trace(void (*fn)(u32, unsigned, u32)) { g_x86_trace = fn; }

static unsigned g_last_opcode = 0;
static u32 g_last_fault_va = 0;
unsigned trt_x86_last_opcode(void) { return g_last_opcode; }
u32 trt_x86_last_fault_va(void) { return g_last_fault_va; }

int trt_x86_mem_read(const trt_x86_ctx* c, u32 va, u32 len, void* out) {
  if (!c || !c->mem) return -1;
  if (va < c->mem_va || (u64)va + len > (u64)c->mem_va + c->mem_size) return -1;
  memcpy(out, c->mem + (va - c->mem_va), len);
  return 0;
}

int trt_x86_mem_write(trt_x86_ctx* c, u32 va, u32 len, const void* in) {
  if (!c || !c->mem) return -1;
  if (va < c->mem_va || (u64)va + len > (u64)c->mem_va + c->mem_size) return -1;
  memcpy(c->mem + (va - c->mem_va), in, len);
  return 0;
}

int trt_x86_run(trt_x86_ctx* c, u64 max_instructions) {
  g_last_opcode = 0; g_last_fault_va = 0;
  if (!c || !c->mem) return 2;
  decoder d{c, false};
  for (u64 n = 0; n < max_instructions; ++n) {
    // A trap is an address outside the mapped window.
    if (c->eip < c->mem_va || c->eip >= c->mem_va + c->mem_size) {
      if (!c->trap) { c->stop_code = 0x80000003u; return 1; }
      int r = c->trap(c, c->eip, c->trap_user);
      if (r) { c->stop_code = (u32)r; return 1; }
      continue;
    }
    const u32 op_va = c->eip;
    u8 op = d.byte();
    // Segment/operand/REP prefixes. FS/GS are real on 32-bit Windows (TEB /
    // TLS), so their bases are applied to the effective address.
    d.seg_base = 0;
    d.ops16 = false;
    d.rep = 0;
    while (op == 0x64 || op == 0x65 || op == 0x26 || op == 0x2e ||
           op == 0x36 || op == 0x3e || op == 0xf2 || op == 0xf3 ||
           op == 0x66 || op == 0xf0) {
      if (op == 0x64) d.seg_base = c->fs_base;
      if (op == 0x65) d.seg_base = c->gs_base;
      if (op == 0x66) d.ops16 = true;
      if (op == 0xf3) d.rep = 1;
      if (op == 0xf2) d.rep = 2;
      op = d.byte();
      if (d.fault) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = op_va; return 2; }
    }
    if (d.fault) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = op_va; return 2; }
    if (g_x86_trace) g_x86_trace(op_va, op, c->r[X86_ESP]);
    switch (op) {
      case 0x40: case 0x41: case 0x42: case 0x43:          // inc r32/r16
      case 0x44: case 0x45: case 0x46: case 0x47:
      case 0x48: case 0x49: case 0x4a: case 0x4b:          // dec r32/r16
      case 0x4c: case 0x4d: case 0x4e: case 0x4f: {
        const int ri = op & 7;
        const bool dec = (op & 8) != 0;
        if (d.ops16) {
          const u32 before = c->r[ri] & 0xffffu;
          const u32 res = (dec ? before - 1 : before + 1) & 0xffffu;
          c->r[ri] = (c->r[ri] & 0xffff0000u) | res;
          set_incdec_flags(c, before, res, 16, dec);
        } else {
          const u32 before = c->r[ri];
          const u32 res = dec ? before - 1 : before + 1;
          c->r[ri] = res;
          set_incdec_flags(c, before, res, 32, dec);
        }
        break; }
      case 0x0d: {                                        // or eax, imm32 (no ModRM)
        u32 imm = d.i32();
        c->r[X86_EAX] |= imm;
        set_logic_flags(c, c->r[X86_EAX]);
        break;
      }
      case 0x11: case 0x13: case 0x19: case 0x1b: {       // ADC / SBB
        modrm_t m; decode_modrm(d, m);
        if (d.fault) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = op_va; return 2; }
        const unsigned w = d.ops16 ? 16 : 32;
        const u32 a = read_rm(d, m);
        const u32 b = d.ops16 ? (c->r[m.reg] & 0xffffu) : c->r[m.reg];
        if (d.fault) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = op_va; return 2; }
        const u32 cin = (c->eflags & CF) ? 1u : 0u;
        const bool reg_dst = (op & 2) != 0, sub = (op & 8) != 0;
        const u32 lhs = reg_dst ? b : a, rhs = reg_dst ? a : b;
        const u32 res = sub ? lhs - rhs - cin : lhs + rhs + cin;
        if (reg_dst) set_reg_op(d, m.reg, res); else write_rm(d, m, res);
        if (sub) set_sub_flags_w(c, lhs, rhs, cin, res, w);
        else set_add_flags_w(c, lhs, rhs, cin, res, w);
        break; }
      case 0xf8: c->eflags &= ~CF; break;                 // clc
      case 0xf9: c->eflags |= CF; break;                  // stc
      case 0xf5: c->eflags ^= CF; break;                  // cmc
      case 0xfc: c->eflags &= ~DF; break;                 // cld
      case 0xfd: c->eflags |= DF; break;                  // std
      case 0x98:                                          // cbw / cwde
        if (d.ops16) c->r[X86_EAX] = (c->r[X86_EAX] & 0xffff0000u) | (u32)(u16)(i16)(i8)(c->r[X86_EAX] & 0xffu);
        else c->r[X86_EAX] = (u32)(i32)(i16)(c->r[X86_EAX] & 0xffffu);
        break;
      case 0x99:                                          // cwd / cdq
        if (d.ops16) c->r[X86_EDX] = (c->r[X86_EDX] & 0xffff0000u) | ((c->r[X86_EAX] & 0x8000u) ? 0xffffu : 0u);
        else c->r[X86_EDX] = (c->r[X86_EAX] & 0x80000000u) ? 0xffffffffu : 0u;
        break;
      case 0xa4: case 0xa5: case 0xa6: case 0xa7:          // MOVS / CMPS
      case 0xaa: case 0xab: case 0xac: case 0xad:          // STOS / LODS
      case 0xae: case 0xaf: {                              // SCAS
        const u32 step = (op & 1) ? (d.ops16 ? 2u : 4u) : 1u;
        const bool down = (c->eflags & DF) != 0;
        u32 n = d.rep ? c->r[X86_ECX] : 1u;
        const bool compare = op == 0xa6 || op == 0xa7 || op == 0xae || op == 0xaf;
        while (n) {
          u32 src = 0, dstv = 0;
          int bad = 0;
          if (op == 0xa4 || op == 0xa5) {
            bad |= trt_x86_mem_read(c, c->r[X86_ESI], step, &src);
            bad |= trt_x86_mem_write(c, c->r[X86_EDI], step, &src);
            c->r[X86_ESI] += down ? (u32)-(i32)step : step;
            c->r[X86_EDI] += down ? (u32)-(i32)step : step;
          } else if (op == 0xaa || op == 0xab) {
            u32 v = c->r[X86_EAX];
            bad |= trt_x86_mem_write(c, c->r[X86_EDI], step, &v);
            c->r[X86_EDI] += down ? (u32)-(i32)step : step;
          } else if (op == 0xac || op == 0xad) {
            bad |= trt_x86_mem_read(c, c->r[X86_ESI], step, &src);
            if (step == 1) c->r[X86_EAX] = (c->r[X86_EAX] & 0xffffff00u) | (src & 0xffu);
            else if (step == 2) c->r[X86_EAX] = (c->r[X86_EAX] & 0xffff0000u) | (src & 0xffffu);
            else c->r[X86_EAX] = src;
            c->r[X86_ESI] += down ? (u32)-(i32)step : step;
          } else if (op == 0xa6 || op == 0xa7) {
            bad |= trt_x86_mem_read(c, c->r[X86_ESI], step, &src);
            bad |= trt_x86_mem_read(c, c->r[X86_EDI], step, &dstv);
            set_sub_flags_w(c, src, dstv, 0, src - dstv, step * 8);
            c->r[X86_ESI] += down ? (u32)-(i32)step : step;
            c->r[X86_EDI] += down ? (u32)-(i32)step : step;
          } else {
            bad |= trt_x86_mem_read(c, c->r[X86_EDI], step, &dstv);
            const u32 acc = c->r[X86_EAX] & width_mask(step * 8);
            set_sub_flags_w(c, acc, dstv, 0, acc - dstv, step * 8);
            c->r[X86_EDI] += down ? (u32)-(i32)step : step;
          }
          if (bad) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = op_va; return 2; }
          if (!d.rep) break;
          n--;
          c->r[X86_ECX] = n;
          if (compare && n) {
            const bool zf = (c->eflags & ZF) != 0;
            if (d.rep == 1 && !zf) break;
            if (d.rep == 2 && zf) break;
          }
        }
        break; }
      case 0xf4: return 0;                                // hlt
      case 0xcc: c->stop_code = 0x80000003u; return 1;    // int3
      case 0xc2: {                                        // ret imm16
        u32 sp = c->r[X86_ESP], dest = 0;
        if (trt_x86_mem_read(c, sp, 4, &dest)) { c->stop_code = sp; return 2; }
        u16 extra = d.i16();
        c->r[X86_ESP] = sp + 4 + extra;
        c->eip = dest;
        break;
      }
      case 0xc3: {                                        // ret
        u32 sp = c->r[X86_ESP];
        u32 dest = 0;
        if (trt_x86_mem_read(c, sp, 4, &dest)) { c->stop_code = sp; return 2; }
        c->r[X86_ESP] = sp + 4;
        c->eip = dest;
        break;
      }
      case 0xc9:                                          // leave
        c->r[X86_ESP] = c->r[X86_EBP];
        { u32 dest = 0;
          if (trt_x86_mem_read(c, c->r[X86_ESP], 4, &dest)) {
            g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = c->r[X86_ESP]; return 2;
          }
          c->r[X86_ESP] += 4; c->r[X86_EBP] = dest; }
        break;
      case 0xe8: {                                        // call rel32
        u32 rel = d.i32();
        u32 sp = c->r[X86_ESP] - 4;
        if (trt_x86_mem_write(c, sp, 4, &c->eip)) { c->stop_code = sp; return 2; }
        c->r[X86_ESP] = sp;
        c->eip += rel;
        break;
      }
      case 0xe9: c->eip += d.i32(); break;                // jmp rel32
      case 0xeb: { u8 r = d.byte(); c->eip += (u32)(i8)r; break; }
      case 0xe0: case 0xe1: case 0xe2: {                   // loop/loopne/loope
        u8 rel = d.byte();
        --c->r[X86_ECX];
        bool take = c->r[X86_ECX] != 0;
        if (op == 0xe0) take = take && !(c->eflags & ZF);
        if (op == 0xe1) take = take && (c->eflags & ZF);
        if (take) c->eip += (u32)(i8)rel;
        break; }
      case 0xe3: { u8 r = d.byte();                        // jecxz
        if (!c->r[X86_ECX]) c->eip += (u32)(i8)r; break; }
      case 0x68: { u32 v = d.i32();                       // push imm32
        u32 sp = c->r[X86_ESP] - 4;
        if (trt_x86_mem_write(c, sp, 4, &v)) { c->stop_code = sp; return 2; }
        c->r[X86_ESP] = sp; break; }
      case 0x6a: { u8 v = d.byte();                       // push imm8
        u32 w = (u32)(i8)v, sp = c->r[X86_ESP] - 4;
        if (trt_x86_mem_write(c, sp, 4, &w)) { c->stop_code = sp; return 2; }
        c->r[X86_ESP] = sp; break; }
      case 0x00: case 0x02: case 0x08: case 0x0a:
      case 0x10: case 0x12: case 0x18: case 0x1a:
      case 0x20: case 0x22: case 0x28: case 0x2a: case 0x30:
      case 0x32: case 0x38: case 0x3a: case 0x84:
      case 0x88: case 0x8a: case 0xc6: {                   // 8-bit ALU/mov
        // 0x85 (TEST r/m32, r32) used to be decoded here as an 8-bit TEST,
        // so TEST EAX,EBX only compared AL with BL.
        modrm_t m; decode_modrm(d, m);
        if (d.fault) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = op_va; return 2; }
        u8 a = read_rm8(d, m), b = get_reg8(c, m.reg), r = 0;
        if (d.fault) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = op_va; return 2; }
        const u32 cin = (c->eflags & CF) ? 1u : 0u;
        enum { F_NONE, F_LOGIC, F_ADD, F_ADC, F_SUB, F_SBB } fk = F_NONE;
        u32 fa = 0, fb = 0;
        switch (op) {
          case 0x00: r = a + b; write_rm8(d, m, r); fk = F_ADD; fa = a; fb = b; break;
          case 0x02: r = b + a; set_reg8(c, m.reg, r); fk = F_ADD; fa = b; fb = a; break;
          case 0x08: r = a | b; write_rm8(d, m, r); fk = F_LOGIC; break;
          case 0x0a: r = b | a; set_reg8(c, m.reg, r); fk = F_LOGIC; break;
          case 0x10: r = (u8)(a + b + cin); write_rm8(d, m, r); fk = F_ADC; fa = a; fb = b; break;
          case 0x12: r = (u8)(b + a + cin); set_reg8(c, m.reg, r); fk = F_ADC; fa = b; fb = a; break;
          case 0x18: r = (u8)(a - b - cin); write_rm8(d, m, r); fk = F_SBB; fa = a; fb = b; break;
          case 0x1a: r = (u8)(b - a - cin); set_reg8(c, m.reg, r); fk = F_SBB; fa = b; fb = a; break;
          case 0x20: r = a & b; write_rm8(d, m, r); fk = F_LOGIC; break;
          case 0x22: r = b & a; set_reg8(c, m.reg, r); fk = F_LOGIC; break;
          case 0x28: r = a - b; write_rm8(d, m, r); fk = F_SUB; fa = a; fb = b; break;
          case 0x2a: r = b - a; set_reg8(c, m.reg, r); fk = F_SUB; fa = b; fb = a; break;
          case 0x30: r = a ^ b; write_rm8(d, m, r); fk = F_LOGIC; break;
          case 0x32: r = b ^ a; set_reg8(c, m.reg, r); fk = F_LOGIC; break;
          case 0x38: r = a - b; fk = F_SUB; fa = a; fb = b; break;
          case 0x3a: r = b - a; fk = F_SUB; fa = b; fb = a; break;
          case 0x84: r = a & b; fk = F_LOGIC; break;
          case 0x88: write_rm8(d, m, b); break;
          case 0x8a: set_reg8(c, m.reg, a); break;
          case 0xc6: r = d.byte(); write_rm8(d, m, r); break;
        }
        switch (fk) {
          case F_LOGIC: set_logic_flags_w(c, r, 8); break;
          case F_ADD: set_add_flags_w(c, fa, fb, 0, r, 8); break;
          case F_ADC: set_add_flags_w(c, fa, fb, cin, r, 8); break;
          case F_SUB: set_sub_flags_w(c, fa, fb, 0, r, 8); break;
          case F_SBB: set_sub_flags_w(c, fa, fb, cin, r, 8); break;
          default: break;
        }
        if (d.fault) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = op_va; return 2; }
        break;
      }
      case 0xb0: case 0xb1: case 0xb2: case 0xb3:          // mov r8, imm8
      case 0xb4: case 0xb5: case 0xb6: case 0xb7:
        set_reg8(c, op & 7, d.byte());
        break;
      case 0xa0: case 0xa1: case 0xa2: case 0xa3: {        // moffs moves
        u32 addr = d.d32() + d.seg_base;
        int bad = 0;
        if (op == 0xa0) { u8 v = 0; bad = trt_x86_mem_read(c, addr, 1, &v); c->r[X86_EAX] = (c->r[X86_EAX] & 0xffffff00u) | v; }
        else if (op == 0xa1) {
          if (d.ops16) { u16 v = 0; bad = trt_x86_mem_read(c, addr, 2, &v); c->r[X86_EAX] = (c->r[X86_EAX] & 0xffff0000u) | v; }
          else { u32 v = 0; bad = trt_x86_mem_read(c, addr, 4, &v); c->r[X86_EAX] = v; }
        }
        else if (op == 0xa2) { u8 v = (u8)c->r[X86_EAX]; bad = trt_x86_mem_write(c, addr, 1, &v); }
        else if (d.ops16) { u16 v = (u16)c->r[X86_EAX]; bad = trt_x86_mem_write(c, addr, 2, &v); }
        else { u32 v = c->r[X86_EAX]; bad = trt_x86_mem_write(c, addr, 4, &v); }
        if (bad || d.fault) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = bad ? addr : op_va; return 2; }
        break;
      }
      case 0xf7: {                                        // group-3 r/m32,imm
        modrm_t m; decode_modrm(d, m);
        if (d.fault) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = op_va; return 2; }
        u32 a = read_rm(d, m);
        if (d.fault) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = op_va; return 2; }
        if (m.reg == 0) { /* test imm32 */ set_logic_flags(c, a & d.i32()); }
        else if (m.reg == 2) { write_rm(d, m, ~a); }
        else if (m.reg == 3) { u32 r = (u32)(-(i32)a); write_rm(d, m, r); set_sub_flags(c, 0, a, r); }
        else if (m.reg == 4) { u64 r = (u64)a * (u64)c->r[X86_EAX];
          c->r[X86_EAX] = (u32)r; c->r[X86_EDX] = (u32)(r >> 32); }
        else if (m.reg == 5) { // IMUL: both operands are signed (a was zero-extended)
          i64 r = (i64)(i32)a * (i64)(i32)c->r[X86_EAX];
          c->r[X86_EAX] = (u32)r; c->r[X86_EDX] = (u32)((u64)r >> 32); }
        else if (m.reg == 6) { // DIV EDX:EAX by r/m32
          if (a == 0) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = 0xC0000094u; return 2; }
          const u64 dividend = ((u64)c->r[X86_EDX] << 32) | c->r[X86_EAX];
          const u64 q = dividend / a;
          if (q > 0xffffffffu) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = 0xC0000094u; return 2; }
          c->r[X86_EAX] = (u32)q; c->r[X86_EDX] = (u32)(dividend % a);
        }
        else if (m.reg == 7) { // IDIV EDX:EAX by r/m32
          const i64 dividend = (i64)(((u64)c->r[X86_EDX] << 32) | c->r[X86_EAX]);
          const i64 divisor = (i64)(i32)a;
          if (divisor == 0) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = 0xC0000094u; return 2; }
          // INT64_MIN / -1 is undefined in C++; it is also a quotient overflow.
          if (dividend == (-9223372036854775807LL - 1) && divisor == -1) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = 0xC0000094u; return 2; }
          const i64 q = dividend / divisor;
          if (q > 2147483647LL || q < -2147483648LL) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = 0xC0000094u; return 2; }
          c->r[X86_EAX] = (u32)q; c->r[X86_EDX] = (u32)(dividend % divisor);
        }
        else { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = op_va; return 2; }
        break;
      }
      case 0xd0: case 0xd2: {                             // 8-bit shift group
        modrm_t m; decode_modrm(d, m);
        if (d.fault) { c->stop_code = op_va; return 2; }
        u8 a = read_rm8(d, m);
        unsigned n = (op == 0xd0) ? 1 : (c->r[X86_ECX] & 31);
        u8 res = (u8)apply_shift_w(m.reg, a, n, 8);
        write_rm8(d, m, res);
        if (n) set_szp_flags(c, res, 8);
        if (d.fault) { c->stop_code = op_va; return 2; }
        break;
      }
      case 0xc1: case 0xd1: case 0xd3: {                   // shift/rotate group
        modrm_t m; decode_modrm(d, m);
        if (d.fault) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = op_va; return 2; }
        u32 a = read_rm(d, m);
        unsigned n = (op == 0xc1) ? d.byte() : (op == 0xd1) ? 1
                                                          : (c->r[X86_ECX] & 31);
        const unsigned w = d.ops16 ? 16 : 32;
        u32 res = apply_shift_w(m.reg, a, n, w);
        write_rm(d, m, res);
        if (d.fault) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = op_va; return 2; }
        if (n & 31u) set_szp_flags(c, res, w);  // count 0 leaves flags unchanged
        break;
      }
      case 0x0f: {                                        // two-byte opcodes
        u8 sub = d.byte();
        if (sub == 0x31) {                                 // rdtsc
          static u64 ticks = 0;
          c->r[X86_EAX] = (u32)ticks;
          c->r[X86_EDX] = (u32)(ticks++ >> 32);
        } else if (sub == 0x10 || sub == 0x11 || sub == 0x28 ||
                   sub == 0x29 || sub == 0x57) {
          // SSE moves/xor: movups/movaps (10/28 load, 11/29 store), xorps 57.
          modrm_t m; decode_modrm(d, m);
          if (d.fault) { c->stop_code = op_va; return 2; }
          const int xi = m.reg, xm = m.rm;
          if (sub == 0x11 || sub == 0x29) {
            if (trt_x86_mem_write(c, m.va, 16, c->xmm[xi])) d.fault = true;
          } else {
            if (m.mod == 3) {
              u32 tmp[4];
              for (int k = 0; k < 4; ++k) tmp[k] = c->xmm[xm][k];
              if (sub == 0x57)
                for (int k = 0; k < 4; ++k) c->xmm[xi][k] ^= tmp[k];
              else
                for (int k = 0; k < 4; ++k) c->xmm[xi][k] = tmp[k];
            } else {
              u32 tmp[4] = {};
              if (trt_x86_mem_read(c, m.va, 16, tmp)) d.fault = true;
              for (int k = 0; k < 4; ++k)
                c->xmm[xi][k] = (sub == 0x57) ? (c->xmm[xi][k] ^ tmp[k]) : tmp[k];
            }
          }
        } else if (sub == 0xb6 || sub == 0xb7 || sub == 0xbe || sub == 0xbf) {
          modrm_t m; decode_modrm(d, m);
          if (d.fault) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = op_va; return 2; }
          u32 v = 0;
          const int len = (sub == 0xb6 || sub == 0xbe) ? 1 : 2;
          if (m.mod == 3) v = (len == 1) ? get_reg8(c, m.rm) : (c->r[m.rm] & 0xffffu);
          else {
            u8 tmp[4] = {};
            if (trt_x86_mem_read(c, m.va, (u32)len, tmp)) d.fault = true;
            v = (len == 1) ? tmp[0] : (u32)(u16)(tmp[0] | (tmp[1] << 8));
          }
          const bool sign = sub == 0xbe || sub == 0xbf;
          if (sign && ((len == 1 && (v & 0x80)) || (len == 2 && (v & 0x8000))))
            v |= (len == 1) ? 0xffffff00u : 0xffff0000u;
          if (d.ops16) c->r[m.reg] = (c->r[m.reg] & 0xffff0000u) | (v & 0xffffu);
          else c->r[m.reg] = v;
        } else if ((sub & 0xf0) == 0x80) {                 // jcc rel32
          u32 rel = d.i32();
          if (jcc(sub & 0xf, c->eflags)) c->eip += rel;
        } else { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = op_va; return 2; }
        break; }
      default:
        if ((op & 0xf0) == 0x70) {                        // jcc rel8
          u8 r = d.byte();
          if (jcc(op & 0xf, c->eflags)) c->eip += (u32)(i8)r;
        } else if ((op & 0xf8) == 0xb8) {                 // mov r32/r16, imm
          if (d.ops16) set_reg_op(d, op & 7, d.i16());
          else c->r[op & 7] = d.i32();
        } else if ((op & 0xf8) == 0x50) {                 // push r32
          u32 sp = c->r[X86_ESP] - 4;
          if (trt_x86_mem_write(c, sp, 4, &c->r[op & 7])) { c->stop_code = sp; return 2; }
          c->r[X86_ESP] = sp;
        } else if ((op & 0xf8) == 0x58) {                 // pop r32
          u32 sp = c->r[X86_ESP], v = 0;
          if (trt_x86_mem_read(c, sp, 4, &v)) { c->stop_code = sp; return 2; }
          c->r[X86_ESP] = sp + 4; c->r[op & 7] = v;
        } else if (op == 0x89 || op == 0x8b || op == 0x01 ||
                   op == 0x03 || op == 0x29 || op == 0x2b ||
                   op == 0x31 || op == 0x33 || op == 0x39 ||
                   op == 0x3b || op == 0x09 || op == 0x0b ||
                   op == 0x85 || op == 0x81 || op == 0xc7 ||
                   op == 0x8d || op == 0x83 || op == 0xff) {
          modrm_t m; decode_modrm(d, m);
          if (d.fault) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = op_va; return 2; }
          u32 a = read_rm(d, m);
          u32 b = d.ops16 ? (c->r[m.reg] & 0xffffu) : c->r[m.reg];
          u32 res = 0;
          if (d.fault) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = op_va; return 2; }
          switch (op) {
            case 0x89: write_rm(d, m, b); break;          // mov r/m, r
            case 0x8b: set_reg_op(d, m.reg, a); break;            // mov r, r/m
            case 0x09: res = a | b; write_rm(d, m, res); set_logic_flags(c, res); break;
            case 0x0b: res = b | a; set_reg_op(d, m.reg, res); set_logic_flags(c, res); break;

            case 0x01: res = a + b; write_rm(d, m, res); set_add_flags(c, a, b, res); break;
            case 0x03: res = b + a; set_reg_op(d, m.reg, res); set_add_flags(c, b, a, res); break;
            case 0x29: res = a - b; write_rm(d, m, res); set_sub_flags(c, a, b, res); break;
            case 0x2b: res = b - a; set_reg_op(d, m.reg, res); set_sub_flags(c, b, a, res); break;
            case 0x31: res = a ^ b; write_rm(d, m, res); set_logic_flags(c, res); break;
            case 0x33: res = b ^ a; set_reg_op(d, m.reg, res); set_logic_flags(c, res); break;
            case 0x39: set_sub_flags(c, a, b, a - b); break;   // cmp r/m, r
            case 0x3b: set_sub_flags(c, b, a, b - a); break;   // cmp r, r/m
            case 0x85: set_logic_flags(c, a & b); break;       // test
            case 0x8d: set_reg_op(d, m.reg, m.va); break;              // lea
            case 0xc7: res = d.ops16 ? d.i16() : d.i32(); write_rm(d, m, res); break;
            case 0xff: {                            // group-5 call/jmp r/m32
              if (m.reg == 2) {                     // call near r/m32
                u32 sp = c->r[X86_ESP] - 4;
                if (trt_x86_mem_write(c, sp, 4, &c->eip)) { c->stop_code = sp; return 2; }
                c->r[X86_ESP] = sp;
                c->eip = a;
              } else if (m.reg == 4) {              // jmp near r/m32
                c->eip = a;
              } else if (m.reg == 6) {              // push r/m32
                u32 sp = c->r[X86_ESP] - 4;
                if (trt_x86_mem_write(c, sp, 4, &a)) { c->stop_code = sp; return 2; }
                c->r[X86_ESP] = sp;
              } else { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = op_va; return 2; }
              break; }
            case 0x81: { u32 imm = d.i32();                    // group-1 imm32
              if (m.reg == 0) { res = a + imm; write_rm(d, m, res); set_add_flags(c, a, imm, res); }
              else if (m.reg == 1) { res = a | imm; write_rm(d, m, res); set_logic_flags(c, res); }
              else if (m.reg == 4) { res = a & imm; write_rm(d, m, res); set_logic_flags(c, res); }
              else if (m.reg == 5) { res = a - imm; write_rm(d, m, res); set_sub_flags(c, a, imm, res); }
              else if (m.reg == 6) { res = a ^ imm; write_rm(d, m, res); set_logic_flags(c, res); }
              else if (m.reg == 7) set_sub_flags(c, a, imm, a - imm);
              else { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = op_va; return 2; }
              break; }
            case 0x83: { u8 imm = d.byte();                    // group-1 imm8
              if (m.reg == 0) { res = a + (u32)(i8)imm; write_rm(d, m, res); set_add_flags(c, a, (u32)(i8)imm, res); }
              else if (m.reg == 5) { res = a - (u32)(i8)imm; write_rm(d, m, res); set_sub_flags(c, a, (u32)(i8)imm, res); }
              else if (m.reg == 7) set_sub_flags(c, a, (u32)(i8)imm, a - (u32)(i8)imm);
              else if (m.reg == 1) { res = a | (u32)(i8)imm; write_rm(d, m, res); set_logic_flags(c, res); }
              else if (m.reg == 4) { res = a & (u32)(i8)imm; write_rm(d, m, res); set_logic_flags(c, res); }
              else if (m.reg == 6) { res = a ^ (u32)(i8)imm; write_rm(d, m, res); set_logic_flags(c, res); }
              else { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = op_va; return 2; }
              break; }
          }
        } else {
          g_last_opcode = op; g_last_fault_va = op_va;
          c->stop_code = op_va;
          return 2;  // fail-visible: name the first unsupported opcode
        }
    }
    if (d.fault) { g_last_opcode = op; g_last_fault_va = op_va; c->stop_code = op_va; return 2; }
  }
  c->stop_code = 0x80000004u;  // instruction budget = named hang
  return 2;
}

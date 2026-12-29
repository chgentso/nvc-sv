//
//  Copyright (C) 2022-2026  Nick Gasson
//  Copyright (C) 2026  Christos Gentsos
//
//  This program is free software: you can redistribute it and/or modify
//  it under the terms of the GNU General Public License as published by
//  the Free Software Foundation, either version 3 of the License, or
//  (at your option) any later version.
//
//  This program is distributed in the hope that it will be useful,
//  but WITHOUT ANY WARRANTY; without even the implied warranty of
//  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//  GNU General Public License for more details.
//
//  You should have received a copy of the GNU General Public License
//  along with this program.  If not, see <http://www.gnu.org/licenses/>.
//

#include "util.h"
#include "array.h"
#include "diag.h"
#include "ident.h"
#include "jit/jit-exits.h"
#include "jit/jit-ffi.h"
#include "jit/jit-frame.h"
#include "jit/jit-priv.h"
#include "mask.h"
#include "mir/mir-node.h"
#include "mir/mir-unit.h"
#include "option.h"
#include "rt/defs.h"
#include "tree.h"

#include <assert.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

typedef struct _irgen_label irgen_label_t;
typedef struct _patch_list  patch_list_t;

typedef A(jit_value_t) value_list_t;

#define PATCH_CHUNK_SZ  4
#define MAX_STACK_ALLOC 65536
#define DEDUP_PREFIX    16384

struct _patch_list {
   patch_list_t *next;
   unsigned      count;
   unsigned      offsets[PATCH_CHUNK_SZ];
};

struct _irgen_label {
   jit_label_t    label;
   unsigned       uses;
   patch_list_t   patchlist;
   irgen_label_t *next;
};

#define MAX_TRIM_LOOPS 16

typedef struct {
   uint32_t prehdr;
   uint32_t hdr;
} trim_loop_t;

typedef struct {
   jit_func_t     *func;
   jit_value_t    *vars;
   jit_value_t    *params;
   jit_reg_t       next_reg;
   value_list_t    temps;
   unsigned        next_temp;
   jit_value_t    *map;
   irgen_label_t  *labels;
   irgen_label_t **blocks;
   mir_unit_t     *mu;
   unsigned char  *cpool;
   size_t          cpoolcap;
   size_t          cpoolptr;
   size_t          oldptr;
   ffi_spec_t      spec;
   jit_value_t     statereg;
   jit_value_t     contextarg;
   mir_value_t     flags;
   mir_block_t     curblock;
   unsigned        bufsz;
   bool            used_tlab;
   bool            stateless;
   bool            needs_context;
   bool            have_frame;   // The layout of the frame has been made
   bool            signal_only;
   bool            no_mem_dirty;   // Chunk functions of --sv-engine=fast
   frame_layout_t *frame;
   uint8_t        *uses;        // Uses of each node as an argument (max 2)
   uint32_t       *def_block;   // Block of each node
   unsigned        cur_op;      // Index in its block of the node being made
   trim_loop_t     trim_loops[MAX_TRIM_LOOPS];
   unsigned        n_trim_loops;
   size_t          trim_loop_off;
} jit_irgen_t;

static bool irgen_temp_in_state(jit_irgen_t *g, mir_value_t var);

////////////////////////////////////////////////////////////////////////////////
// IR emission

static inline jit_value_t jit_value_from_reg(jit_reg_t reg)
{
   jit_value_t value = { .kind = JIT_VALUE_REG, .reg = reg };
   return value;
}

static inline jit_value_t jit_value_from_int64(int64_t immed)
{
   jit_value_t value = { .kind = JIT_VALUE_INT64, .int64 = immed };
   return value;
}

static inline jit_value_t jit_value_from_double(double immed)
{
   return (jit_value_t){ .kind = JIT_VALUE_DOUBLE, .dval = immed };
}

static inline jit_value_t jit_value_from_cpool_addr(int offset)
{
   jit_value_t value = { .kind = JIT_ADDR_CPOOL, .int64 = offset };
   return value;
}

static inline jit_value_t jit_value_from_loc(const loc_t *loc)
{
   jit_value_t value = { .kind = JIT_VALUE_LOC, .loc = *loc };
   return value;
}

static inline jit_value_t jit_null_ptr(void)
{
   jit_value_t value = { .kind = JIT_ADDR_ABS, .int64 = 0 };
   return value;
}

static inline bool jit_value_is_addr(jit_value_t value)
{
   switch (value.kind) {
   case JIT_ADDR_ABS:
   case JIT_ADDR_CPOOL:
   case JIT_ADDR_REG:
      return true;
   default:
      return false;
   }
}

static jit_value_t jit_addr_from_value(jit_value_t value, int32_t disp)
{
   switch (value.kind) {
   case JIT_VALUE_REG:
      return (jit_value_t){
         .kind = JIT_ADDR_REG,
         .disp = disp,
         .reg = value.reg
      };
   case JIT_VALUE_INT64:
   case JIT_ADDR_ABS:
      return (jit_value_t){
         .kind = JIT_ADDR_ABS,
         .int64 = value.int64 + disp
      };
   case JIT_ADDR_CPOOL:
      return (jit_value_t){
         .kind = value.kind,
         .int64 = value.int64 + disp
      };
   case JIT_ADDR_REG:
      return (jit_value_t){
         .kind = JIT_ADDR_REG,
         .disp = value.disp + disp,
         .reg = value.reg
      };
   default:
      fatal_trace("cannot convert value kind %d to address", value.kind);
   }
}

static jit_value_t jit_value_from_label(irgen_label_t *l)
{
   return (jit_value_t){ .kind = JIT_VALUE_LABEL, .label = l->label };
}

static jit_value_t jit_value_from_handle(jit_handle_t handle)
{
   return (jit_value_t){ .kind = JIT_VALUE_HANDLE, .handle = handle };
}

static jit_value_t jit_value_from_exit(jit_exit_t exit)
{
   return (jit_value_t){ .kind = JIT_VALUE_EXIT, .exit = exit };
}

static jit_ir_t *irgen_append(jit_irgen_t *g)
{
   if (g->func->nirs == g->bufsz) {
      g->bufsz = MAX(g->bufsz * 2, 256);
      g->func->irbuf = xrealloc_array(g->func->irbuf, g->bufsz,
                                      sizeof(jit_ir_t));
   }

   return &(g->func->irbuf[g->func->nirs++]);
}

static jit_value_t irgen_alloc_reg(jit_irgen_t *g, int slots)
{
   if (unlikely(g->next_reg + slots > JIT_REG_INVALID))
      fatal("unit %s is too big to compile", istr(g->func->name));
   else {
      jit_value_t result = { .kind = JIT_VALUE_REG, .reg = g->next_reg };
      DEBUG_ONLY(result.disp = slots);
      g->next_reg += slots;
      return result;
   }
}

static jit_value_t irgen_alloc_temp(jit_irgen_t *g)
{
   if (g->next_temp == g->temps.count)
      APUSH(g->temps, irgen_alloc_reg(g, 1));

   return g->temps.items[g->next_temp++];
}

static irgen_label_t *irgen_alloc_label(jit_irgen_t *g)
{
   irgen_label_t *l = xcalloc(sizeof(irgen_label_t));
   l->next  = g->labels;
   l->label = JIT_LABEL_INVALID;

   return (g->labels = l);
}

static void irgen_bind_label(jit_irgen_t *g, irgen_label_t *l)
{
   assert(l->label == JIT_LABEL_INVALID);

   l->label = g->func->nirs;

   for (patch_list_t *p = &(l->patchlist); p; p = p->next) {
      for (int i = 0; i < p->count; i++) {
         jit_ir_t *ir = &(g->func->irbuf[p->offsets[i]]);
         if (ir->arg1.kind == JIT_VALUE_LABEL)
            ir->arg1.label = l->label;
         else if (ir->arg2.kind == JIT_VALUE_LABEL)
            ir->arg2.label = l->label;
         else
            fatal_trace("cannot find label argument to patch");
      }
   }

   for (patch_list_t *p = l->patchlist.next, *tmp; p; p = tmp) {
      tmp = p->next;
      free(p);
   }
}

static jit_cc_t irgen_get_jit_cc(mir_cmp_t cmp)
{
   switch (cmp) {
   case MIR_CMP_EQ: return JIT_CC_EQ;
   case MIR_CMP_NEQ: return JIT_CC_NE;
   case MIR_CMP_LT: return JIT_CC_LT;
   case MIR_CMP_GT: return JIT_CC_GT;
   case MIR_CMP_LEQ: return JIT_CC_LE;
   case MIR_CMP_GEQ: return JIT_CC_GE;
   default: return JIT_CC_NONE;
   }
}

static void irgen_emit_nullary(jit_irgen_t *g, jit_op_t op, jit_cc_t cc,
                               jit_reg_t result)
{
   jit_ir_t *ir = irgen_append(g);
   ir->op        = op;
   ir->size      = JIT_SZ_UNSPEC;
   ir->cc        = cc;
   ir->target    = 0;
   ir->result    = result;
   ir->arg1.kind = JIT_VALUE_INVALID;
   ir->arg2.kind = JIT_VALUE_INVALID;
}

static jit_ir_t *irgen_emit_unary(jit_irgen_t *g, jit_op_t op, jit_size_t sz,
                                  jit_cc_t cc, jit_reg_t result,
                                  jit_value_t arg)
{
   jit_ir_t *ir = irgen_append(g);
   ir->op        = op;
   ir->size      = sz;
   ir->cc        = cc;
   ir->target    = 0;
   ir->result    = result;
   ir->arg1      = arg;
   ir->arg2.kind = JIT_VALUE_INVALID;

   return ir;
}

static jit_ir_t *irgen_emit_binary(jit_irgen_t *g, jit_op_t op, jit_size_t sz,
                                   jit_cc_t cc, jit_reg_t result,
                                   jit_value_t arg1, jit_value_t arg2)
{
   jit_ir_t *ir = irgen_append(g);
   ir->op     = op;
   ir->size   = sz;
   ir->cc     = cc;
   ir->target = 0;
   ir->size   = sz;
   ir->result = result;
   ir->arg1   = arg1;
   ir->arg2   = arg2;

   return ir;
}

static void irgen_patch_label(jit_irgen_t *g, jit_ir_t *ir, irgen_label_t *l)
{
   if (l->label == JIT_LABEL_INVALID) {
      patch_list_t *p = &(l->patchlist);
      for (; p->count == PATCH_CHUNK_SZ; p = p->next) {
         if (p->next == NULL)
            p->next = xcalloc(sizeof(patch_list_t));
      }
      p->offsets[p->count++] = ir - g->func->irbuf;
   }

   l->uses++;
}

static void j_recv(jit_irgen_t *g, jit_value_t dst, int pos)
{
   assert(dst.kind == JIT_VALUE_REG);
   assert(pos < JIT_MAX_ARGS);
   irgen_emit_unary(g, J_RECV, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg,
                    jit_value_from_int64(pos));
}

static void j_send(jit_irgen_t *g, int pos, jit_value_t value)
{
   assert(pos < JIT_MAX_ARGS);
   irgen_emit_binary(g, J_SEND, JIT_SZ_UNSPEC, JIT_CC_NONE, JIT_REG_INVALID,
                     jit_value_from_int64(pos), value);
}

static void j_ret(jit_irgen_t *g)
{
   irgen_emit_nullary(g, J_RET, JIT_CC_NONE, JIT_REG_INVALID);
   g->flags = MIR_NULL_VALUE;
}

__attribute__((unused))
static void j_trap(jit_irgen_t *g)
{
   irgen_emit_nullary(g, J_TRAP, JIT_CC_NONE, JIT_REG_INVALID);
}

static void j_jump(jit_irgen_t *g, jit_cc_t cc, irgen_label_t *l)
{
   jit_ir_t *ir = irgen_emit_unary(g, J_JUMP, JIT_SZ_UNSPEC, cc,
                                   JIT_REG_INVALID, jit_value_from_label(l));
   irgen_patch_label(g, ir, l);
}

static void j_call(jit_irgen_t *g, jit_handle_t handle)
{
   irgen_emit_unary(g, J_CALL, JIT_SZ_UNSPEC, JIT_CC_NONE,
                    JIT_REG_INVALID, jit_value_from_handle(handle));
   g->flags = MIR_NULL_VALUE;
}

static void j_neg(jit_irgen_t *g, jit_value_t dst, jit_value_t arg)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_unary(g, J_NEG, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, arg);
}

static void j_fneg(jit_irgen_t *g, jit_value_t dst, jit_value_t arg)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_unary(g, J_FNEG, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, arg);
}

static void j_rem(jit_irgen_t *g, jit_value_t dst, jit_value_t lhs,
                  jit_value_t rhs)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, J_REM, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, lhs, rhs);
}

static void j_not(jit_irgen_t *g, jit_value_t dst, jit_value_t arg)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_unary(g, J_NOT, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, arg);
}

static void j_and(jit_irgen_t *g, jit_value_t dst, jit_value_t lhs,
                  jit_value_t rhs)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, J_AND, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, lhs, rhs);
}

static void j_or(jit_irgen_t *g, jit_value_t dst, jit_value_t lhs,
                 jit_value_t rhs)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, J_OR, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, lhs, rhs);
}

static void j_xor(jit_irgen_t *g, jit_value_t dst, jit_value_t lhs,
                  jit_value_t rhs)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, J_XOR, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, lhs, rhs);
}

static void j_asr(jit_irgen_t *g, jit_value_t dst, jit_value_t lhs,
                  jit_value_t rhs)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, J_ASR, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, lhs, rhs);
}

static void j_shl(jit_irgen_t *g, jit_value_t dst, jit_value_t lhs,
                  jit_value_t rhs)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, J_SHL, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, lhs, rhs);
}

static void j_shr(jit_irgen_t *g, jit_value_t dst, jit_value_t lhs,
                  jit_value_t rhs)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, J_SHR, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, lhs, rhs);
}

static void j_add(jit_irgen_t *g, jit_value_t dst, jit_value_t lhs,
                  jit_value_t rhs)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, J_ADD, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, lhs, rhs);
}

static void j_adds(jit_irgen_t *g, jit_size_t sz, jit_cc_t cc,
                   jit_value_t dst, jit_value_t lhs, jit_value_t rhs)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, J_ADD, sz, cc, dst.reg, lhs, rhs);
   g->flags = MIR_NULL_VALUE;
}

static void j_fadd(jit_irgen_t *g, jit_value_t dst, jit_value_t lhs,
                   jit_value_t rhs)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, J_FADD, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, lhs, rhs);
}

static void j_mul(jit_irgen_t *g, jit_value_t dst, jit_value_t lhs,
                  jit_value_t rhs)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, J_MUL, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, lhs, rhs);
}

static void j_muls(jit_irgen_t *g, jit_size_t sz, jit_cc_t cc,
                   jit_value_t dst, jit_value_t lhs, jit_value_t rhs)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, J_MUL, sz, cc, dst.reg, lhs, rhs);
   g->flags = MIR_NULL_VALUE;
}

static void j_fmul(jit_irgen_t *g, jit_value_t dst, jit_value_t lhs,
                   jit_value_t rhs)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, J_FMUL, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, lhs, rhs);
}

static void j_div(jit_irgen_t *g, jit_value_t dst, jit_value_t lhs,
                  jit_value_t rhs)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, J_DIV, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, lhs, rhs);
}

static void j_fdiv(jit_irgen_t *g, jit_value_t dst, jit_value_t lhs,
                   jit_value_t rhs)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, J_FDIV, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, lhs, rhs);
}

static void j_sub(jit_irgen_t *g, jit_value_t dst, jit_value_t lhs,
                  jit_value_t rhs)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, J_SUB, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, lhs, rhs);
}

static void j_subs(jit_irgen_t *g, jit_size_t sz, jit_cc_t cc, jit_value_t dst,
                   jit_value_t lhs, jit_value_t rhs)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, J_SUB, sz, cc, dst.reg, lhs, rhs);
   g->flags = MIR_NULL_VALUE;
}

static void j_fsub(jit_irgen_t *g, jit_value_t dst, jit_value_t lhs,
                   jit_value_t rhs)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, J_FSUB, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, lhs, rhs);
}

static void j_cmp(jit_irgen_t *g, jit_cc_t cc, jit_value_t lhs, jit_value_t rhs)
{
   irgen_emit_binary(g, J_CMP, JIT_SZ_UNSPEC, cc, JIT_REG_INVALID, lhs, rhs);
   g->flags = MIR_NULL_VALUE;
}

static void j_ccmp(jit_irgen_t *g, jit_cc_t cc, jit_value_t lhs, jit_value_t rhs)
{
   irgen_emit_binary(g, J_CCMP, JIT_SZ_UNSPEC, cc, JIT_REG_INVALID, lhs, rhs);
   g->flags = MIR_NULL_VALUE;
}

static void j_fcmp(jit_irgen_t *g, jit_cc_t cc, jit_value_t lhs,
                   jit_value_t rhs)
{
   irgen_emit_binary(g, J_FCMP, JIT_SZ_UNSPEC, cc, JIT_REG_INVALID, lhs, rhs);
   g->flags = MIR_NULL_VALUE;
}

static void j_fccmp(jit_irgen_t *g, jit_cc_t cc, jit_value_t lhs,
                    jit_value_t rhs)
{
   irgen_emit_binary(g, J_FCCMP, JIT_SZ_UNSPEC, cc, JIT_REG_INVALID, lhs, rhs);
   g->flags = MIR_NULL_VALUE;
}

static void j_cset(jit_irgen_t *g, jit_value_t dst)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_nullary(g, J_CSET, JIT_CC_NONE, dst.reg);
}

static void j_uload(jit_irgen_t *g, jit_size_t sz, jit_value_t dst,
                    jit_value_t addr)
{
   assert(dst.kind == JIT_VALUE_REG);
   assert(jit_value_is_addr(addr));
   irgen_emit_unary(g, J_ULOAD, sz, JIT_CC_NONE, dst.reg, addr);
}

static void j_load(jit_irgen_t *g, jit_size_t sz, jit_value_t dst,
                   jit_value_t addr)
{
   assert(dst.kind == JIT_VALUE_REG);
   assert(jit_value_is_addr(addr));
   irgen_emit_unary(g, J_LOAD, sz, JIT_CC_NONE, dst.reg, addr);
}

static void j_store(jit_irgen_t *g, jit_size_t sz, jit_value_t value,
                    jit_value_t addr)
{
   assert(!jit_value_is_addr(value));
   irgen_emit_binary(g, J_STORE, sz, JIT_CC_NONE, JIT_REG_INVALID, value, addr);
}

static void j_mov(jit_irgen_t *g, jit_value_t dst, jit_value_t value)
{
   assert(dst.kind == JIT_VALUE_REG);
   assert(!jit_value_is_addr(value));
   irgen_emit_unary(g, J_MOV, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, value);
}

static void j_lea(jit_irgen_t *g, jit_value_t dst, jit_value_t addr)
{
   assert(dst.kind == JIT_VALUE_REG);
   assert(jit_value_is_addr(addr));
   irgen_emit_unary(g, J_LEA, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, addr);
}

static void j_scvtf(jit_irgen_t *g, jit_value_t dst, jit_value_t value)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_unary(g, J_SCVTF, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, value);
}

static void j_fcvtns(jit_irgen_t *g, jit_value_t dst, jit_value_t value)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_unary(g, J_FCVTNS, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, value);
}

static void j_csel(jit_irgen_t *g, jit_value_t dst, jit_value_t iftrue,
                   jit_value_t iffalse)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, J_CSEL, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg,
                     iftrue, iffalse);
}

static void j_clamp(jit_irgen_t *g, jit_value_t dst, jit_value_t value)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_unary(g, J_CLAMP, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg, value);
}

static void macro_copy(jit_irgen_t *g, jit_value_t dest, jit_value_t src,
                       jit_value_t count)
{
   assert(count.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, MACRO_COPY, JIT_SZ_UNSPEC, JIT_CC_NONE,
                     count.reg, dest, src);
}

static void macro_move(jit_irgen_t *g, jit_value_t dest, jit_value_t src,
                       jit_value_t count)
{
   assert(count.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, MACRO_MOVE, JIT_SZ_UNSPEC, JIT_CC_NONE,
                     count.reg, dest, src);
}

static void macro_bzero(jit_irgen_t *g, jit_value_t dest, jit_value_t count)
{
   assert(count.kind == JIT_VALUE_REG);
   assert(jit_value_is_addr(dest));
   irgen_emit_unary(g, MACRO_BZERO, JIT_SZ_UNSPEC, JIT_CC_NONE,
                    count.reg, dest);
}

static void macro_memset(jit_irgen_t *g, jit_size_t sz, jit_value_t dest,
                         jit_value_t value, jit_value_t count)
{
   assert(count.kind == JIT_VALUE_REG);
   assert(jit_value_is_addr(dest));
   irgen_emit_binary(g, MACRO_MEMSET, sz, JIT_CC_NONE, count.reg, dest, value);
}

static void macro_galloc(jit_irgen_t *g, jit_value_t dst, jit_value_t bytes)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_unary(g, MACRO_GALLOC, JIT_SZ_UNSPEC, JIT_CC_NONE,
                    dst.reg, bytes);
}

static void macro_lalloc(jit_irgen_t *g, jit_value_t dst, jit_value_t bytes)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_unary(g, MACRO_LALLOC, JIT_SZ_UNSPEC, JIT_CC_NONE,
                    dst.reg, bytes);
}

static void macro_salloc(jit_irgen_t *g, jit_value_t dst, size_t size)
{
   assert(dst.kind == JIT_VALUE_REG);
   jit_value_t arg1 = jit_value_from_int64(g->func->framesz);
   jit_value_t arg2 = jit_value_from_int64(size);
   irgen_emit_binary(g, MACRO_SALLOC, JIT_SZ_UNSPEC, JIT_CC_NONE,
                     dst.reg, arg1, arg2);
   g->func->framesz += ALIGN_UP(size, 8);
}

static void macro_exit(jit_irgen_t *g, jit_exit_t exit)
{
   irgen_emit_unary(g, MACRO_EXIT, JIT_SZ_UNSPEC, JIT_CC_NONE, JIT_REG_INVALID,
                    jit_value_from_exit(exit));
   g->flags = MIR_NULL_VALUE;
}

static void macro_fexp(jit_irgen_t *g, jit_value_t dst, jit_value_t lhs,
                       jit_value_t rhs)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, MACRO_FEXP, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg,
                     lhs, rhs);
}

static void macro_exp(jit_irgen_t *g, jit_size_t sz, jit_cc_t cc,
                      jit_value_t dst, jit_value_t lhs, jit_value_t rhs)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_binary(g, MACRO_EXP, sz, cc, dst.reg, lhs, rhs);
}

static void macro_getpriv(jit_irgen_t *g, jit_value_t dst, jit_handle_t handle)
{
   assert(dst.kind == JIT_VALUE_REG);
   irgen_emit_unary(g, MACRO_GETPRIV, JIT_SZ_UNSPEC, JIT_CC_NONE, dst.reg,
                    jit_value_from_handle(handle));
}

static void macro_putpriv(jit_irgen_t *g, jit_handle_t handle, jit_value_t ptr)
{
   irgen_emit_binary(g, MACRO_PUTPRIV, JIT_SZ_UNSPEC, JIT_CC_NONE,
                     JIT_REG_INVALID, jit_value_from_handle(handle), ptr);
}

static void macro_case(jit_irgen_t *g, jit_value_t test, jit_value_t cmp,
                       irgen_label_t *l)
{
   assert(test.kind == JIT_VALUE_REG);
   jit_ir_t *ir = irgen_emit_binary(g, MACRO_CASE, JIT_SZ_UNSPEC, JIT_CC_NONE,
                                    test.reg, cmp, jit_value_from_label(l));
   irgen_patch_label(g, ir, l);
}

static void macro_trim(jit_irgen_t *g)
{
   irgen_emit_nullary(g, MACRO_TRIM, JIT_CC_NONE, JIT_REG_INVALID);
}

static void macro_trim_to(jit_irgen_t *g, jit_value_t wm)
{
   irgen_emit_unary(g, MACRO_TRIM, JIT_SZ_UNSPEC, JIT_CC_NONE,
                    JIT_REG_INVALID, wm);
}

static void macro_get_watermark(jit_irgen_t *g, jit_value_t result)
{
   irgen_emit_nullary(g, MACRO_TRIM, JIT_CC_NONE, result.reg);
}

static void macro_get_tlab_alloc(jit_irgen_t *g, jit_value_t result)
{
   irgen_emit_unary(g, MACRO_TRIM, JIT_SZ_UNSPEC, JIT_CC_NONE,
                    result.reg, jit_value_from_int64(1));
}

static void macro_reexec(jit_irgen_t *g)
{
   irgen_emit_nullary(g, MACRO_REEXEC, JIT_CC_NONE, JIT_REG_INVALID);
   g->flags = MIR_NULL_VALUE;
}

static void macro_sadd(jit_irgen_t *g, jit_size_t sz, jit_value_t addr,
                       jit_value_t addend)
{
   irgen_emit_binary(g, MACRO_SADD, sz, JIT_CC_NONE, JIT_REG_INVALID,
                     addr, addend);
}

static void macro_pack(jit_irgen_t *g, jit_value_t ptr, jit_value_t size)
{
   irgen_emit_binary(g, MACRO_PACK, JIT_SZ_UNSPEC, JIT_CC_NONE,
                     JIT_REG_INVALID, ptr, size);
}

static void macro_unpack(jit_irgen_t *g, jit_value_t abits, jit_value_t bbits)
{
   irgen_emit_binary(g, MACRO_UNPACK, JIT_SZ_UNSPEC, JIT_CC_NONE,
                     JIT_REG_INVALID, abits, bbits);
}

static void macro_vec4op(jit_irgen_t *g, jit_vec_op_t op, int size)
{
   if (size > 64)
      g->used_tlab = true;

   irgen_emit_binary(g, MACRO_VEC4OP, JIT_SZ_UNSPEC, JIT_CC_NONE,
                     JIT_REG_INVALID, jit_value_from_int64(op),
                     jit_value_from_int64(size));
}

static void macro_mem_dirty(jit_irgen_t *g)
{
   irgen_emit_nullary(g, MACRO_MEM_DIRTY, JIT_CC_NONE, JIT_REG_INVALID);
}

////////////////////////////////////////////////////////////////////////////////
// MIR to JIT IR lowering

static int irgen_repr_bits(mir_repr_t repr)
{
   switch (repr) {
   case MIR_REPR_U1: return 1;
   case MIR_REPR_U8: case MIR_REPR_I8: return 8;
   case MIR_REPR_U16: case MIR_REPR_I16: return 16;
   case MIR_REPR_U32: case MIR_REPR_I32: return 32;
   case MIR_REPR_U64: case MIR_REPR_I64: return 64;
   default: return -1;
   }
}

static bool irgen_repr_signed(mir_repr_t repr)
{
   return repr == MIR_REPR_I8 || repr == MIR_REPR_I16
      || repr == MIR_REPR_I32 || repr == MIR_REPR_I64;
}

static int irgen_align_of(jit_irgen_t *g, mir_type_t type)
{
   switch (mir_get_class(g->mu, type)) {
   case MIR_TYPE_INT:
   case MIR_TYPE_OFFSET:
      {
         const int bits = irgen_repr_bits(mir_get_repr(g->mu, type));
         return ALIGN_UP(bits, 8) / 8;
      }
   case MIR_TYPE_REAL:
   case MIR_TYPE_RECORD:
      return sizeof(double);
   case MIR_TYPE_POINTER:
   case MIR_TYPE_ACCESS:
   case MIR_TYPE_UARRAY:
   case MIR_TYPE_SIGNAL:
   case MIR_TYPE_CONTEXT:
   case MIR_TYPE_TRIGGER:
   case MIR_TYPE_RESOLUTION:
      return sizeof(void *);
   case MIR_TYPE_VEC4:
   case MIR_TYPE_VEC2:
      return sizeof(uint64_t);
   case MIR_TYPE_FILE:
      return sizeof(uint32_t);
   case MIR_TYPE_CARRAY:
      return irgen_align_of(g, mir_get_elem(g->mu, type));
   default:
      fatal_trace("cannot handle type %d in irgen_align_of",
                  mir_get_class(g->mu, type));
   }
}

static int irgen_size_bits(jit_irgen_t *g, mir_type_t type)
{
   switch (mir_get_class(g->mu, type)) {
   case MIR_TYPE_INT:
   case MIR_TYPE_OFFSET:
      return irgen_repr_bits(mir_get_repr(g->mu, type));
   case MIR_TYPE_REAL:
      return sizeof(double) * 8;
   case MIR_TYPE_POINTER:
   case MIR_TYPE_ACCESS:
   case MIR_TYPE_CONTEXT:
   case MIR_TYPE_TRIGGER:
      return sizeof(void *) * 8;
   case MIR_TYPE_VEC2:
      return sizeof(uint64_t) * 8;
   case MIR_TYPE_FILE:
      return sizeof(uint32_t) * 8;
   default:
      fatal_trace("cannot handle type %d in irgen_size_bits",
                  mir_get_class(g->mu, type));
   }
}

static int irgen_size_bytes(jit_irgen_t *g, mir_type_t type)
{
   switch (mir_get_class(g->mu, type)) {
   case MIR_TYPE_INT:
   case MIR_TYPE_OFFSET:
      {
         const int bits = irgen_size_bits(g, type);
         return ALIGN_UP(bits, 8) / 8;
      }

   case MIR_TYPE_REAL:
      return sizeof(double);

   case MIR_TYPE_CARRAY:
      {
         // Larger objects are rejected by lower_check_object_size
         mir_type_t elem = mir_get_elem(g->mu, type);
         int bytes;
         if (__builtin_mul_overflow(mir_get_size(g->mu, type),
                                    irgen_size_bytes(g, elem), &bytes))
            fatal_trace("array of %u elements is too large",
                        mir_get_size(g->mu, type));
         return bytes;
      }

   case MIR_TYPE_RECORD:
      {
         // TODO: cache this
         size_t nfields, bytes = 0;
         const mir_type_t *fields = mir_get_fields(g->mu, type, &nfields);
         for (int i = 0; i < nfields; i++) {
            const int fb = irgen_size_bytes(g, fields[i]);
            const int align = irgen_align_of(g, fields[i]);

            bytes = ALIGN_UP(bytes, align);
            bytes += fb;
         }

         if (ALIGN_UP(bytes, sizeof(double)) > INT32_MAX)
            fatal_trace("record of %zu bytes is too large", bytes);

         return ALIGN_UP(bytes, sizeof(double));
      }

   case MIR_TYPE_UARRAY:
      {
         const int ndims = mir_get_dims(g->mu, type);
         if (mir_get_class(g->mu, mir_get_elem(g->mu, type)) == MIR_TYPE_SIGNAL)
            return 2*sizeof(void *) + 2 * sizeof(int64_t) * ndims;
         else
            return sizeof(void *) + 2 * sizeof(int64_t) * ndims;
      }

   case MIR_TYPE_ACCESS:
   case MIR_TYPE_POINTER:
   case MIR_TYPE_CONTEXT:
   case MIR_TYPE_TRIGGER:
      return sizeof(void *);

   case MIR_TYPE_FILE:
      return sizeof(uint32_t);

   case MIR_TYPE_SIGNAL:
      return sizeof(void *) + sizeof(int32_t);

   case MIR_TYPE_RESOLUTION:
      return sizeof(void *) + sizeof(int64_t) + sizeof(int32_t);

   case MIR_TYPE_VEC2:
      return sizeof(uint64_t);

   case MIR_TYPE_VEC4:
      return 2*sizeof(uint64_t);

   default:
      fatal_trace("cannot handle type %d in irgen_size_bytes",
                  mir_get_class(g->mu, type));
   }
}

static jit_size_t irgen_jit_size(jit_irgen_t *g, mir_type_t type)
{
   const int bits = irgen_size_bits(g, type);
   switch (bits) {
   case 1:
   case 8: return JIT_SZ_8;
   case 16: return JIT_SZ_16;
   case 32: return JIT_SZ_32;
   case 64: return JIT_SZ_64;
   default:
      fatal_trace("illegal operand size %d", bits);
   }
}

static jit_value_t irgen_vector_mask(int size)
{
   assert(size <= 64);

   uint64_t mask = ~UINT64_C(0);
   if (size == 0)
      mask = 0;
   else if (size < 64)
      mask >>= 64 - size;

   return jit_value_from_int64(mask);
}

static jit_value_t irgen_sign_extend(jit_irgen_t *g, jit_value_t value,
                                     int size)
{
   assert(size >= 0 && size <= 64);

   if (size < 64) {
      // The value may be used again so must not be changed in place
      jit_value_t shift = jit_value_from_int64(64 - size);
      jit_value_t result = irgen_alloc_temp(g);
      j_shl(g, result, value, shift);
      j_asr(g, result, result, shift);
      return result;
   }

   return value;
}

static jit_value_t irgen_get_value(jit_irgen_t *g, mir_value_t value)
{
   assert(!mir_is_null(value));

   switch (value.tag) {
   case MIR_TAG_NODE:
      assert(g->map[value.id].kind != JIT_VALUE_INVALID);
      return g->map[value.id];
   case MIR_TAG_CONST:
      {
         int64_t cval;
         if (mir_get_const(g->mu, value, &cval))
            return jit_value_from_int64(cval);

         should_not_reach_here();
      }
   case MIR_TAG_VAR:
      return g->vars[value.id];
   case MIR_TAG_PARAM:
      return g->params[value.id];
   default:
      DEBUG_ONLY(mir_dump(g->mu));
      should_not_reach_here();
   }
}

static jit_value_t irgen_get_slot(jit_irgen_t *g, mir_value_t value, int slot)
{
   assert(!mir_is_null(value));

   jit_value_t base;
   switch (value.tag) {
   case MIR_TAG_NODE:
      base = g->map[value.id];
      break;
   case MIR_TAG_PARAM:
      base = g->params[value.id];
      break;
   case MIR_TAG_VAR:
      {
         assert(slot == 0);
         jit_value_t tmp = irgen_alloc_temp(g);
         j_lea(g, tmp, g->vars[value.id]);
         return tmp;
      }
   default:
      DEBUG_ONLY(mir_dump(g->mu));
      should_not_reach_here();
   }

   assert(base.kind == JIT_VALUE_REG);
   assert(slot < base.disp);

   jit_value_t result = { .kind = JIT_VALUE_REG, .reg = base.reg + slot };
   return result;
}

static jit_value_t irgen_get_arg(jit_irgen_t *g, mir_value_t n, int arg)
{
   return irgen_get_value(g, mir_get_arg(g->mu, n, arg));
}

static jit_value_t irgen_get_arg_slot(jit_irgen_t *g, mir_value_t n, int arg,
                                      int slot)
{
   return irgen_get_slot(g, mir_get_arg(g->mu, n, arg), slot);
}

static unsigned irgen_get_enum(jit_irgen_t *g, mir_value_t n, int arg)
{
   mir_value_t value = mir_get_arg(g->mu, n, arg);
   assert(value.tag == MIR_TAG_ENUM);
   return value.id;
}

static int64_t irgen_get_const(jit_irgen_t *g, mir_value_t n, int arg)
{
   mir_value_t value = mir_get_arg(g->mu, n, arg);

   int64_t result;
   if (mir_get_const(g->mu, value, &result))
      return result;

#ifdef DEBUG
   mir_dump(g->mu);
   fatal_trace("argument %d is not constant", arg);
#else
   should_not_reach_here();
#endif
}

static void irgen_lea(jit_irgen_t *g, jit_value_t dst, jit_value_t addr)
{
   switch (addr.kind) {
   case JIT_ADDR_REG:
      if (addr.disp == 0) {
         j_mov(g, dst, jit_value_from_reg(addr.reg));
         break;
      }
      // Fall-through
   case JIT_ADDR_CPOOL:
      j_lea(g, dst, addr);
      break;
   case JIT_ADDR_ABS:
      j_mov(g, dst, jit_value_from_int64(addr.int64));
      break;
   case JIT_VALUE_REG:
   case JIT_VALUE_INT64:
      j_mov(g, dst, addr);
      break;
   default:
      should_not_reach_here();
   }
}

static jit_value_t irgen_is_scalar(jit_irgen_t *g, mir_value_t n, int arg)
{
   mir_value_t value = mir_get_arg(g->mu, n, arg);
   return jit_value_from_int64(!mir_is(g->mu, value, MIR_TYPE_POINTER));
}

static jit_value_t irgen_get_context(jit_irgen_t *g)
{
   if (g->statereg.kind != JIT_VALUE_INVALID) {
      jit_value_t tmp = irgen_alloc_temp(g);
      j_load(g, JIT_SZ_PTR, tmp, jit_addr_from_value(g->statereg, 0));
      return tmp;
   }
   else if (g->contextarg.kind != JIT_VALUE_INVALID)
      return g->contextarg;
   else
      return g->params[mir_get_param(g->mu, 0).id];
}

static size_t irgen_append_cpool(jit_irgen_t *g, size_t sz, int align)
{
   if (g->cpoolptr + sz + align - 1 > g->cpoolcap) {
      const size_t oldsz = g->cpoolcap;
      g->cpoolcap = MAX(128, MAX((oldsz * 3) / 2,
                                 g->cpoolptr + sz + align - 1));
      g->cpool = xrealloc(g->cpool, g->cpoolcap);
      memset(g->cpool + oldsz, 0, g->cpoolcap - oldsz);
   }

   const size_t result = ALIGN_UP(g->cpoolptr, align);
   if (result > g->cpoolptr)
      memset(g->cpool + g->cpoolptr, 0, result - g->cpoolptr);
   g->oldptr = result;
   g->cpoolptr = result + sz;
   return result;
}

static jit_value_t irgen_dedup_cpool(jit_irgen_t *g)
{
   unsigned char *dup = memmem(g->cpool, MIN(g->oldptr, DEDUP_PREFIX),
                               g->cpool + g->oldptr,
                               g->cpoolptr - g->oldptr);
   if (dup != NULL) {
      g->cpoolptr = g->oldptr;
      return jit_value_from_cpool_addr(dup - g->cpool);
   }
   else
      return jit_value_from_cpool_addr(g->oldptr);
}

static void irgen_emit_debuginfo(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t arg1 = jit_value_from_loc(mir_get_loc(g->mu, n));

   jit_value_t arg2 = {
      .kind = JIT_VALUE_VPOS,
      .vpos = { .block = g->curblock.id, .op = n.id }
   };

   if (g->func->nirs > 0 && g->func->irbuf[g->func->nirs - 1].op == J_DEBUG) {
      jit_ir_t *prev = &(g->func->irbuf[g->func->nirs - 1]);
      prev->arg1 = arg1;
      prev->arg2 = arg2;
   }
   else
      irgen_emit_binary(g, J_DEBUG, JIT_SZ_UNSPEC, JIT_CC_NONE,
                        JIT_REG_INVALID, arg1, arg2);
}

static ffi_type_t irgen_ffi_type(jit_irgen_t *g, mir_type_t type)
{
   if (mir_is_null(type))
      return FFI_VOID;

   switch (mir_get_class(g->mu, type)) {
   case MIR_TYPE_INT:
   case MIR_TYPE_OFFSET:
      switch (mir_get_repr(g->mu, type)) {
      case MIR_REPR_U1:
      case MIR_REPR_U8:
         return FFI_UINT8;
      case MIR_REPR_I8:
         return FFI_INT8;
      case MIR_REPR_I16:
         return FFI_INT16;
      case MIR_REPR_U16:
         return FFI_UINT16;
      case MIR_REPR_I32:
         return FFI_INT32;
      case MIR_REPR_U32:
         return FFI_UINT32;
      default:
         return FFI_INT64;
      }
   case MIR_TYPE_REAL:
      return FFI_FLOAT;
   case MIR_TYPE_CARRAY:
   case MIR_TYPE_RECORD:
   case MIR_TYPE_POINTER:
   case MIR_TYPE_CONTEXT:
   case MIR_TYPE_ACCESS:
   case MIR_TYPE_LOCUS:
      return FFI_POINTER;
   case MIR_TYPE_FILE:
      return FFI_UINT32;
   case MIR_TYPE_UARRAY:
      return FFI_UARRAY;
   case MIR_TYPE_SIGNAL:
      return FFI_SIGNAL;
   case MIR_TYPE_VEC2:
      return FFI_VEC2;
   case MIR_TYPE_VEC4:
      return FFI_VEC4;
   default:
      fatal_trace("cannot handle type %d in irgen_ffi_type",
                  mir_get_class(g->mu, type));
   }
}

static jit_handle_t irgen_get_handle(jit_irgen_t *g, mir_value_t n, int arg)
{
   ident_t func = mir_get_name(g->mu, mir_get_arg(g->mu, n, arg));
   jit_handle_t handle = jit_lazy_compile(g->func->jit, func);
   if (handle == JIT_HANDLE_INVALID)
      fatal_at(mir_get_loc(g->mu, n), "missing definition for %s", istr(func));

   return handle;
}

static jit_value_t irgen_state_ptr(jit_irgen_t *g)
{
   assert(g->statereg.kind != JIT_VALUE_INVALID);
   return jit_addr_from_value(g->statereg, 2 * sizeof(void *));
}

static jit_value_t irgen_pcall_ptr(jit_irgen_t *g)
{
   assert(g->statereg.kind != JIT_VALUE_INVALID);
   return jit_addr_from_value(g->statereg, 1 * sizeof(void *));
}

static void irgen_op_null(jit_irgen_t *g, mir_value_t n)
{
   switch (mir_get_class(g->mu, mir_get_type(g->mu, n))) {
   case MIR_TYPE_POINTER:
   case MIR_TYPE_ACCESS:
   case MIR_TYPE_CONTEXT:
      g->map[n.id] = jit_null_ptr();
      break;
   case MIR_TYPE_FILE:
      g->map[n.id] = jit_value_from_int64(0);
      break;
   default:
      should_not_reach_here();
   }
}

static void irgen_op_const(jit_irgen_t *g, mir_value_t n)
{
   int64_t cval;
   if (mir_get_const(g->mu, n, &cval)) {
      assert(g->map[n.id].kind == JIT_VALUE_INVALID);
      g->map[n.id] = jit_value_from_int64(cval);
   }
   else
      should_not_reach_here();
}

static void irgen_op_const_real(jit_irgen_t *g, mir_value_t n)
{
   double val;
   if (mir_get_const_real(g->mu, n, &val)) {
      assert(g->map[n.id].kind == JIT_VALUE_INVALID);
      g->map[n.id] = jit_value_from_double(val);
   }
   else
      should_not_reach_here();
}

static void irgen_op_const_vec(jit_irgen_t *g, mir_value_t n)
{
   uint64_t aconst, bconst;
   mir_get_bits(g->mu, n, &aconst, &bconst);

   mir_type_t type = mir_get_type(g->mu, n);
   unsigned size = mir_get_size(g->mu, type);
   assert(size <= 64);

   if (mir_get_signed(g->mu, type) && size < 64)
      aconst = (int64_t)(aconst << (64 - size)) >> (64 - size);

   uint64_t mask = ~UINT64_C(0);
   if (size == 0)
      mask = 0;
   else if (size < 64)
      mask >>= 64 - size;

   aconst &= mask;
   bconst &= mask;

   jit_value_t abits = irgen_get_slot(g, n, 0);
   j_mov(g, abits, jit_value_from_int64(aconst));

   if (mir_is(g->mu, n, MIR_TYPE_VEC2))
      assert(bconst == 0);
   else {
      jit_value_t bbits = irgen_get_slot(g, n, 1);
      j_mov(g, bbits, jit_value_from_int64(bconst));
   }
}

static void irgen_copy_const(jit_irgen_t *g, unsigned char *p,
                             jit_value_t value, int bytes)
{
   switch (value.kind) {
   case JIT_VALUE_INT64:
      switch (bytes) {
      case 1: *(uint8_t *)p = (uint8_t)value.int64; break;
      case 2: *(uint16_t *)p = (uint16_t)value.int64; break;
      case 4: *(uint32_t *)p = (uint32_t)value.int64; break;
      case 8: *(uint64_t *)p = (uint64_t)value.int64; break;
      default:
         fatal_trace("cannot handle value size %d", bytes);
      }
      break;

   case JIT_VALUE_DOUBLE:
      assert(bytes == sizeof(double));
      *(double *)p = value.dval;
      break;

   case JIT_ADDR_CPOOL:
      assert(value.int64 >= 0 && value.int64 + bytes <= g->cpoolptr);
      memcpy(p, g->cpool + value.int64, bytes);
      break;

   case JIT_ADDR_ABS:
      assert(value.int64 == 0);
      switch (bytes) {
      case sizeof(void *): *(uintptr_t *)p = (uintptr_t)value.int64; break;
      case 0: break;
      default: should_not_reach_here();
      }
      break;

   default:
      fatal_trace("cannot handle value kind %d", value.kind);
   }
}

static void irgen_op_const_bytes(jit_irgen_t *g, mir_value_t n)
{
   size_t size = 0;
   const void *ptr = mir_get_const_bytes(g->mu, n, &size);

   assert(g->map[n.id].kind == JIT_VALUE_INVALID);

   if (size > 0) {
      const size_t offset = irgen_append_cpool(g, size, 8);
      memcpy(g->cpool + offset, ptr, size);
      g->map[n.id] = irgen_dedup_cpool(g);
   }
   else
      g->map[n.id] = jit_null_ptr();
}

static void irgen_op_const_array(jit_irgen_t *g, mir_value_t n)
{
   mir_type_t type = mir_get_type(g->mu, n);
   mir_type_t elem = mir_get_elem(g->mu, type);

   const int elemsz = irgen_size_bytes(g, elem);
   const int align = irgen_align_of(g, elem);
   const int count = mir_get_size(g->mu, type);

   assert(g->map[n.id].kind == JIT_VALUE_INVALID);

   if (count > 0) {
      const size_t offset = irgen_append_cpool(g, elemsz * count, align);

      unsigned char *p = g->cpool + offset;
      for (int i = 0; i < count; i++, p += elemsz) {
         jit_value_t elem = irgen_get_arg(g, n, i);
         irgen_copy_const(g, p, elem, elemsz);
      }

      g->map[n.id] = irgen_dedup_cpool(g);
   }
   else
      g->map[n.id] = jit_null_ptr();
}

static void irgen_op_const_rep(jit_irgen_t *g, mir_value_t n)
{
   mir_type_t elem = mir_get_elem(g->mu, mir_get_type(g->mu, n));

   const int count = irgen_get_const(g, n, 1);
   jit_value_t value = irgen_get_arg(g, n, 0);

   const int elemsz = irgen_size_bytes(g, elem);
   const int align = irgen_align_of(g, elem);

   const size_t offset = irgen_append_cpool(g, elemsz * count, align);

   unsigned char *p = g->cpool + offset;
   for (int i = 0; i < count; i++, p += elemsz)
      irgen_copy_const(g, p, value, elemsz);

   assert(g->map[n.id].kind == JIT_VALUE_INVALID);
   g->map[n.id] = irgen_dedup_cpool(g);
}

static void irgen_op_const_record(jit_irgen_t *g, mir_value_t n)
{
   mir_type_t type = mir_get_type(g->mu, n);

   size_t nfields;
   const mir_type_t *fields = mir_get_fields(g->mu, type, &nfields);

   const int sz = irgen_size_bytes(g, type);
   const int align = irgen_align_of(g, type);
   const size_t offset = irgen_append_cpool(g, sz, align);

   unsigned char *p = g->cpool + offset;
   for (int i = 0; i < nfields; i++) {
      jit_value_t elem = irgen_get_arg(g, n, i);

      const int bytes = irgen_size_bytes(g, fields[i]);
      const int align = irgen_align_of(g, fields[i]);

      while (p != ALIGN_UP(p, align))
         *p++ = 0;   // Pad to field alignment

      irgen_copy_const(g, p, elem, bytes);
      p += bytes;
   }
   assert(g->cpool + offset + sz - p < sizeof(double));

   assert(g->map[n.id].kind == JIT_VALUE_INVALID);
   g->map[n.id] = jit_value_from_cpool_addr(offset);
}

static void irgen_op_address_of(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t addr = irgen_get_arg(g, n, 0);
   assert(addr.kind == JIT_ADDR_CPOOL || addr.kind == JIT_ADDR_ABS);

   // No-op
   assert(g->map[n.id].kind == JIT_VALUE_INVALID);
   g->map[n.id] = addr;
}

static void irgen_op_copy(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t arg0 = irgen_get_arg(g, n, 0);
   jit_value_t arg1 = irgen_get_arg(g, n, 1);

   mir_type_t elem = mir_get_type(g->mu, n);

   jit_value_t bytes = irgen_alloc_temp(g);
   if (mir_count_args(g->mu, n) > 2) {
      jit_value_t arg2 = irgen_get_arg(g, n, 2);

      const int scale = irgen_size_bytes(g, elem);
      j_mul(g, bytes, arg2, jit_value_from_int64(scale));
   }
   else
      j_mov(g, bytes, jit_value_from_int64(irgen_size_bytes(g, elem)));

   jit_value_t dest = jit_addr_from_value(arg0, 0);
   jit_value_t src = jit_addr_from_value(arg1, 0);

   macro_move(g, dest, src, bytes);
}

static void irgen_op_set(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t base   = irgen_get_arg(g, n, 0);
   jit_value_t value  = irgen_get_arg(g, n, 1);
   jit_value_t length = irgen_get_arg(g, n, 2);

   mir_type_t type = mir_get_type(g->mu, n);

   jit_value_t addr = jit_addr_from_value(base, 0);
   jit_value_t scale = jit_value_from_int64(irgen_size_bytes(g, type));
   jit_value_t bytes = irgen_alloc_temp(g);
   j_mul(g, bytes, length, scale);

   if (value.kind == JIT_VALUE_INT64 && value.int64 == 0)
      macro_bzero(g, addr, bytes);
   else if (value.kind == JIT_VALUE_DOUBLE) {
      jit_value_t bits = jit_value_from_int64(value.int64);
      macro_memset(g, irgen_jit_size(g, type), addr, bits, bytes);
   }
   else if (mir_get_class(g->mu, type) == MIR_TYPE_VEC4)
      macro_memset(g, JIT_SZ_64, addr, value, bytes);
   else
      macro_memset(g, irgen_jit_size(g, type), addr, value, bytes);
}

static void irgen_send_args(jit_irgen_t *g, mir_value_t n, int first)
{
   const int nargs = mir_count_args(g->mu, n);

   jit_value_t spill = { .kind = JIT_VALUE_INVALID };
   int32_t spilloff = 0;

   for (int i = 0, pslot = first; i < nargs; i++) {
      mir_value_t arg = mir_get_arg(g->mu, n, i);
      if (arg.tag == MIR_TAG_LINKAGE || arg.tag == MIR_TAG_BLOCK)
         continue;   // Skip function name and resume block

      int slots = mir_get_slots(g->mu, mir_get_type(g->mu, arg));

      if (pslot + slots >= JIT_MAX_ARGS - 1) {
         // Large number of arguments spill to the heap
         if (spill.kind == JIT_VALUE_INVALID) {
            size_t size = slots * sizeof(jit_scalar_t);
            for (int j = i + 1; j < nargs; j++) {
               mir_type_t type = mir_get_type(g->mu, mir_get_arg(g->mu, n, j));
               size += mir_get_slots(g->mu, type) * sizeof(jit_scalar_t);
            }

            spill = irgen_alloc_temp(g);
            macro_lalloc(g, spill, jit_value_from_int64(size));
            j_send(g, JIT_MAX_ARGS - 1, spill);
            pslot = JIT_MAX_ARGS;
            g->used_tlab = true;
         }

         for (int j = 0; j < slots; j++, spilloff += sizeof(jit_scalar_t)) {
            jit_value_t ptr = jit_addr_from_value(spill, spilloff);
            if (slots > 1) {
               jit_value_t slot = irgen_get_slot(g, arg, j);
               j_store(g, JIT_SZ_64, slot, ptr);
            }
            else {
               jit_value_t tmp = irgen_alloc_temp(g);
               irgen_lea(g, tmp, irgen_get_value(g, arg));
               j_store(g, JIT_SZ_64, tmp, ptr);
            }
         }
      }
      else if (slots > 1) {
         for (int j = 0; j < slots; j++)
            j_send(g, pslot++, irgen_get_slot(g, arg, j));
      }
      else
         j_send(g, pslot++, irgen_get_value(g, arg));
   }
}

static void irgen_op_return(jit_irgen_t *g, mir_value_t n)
{
   switch (mir_get_kind(g->mu)) {
   case MIR_UNIT_PROCESS:
      if (g->statereg.kind != JIT_VALUE_INVALID) {
         // Set up for first call to process after reset
         jit_value_t ptr = irgen_state_ptr(g);
         j_store(g, JIT_SZ_32, jit_value_from_int64(1), ptr);
         j_send(g, 0, g->statereg);
      }
      else
         j_send(g, 0, jit_null_ptr());   // Stateless process
      break;

   case MIR_UNIT_PROCEDURE:
      j_send(g, 0, jit_null_ptr());
      if (g->statereg.kind != JIT_VALUE_INVALID) {
         jit_value_t wm = irgen_alloc_temp(g);
         j_load(g, JIT_SZ_32, wm,
                jit_addr_from_value(g->statereg,
                                    2 * sizeof(void *) + sizeof(int32_t)));
         macro_trim_to(g, wm);
      }
      else
         macro_trim(g);
      break;

   case MIR_UNIT_INSTANCE:
   case MIR_UNIT_PROTECTED:
   case MIR_UNIT_PACKAGE:
      j_send(g, 0, g->statereg);
      break;

   case MIR_UNIT_PROPERTY:
      if (mir_count_args(g->mu, n) > 0)
         irgen_send_args(g, n, 1);

      if (g->statereg.kind != JIT_VALUE_INVALID)
         j_send(g, 0, g->statereg);
      else
         j_send(g, 0, jit_null_ptr());   // Stateless property
      break;

   case MIR_UNIT_FUNCTION:
   case MIR_UNIT_THUNK:
      if (mir_count_args(g->mu, n) > 0)
         irgen_send_args(g, n, 0);
      else
         j_send(g, 0, jit_null_ptr());  // Procedure compiled as function

      if (g->used_tlab) {
         if (mir_count_args(g->mu, n) == 0)
            macro_trim(g);
         else {
            mir_value_t rval = mir_get_arg(g->mu, n, 0);
            mir_type_t rtype = mir_get_type(g->mu, rval);
            const mir_mem_t mem = mir_get_mem(g->mu, rval);
            const bool wide_vec = !mir_is_null(rtype)
               && (mir_get_class(g->mu, rtype) == MIR_TYPE_VEC2
                   || mir_get_class(g->mu, rtype) == MIR_TYPE_VEC4)
               && mir_get_size(g->mu, rtype) > 64;
            if (mem <= MIR_MEM_CONST && !wide_vec)
               macro_trim(g);
            else if (mem == MIR_MEM_STACK) {
               mir_dump(g->mu);
               fatal_trace("returning pointer to stack allocation");
            }
         }
      }
      break;
   }

   j_ret(g);
}

static void irgen_op_not(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t arg0 = irgen_get_arg(g, n, 0);
   j_not(g, g->map[n.id], arg0);
}

static void irgen_op_and(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t arg0 = irgen_get_arg(g, n, 0);
   jit_value_t arg1 = irgen_get_arg(g, n, 1);

   j_and(g, g->map[n.id], arg0, arg1);
}

static void irgen_op_or(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t arg0 = irgen_get_arg(g, n, 0);
   jit_value_t arg1 = irgen_get_arg(g, n, 1);

   j_or(g, g->map[n.id], arg0, arg1);
}

static void irgen_op_xor(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t arg0 = irgen_get_arg(g, n, 0);
   jit_value_t arg1 = irgen_get_arg(g, n, 1);

   j_xor(g, g->map[n.id], arg0, arg1);
}

static inline bool irgen_wraps_overflow(jit_value_t locus)
{
   if (locus.kind != JIT_VALUE_LOCUS || locus.locus == NULL)
      return false;

   tree_t where = tree_from_object(locus.locus);
   return where != NULL && tree_kind(where) == T_FCALL
      && (tree_flags(where) & TREE_F_WRAP_OVERFLOW);
}

static void irgen_emit_overflow_trap(jit_irgen_t *g, jit_value_t arg0,
                                     jit_value_t arg1, jit_value_t locus)
{
   if (irgen_wraps_overflow(locus))
      return;

   irgen_label_t *l_pass = irgen_alloc_label(g);
   j_jump(g, JIT_CC_F, l_pass);

   j_send(g, 0, arg0);
   j_send(g, 1, arg1);
   j_send(g, 2, locus);
   macro_exit(g, JIT_EXIT_OVERFLOW);

   irgen_bind_label(g, l_pass);
}

static void irgen_op_trap_add(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t arg0 = irgen_get_arg(g, n, 0);
   jit_value_t arg1 = irgen_get_arg(g, n, 1);
   jit_value_t locus = irgen_get_arg(g, n, 2);

   mir_type_t type = mir_get_type(g->mu, n);
   jit_size_t sz = irgen_jit_size(g, type);
   mir_repr_t repr = mir_get_repr(g->mu, type);

   jit_cc_t cc = irgen_repr_signed(repr) ? JIT_CC_O : JIT_CC_C;
   j_adds(g, sz, cc, g->map[n.id], arg0, arg1);

   irgen_emit_overflow_trap(g, arg0, arg1, locus);
}

static void irgen_op_add(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t arg0 = irgen_get_arg(g, n, 0);
   jit_value_t arg1 = irgen_get_arg(g, n, 1);

   if (mir_is(g->mu, n, MIR_TYPE_REAL))
      j_fadd(g, g->map[n.id], arg0, arg1);
   else
      j_add(g, g->map[n.id], arg0, arg1);
}

static void irgen_op_trap_mul(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t arg0 = irgen_get_arg(g, n, 0);
   jit_value_t arg1 = irgen_get_arg(g, n, 1);
   jit_value_t locus = irgen_get_arg(g, n, 2);

   mir_type_t type = mir_get_type(g->mu, n);
   jit_size_t sz = irgen_jit_size(g, type);
   mir_repr_t repr = mir_get_repr(g->mu, type);

   jit_cc_t cc = irgen_repr_signed(repr) ? JIT_CC_O : JIT_CC_C;
   j_muls(g, sz, cc, g->map[n.id], arg0, arg1);

   irgen_emit_overflow_trap(g, arg0, arg1, locus);
}

static void irgen_op_mul(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t arg0 = irgen_get_arg(g, n, 0);
   jit_value_t arg1 = irgen_get_arg(g, n, 1);

   if (mir_is(g->mu, n, MIR_TYPE_REAL))
      j_fmul(g, g->map[n.id], arg0, arg1);
   else
      j_mul(g, g->map[n.id], arg0, arg1);
}

static void irgen_op_div(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t arg0 = irgen_get_arg(g, n, 0);
   jit_value_t arg1 = irgen_get_arg(g, n, 1);

   if (mir_is(g->mu, n, MIR_TYPE_REAL))
      j_fdiv(g, g->map[n.id], arg0, arg1);
   else
      j_div(g, g->map[n.id], arg0, arg1);
}

static void irgen_op_exp(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t arg0 = irgen_get_arg(g, n, 0);
   jit_value_t arg1 = irgen_get_arg(g, n, 1);

   if (mir_is(g->mu, n, MIR_TYPE_REAL))
      macro_fexp(g, g->map[n.id], arg0, arg1);
   else
      macro_exp(g, JIT_SZ_UNSPEC, JIT_CC_NONE, g->map[n.id], arg0, arg1);
}

static void irgen_op_trap_exp(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t arg0 = irgen_get_arg(g, n, 0);
   jit_value_t arg1 = irgen_get_arg(g, n, 1);
   jit_value_t locus = irgen_get_arg(g, n, 2);

   mir_type_t type = mir_get_type(g->mu, n);
   jit_size_t sz = irgen_jit_size(g, type);
   mir_repr_t repr = mir_get_repr(g->mu, type);

   jit_cc_t cc = irgen_repr_signed(repr) ? JIT_CC_O : JIT_CC_C;
   macro_exp(g, sz, cc, g->map[n.id], arg0, arg1);

   irgen_label_t *l_pass = irgen_alloc_label(g);
   j_jump(g, JIT_CC_F, l_pass);

   j_send(g, 0, arg0);
   j_send(g, 1, arg1);
   j_send(g, 2, locus);
   macro_exit(g, JIT_EXIT_OVERFLOW);

   irgen_bind_label(g, l_pass);
}

static void irgen_op_sub(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t arg0 = irgen_get_arg(g, n, 0);
   jit_value_t arg1 = irgen_get_arg(g, n, 1);

   if (mir_is(g->mu, n, MIR_TYPE_REAL))
      j_fsub(g, g->map[n.id], arg0, arg1);
   else
      j_sub(g, g->map[n.id], arg0, arg1);
}

static void irgen_op_trap_sub(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t arg0 = irgen_get_arg(g, n, 0);
   jit_value_t arg1 = irgen_get_arg(g, n, 1);
   jit_value_t locus = irgen_get_arg(g, n, 2);

   mir_type_t type = mir_get_type(g->mu, n);
   jit_size_t sz = irgen_jit_size(g, type);
   mir_repr_t repr = mir_get_repr(g->mu, type);

   jit_cc_t cc = irgen_repr_signed(repr) ? JIT_CC_O : JIT_CC_C;
   j_subs(g, sz, cc, g->map[n.id], arg0, arg1);

   irgen_emit_overflow_trap(g, arg0, arg1, locus);
}

static void irgen_op_neg(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t arg0 = irgen_get_arg(g, n, 0);

   if (mir_is_integral(g->mu, n))
      j_neg(g, g->map[n.id], arg0);
   else
      j_fneg(g, g->map[n.id], arg0);
}

static void irgen_op_trap_neg(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t arg0 = irgen_get_arg(g, n, 0);
   jit_value_t locus = irgen_get_arg(g, n, 1);

   if (!irgen_wraps_overflow(locus)) {
      int64_t cmp;
      switch (irgen_jit_size(g, mir_get_type(g->mu, n))) {
      case JIT_SZ_8: cmp = INT8_MIN; break;
      case JIT_SZ_16: cmp = INT16_MIN; break;
      case JIT_SZ_32: cmp = INT32_MIN; break;
      case JIT_SZ_64: cmp = INT64_MIN; break;
      default: cmp = 0;
      }

      irgen_label_t *cont = irgen_alloc_label(g);
      j_cmp(g, JIT_CC_GT, arg0, jit_value_from_int64(cmp));
      j_jump(g, JIT_CC_T, cont);

      j_send(g, 0, arg0);
      j_send(g, 1, jit_value_from_int64(0));
      j_send(g, 2, locus);
      macro_exit(g, JIT_EXIT_OVERFLOW);

      irgen_bind_label(g, cont);
   }

   j_neg(g, g->map[n.id], arg0);
}

static void irgen_op_abs(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t arg0 = irgen_get_arg(g, n, 0);

   jit_value_t neg = irgen_alloc_temp(g);
   if (mir_is(g->mu, n, MIR_TYPE_REAL)) {
      j_fneg(g, neg, arg0);
      j_fcmp(g, JIT_CC_LT, arg0, jit_value_from_double(0.0));
      j_csel(g, g->map[n.id], neg, arg0);
   }
   else {
      j_neg(g, neg, arg0);
      j_cmp(g, JIT_CC_LT, arg0, jit_value_from_int64(0));
      j_csel(g, g->map[n.id], neg, arg0);
   }
}

static void irgen_op_mod(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t numer = irgen_get_arg(g, n, 0);
   jit_value_t denom = irgen_get_arg(g, n, 1);

   // Calculate the following:
   //
   //   long r = numer % denom;
   //   if ((r > 0 && denom < 0) || (r < 0 && denom > 0))
   //      r = r + denom;

   jit_value_t r = g->map[n.id];
   j_rem(g, r, numer, denom);

   irgen_label_t *l1 = irgen_alloc_label(g);
   irgen_label_t *l2 = irgen_alloc_label(g);

   jit_value_t zero = jit_value_from_int64(0);

   j_cmp(g, JIT_CC_GT, r, zero);
   j_ccmp(g, JIT_CC_LT, denom, zero);
   j_jump(g, JIT_CC_T, l1);

   j_cmp(g, JIT_CC_LT, r, zero);
   j_ccmp(g, JIT_CC_GT, denom, zero);
   j_jump(g, JIT_CC_F, l2);

   irgen_bind_label(g, l1);

   j_add(g, r, r, denom);

   irgen_bind_label(g, l2);
}

static void irgen_op_rem(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t arg0 = irgen_get_arg(g, n, 0);
   jit_value_t arg1 = irgen_get_arg(g, n, 1);

   j_rem(g, g->map[n.id], arg0, arg1);
}

static void irgen_op_cmp(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg1 = mir_get_arg(g->mu, n, 1);
   jit_value_t left = irgen_get_value(g, arg1);
   jit_value_t right = irgen_get_arg(g, n, 2);

   jit_cc_t cc = irgen_get_jit_cc(irgen_get_enum(g, n, 0));

   if (mir_is(g->mu, arg1, MIR_TYPE_REAL))
      j_fcmp(g, cc, left, right);
   else
      j_cmp(g, cc, left, right);

   j_cset(g, g->map[n.id]);
   g->flags = n;
}

static void irgen_op_load(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t addr = jit_addr_from_value(irgen_get_arg(g, n, 0), 0);
   mir_type_t type = mir_get_type(g->mu, n);

   switch (mir_get_class(g->mu, type)) {
   case MIR_TYPE_OFFSET:
   case MIR_TYPE_INT:
      if (irgen_repr_signed(mir_get_repr(g->mu, type)))
         j_load(g, irgen_jit_size(g, type), g->map[n.id], addr);
      else
         j_uload(g, irgen_jit_size(g, type), g->map[n.id], addr);
      break;

   case MIR_TYPE_REAL:
   case MIR_TYPE_VEC2:
      j_load(g, JIT_SZ_64, g->map[n.id], addr);
      break;

   case MIR_TYPE_ACCESS:
   case MIR_TYPE_POINTER:
   case MIR_TYPE_CONTEXT:
   case MIR_TYPE_TRIGGER:
      j_load(g, JIT_SZ_PTR, g->map[n.id], addr);
      break;

   case MIR_TYPE_FILE:
      j_load(g, JIT_SZ_32, g->map[n.id], addr);
      break;

   case MIR_TYPE_SIGNAL:
      {
         jit_value_t shared = irgen_get_slot(g, n, 0);
         jit_value_t offset = irgen_get_slot(g, n, 1);

         j_load(g, JIT_SZ_PTR, shared, addr);
         addr = jit_addr_from_value(addr, sizeof(void *));
         j_load(g, JIT_SZ_32, offset, addr);
      }
      break;

   case MIR_TYPE_UARRAY:
      {
         const int slots = (mir_get_class(g->mu, mir_get_elem(g->mu, type)) == MIR_TYPE_SIGNAL
                               ? 2 : 1);
         for (int i = 0; i < slots; i++) {
            jit_value_t slot = irgen_get_slot(g, n, i);
            j_load(g, JIT_SZ_PTR, slot, addr);
            addr = jit_addr_from_value(addr, sizeof(void *));
         }

         const int ndims = mir_get_dims(g->mu, type);
         for (int i = 0; i < 2*ndims; i++) {
            jit_value_t slot = irgen_get_slot(g, n, i + slots);
            j_load(g, JIT_SZ_64, slot, addr);
            addr = jit_addr_from_value(addr, sizeof(int64_t));
         }
      }
      break;

   case MIR_TYPE_RESOLUTION:
      {
         jit_value_t closure = irgen_get_slot(g, n, 0);
         jit_value_t nlits   = irgen_get_slot(g, n, 1);
         jit_value_t flags   = irgen_get_slot(g, n, 2);

         j_load(g, JIT_SZ_PTR, closure, addr);
         addr = jit_addr_from_value(addr, sizeof(void *));
         j_load(g, JIT_SZ_64, nlits, addr);
         addr = jit_addr_from_value(addr, sizeof(int64_t));
         j_load(g, JIT_SZ_32, flags, addr);
      }
      break;

   case MIR_TYPE_VEC4:
      {
         jit_value_t abits = irgen_get_slot(g, n, 0);
         jit_value_t bbits = irgen_get_slot(g, n, 1);

         j_load(g, JIT_SZ_64, abits, addr);
         addr = jit_addr_from_value(addr, sizeof(uint64_t));
         j_load(g, JIT_SZ_PTR, bbits, addr);
      }
      break;

   default:
      mir_dump(g->mu);
      fatal_trace("cannot load type kind %d", mir_get_class(g->mu, type));
   }
}

static bool irgen_vec_store_persists(jit_irgen_t *g, mir_value_t dst,
                                     mir_type_t type)
{
   if (mir_get_size(g->mu, type) <= 64)
      return false;

   if (dst.tag == MIR_TAG_VAR)
      return g->statereg.kind != JIT_VALUE_INVALID
         && (!(mir_get_var_flags(g->mu, dst) & MIR_VAR_TEMP)
             || irgen_temp_in_state(g, dst));

   return g->statereg.kind != JIT_VALUE_INVALID
      || mir_get_mem(g->mu, dst) != MIR_MEM_STACK;
}

static void irgen_op_store(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg0 = mir_get_arg(g->mu, n, 0);
   mir_value_t arg1 = mir_get_arg(g->mu, n, 1);

   jit_value_t addr = irgen_get_value(g, arg0);
   jit_value_t value = irgen_get_value(g, arg1);
   mir_type_t type = mir_get_pointer(g->mu, mir_get_type(g->mu, arg0));

   switch (mir_get_class(g->mu, type)) {
   case MIR_TYPE_OFFSET:
   case MIR_TYPE_INT:
   case MIR_TYPE_REAL:
   case MIR_TYPE_TRIGGER:
      j_store(g, irgen_jit_size(g, type), value, addr);
      break;

   case MIR_TYPE_CONTEXT:
   case MIR_TYPE_ACCESS:
   case MIR_TYPE_POINTER:
      if (jit_value_is_addr(value)) {
         jit_value_t tmp = irgen_alloc_temp(g);
         irgen_lea(g, tmp, value);   // Storing an address
         j_store(g, JIT_SZ_PTR, tmp, addr);
      }
      else
         j_store(g, JIT_SZ_PTR, value, addr);
      break;

   case MIR_TYPE_FILE:
      j_store(g, JIT_SZ_32, value, addr);
      break;

   case MIR_TYPE_UARRAY:
      {
         const int slots = (mir_get_class(g->mu, mir_get_elem(g->mu, type)) == MIR_TYPE_SIGNAL
                               ? 2 : 1);
         for (int i = 0; i < slots; i++) {
            j_store(g, JIT_SZ_PTR, irgen_get_slot(g, arg1, i), addr);
            addr = jit_addr_from_value(addr, sizeof(void *));
         }

         const int ndims = mir_get_dims(g->mu, type);
         for (int i = 0; i < 2*ndims; i++) {
            j_store(g, JIT_SZ_64, irgen_get_slot(g, arg1, slots + i), addr);
            addr = jit_addr_from_value(addr, sizeof(int64_t));
         }
      }
      break;

   case MIR_TYPE_SIGNAL:
      j_store(g, JIT_SZ_PTR, irgen_get_slot(g, arg1, 0), addr);
      addr = jit_addr_from_value(addr, sizeof(void *));
      j_store(g, JIT_SZ_32, irgen_get_slot(g, arg1, 1), addr);
      break;

   case MIR_TYPE_RESOLUTION:
      j_store(g, JIT_SZ_PTR, irgen_get_slot(g, arg1, 0), addr); // Closure
      addr = jit_addr_from_value(addr, sizeof(void *));
      j_store(g, JIT_SZ_64, irgen_get_slot(g, arg1, 1), addr);  // Literals
      addr = jit_addr_from_value(addr, sizeof(int64_t));
      j_store(g, JIT_SZ_32, irgen_get_slot(g, arg1, 2), addr);  // Flags
      break;

   case MIR_TYPE_VEC2:
      if (irgen_vec_store_persists(g, arg0, type)) {
         const size_t wbytes =
            ((mir_get_size(g->mu, type) + 63) / 64) * sizeof(uint64_t);
         jit_value_t copy = irgen_alloc_temp(g);
         jit_value_t cnt = irgen_alloc_temp(g);
         macro_galloc(g, copy, jit_value_from_int64(wbytes));
         j_mov(g, cnt, jit_value_from_int64(wbytes));
         macro_copy(g, copy, value, cnt);
         j_store(g, JIT_SZ_64, copy, addr);
         break;
      }
      j_store(g, JIT_SZ_64, value, addr);
      break;

   case MIR_TYPE_VEC4:
      if (irgen_vec_store_persists(g, arg0, type)) {
         const size_t wbytes =
            ((mir_get_size(g->mu, type) + 63) / 64) * sizeof(uint64_t);
         jit_value_t copy = irgen_alloc_temp(g);
         jit_value_t bcopy = irgen_alloc_temp(g);
         jit_value_t cnt = irgen_alloc_temp(g);
         macro_galloc(g, copy, jit_value_from_int64(2 * wbytes));
         j_mov(g, cnt, jit_value_from_int64(wbytes));
         macro_copy(g, copy, irgen_get_slot(g, arg1, 0), cnt);
         j_add(g, bcopy, copy, jit_value_from_int64(wbytes));
         macro_copy(g, bcopy, irgen_get_slot(g, arg1, 1), cnt);
         j_store(g, JIT_SZ_64, copy, addr);
         addr = jit_addr_from_value(addr, sizeof(uint64_t));
         j_store(g, JIT_SZ_64, bcopy, addr);
         break;
      }
      j_store(g, JIT_SZ_64, irgen_get_slot(g, arg1, 0), addr);
      addr = jit_addr_from_value(addr, sizeof(uint64_t));
      j_store(g, JIT_SZ_64, irgen_get_slot(g, arg1, 1), addr);
      break;

   default:
      mir_dump(g->mu);
      fatal_trace("cannot store type kind %d", mir_get_class(g->mu, type));
   }
}

static void irgen_op_debug_locus(jit_irgen_t *g, mir_value_t n)
{
   g->map[n.id] = (jit_value_t){
      .kind  = JIT_VALUE_LOCUS,
      .locus = mir_get_locus(g->mu, n),
   };
}

static void irgen_op_wrap(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg0 = mir_get_arg(g->mu, n, 0);
   jit_value_t ptr = irgen_get_value(g, arg0);

   mir_type_t type = mir_get_type(g->mu, arg0);

   const int ndims = mir_count_args(g->mu, n) / 3;
   const int slots = mir_get_slots(g->mu, type);

   if (slots > 1) {
      j_mov(g, irgen_get_slot(g, n, 0), ptr);
      for (int i = 1; i < slots; i++)
         j_mov(g, irgen_get_slot(g, n, i), irgen_get_slot(g, arg0, i));
   }
   else
      irgen_lea(g, g->map[n.id], ptr);

   for (int i = 0; i < ndims; i++) {
      jit_value_t left  = irgen_get_arg(g, n, (i * 3) + 1);
      jit_value_t right = irgen_get_arg(g, n, (i * 3) + 2);
      jit_value_t dir   = irgen_get_arg(g, n, (i * 3) + 3);

      jit_value_t dim_left = irgen_get_slot(g, n, slots + i * 2);
      jit_value_t dim_length = irgen_get_slot(g, n, slots + i * 2 + 1);
      j_mov(g, dim_left, left);

      jit_value_t diff_up = irgen_alloc_temp(g);
      j_sub(g, diff_up, right, left);

      jit_value_t diff_down = irgen_alloc_temp(g);
      j_sub(g, diff_down, left, right);

      j_cmp(g, JIT_CC_EQ, dir, jit_value_from_int64(RANGE_DOWNTO));

      jit_value_t diff = irgen_alloc_temp(g);
      j_csel(g, diff, diff_down, diff_up);

      jit_value_t length = irgen_alloc_temp(g);
      j_add(g, length, diff, jit_value_from_int64(1));
      j_clamp(g, length, length);

      jit_value_t mask = irgen_alloc_temp(g);
      j_neg(g, mask, dir);
      j_xor(g, dim_length, mask, length);
   }
}

static void irgen_op_uarray_right(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg0 = mir_get_arg(g->mu, n, 0);
   mir_type_t elem = mir_get_elem(g->mu, mir_get_type(g->mu, arg0));

   const int dim = irgen_get_const(g, n, 1);
   const int slots = mir_get_class(g->mu, elem) == MIR_TYPE_SIGNAL ? 2 : 1;

   jit_value_t left   = irgen_get_slot(g, arg0, slots + dim*2);
   jit_value_t length = irgen_get_slot(g, arg0, slots + 1 + dim*2);
   j_cmp(g, JIT_CC_LT, length, jit_value_from_int64(0));

   jit_value_t adj = irgen_alloc_temp(g);
   j_csel(g, adj, jit_value_from_int64(2), jit_value_from_int64(-1));

   jit_value_t result = g->map[n.id];
   j_add(g, result, left, length);
   j_add(g, result, result, adj);
}

static void irgen_op_uarray_left(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg0 = mir_get_arg(g->mu, n, 0);
   mir_type_t elem = mir_get_elem(g->mu, mir_get_type(g->mu, arg0));

   const int dim = irgen_get_const(g, n, 1);
   const int slots = mir_get_class(g->mu, elem) == MIR_TYPE_SIGNAL ? 2 : 1;

   j_mov(g, g->map[n.id], irgen_get_slot(g, arg0, slots + dim*2));
}

static void irgen_op_uarray_dir(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg0 = mir_get_arg(g->mu, n, 0);
   mir_type_t elem = mir_get_elem(g->mu, mir_get_type(g->mu, arg0));

   const int dim = irgen_get_const(g, n, 1);
   const int slots = mir_get_class(g->mu, elem) == MIR_TYPE_SIGNAL ? 2 : 1;

   jit_value_t length = irgen_get_slot(g, arg0, slots + 1 + dim*2);
   j_cmp(g, JIT_CC_LT, length, jit_value_from_int64(0));

   STATIC_ASSERT(RANGE_DOWNTO == 1);

   j_cset(g, g->map[n.id]);
   g->flags = n;
}

static void irgen_op_uarray_len(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg0 = mir_get_arg(g->mu, n, 0);
   mir_type_t elem = mir_get_elem(g->mu, mir_get_type(g->mu, arg0));

   const int dim = irgen_get_const(g, n, 1);
   const int slots = mir_get_class(g->mu, elem) == MIR_TYPE_SIGNAL ? 2 : 1;

   jit_value_t result = g->map[n.id];
   jit_value_t length = irgen_get_slot(g, arg0, slots + 1 + dim*2);
   j_asr(g, result, length, jit_value_from_int64(63));
   j_xor(g, result, result, length);
}

static void irgen_op_unwrap(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg0 = mir_get_arg(g->mu, n, 0);

   mir_type_t elem = mir_get_elem(g->mu, mir_get_type(g->mu, arg0));

   const int slots = mir_get_class(g->mu, elem) == MIR_TYPE_SIGNAL ? 2 : 1;
   for (int i = 0; i < slots; i++)
      j_mov(g, irgen_get_slot(g, n, i), irgen_get_slot(g, arg0, i));
}

static void irgen_op_array_ref(jit_irgen_t *g, mir_value_t n)
{
   if (mir_is_signal(g->mu, n)) {
      jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
      jit_value_t offset = irgen_get_arg_slot(g, n, 0, 1);

      jit_value_t arg1 = irgen_get_arg(g, n, 1);

      j_mov(g, irgen_get_slot(g, n, 0), shared);
      j_add(g, irgen_get_slot(g, n, 1), offset, arg1);
   }
   else {
      assert(mir_is(g->mu, n, MIR_TYPE_POINTER));
      mir_type_t elem = mir_get_elem(g->mu, mir_get_type(g->mu, n));
      const int scale = irgen_size_bytes(g, elem);

      jit_value_t arg0 = irgen_get_arg(g, n, 0);
      jit_value_t arg1 = irgen_get_arg(g, n, 1);

      jit_value_t result = g->map[n.id];
      if (arg1.kind == JIT_VALUE_INT64)
         irgen_lea(g, result, jit_addr_from_value(arg0, arg1.int64 * scale));
      else {
         jit_value_t tmp = irgen_alloc_temp(g);
         j_mul(g, tmp, arg1, jit_value_from_int64(scale));
         irgen_lea(g, result, arg0);
         j_add(g, result, result, tmp);
      }
   }
}

static void irgen_op_table_ref(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t array = irgen_get_arg(g, n, 0);
   jit_value_t stride = irgen_get_arg(g, n, 1);

   mir_type_t elem = mir_get_elem(g->mu, mir_get_type(g->mu, n));
   const int scale = irgen_size_bytes(g, elem);

   jit_value_t offset = irgen_alloc_temp(g);
   j_mov(g, offset, jit_value_from_int64(0));

   const int nargs = mir_count_args(g->mu, n);
   for (int i = 2; i < nargs; i++) {
      jit_value_t idx = irgen_get_arg(g, n, i);
      j_mul(g, offset, offset, stride);
      j_add(g, offset, offset, idx);
   }

   j_mul(g, offset, offset, jit_value_from_int64(scale));

   jit_value_t result = g->map[n.id];
   irgen_lea(g, result, array);
   j_add(g, result, result, offset);
}

static void irgen_op_record_ref(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg0 = mir_get_arg(g->mu, n, 0);
   mir_type_t rtype = mir_get_elem(g->mu, mir_get_type(g->mu, arg0));
   assert(mir_get_class(g->mu, rtype) == MIR_TYPE_RECORD);

   const int field = irgen_get_const(g, n, 1);

   size_t nfields;
   const mir_type_t *ftypes = mir_get_fields(g->mu, rtype, &nfields);
   assert(field < nfields);

   // TODO: cache field offsets somewhere? This duplicates irgen_size_bytes
   int offset = 0;
   for (int i = 0; i < field; i++) {
      const int fb = irgen_size_bytes(g, ftypes[i]);
      const int align = irgen_align_of(g, ftypes[i]);

      offset = ALIGN_UP(offset, align);
      offset += fb;
   }

   const int align = irgen_align_of(g, ftypes[field]);
   offset = ALIGN_UP(offset, align);

   jit_value_t rptr = irgen_get_value(g, arg0);
   irgen_lea(g, g->map[n.id], jit_addr_from_value(rptr, offset));
}

static void irgen_op_context_upref(jit_irgen_t *g, mir_value_t n)
{
   const int hops = irgen_get_const(g, n, 0);

   if (hops == 0) {
      assert(g->statereg.kind != JIT_VALUE_INVALID);
      j_mov(g, g->map[n.id], g->statereg);
   }
   else {
      jit_value_t context = irgen_get_context(g), result = g->map[n.id];

      j_mov(g, result, context);
      for (int i = 1; i < hops; i++)
         j_load(g, JIT_SZ_PTR, result, jit_addr_from_value(result, 0));
   }
}

static void irgen_op_var_upref(jit_irgen_t *g, mir_value_t n)
{
   const int hops = irgen_get_const(g, n, 0);
   const int nth = irgen_get_const(g, n, 2);
   ident_t unit_name = mir_get_name(g->mu, mir_get_arg(g->mu, n, 1));

   jit_value_t context;
   if (hops == 1)
      context = irgen_get_context(g);
   else {
      context = irgen_alloc_temp(g);
      j_mov(g, context, irgen_get_context(g));

      for (int i = 1; i < hops; i++)
         j_load(g, JIT_SZ_PTR, context, jit_addr_from_value(context, 0));
   }

   // TODO: maybe we should cache these somewhere?
   jit_handle_t handle = jit_lazy_compile(g->func->jit, unit_name);
   jit_func_t *cf = jit_get_func(g->func->jit, handle);

   // Handle potential circular dependency
   // TODO: it would be better to avoid this entirely
   const link_tab_t *tab = load_acquire(&(cf->linktab));
   if (tab == NULL) {
      jit_fill_irbuf(cf);
      tab = load_acquire(&(cf->linktab));
      assert(tab);
   }

   assert(nth < cf->nvars);
   const int offset = tab[nth].offset;

   irgen_lea(g, g->map[n.id], jit_addr_from_value(context, offset));
}

// Word I of a value wider than 64 bits held in memory at PTR, or zero
// when PTR is the constant zero of an absent unknown plane
static jit_value_t irgen_wide_word(jit_irgen_t *g, jit_value_t ptr, int i)
{
   if (ptr.kind == JIT_VALUE_INT64 && ptr.int64 == 0)
      return jit_value_from_int64(0);

   jit_value_t word = irgen_alloc_temp(g);
   j_load(g, JIT_SZ_64, word, jit_addr_from_value(ptr, i * 8));
   return word;
}

// Values of up to this many words are compared and extracted from inline
// instead of with __nvc_vec4op
#define WIDE_INLINE_WORDS 8

// Vectors of up to this many words are added and subtracted inline
#define ARITH_INLINE_WORDS 4

// A word index of a wide value limited to the words it has
static jit_value_t irgen_clamp_word(jit_irgen_t *g, jit_value_t index,
                                    int nwords)
{
   jit_value_t result = irgen_alloc_temp(g);
   j_cmp(g, JIT_CC_C, index, jit_value_from_int64(nwords));
   j_csel(g, result, index, jit_value_from_int64(nwords - 1));
   return result;
}

// The address of the word of a wide value whose index is in a register
static jit_value_t irgen_word_addr(jit_irgen_t *g, jit_value_t ptr,
                                   jit_value_t index)
{
   jit_value_t off = irgen_alloc_temp(g);
   j_shl(g, off, index, jit_value_from_int64(3));

   jit_value_t addr = irgen_alloc_temp(g);
   j_add(g, addr, ptr, off);
   return addr;
}

// Word I of a wide value held in memory at SRC shifted right by a number
// of bits which is either the constant CBIT or in the register RBIT:
// CHUNK is the number of bits of the result in the word
static void irgen_funnel_word(jit_irgen_t *g, jit_value_t dst, jit_value_t src,
                              int nwords, bool is_const, int64_t cbit,
                              jit_value_t rbit, int i, int chunk)
{
   if (src.kind == JIT_VALUE_INT64 && src.int64 == 0) {
      j_mov(g, dst, jit_value_from_int64(0));
      return;
   }

   if (is_const) {
      const int off = cbit + 64 * i;
      const int word = off / 64, shift = off % 64;
      jit_value_t lo = irgen_wide_word(g, src, word);
      if (shift == 0)
         j_mov(g, dst, lo);
      else
         j_shr(g, dst, lo, jit_value_from_int64(shift));
      if (shift != 0 && chunk > 64 - shift) {
         jit_value_t hi = irgen_wide_word(g, src, word + 1);
         jit_value_t up = irgen_alloc_temp(g);
         j_shl(g, up, hi, jit_value_from_int64(64 - shift));
         j_or(g, dst, dst, up);
      }
   }
   else {
      // The index is not known to be in range: never read outside the value
      jit_value_t off = irgen_alloc_temp(g);
      j_add(g, off, rbit, jit_value_from_int64(64 * i));

      jit_value_t word = irgen_alloc_temp(g);
      j_shr(g, word, off, jit_value_from_int64(6));

      jit_value_t shift = irgen_alloc_temp(g);
      j_and(g, shift, off, jit_value_from_int64(63));

      jit_value_t lo = irgen_alloc_temp(g);
      j_load(g, JIT_SZ_64, lo,
             jit_addr_from_value(irgen_word_addr(
                                    g, src, irgen_clamp_word(g, word, nwords)),
                                 0));
      j_shr(g, dst, lo, shift);

      // Avoid shifting by 64 (UB/poison) when shift == 0
      irgen_label_t *no_hi = irgen_alloc_label(g);
      j_cmp(g, JIT_CC_EQ, shift, jit_value_from_int64(0));
      j_jump(g, JIT_CC_T, no_hi);

      jit_value_t next = irgen_alloc_temp(g);
      j_add(g, next, word, jit_value_from_int64(1));

      jit_value_t hi = irgen_alloc_temp(g);
      j_load(g, JIT_SZ_64, hi,
             jit_addr_from_value(irgen_word_addr(
                                    g, src, irgen_clamp_word(g, next, nwords)),
                                 0));

      jit_value_t back = irgen_alloc_temp(g);
      j_sub(g, back, jit_value_from_int64(64), shift);

      jit_value_t up = irgen_alloc_temp(g);
      j_shl(g, up, hi, back);
      j_or(g, dst, dst, up);
      irgen_bind_label(g, no_hi);
   }

   if (chunk < 64)
      j_and(g, dst, dst, irgen_vector_mask(chunk));
}

// Memory for a wide result: the unknown plane follows the value plane
static void irgen_alloc_wide(jit_irgen_t *g, jit_value_t ares,
                             jit_value_t bres, int nwords)
{
   const size_t wbytes = nwords * sizeof(uint64_t);
   const bool two = bres.kind == JIT_VALUE_REG;

   g->used_tlab = true;
   macro_lalloc(g, ares, jit_value_from_int64((two ? 2 : 1) * wbytes));
   if (two)
      j_add(g, bres, ares, jit_value_from_int64(wbytes));
}

// The bits of word I of a vector of SIZE bits
static jit_value_t irgen_word_mask(int size, int i)
{
   const int nwords = (size + 63) / 64;
   return i == nwords - 1 && size % 64 != 0
      ? irgen_vector_mask(size % 64) : jit_value_from_int64(~UINT64_C(0));
}

// Words of a vector in memory added to or subtracted from another with a
// carry chain, the result masked to SIZE bits and stored to A (the value
// plane) and, when it is four-state, B: any unknown bit in an operand makes
// the whole result unknown (as vec4_add and vec4_sub).  LEFT is the
// constant zero to negate.
static void irgen_wide_addsub(jit_irgen_t *g, jit_value_t ares,
                              jit_value_t bres, jit_value_t aleft,
                              jit_value_t bleft, jit_value_t aright,
                              jit_value_t bright, int size, bool is_sub)
{
   const int nwords = (size + 63) / 64;
   const jit_value_t zero = jit_value_from_int64(0);

   jit_value_t unknown = jit_value_from_int64(0);
   if (bres.kind == JIT_VALUE_REG) {
      unknown = irgen_alloc_temp(g);
      j_mov(g, unknown, zero);
      const unsigned temps = g->next_temp;
      for (int i = 0; i < nwords; i++) {
         j_or(g, unknown, unknown, irgen_wide_word(g, bleft, i));
         j_or(g, unknown, unknown, irgen_wide_word(g, bright, i));
         g->next_temp = temps;
      }
   }

   jit_value_t carry = irgen_alloc_temp(g);
   j_mov(g, carry, zero);
   const unsigned temps = g->next_temp;
   for (int i = 0; i < nwords; i++) {
      jit_value_t l = irgen_alloc_temp(g);
      if (aleft.kind == JIT_VALUE_INT64)
         j_mov(g, l, aleft);
      else
         j_mov(g, l, irgen_wide_word(g, aleft, i));
      jit_value_t r = irgen_wide_word(g, aright, i);

      jit_value_t t = irgen_alloc_temp(g), s = irgen_alloc_temp(g);
      jit_value_t c1 = irgen_alloc_temp(g), c2 = irgen_alloc_temp(g);
      if (is_sub) {
         j_sub(g, t, l, r);
         j_cmp(g, JIT_CC_C, l, r);           // Borrow out of the subtraction
      }
      else {
         j_add(g, t, l, r);
         j_cmp(g, JIT_CC_C, t, l);           // Carry out of the addition
      }
      j_cset(g, c1);

      if (i == 0)
         j_mov(g, s, t);
      else if (is_sub) {
         j_sub(g, s, t, carry);
         j_cmp(g, JIT_CC_C, t, carry);
         j_cset(g, c2);
         j_or(g, c1, c1, c2);
      }
      else {
         j_add(g, s, t, carry);
         j_cmp(g, JIT_CC_C, s, t);
         j_cset(g, c2);
         j_or(g, c1, c1, c2);
      }
      j_mov(g, carry, c1);

      if (i == nwords - 1)
         j_and(g, s, s, irgen_word_mask(size, i));

      if (bres.kind == JIT_VALUE_REG) {
         const jit_value_t mask = irgen_word_mask(size, i);
         jit_value_t ra = irgen_alloc_temp(g), rb = irgen_alloc_temp(g);
         j_cmp(g, JIT_CC_NE, unknown, zero);
         j_csel(g, ra, mask, s);
         j_cmp(g, JIT_CC_NE, unknown, zero);
         j_csel(g, rb, mask, zero);
         s = ra;
         j_store(g, JIT_SZ_64, rb, jit_addr_from_value(bres, i * 8));
      }
      j_store(g, JIT_SZ_64, s, jit_addr_from_value(ares, i * 8));
      g->next_temp = temps;
   }
}

static void irgen_op_cast(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg = mir_get_arg(g->mu, n, 0);

   mir_type_t result_type = mir_get_type(g->mu, n);
   mir_class_t result_kind = mir_get_class(g->mu, result_type);

   if (result_kind == MIR_TYPE_REAL && mir_is_integral(g->mu, arg))
      j_scvtf(g, g->map[n.id], irgen_get_value(g, arg));
   else if ((result_kind == MIR_TYPE_INT || result_kind == MIR_TYPE_OFFSET)
            && mir_is(g->mu, arg, MIR_TYPE_REAL))
      j_fcvtns(g, g->map[n.id], irgen_get_value(g, arg));
   else if ((result_kind == MIR_TYPE_INT || result_kind == MIR_TYPE_OFFSET)
            && mir_is_integral(g->mu, arg)) {
      // No sign extension or truncation is necessary as integer
      // registers are always 64 bits wide
      j_mov(g, g->map[n.id], irgen_get_value(g, arg));
   }
   else if (result_kind == MIR_TYPE_REAL) {
      // Reals are always represented with IEEE doubles
      assert(mir_is(g->mu, arg, MIR_TYPE_REAL));
      j_mov(g, g->map[n.id], irgen_get_value(g, arg));
   }
   else if (result_kind == MIR_TYPE_CONTEXT) {
      // Class handle converted to a base class handle or the address held
      // as the key of an associative array
      assert(mir_is(g->mu, arg, MIR_TYPE_CONTEXT)
             || mir_is(g->mu, arg, MIR_TYPE_OFFSET));
      irgen_lea(g, g->map[n.id], irgen_get_value(g, arg));
   }
   else if (result_kind == MIR_TYPE_OFFSET
            && (mir_is(g->mu, arg, MIR_TYPE_CONTEXT)
                || mir_is(g->mu, arg, MIR_TYPE_ACCESS)))
      irgen_lea(g, g->map[n.id], irgen_get_value(g, arg));
   else if (result_kind == MIR_TYPE_ACCESS) {
      // Casting away opaqueness or restoring a handle associative array key
      assert(mir_is(g->mu, arg, MIR_TYPE_ACCESS)
             || mir_is(g->mu, arg, MIR_TYPE_OFFSET));
      irgen_lea(g, g->map[n.id], irgen_get_value(g, arg));
   }
   else if (result_kind == MIR_TYPE_POINTER
            && mir_is(g->mu, arg, MIR_TYPE_POINTER)) {
      j_mov(g, g->map[n.id], irgen_get_value(g, arg));
   }
   else if (result_kind == MIR_TYPE_SIGNAL
            && mir_is(g->mu, arg, MIR_TYPE_SIGNAL)) {
      j_mov(g, irgen_get_slot(g, n, 0), irgen_get_arg_slot(g, n, 0, 0));
      j_mov(g, irgen_get_slot(g, n, 1), irgen_get_arg_slot(g, n, 0, 1));
   }
   else if (result_kind == MIR_TYPE_CONTEXT) {
      // Casting between protected types
      assert(mir_is(g->mu, arg, MIR_TYPE_CONTEXT));
      j_mov(g, g->map[n.id], irgen_get_value(g, arg));
   }
   else if (result_kind == MIR_TYPE_VEC4 || result_kind == MIR_TYPE_VEC2) {
      const bool arg_is_const = (arg.tag == MIR_TAG_CONST);
      mir_type_t arg_type = arg_is_const
         ? MIR_NULL_TYPE : mir_get_type(g->mu, arg);

      const mir_class_t arg_class = arg_is_const
         ? MIR_TYPE_OFFSET : mir_get_class(g->mu, arg_type);
      jit_value_t abits = irgen_get_value(g, arg), bbits;
      if (arg_class == MIR_TYPE_VEC4)
         bbits = irgen_get_slot(g, arg, 1);
      else
         bbits = jit_value_from_int64(0);

      const int result_size = mir_get_size(g->mu, result_type);

      bool arg_signed;
      int arg_size;
      if (arg_is_const) {
         arg_signed = true;
         arg_size = 64;
      }
      else if (arg_class == MIR_TYPE_INT || arg_class == MIR_TYPE_OFFSET) {
         const mir_repr_t repr = mir_get_repr(g->mu, arg_type);
         arg_signed = irgen_repr_signed(repr);
         arg_size = irgen_repr_bits(repr);
      }
      else if (arg_class == MIR_TYPE_REAL || arg_class == MIR_TYPE_ACCESS
               || arg_class == MIR_TYPE_POINTER
               || arg_class == MIR_TYPE_CONTEXT) {
         // The bits of the double or handle/pointer
         arg_signed = false;
         arg_size = 64;
      }
      else {
         arg_signed = mir_get_signed(g->mu, arg_type);
         arg_size = mir_get_size(g->mu, arg_type);
      }

      const bool zext_copy = result_size > 64 && !arg_signed
         && (result_size + 63) / 64 > WIDE_INLINE_WORDS
         && (result_size + 63) / 64 <= 64
         && (arg_size <= 64 || (arg_size + 63) / 64 <= (result_size + 63) / 64)
         && !(result_kind == MIR_TYPE_VEC2 && arg_class == MIR_TYPE_VEC4);
      if (zext_copy) {
         // A copy of the words of the value with the rest cleared
         const int nwords = (result_size + 63) / 64;
         const int awords = (arg_size + 63) / 64;
         const size_t wbytes = nwords * sizeof(uint64_t);
         const bool two = result_kind == MIR_TYPE_VEC4;

         jit_value_t ares = irgen_get_slot(g, n, 0), bres = ares;
         g->used_tlab = true;
         macro_lalloc(g, ares, jit_value_from_int64((two ? 2 : 1) * wbytes));
         if (two) {
            bres = irgen_get_slot(g, n, 1);
            j_add(g, bres, ares, jit_value_from_int64(wbytes));
         }

         jit_value_t asrc[2] = { abits, bbits };
         jit_value_t cnt = irgen_alloc_temp(g);
         for (int p = 0; p < (two ? 2 : 1); p++) {
            jit_value_t dst = p == 0 ? ares : bres;
            const bool absent = asrc[p].kind == JIT_VALUE_INT64
               && asrc[p].int64 == 0;
            int copied = 0;
            if (absent)
               ;
            else if (arg_size <= 64) {
               j_store(g, JIT_SZ_64, asrc[p], jit_addr_from_value(dst, 0));
               copied = 1;
            }
            else {
               j_mov(g, cnt, jit_value_from_int64(awords * sizeof(uint64_t)));
               macro_copy(g, dst, asrc[p], cnt);
               copied = awords;
            }
            if (copied < nwords) {
               jit_value_t tail = irgen_alloc_temp(g);
               j_add(g, tail, dst, jit_value_from_int64(copied * 8));
               j_mov(g, cnt, jit_value_from_int64((nwords - copied) * 8));
               macro_bzero(g, jit_addr_from_value(tail, 0), cnt);
            }
         }
      }
      else if (result_size > 64 && (result_size + 63) / 64 <= WIDE_INLINE_WORDS
          && (arg_size <= 64 || (arg_size + 63) / 64 <= WIDE_INLINE_WORDS)) {
         // Extension to a vector in memory (as __nvc_vec4op)
         const int nwords = (result_size + 63) / 64;
         const size_t wbytes = nwords * sizeof(uint64_t);
         const bool two = result_kind == MIR_TYPE_VEC4;
         const bool drop = !two && arg_class == MIR_TYPE_VEC4;

         jit_value_t ares = irgen_get_slot(g, n, 0), bres = ares;
         g->used_tlab = true;
         macro_lalloc(g, ares, jit_value_from_int64((two ? 2 : 1) * wbytes));
         if (two) {
            bres = irgen_get_slot(g, n, 1);
            j_add(g, bres, ares, jit_value_from_int64(wbytes));
         }

         // The sign of each plane is replicated into the new bits
         jit_value_t asrc[2] = { abits, bbits };
         jit_value_t ext[2] = { jit_value_from_int64(0),
                                jit_value_from_int64(0) };
         const int nplanes = two || drop ? 2 : 1;
         for (int p = 0; p < nplanes; p++) {
            if (!arg_signed)
               continue;
            else if (asrc[p].kind == JIT_VALUE_INT64 && asrc[p].int64 == 0)
               continue;

            jit_value_t msb = irgen_alloc_temp(g);
            if (arg_size <= 64)
               j_shr(g, msb, asrc[p], jit_value_from_int64(arg_size - 1));
            else
               j_shr(g, msb,
                     irgen_wide_word(g, asrc[p], (arg_size - 1) / 64),
                     jit_value_from_int64((arg_size - 1) % 64));
            j_and(g, msb, msb, jit_value_from_int64(1));
            ext[p] = irgen_alloc_temp(g);
            j_neg(g, ext[p], msb);
         }

         const unsigned temps = g->next_temp;
         for (int i = 0; i < nwords; i++) {
            jit_value_t w[2] = { jit_value_from_int64(0),
                                 jit_value_from_int64(0) };
            for (int p = 0; p < nplanes; p++) {
               const bool absent = asrc[p].kind == JIT_VALUE_INT64
                  && asrc[p].int64 == 0;
               jit_value_t word = irgen_alloc_temp(g);
               const int full = arg_size / 64;   // Whole words of the source
               if (arg_size <= 64 ? i == 0 : i < full) {
                  if (absent)
                     j_mov(g, word, jit_value_from_int64(0));
                  else if (arg_size <= 64)
                     j_mov(g, word, asrc[p]);
                  else
                     j_mov(g, word, irgen_wide_word(g, asrc[p], i));
               }
               else if (arg_size > 64 && i == full && arg_size % 64 != 0)
                  j_mov(g, word, absent ? jit_value_from_int64(0)
                        : irgen_wide_word(g, asrc[p], i));
               else if (!absent && arg_signed)
                  j_mov(g, word, ext[p]);
               else
                  j_mov(g, word, jit_value_from_int64(0));

               const int shift = arg_size <= 64 ? arg_size : arg_size - 64 * i;
               if (!absent && arg_signed
                   && ((arg_size <= 64 && i == 0 && arg_size < 64)
                       || (arg_size > 64 && i == full && arg_size % 64 != 0))) {
                  jit_value_t up = irgen_alloc_temp(g);
                  j_shl(g, up, ext[p], jit_value_from_int64(shift));
                  j_or(g, word, word, up);
               }

               if (i == nwords - 1 && result_size % 64 != 0)
                  j_and(g, word, word,
                        irgen_vector_mask(result_size % 64));
               w[p] = word;
            }

            if (drop) {
               // Unknown bits of a four-state value become zero
               jit_value_t unknown = irgen_alloc_temp(g);
               j_and(g, unknown, w[0], w[1]);
               j_xor(g, w[0], w[0], unknown);
            }

            j_store(g, JIT_SZ_64, w[0], jit_addr_from_value(ares, i * 8));
            if (two)
               j_store(g, JIT_SZ_64, w[1], jit_addr_from_value(bres, i * 8));
            g->next_temp = temps;
         }
      }
      else if (result_size > 64) {
         j_send(g, 0, abits);
         j_send(g, 1, bbits);
         j_send(g, 2, jit_value_from_int64(arg_size));

         if (arg_signed)
            macro_vec4op(g, JIT_VEC_SEXT, result_size);
         else
            macro_vec4op(g, JIT_VEC_ZEXT, result_size);

         j_recv(g, irgen_get_slot(g, n, 0), 0);
         if (result_kind == MIR_TYPE_VEC4)
            j_recv(g, irgen_get_slot(g, n, 1), 1);
         else if (arg_class == MIR_TYPE_VEC4) {
            // Unknown bits of a four-state value become zero
            jit_value_t bres = irgen_alloc_temp(g);
            j_recv(g, bres, 1);

            jit_value_t ares = irgen_get_slot(g, n, 0);
            for (int i = 0; i < (result_size + 63) / 64; i++) {
               jit_value_t aw = irgen_alloc_temp(g);
               jit_value_t bw = irgen_alloc_temp(g);
               j_load(g, JIT_SZ_64, aw, jit_addr_from_value(ares, i * 8));
               j_load(g, JIT_SZ_64, bw, jit_addr_from_value(bres, i * 8));
               j_and(g, bw, aw, bw);
               j_xor(g, aw, aw, bw);
               j_store(g, JIT_SZ_64, aw, jit_addr_from_value(ares, i * 8));
            }
         }
      }
      else {
         if (arg_size > 64) {
            // Truncating wide vector
            jit_value_t atmp = irgen_alloc_temp(g);
            j_load(g, JIT_SZ_64, atmp, jit_addr_from_value(abits, 0));
            abits = atmp;

            if (bbits.kind != JIT_VALUE_INT64) {
               jit_value_t btmp = irgen_alloc_temp(g);
               j_load(g, JIT_SZ_64, btmp, jit_addr_from_value(bbits, 0));
               bbits = btmp;
            }
         }

         if (arg_signed && arg_size < 64) {
            abits = irgen_sign_extend(g, abits, arg_size);
            j_and(g, abits, abits, irgen_vector_mask(result_size));

            jit_value_t btmp = irgen_alloc_temp(g);
            if (arg_class == MIR_TYPE_VEC4) {
               bbits = irgen_sign_extend(g, bbits, arg_size);
               j_and(g, btmp, bbits, irgen_vector_mask(result_size));
            }
            else
               j_mov(g, btmp, bbits);
            bbits = btmp;
         }

         if (result_kind == MIR_TYPE_VEC2 && arg_class == MIR_TYPE_VEC4) {
            // Unknown bits of a four-state value become zero
            jit_value_t unknown = irgen_alloc_temp(g);
            j_and(g, unknown, abits, bbits);
            jit_value_t tmp = irgen_alloc_temp(g);
            j_xor(g, tmp, abits, unknown);
            abits = tmp;
         }

         if (arg_class == MIR_TYPE_INT && !arg_signed && arg_size < 64) {
            jit_value_t amask = irgen_vector_mask(MIN(arg_size, result_size));
            jit_value_t tmp = irgen_alloc_temp(g);
            j_and(g, tmp, abits, amask);
            abits = tmp;
         }

         if (result_size < arg_size) {
            jit_value_t mask = irgen_vector_mask(result_size);
            j_and(g, irgen_get_slot(g, n, 0), abits, mask);
            if (result_kind == MIR_TYPE_VEC4)
               j_and(g, irgen_get_slot(g, n, 1), bbits, mask);
         }
         else {
            j_mov(g, irgen_get_slot(g, n, 0), abits);
            if (result_kind == MIR_TYPE_VEC4)
               j_mov(g, irgen_get_slot(g, n, 1), bbits);
         }
      }
   }
   else if ((result_kind == MIR_TYPE_INT || result_kind == MIR_TYPE_OFFSET)
            && mir_is_vector(g->mu, arg)) {
      jit_value_t abits = irgen_get_value(g, arg);
      mir_type_t arg_type = mir_get_type(g->mu, arg);
      if (mir_get_signed(g->mu, arg_type)) {
         const int arg_size = mir_get_size(g->mu, arg_type);
         abits = irgen_sign_extend(g, abits, arg_size);
      }
      j_mov(g, g->map[n.id], abits);
   }
   else {
      mir_dump(g->mu);
      fatal_trace("unhandled cast");
   }
}

static void irgen_op_range_null(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t left  = irgen_get_arg(g, n, 0);
   jit_value_t right = irgen_get_arg(g, n, 1);

   irgen_label_t *l_downto = irgen_alloc_label(g);
   irgen_label_t *l_after  = irgen_alloc_label(g);

   mir_value_t arg2 = mir_get_arg(g->mu, n, 2);
   if (!mir_equals(arg2, g->flags)) {
      jit_value_t dir = irgen_get_value(g, arg2);
      j_cmp(g, JIT_CC_EQ, dir, jit_value_from_int64(RANGE_DOWNTO));
   }

   j_jump(g, JIT_CC_T, l_downto);

   j_cmp(g, JIT_CC_GT, left, right);
   j_jump(g, JIT_CC_NONE, l_after);

   irgen_bind_label(g, l_downto);

   j_cmp(g, JIT_CC_GT, right, left);

   irgen_bind_label(g, l_after);

   j_cset(g, g->map[n.id]);
   g->flags = n;
}

static void irgen_op_range_length(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t left  = irgen_get_arg(g, n, 0);
   jit_value_t right = irgen_get_arg(g, n, 1);

   mir_value_t arg2 = mir_get_arg(g->mu, n, 2);

   jit_value_t diff = irgen_alloc_temp(g);
   int64_t dconst;
   if (mir_get_const(g->mu, arg2, &dconst)) {
      jit_value_t high = dconst == RANGE_TO ? right : left;
      jit_value_t low = dconst == RANGE_TO ? left : right;

      j_sub(g, diff, high, low);
   }
   else {
      irgen_label_t *l_downto = irgen_alloc_label(g);
      irgen_label_t *l_after  = irgen_alloc_label(g);
      if (!mir_equals(arg2, g->flags)) {
         jit_value_t dir = irgen_get_value(g, arg2);
         j_cmp(g, JIT_CC_EQ, dir, jit_value_from_int64(RANGE_DOWNTO));
      }

      j_jump(g, JIT_CC_T, l_downto);

      j_sub(g, diff, right, left);
      j_jump(g, JIT_CC_NONE, l_after);

      irgen_bind_label(g, l_downto);

      j_sub(g, diff, left, right);

      irgen_bind_label(g, l_after);
   }

   jit_value_t length = irgen_alloc_temp(g);
   j_add(g, length, diff, jit_value_from_int64(1));
   j_clamp(g, g->map[n.id], length);
}

static void irgen_op_cond(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg0 = mir_get_arg(g->mu, n, 0);
   if (!mir_equals(arg0, g->flags)) {
      jit_value_t test = irgen_get_value(g, arg0);
      j_cmp(g, JIT_CC_NE, test, jit_value_from_int64(0));
   }

   mir_block_t t0 = mir_cast_block(mir_get_arg(g->mu, n, 1));
   mir_block_t t1 = mir_cast_block(mir_get_arg(g->mu, n, 2));

   if (t0.id == g->curblock.id + 1)
      j_jump(g, JIT_CC_F, g->blocks[t1.id]);
   else if (t1.id == g->curblock.id + 1)
      j_jump(g, JIT_CC_T, g->blocks[t0.id]);
   else {
      j_jump(g, JIT_CC_T, g->blocks[t0.id]);
      j_jump(g, JIT_CC_NONE, g->blocks[t1.id]);
   }
}

static void irgen_op_case(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t value = irgen_get_arg(g, n, 0);
   mir_block_t def = mir_cast_block(mir_get_arg(g->mu, n, 1));

   const int nargs = mir_count_args(g->mu, n);
   for (int i = 2; i < nargs; i += 2) {
      jit_value_t cmp = irgen_get_arg(g, n, i);
      mir_block_t b = mir_cast_block(mir_get_arg(g->mu, n, i + 1));
      irgen_label_t *l = g->blocks[b.id];
      macro_case(g, value, cmp, l);
   }

   j_jump(g, JIT_CC_NONE, g->blocks[def.id]);
}

static void irgen_op_select(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t iftrue  = irgen_get_arg(g, n, 1);
   jit_value_t iffalse = irgen_get_arg(g, n, 2);

   mir_value_t arg0 = mir_get_arg(g->mu, n, 0);
   if (!mir_equals(arg0, g->flags)) {
      jit_value_t test = irgen_get_arg(g, n, 0);
      j_cmp(g, JIT_CC_NE, test, jit_value_from_int64(0));
   }

   j_csel(g, irgen_get_slot(g, n, 0), iftrue, iffalse);

   const int slots = mir_get_slots(g->mu, mir_get_type(g->mu, n));
   for (int i = 1; i < slots; i++) {
      jit_value_t iftrue_i = irgen_get_arg_slot(g, n, 1, i);
      jit_value_t iffalse_i = irgen_get_arg_slot(g, n, 2, i);
      j_csel(g, irgen_get_slot(g, n, i), iftrue_i, iffalse_i);
   }
}

static void irgen_op_ternary(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t atest = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t btest = irgen_get_arg_slot(g, n, 0, 1);
   jit_value_t atrue = irgen_get_arg_slot(g, n, 1, 0);
   jit_value_t btrue = irgen_get_arg_slot(g, n, 1, 1);
   jit_value_t afalse = irgen_get_arg_slot(g, n, 2, 0);
   jit_value_t bfalse = irgen_get_arg_slot(g, n, 2, 1);

   mir_type_t result_type = mir_get_type(g->mu, n);
   assert(mir_get_class(g->mu, result_type) == MIR_TYPE_VEC4);

   const int result_size = mir_get_size(g->mu, result_type);

   if (result_size > 64 && (result_size + 63) / 64 <= WIDE_INLINE_WORDS) {
      // Select a word at a time: an unknown condition merges the values
      // (as __nvc_vec4op)
      const int nwords = (result_size + 63) / 64;
      const jit_value_t all = jit_value_from_int64(~UINT64_C(0));
      jit_value_t ares = irgen_get_slot(g, n, 0), bres = irgen_get_slot(g, n, 1);
      irgen_alloc_wide(g, ares, bres, nwords);

      jit_value_t at = irgen_alloc_temp(g), bt = irgen_alloc_temp(g);
      j_and(g, at, atest, jit_value_from_int64(1));
      j_and(g, bt, btest, jit_value_from_int64(1));

      jit_value_t nb = irgen_alloc_temp(g), known = irgen_alloc_temp(g);
      j_xor(g, nb, bt, jit_value_from_int64(1));
      j_and(g, known, at, nb);

      jit_value_t selt = irgen_alloc_temp(g), self = irgen_alloc_temp(g);
      jit_value_t t1 = irgen_alloc_temp(g);
      j_cmp(g, JIT_CC_NE, known, jit_value_from_int64(0));
      j_cset(g, t1);
      j_neg(g, selt, t1);

      jit_value_t maybe = irgen_alloc_temp(g);
      j_or(g, maybe, at, bt);
      j_cmp(g, JIT_CC_EQ, maybe, jit_value_from_int64(0));
      j_cset(g, t1);
      j_neg(g, self, t1);

      jit_value_t mix = irgen_alloc_temp(g);
      j_or(g, mix, selt, self);
      j_xor(g, mix, mix, all);

      const unsigned temps = g->next_temp;
      for (int i = 0; i < nwords; i++) {
         jit_value_t wat = irgen_wide_word(g, atrue, i);
         jit_value_t waf = irgen_wide_word(g, afalse, i);
         jit_value_t wbt = irgen_wide_word(g, btrue, i);
         jit_value_t wbf = irgen_wide_word(g, bfalse, i);

         jit_value_t diff = irgen_alloc_temp(g), d2 = irgen_alloc_temp(g);
         j_xor(g, diff, wat, waf);
         j_xor(g, d2, wbt, wbf);
         j_or(g, diff, diff, d2);

         jit_value_t ra = irgen_alloc_temp(g), rb = irgen_alloc_temp(g);
         jit_value_t x = irgen_alloc_temp(g), y = irgen_alloc_temp(g);
         jit_value_t mb = irgen_alloc_temp(g);
         j_or(g, mb, wbt, wbf);
         j_or(g, mb, mb, diff);

         j_and(g, ra, wat, selt);
         j_and(g, x, waf, self);
         j_or(g, ra, ra, x);
         j_or(g, y, wat, mb);
         j_and(g, y, y, mix);
         j_or(g, ra, ra, y);

         j_and(g, rb, wbt, selt);
         j_and(g, x, wbf, self);
         j_or(g, rb, rb, x);
         j_and(g, y, mb, mix);
         j_or(g, rb, rb, y);

         j_store(g, JIT_SZ_64, ra, jit_addr_from_value(ares, i * 8));
         j_store(g, JIT_SZ_64, rb, jit_addr_from_value(bres, i * 8));
         g->next_temp = temps;
      }
      return;
   }

   if (result_size > 64) {
      j_send(g, 0, atest);
      j_send(g, 1, btest);
      j_send(g, 2, atrue);
      j_send(g, 3, btrue);
      j_send(g, 4, afalse);
      j_send(g, 5, bfalse);

      macro_vec4op(g, JIT_VEC_TERNARY, result_size);

      j_recv(g, irgen_get_slot(g, n, 0), 0);
      j_recv(g, irgen_get_slot(g, n, 1), 1);
      return;
   }

   jit_value_t known = irgen_alloc_temp(g);
   j_not(g, known, btest);
   j_and(g, known, known, atest);

   jit_value_t is_true = irgen_alloc_temp(g);
   j_cmp(g, JIT_CC_NE, known, jit_value_from_int64(0));
   j_cset(g, is_true);

   jit_value_t maybe = irgen_alloc_temp(g);
   j_or(g, maybe, atest, btest);

   jit_value_t is_false = irgen_alloc_temp(g);
   j_cmp(g, JIT_CC_EQ, maybe, jit_value_from_int64(0));
   j_cset(g, is_false);

   const jit_value_t result_mask = irgen_vector_mask(result_size);
   jit_value_t diff = irgen_alloc_temp(g);
   jit_value_t bdiff = irgen_alloc_temp(g);
   jit_value_t merged_a = irgen_alloc_temp(g);

   j_xor(g, diff, atrue, afalse);
   j_xor(g, bdiff, btrue, bfalse);
   j_or(g, diff, diff, bdiff);
   j_and(g, diff, diff, result_mask);
   jit_value_t merged_b = irgen_alloc_temp(g);
   j_or(g, merged_b, btrue, bfalse);
   j_or(g, merged_b, merged_b, diff);

   j_or(g, merged_a, atrue, merged_b);

   jit_value_t a_false_or_x = irgen_alloc_temp(g);
   jit_value_t b_false_or_x = irgen_alloc_temp(g);
   j_cmp(g, JIT_CC_NE, is_false, jit_value_from_int64(0));
   j_csel(g, a_false_or_x, afalse, merged_a);
   j_csel(g, b_false_or_x, bfalse, merged_b);

   j_cmp(g, JIT_CC_NE, is_true, jit_value_from_int64(0));
   j_csel(g, irgen_get_slot(g, n, 0), atrue, a_false_or_x);
   j_csel(g, irgen_get_slot(g, n, 1), btrue, b_false_or_x);
}

static void irgen_op_jump(jit_irgen_t *g, mir_value_t n)
{
   mir_block_t target = mir_cast_block(mir_get_arg(g->mu, n, 0));
   j_jump(g, JIT_CC_NONE, g->blocks[target.id]);
}

static void irgen_op_fcall(jit_irgen_t *g, mir_value_t n)
{
   irgen_emit_debuginfo(g, n);   // For stack traces

   mir_type_t rtype = mir_get_type(g->mu, n);
   if (mir_is_null(rtype)) {
      // Must call using procedure calling convention
      j_send(g, 0, jit_value_from_int64(0));
      irgen_send_args(g, n, 1);
   }
   else
      irgen_send_args(g, n, 0);

   j_call(g, irgen_get_handle(g, n, 0));

   if (!mir_is_null(rtype)) {
      const int slots = mir_get_slots(g->mu, rtype);
      for (int i = 0; i < slots; i++)
         j_recv(g, irgen_get_slot(g, n, i), i);

      const mir_class_t rclass = mir_get_class(g->mu, rtype);
      const bool wide_vec = (rclass == MIR_TYPE_VEC2 || rclass == MIR_TYPE_VEC4)
         && mir_get_size(g->mu, rtype) > 64;
      g->used_tlab |= rclass == MIR_TYPE_UARRAY
         || rclass == MIR_TYPE_POINTER || wide_vec;
   }
   else {
      irgen_label_t *cont = irgen_alloc_label(g);
      jit_value_t state = irgen_alloc_temp(g);
      j_recv(g, state, 0);
      j_cmp(g, JIT_CC_EQ, state, jit_null_ptr());
      j_jump(g, JIT_CC_T, cont);
      macro_exit(g, JIT_EXIT_FUNC_WAIT);
      irgen_bind_label(g, cont);
   }
}

static void irgen_op_syscall(jit_irgen_t *g, mir_value_t n)
{
   irgen_emit_debuginfo(g, n);   // For stack traces

   irgen_send_args(g, n, 0);
   macro_exit(g, JIT_EXIT_SYSCALL);

   mir_type_t rtype = mir_get_type(g->mu, n);
   if (!mir_is_null(rtype)) {
      const int slots = mir_get_slots(g->mu, rtype);
      for (int i = 0; i < slots; i++)
         j_recv(g, irgen_get_slot(g, n, i), i);
   }
}

static void irgen_pcall_suspend(jit_irgen_t *g, jit_value_t state,
                                irgen_label_t *cont)
{
   jit_value_t pcall_ptr = irgen_pcall_ptr(g);
   j_store(g, JIT_SZ_PTR, state, pcall_ptr);

   j_cmp(g, JIT_CC_EQ, state, jit_null_ptr());
   j_jump(g, JIT_CC_T, cont);

   j_send(g, 0, g->statereg);

   j_ret(g);
}

static void irgen_op_pcall(jit_irgen_t *g, mir_value_t n)
{
   irgen_emit_debuginfo(g, n);   // For stack traces

   // First argument to procedure is suspended state
   j_send(g, 0, jit_value_from_int64(0));

   irgen_send_args(g, n, 1);

   jit_handle_t handle = irgen_get_handle(g, n, 1);
   j_call(g, handle);

   irgen_label_t *cont = irgen_alloc_label(g);

   jit_value_t state = irgen_alloc_temp(g);
   j_recv(g, state, 0);

   mir_block_t resume = mir_cast_block(mir_get_arg(g->mu, n, 0));

   jit_value_t state_ptr = irgen_state_ptr(g);
   j_store(g, JIT_SZ_32, jit_value_from_int64(resume.id), state_ptr);

   irgen_pcall_suspend(g, state, cont);

   irgen_bind_label(g, cont);
   j_jump(g, JIT_CC_NONE, g->blocks[resume.id]);
}

static void irgen_op_resume(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t old_state = irgen_alloc_temp(g);
   j_load(g, JIT_SZ_PTR, old_state, irgen_pcall_ptr(g));

   irgen_label_t *cont = irgen_alloc_label(g);
   j_cmp(g, JIT_CC_EQ, old_state, jit_null_ptr());
   j_jump(g, JIT_CC_T, cont);

   jit_handle_t handle = irgen_get_handle(g, n, 0);

   j_send(g, 0, old_state);
   j_call(g, handle);

   jit_value_t new_state = irgen_alloc_temp(g);
   j_recv(g, new_state, 0);

   irgen_pcall_suspend(g, new_state, cont);

   irgen_bind_label(g, cont);
}

static void irgen_op_wait(jit_irgen_t *g, mir_value_t n)
{
   if (g->statereg.kind != JIT_VALUE_INVALID) {
      mir_block_t target = mir_cast_block(mir_get_arg(g->mu, n, 0));
      jit_value_t ptr = irgen_state_ptr(g);
      j_store(g, JIT_SZ_32, jit_value_from_int64(target.id), ptr);
   }

   if (mir_get_kind(g->mu) == MIR_UNIT_PROCEDURE)
      j_send(g, 0, g->statereg);
   else
      j_send(g, 0, jit_value_from_int64(0));

   j_ret(g);
}

static void irgen_op_sched_process(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t delay = irgen_get_arg(g, n, 0);
   j_send(g, 0, delay);
   macro_exit(g, JIT_EXIT_SCHED_PROCESS);
}

static void irgen_op_sched_inactive(jit_irgen_t *g, mir_value_t n)
{
   macro_exit(g, JIT_EXIT_SCHED_INACTIVE);
}

static void irgen_op_protected_init(jit_irgen_t *g, mir_value_t n)
{
   jit_handle_t handle = irgen_get_handle(g, n, 0);

   irgen_send_args(g, n, 0);
   j_call(g, handle);

   j_recv(g, g->map[n.id], 0);
}

static void irgen_op_reflect_value(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t value = irgen_get_arg(g, n, 0);
   jit_value_t context = irgen_get_arg(g, n, 1);
   jit_value_t locus = irgen_get_arg(g, n, 2);

   j_send(g, 0, context);
   j_send(g, 1, value);
   j_send(g, 2, locus);

   if (mir_count_args(g->mu, n) > 3) {
      mir_value_t bounds = mir_get_arg(g->mu, n, 3);
      const int slots = mir_get_slots(g->mu, mir_get_type(g->mu, bounds));
      if (slots > 1) {
         for (int j = 0; j < slots; j++)
            j_send(g, j + 3, irgen_get_slot(g, bounds, j));
      }
      else
         j_send(g, 3, irgen_get_value(g, bounds));
   }
   else
      j_send(g, 3, value);

   macro_exit(g, JIT_EXIT_REFLECT_VALUE);

   j_recv(g, g->map[n.id], 0);
}

static void irgen_op_reflect_subtype(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t context = irgen_get_arg(g, n, 0);
   jit_value_t locus = irgen_get_arg(g, n, 1);

   j_send(g, 0, context);
   j_send(g, 1, locus);

   if (mir_count_args(g->mu, n) > 2) {
      mir_value_t bounds = mir_get_arg(g->mu, n, 2);
      const int slots = mir_get_slots(g->mu, mir_get_type(g->mu, bounds));
      if (slots > 1) {
         for (int j = 0; j < slots; j++)
            j_send(g, j + 2, irgen_get_slot(g, bounds, j));
      }
      else
         j_send(g, 2, irgen_get_value(g, bounds));
   }

   macro_exit(g, JIT_EXIT_REFLECT_SUBTYPE);

   j_recv(g, g->map[n.id], 0);
}

static void irgen_op_process_init(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t closure = irgen_get_arg(g, n, 0);
   jit_value_t locus = irgen_get_arg(g, n, 1);

   j_send(g, 0, closure);
   j_send(g, 1, locus);
   macro_exit(g, JIT_EXIT_PROCESS_INIT);
}

static void irgen_op_index_check(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg3 = mir_get_arg(g->mu, n, 3);

   jit_value_t value = irgen_get_arg(g, n, 0);
   jit_value_t left  = irgen_get_arg(g, n, 1);
   jit_value_t right = irgen_get_arg(g, n, 2);
   jit_value_t dir   = irgen_get_value(g, arg3);
   jit_value_t locus = irgen_get_arg(g, n, 4);
   jit_value_t hint  = irgen_get_arg(g, n, 5);

   if (!mir_equals(arg3, g->flags))
      j_cmp(g, JIT_CC_EQ, dir, jit_value_from_int64(RANGE_DOWNTO));

   jit_value_t low = irgen_alloc_temp(g);
   j_csel(g, low, right, left);

   jit_value_t high = irgen_alloc_temp(g);
   j_csel(g, high, left, right);

   irgen_label_t *l_pass = irgen_alloc_label(g);

   j_cmp(g, JIT_CC_GE, value, low);
   j_ccmp(g, JIT_CC_LE, value, high);
   j_jump(g, JIT_CC_T, l_pass);

   j_send(g, 0, value);
   j_send(g, 1, left);
   j_send(g, 2, right);
   j_send(g, 3, dir);
   j_send(g, 4, locus);
   j_send(g, 5, hint);
   macro_exit(g, JIT_EXIT_INDEX_FAIL);

   irgen_bind_label(g, l_pass);
}

static void irgen_op_dir_check(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t value = irgen_get_arg(g, n, 0);
   jit_value_t dir   = irgen_get_arg(g, n, 1);
   jit_value_t locus = irgen_get_arg(g, n, 2);

   irgen_label_t *l_pass = irgen_alloc_label(g);

   j_cmp(g, JIT_CC_EQ, value, dir);
   j_jump(g, JIT_CC_T, l_pass);

   j_send(g, 0, value);
   j_send(g, 1, dir);
   j_send(g, 2, locus);
   macro_exit(g, JIT_EXIT_DIR_FAIL);

   irgen_bind_label(g, l_pass);
}

static void irgen_op_range_check(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg0 = mir_get_arg(g->mu, n, 0);
   mir_value_t arg3 = mir_get_arg(g->mu, n, 3);

   jit_value_t value = irgen_get_value(g, arg0);
   jit_value_t left  = irgen_get_arg(g, n, 1);
   jit_value_t right = irgen_get_arg(g, n, 2);
   jit_value_t dir   = irgen_get_value(g, arg3);
   jit_value_t locus = irgen_get_arg(g, n, 4);
   jit_value_t hint  = irgen_get_arg(g, n, 5);

   if (!mir_equals(arg3, g->flags))
      j_cmp(g, JIT_CC_EQ, dir, jit_value_from_int64(RANGE_DOWNTO));

   jit_value_t low = irgen_alloc_temp(g);
   j_csel(g, low, right, left);

   jit_value_t high = irgen_alloc_temp(g);
   j_csel(g, high, left, right);

   irgen_label_t *l_fail = irgen_alloc_label(g);
   irgen_label_t *l_pass = irgen_alloc_label(g);

   if (mir_is(g->mu, arg0, MIR_TYPE_REAL)) {
      j_fcmp(g, JIT_CC_GE, value, low);
      j_fccmp(g, JIT_CC_LE, value, high);
      j_jump(g, JIT_CC_T, l_pass);
   }
   else {
      j_cmp(g, JIT_CC_GE, value, low);
      j_ccmp(g, JIT_CC_LE, value, high);
      j_jump(g, JIT_CC_T, l_pass);
   }

   irgen_bind_label(g, l_fail);
   j_send(g, 0, value);
   j_send(g, 1, left);
   j_send(g, 2, right);
   j_send(g, 3, dir);
   j_send(g, 4, locus);
   j_send(g, 5, hint);
   macro_exit(g, JIT_EXIT_RANGE_FAIL);

   irgen_bind_label(g, l_pass);
}

static void irgen_op_null_check(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t ptr = irgen_get_arg(g, n, 0);
   jit_value_t locus = irgen_get_arg(g, n, 1);

   irgen_label_t *l_pass = irgen_alloc_label(g);

   j_cmp(g, JIT_CC_NE, ptr, jit_value_from_int64(0));
   j_jump(g, JIT_CC_T, l_pass);

   j_send(g, 0, locus);
   macro_exit(g, JIT_EXIT_NULL_DEREF);

   irgen_bind_label(g, l_pass);
}

static void irgen_op_zero_check(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t value = irgen_get_arg(g, n, 0);
   jit_value_t locus = irgen_get_arg(g, n, 1);

   irgen_label_t *l_pass = irgen_alloc_label(g);

   j_cmp(g, JIT_CC_NE, value, jit_value_from_int64(0));
   j_jump(g, JIT_CC_T, l_pass);

   j_send(g, 0, locus);
   macro_exit(g, JIT_EXIT_DIV_ZERO);

   irgen_bind_label(g, l_pass);
}

static void irgen_op_exponent_check(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t value = irgen_get_arg(g, n, 0);
   jit_value_t locus = irgen_get_arg(g, n, 1);

   irgen_label_t *l_pass = irgen_alloc_label(g);

   j_cmp(g, JIT_CC_GE, value, jit_value_from_int64(0));
   j_jump(g, JIT_CC_T, l_pass);

   j_send(g, 0, value);
   j_send(g, 1, locus);
   macro_exit(g, JIT_EXIT_EXPONENT_FAIL);

   irgen_bind_label(g, l_pass);
}

static void irgen_op_length_check(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t llen  = irgen_get_arg(g, n, 0);
   jit_value_t rlen  = irgen_get_arg(g, n, 1);
   jit_value_t locus = irgen_get_arg(g, n, 2);

   // TODO: why isn't this encoded with an enum?
   jit_value_t dim;
   if (mir_count_args(g->mu, n) > 3)
      dim = irgen_get_arg(g, n, 3);
   else
      dim = jit_value_from_int64(0);

   irgen_label_t *l_pass = irgen_alloc_label(g);

   j_cmp(g, JIT_CC_EQ, llen, rlen);
   j_jump(g, JIT_CC_T, l_pass);

   j_send(g, 0, llen);
   j_send(g, 1, rlen);
   j_send(g, 2, dim);
   j_send(g, 3, locus);
   macro_exit(g, JIT_EXIT_LENGTH_FAIL);

   irgen_bind_label(g, l_pass);
}

static void irgen_op_package_init(jit_irgen_t *g, mir_value_t n)
{
   if (mir_count_args(g->mu, n) > 1)
      j_send(g, 0, irgen_get_arg(g, n, 1));
   else
      j_send(g, 0, jit_value_from_int64(0));

   j_call(g, irgen_get_handle(g, n, 0));

   j_recv(g, g->map[n.id], 0);
}

static void irgen_op_link_package(jit_irgen_t *g, mir_value_t n)
{
   jit_handle_t handle = irgen_get_handle(g, n, 0);

   macro_getpriv(g, g->map[n.id], handle);
}

static void irgen_op_link_var(jit_irgen_t *g, mir_value_t n)
{
   jit_handle_t handle = irgen_get_handle(g, n, 0);
   jit_value_t context = irgen_get_arg(g, n, 1);
   ident_t var_name = mir_get_name(g->mu, mir_get_arg(g->mu, n, 2));

   jit_func_t *f = jit_get_func(g->func->jit, handle);
   if (load_acquire(&(f->linktab)) == NULL)
      jit_fill_irbuf(f);

   link_tab_t *tab = f->linktab;
   for (; tab < f->linktab + f->nvars; tab++) {
      if (tab->name == var_name)
         break;
   }

   if (tab == f->linktab + f->nvars) {
      mir_dump(g->mu);
      fatal_trace("variable %s not found in unit %s", istr(var_name),
                  istr(f->name));
   }

   irgen_lea(g, g->map[n.id], jit_addr_from_value(context, tab->offset));
}

static void irgen_op_new(jit_irgen_t *g, mir_value_t n)
{
   mir_type_t elem = mir_get_elem(g->mu, mir_get_type(g->mu, n));

   int headersz = 0;
   if (mir_get_class(g->mu, elem) == MIR_TYPE_UARRAY) {
      headersz = irgen_size_bytes(g, elem);
      elem = mir_get_elem(g->mu, elem);
   }

   jit_value_t bytes = irgen_alloc_temp(g);
   j_mov(g, bytes, jit_value_from_int64(irgen_size_bytes(g, elem)));

   irgen_emit_debuginfo(g, n);   // For out-of-memory stack traces

   if (mir_count_args(g->mu, n) > 0)
      j_mul(g, bytes, bytes, irgen_get_arg(g, n, 0));

   if (headersz > 0)
      j_add(g, bytes, bytes, jit_value_from_int64(headersz));

   macro_galloc(g, g->map[n.id], bytes);

   if (headersz > 0) {
      // Initialise the header to point at the body
      jit_value_t ptr = jit_addr_from_value(g->map[n.id], 0);
      jit_value_t body = irgen_alloc_temp(g);
      j_add(g, body, g->map[n.id], jit_value_from_int64(headersz));
      j_store(g, JIT_SZ_PTR, body, ptr);
   }
}

static void irgen_op_alloc(jit_irgen_t *g, mir_value_t n)
{
   mir_type_t type = mir_get_pointer(g->mu, mir_get_type(g->mu, n));

   const int bytes = irgen_size_bytes(g, type);

   jit_value_t count = irgen_get_arg(g, n, 0);
   jit_value_t total = irgen_alloc_temp(g);
   j_mul(g, total, count, jit_value_from_int64(bytes));

   macro_lalloc(g, g->map[n.id], total);
   g->used_tlab = true;
}

static void irgen_op_all(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t arg = irgen_get_arg(g, n, 0);
   j_mov(g, g->map[n.id], arg);
}

static void irgen_op_closure(jit_irgen_t *g, mir_value_t n)
{
   jit_handle_t handle = irgen_get_handle(g, n, 0);

   int total_slots = 0;
   const int nargs = mir_count_args(g->mu, n);
   for (int i = 1; i < nargs; i++) {
      mir_value_t arg = mir_get_arg(g->mu, n, i);
      total_slots += mir_get_slots(g->mu, mir_get_type(g->mu, arg));
   }

   const size_t size = sizeof(ffi_closure_t)
      + (total_slots - 1) * sizeof(jit_scalar_t);

   jit_value_t ptr = irgen_get_slot(g, n, 0);
   macro_lalloc(g, ptr, jit_value_from_int64(size));
   g->used_tlab = true;

   jit_value_t handle_ptr =
      jit_addr_from_value(ptr, offsetof(ffi_closure_t, handle));
   j_store(g, JIT_SZ_32, jit_value_from_handle(handle), handle_ptr);

   jit_value_t nargs_ptr =
      jit_addr_from_value(ptr, offsetof(ffi_closure_t, nargs));
   j_store(g, JIT_SZ_32, jit_value_from_int64(total_slots), nargs_ptr);

   for (int i = 1, pos = 0; i < nargs; i++) {
      mir_value_t arg = mir_get_arg(g->mu, n, i);
      const int slots = mir_get_slots(g->mu, mir_get_type(g->mu, arg));
      for (int j = 0; j < slots; j++) {
         jit_value_t slot_ptr =
            jit_addr_from_value(ptr, offsetof(ffi_closure_t, args[pos++]));
         jit_value_t val = (slots > 1)
            ? irgen_get_slot(g, arg, j)
            : irgen_get_value(g, arg);
         if (jit_value_is_addr(val)) {
            jit_value_t tmp = irgen_alloc_temp(g);
            irgen_lea(g, tmp, val);
            val = tmp;
         }
         j_store(g, JIT_SZ_64, val, slot_ptr);
      }
   }
}

static void irgen_op_resolution_wrapper(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t closure = irgen_get_arg(g, n, 0);

   jit_value_t base = irgen_get_slot(g, n, 0);
   j_mov(g, base, closure);

   jit_value_t nlits = irgen_get_slot(g, n, 1);
   j_mov(g, nlits, irgen_get_arg(g, n, 1));

   mir_type_t type = mir_get_base(g->mu, mir_get_type(g->mu, n));

   uint32_t flagbits = 0;
   if (mir_get_class(g->mu, type) == MIR_TYPE_POINTER)
      flagbits |= R_COMPOSITE;
   else if (mir_get_class(g->mu, type) == MIR_TYPE_CARRAY)
      flagbits |= R_BLOB;   // Resolves whole values of nlits elements

   jit_value_t flags = irgen_get_slot(g, n, 2);
   j_mov(g, flags, jit_value_from_int64(flagbits));
}

static void irgen_op_init_signal(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t count = irgen_get_arg(g, n, 0);
   jit_value_t size  = irgen_get_arg(g, n, 1);
   mir_value_t val_arg = mir_get_arg(g->mu, n, 2);
   jit_value_t value = irgen_get_arg(g, n, 2);
   jit_value_t flags = irgen_get_arg(g, n, 3);
   jit_value_t locus = irgen_get_arg(g, n, 4);

   jit_value_t byteoff;
   if (mir_count_args(g->mu, n) > 5)
      byteoff = irgen_get_arg(g, n, 5);
   else
      byteoff = jit_value_from_int64(0);

   if (mir_is_vector(g->mu, val_arg)) {
      jit_value_t abits = irgen_get_arg_slot(g, n, 2, 0);
      jit_value_t bbits = mir_is(g->mu, val_arg, MIR_TYPE_VEC4)
         ? irgen_get_arg_slot(g, n, 2, 1) : jit_value_from_int64(0);

      j_send(g, 0, count);
      j_send(g, 1, abits);
      j_send(g, 2, bbits);
      j_send(g, 3, flags);
      j_send(g, 4, locus);
      j_send(g, 5, byteoff);

      macro_exit(g, JIT_EXIT_INIT_PACKED);

      jit_value_t shared = irgen_get_slot(g, n, 0);
      jit_value_t offset = irgen_get_slot(g, n, 1);

      j_recv(g, shared, 0);
      j_mov(g, offset, jit_value_from_int64(0));
      return;
   }

   jit_value_t scalar = irgen_is_scalar(g, n, 2);

   j_send(g, 0, count);
   j_send(g, 1, size);
   j_send(g, 2, value);
   j_send(g, 3, flags);
   j_send(g, 4, locus);
   j_send(g, 5, byteoff);
   j_send(g, 6, scalar);

   macro_exit(g, JIT_EXIT_INIT_SIGNAL);

   jit_value_t shared = irgen_get_slot(g, n, 0);
   jit_value_t offset = irgen_get_slot(g, n, 1);

   j_recv(g, shared, 0);
   j_mov(g, offset, jit_value_from_int64(0));
}

static void irgen_op_alias_signal(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t offset = irgen_get_arg_slot(g, n, 0, 1);
   jit_value_t locus  = irgen_get_arg(g, n, 1);

   j_send(g, 0, shared);
   j_send(g, 1, offset);
   j_send(g, 2, locus);

   macro_exit(g, JIT_EXIT_ALIAS_SIGNAL);
}

static void irgen_op_map_signal(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t src_ss  = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t src_off = irgen_get_arg_slot(g, n, 0, 1);
   jit_value_t dst_ss  = irgen_get_arg_slot(g, n, 1, 0);
   jit_value_t dst_off = irgen_get_arg_slot(g, n, 1, 1);
   jit_value_t count   = irgen_get_arg(g, n, 2);

   j_send(g, 0, src_ss);
   j_send(g, 1, src_off);
   j_send(g, 2, dst_ss);
   j_send(g, 3, dst_off);
   j_send(g, 4, count);

   macro_exit(g, JIT_EXIT_MAP_SIGNAL);
}

static void irgen_op_map_const(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t initval   = irgen_get_arg(g, n, 0);
   jit_value_t dst_ss    = irgen_get_arg_slot(g, n, 1, 0);
   jit_value_t dst_off   = irgen_get_arg_slot(g, n, 1, 1);
   jit_value_t dst_count = irgen_get_arg(g, n, 2);

   jit_value_t scalar = irgen_is_scalar(g, n, 0);
   jit_value_t event = mir_count_args(g->mu, n) > 3
      ? irgen_get_arg(g, n, 3) : jit_value_from_int64(0);

   j_send(g, 0, dst_ss);
   j_send(g, 1, dst_off);
   j_send(g, 2, initval);
   j_send(g, 3, dst_count);
   j_send(g, 4, scalar);
   j_send(g, 5, event);

   macro_exit(g, JIT_EXIT_MAP_CONST);
}

static void irgen_op_resolve_signal(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg(g, n, 0);
   jit_value_t resfn  = irgen_get_arg(g, n, 1);

   j_send(g, 0, shared);
   j_send(g, 1, resfn);

   macro_exit(g, JIT_EXIT_RESOLVE_SIGNAL);
}

static void irgen_op_unreachable(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t locus;
   if (mir_count_args(g->mu, n) > 0)
      locus = irgen_get_arg(g, n, 0);
   else
      locus = jit_value_from_int64(0);

   j_send(g, 0, locus);
   macro_exit(g, JIT_EXIT_UNREACHABLE);
}

static void irgen_op_report(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t severity = irgen_get_arg(g, n, 0);
   jit_value_t msg      = irgen_get_arg(g, n, 1);
   jit_value_t length   = irgen_get_arg(g, n, 2);
   jit_value_t locus    = irgen_get_arg(g, n, 3);

   j_send(g, 0, msg);
   j_send(g, 1, length);
   j_send(g, 2, severity);
   j_send(g, 3, locus);
   macro_exit(g, JIT_EXIT_REPORT);
}

static void irgen_op_tcheck(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t stamp = irgen_get_arg(g, n, 0);
   jit_value_t limit = irgen_get_arg(g, n, 1);
   jit_value_t locus = irgen_get_arg(g, n, 2);

   j_send(g, 0, stamp);
   j_send(g, 1, limit);
   j_send(g, 2, locus);
   macro_exit(g, JIT_EXIT_TCHECK);
}

static void irgen_op_assert(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t severity = irgen_get_arg(g, n, 1);
   jit_value_t locus    = irgen_get_arg(g, n, 4);

   // TODO: having null arguments sucks - why not have optional args?
   jit_value_t msg    = jit_value_from_int64(0);
   jit_value_t length = jit_value_from_int64(0);
   if (!mir_is_null(mir_get_arg(g->mu, n, 2))) {
      msg    = irgen_get_arg(g, n, 2);
      length = irgen_get_arg(g, n, 3);
   }

   jit_value_t hint_left, hint_right, hint_valid;
   if (mir_count_args(g->mu, n) > 5) {
      hint_left  = irgen_get_arg(g, n, 5);
      hint_right = irgen_get_arg(g, n, 6);
      hint_valid = jit_value_from_int64(true);
   }
   else {
      hint_left = hint_right = jit_value_from_int64(0);
      hint_valid = jit_value_from_int64(false);
   }

   irgen_label_t *l_pass = irgen_alloc_label(g);

   mir_value_t arg0 = mir_get_arg(g->mu, n, 0);
   if (!mir_equals(arg0, g->flags)) {
      jit_value_t test = irgen_get_value(g, arg0);
      j_cmp(g, JIT_CC_NE, test, jit_value_from_int64(0));
   }

   j_jump(g, JIT_CC_T, l_pass);

   j_send(g, 0, msg);
   j_send(g, 1, length);
   j_send(g, 2, severity);
   j_send(g, 3, hint_left);
   j_send(g, 4, hint_right);
   j_send(g, 5, hint_valid);
   j_send(g, 6, locus);
   macro_exit(g, JIT_EXIT_ASSERT_FAIL);

   irgen_bind_label(g, l_pass);
}

static void irgen_op_file_open(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg0   = mir_get_arg(g->mu, n, 0);
   jit_value_t file   = irgen_get_value(g, arg0);
   jit_value_t name   = irgen_get_arg(g, n, 1);
   jit_value_t length = irgen_get_arg(g, n, 2);
   jit_value_t kind   = irgen_get_arg(g, n, 3);

   irgen_emit_debuginfo(g, n);   // For stack traces

   mir_type_t file_type = mir_get_elem(g->mu, mir_get_type(g->mu, arg0));
   assert(mir_get_class(g->mu, file_type) == MIR_TYPE_FILE);

   mir_type_t elem_type = mir_get_base(g->mu, file_type);
   int64_t elem_bytes = 1;
   if (mir_get_class(g->mu, elem_type) != MIR_TYPE_UARRAY)
      elem_bytes = MAX(irgen_size_bytes(g, elem_type), 1);

   jit_value_t status = jit_null_ptr();
   if (mir_count_args(g->mu, n) == 5)
      status = irgen_get_arg(g, n, 4);

   j_send(g, 0, status);
   j_send(g, 1, file);
   j_send(g, 2, name);
   j_send(g, 3, length);
   j_send(g, 4, kind);
   j_send(g, 5, jit_value_from_int64(elem_bytes));

   macro_exit(g, JIT_EXIT_FILE_OPEN);
}

static void irgen_op_file_read(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg0 = mir_get_arg(g->mu, n, 0);
   mir_value_t arg1 = mir_get_arg(g->mu, n, 1);

   jit_value_t file = irgen_get_value(g, arg0);
   jit_value_t ptr  = irgen_get_value(g, arg1);

   jit_value_t count = jit_value_from_int64(1);
   if (mir_count_args(g->mu, n) >= 3)
      count = irgen_get_arg(g, n, 2);

   mir_type_t file_type = mir_get_elem(g->mu, mir_get_type(g->mu, arg0));
   assert(mir_get_class(g->mu, file_type) == MIR_TYPE_FILE);

   mir_type_t elem_type = mir_get_base(g->mu, file_type);
   switch (mir_get_class(g->mu, elem_type)) {
   case MIR_TYPE_UARRAY:
   case MIR_TYPE_CARRAY:
      elem_type = mir_get_elem(g->mu, elem_type);
      break;
   default:
      break;
   }

   jit_value_t size = jit_value_from_int64(irgen_size_bytes(g, elem_type));

   j_send(g, 0, file);
   j_send(g, 1, ptr);
   j_send(g, 2, size);
   j_send(g, 3, count);

   macro_exit(g, JIT_EXIT_FILE_READ);

   if (mir_count_args(g->mu, n) >= 4) {
      mir_value_t arg3 = mir_get_arg(g->mu, n, 3);
      mir_type_t out_type = mir_get_elem(g->mu, mir_get_type(g->mu, arg3));
      jit_size_t out_size = irgen_jit_size(g, out_type);

      jit_value_t outarg = irgen_get_value(g, arg3);
      jit_value_t outptr = jit_addr_from_value(outarg, 0);
      jit_value_t len = irgen_alloc_temp(g);
      j_recv(g, len, 0);
      j_store(g, out_size, len, outptr);
   }
}

static void irgen_op_file_write(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg0 = mir_get_arg(g->mu, n, 0);
   mir_value_t arg1 = mir_get_arg(g->mu, n, 1);

   jit_value_t file = irgen_get_value(g, arg0);
   jit_value_t data = irgen_get_value(g, arg1);

   jit_value_t count;
   if (mir_count_args(g->mu, n) > 2)
      count = irgen_get_arg(g, n, 2);
   else
      count = jit_value_from_int64(1);

   mir_type_t file_type = mir_get_elem(g->mu, mir_get_type(g->mu, arg0));
   assert(mir_get_class(g->mu, file_type) == MIR_TYPE_FILE);

   mir_type_t elem_type = mir_get_base(g->mu, file_type);
   switch (mir_get_class(g->mu, elem_type)) {
   case MIR_TYPE_UARRAY:
   case MIR_TYPE_CARRAY:
      elem_type = mir_get_elem(g->mu, elem_type);
      break;
   default:
      break;
   }

   jit_value_t bytes = jit_value_from_int64(irgen_size_bytes(g, elem_type));
   jit_value_t scalar = jit_value_from_int64(mir_is_numeric(g->mu, arg1));

   j_send(g, 0, file);
   j_send(g, 1, data);
   j_send(g, 2, bytes);
   j_send(g, 3, count);
   j_send(g, 4, scalar);

   macro_exit(g, JIT_EXIT_FILE_WRITE);
}

static void irgen_op_package_scope(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t locus = irgen_get_arg(g, n, 0);
   j_send(g, 0, locus);
   j_send(g, 1, jit_value_from_int64(0));
   j_send(g, 2, jit_value_from_int64(SCOPE_PACKAGE));

   macro_exit(g, JIT_EXIT_PUSH_SCOPE);
}

static void irgen_op_array_scope(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t locus = irgen_get_arg(g, n, 0);
   j_send(g, 0, locus);

   const int size = irgen_size_bytes(g, mir_get_type(g->mu, n));
   j_send(g, 1, jit_value_from_int64(size));
   j_send(g, 2, jit_value_from_int64(SCOPE_ARRAY));

   macro_exit(g, JIT_EXIT_PUSH_SCOPE);
}

static void irgen_op_record_scope(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t locus = irgen_get_arg(g, n, 0);
   j_send(g, 0, locus);

   const int size = irgen_size_bytes(g, mir_get_type(g->mu, n));
   j_send(g, 1, jit_value_from_int64(size));
   j_send(g, 2, jit_value_from_int64(SCOPE_RECORD));

   macro_exit(g, JIT_EXIT_PUSH_SCOPE);
}

static void irgen_op_pop_scope(jit_irgen_t *g, mir_value_t n)
{
   macro_exit(g, JIT_EXIT_POP_SCOPE);
}

static void irgen_op_drive_signal(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t offset = irgen_get_arg_slot(g, n, 0, 1);
   jit_value_t count  = irgen_get_arg(g, n, 1);

   j_send(g, 0, shared);
   j_send(g, 1, offset);
   j_send(g, 2, count);
   macro_exit(g, JIT_EXIT_DRIVE_SIGNAL);
}

static void irgen_op_transfer_signal(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t target  = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t toffset = irgen_get_arg_slot(g, n, 0, 1);
   jit_value_t source  = irgen_get_arg_slot(g, n, 1, 0);
   jit_value_t soffset = irgen_get_arg_slot(g, n, 1, 1);
   jit_value_t count   = irgen_get_arg(g, n, 2);
   jit_value_t reject  = irgen_get_arg(g, n, 3);
   jit_value_t after   = irgen_get_arg(g, n, 4);

   j_send(g, 0, target);
   j_send(g, 1, toffset);
   j_send(g, 2, source);
   j_send(g, 3, soffset);
   j_send(g, 4, count);
   j_send(g, 5, after);
   j_send(g, 6, reject);

   macro_exit(g, JIT_EXIT_TRANSFER_SIGNAL);
}

static void irgen_op_resolved(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t offset = irgen_get_arg_slot(g, n, 0, 1);

   jit_value_t data_ptr = irgen_alloc_temp(g);
   irgen_lea(g, data_ptr, jit_addr_from_value(shared, 8));

   mir_type_t type = mir_get_pointer(g->mu, mir_get_type(g->mu, n));

   const int scale = irgen_size_bytes(g, type);
   jit_value_t scaled = irgen_alloc_temp(g);
   j_mul(g, scaled, offset, jit_value_from_int64(scale));

   j_add(g, g->map[n.id], data_ptr, scaled);
}

static void irgen_op_last_value(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t offset = irgen_get_arg_slot(g, n, 0, 1);

   jit_value_t data_ptr = irgen_alloc_temp(g);
   irgen_lea(g, data_ptr, jit_addr_from_value(shared, 8));

   jit_value_t size = irgen_alloc_temp(g);
   j_load(g, JIT_SZ_32, size, jit_addr_from_value(shared, 0));

   jit_value_t last_value = g->map[n.id];
   j_add(g, last_value, data_ptr, size);

   mir_type_t type = mir_get_elem(g->mu, mir_get_type(g->mu, n));

   const int scale = irgen_size_bytes(g, type);
   jit_value_t scaled = irgen_alloc_temp(g);
   j_mul(g, scaled, offset, jit_value_from_int64(scale));
   j_add(g, last_value, last_value, scaled);
}

static void irgen_op_sched_waveform(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t offset = irgen_get_arg_slot(g, n, 0, 1);
   jit_value_t count  = irgen_get_arg(g, n, 1);
   jit_value_t value  = irgen_get_arg(g, n, 2);
   jit_value_t reject = irgen_get_arg(g, n, 3);
   jit_value_t after  = irgen_get_arg(g, n, 4);

   jit_value_t scalar = irgen_is_scalar(g, n, 2);

   j_send(g, 0, shared);
   j_send(g, 1, offset);
   j_send(g, 2, count);
   j_send(g, 3, value);

   const bool zero_delay =
      reject.kind == JIT_VALUE_INT64 && reject.int64 == 0
      && after.kind == JIT_VALUE_INT64 && after.int64 == 0;

   if (zero_delay) {
      // The element size lets the code generator compare with the driver
      // value inline (see cgen_quiet_waveform)
      mir_type_t type = mir_get_type(g->mu, mir_get_arg(g->mu, n, 0));
      int scale = 0;   // Unknown
      if (mir_get_class(g->mu, type) == MIR_TYPE_SIGNAL) {
         mir_type_t elem = mir_get_base(g->mu, type);
         switch (mir_get_class(g->mu, elem)) {
         case MIR_TYPE_INT:
         case MIR_TYPE_REAL:
            scale = irgen_size_bytes(g, elem);
            break;
         default:
            break;
         }
      }

      j_send(g, 4, scalar);
      j_send(g, 5, jit_value_from_int64(scale));

      macro_exit(g, JIT_EXIT_SCHED_ZERO);
   }
   else {
      j_send(g, 4, after);
      j_send(g, 5, reject);
      j_send(g, 6, scalar);

      macro_exit(g, JIT_EXIT_SCHED_WAVEFORM);
   }
}

static void irgen_op_disconnect(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t offset = irgen_get_arg_slot(g, n, 0, 1);
   jit_value_t count  = irgen_get_arg(g, n, 1);
   jit_value_t reject = irgen_get_arg(g, n, 2);
   jit_value_t after  = irgen_get_arg(g, n, 3);

   j_send(g, 0, shared);
   j_send(g, 1, offset);
   j_send(g, 2, count);
   j_send(g, 3, reject);
   j_send(g, 4, after);

   macro_exit(g, JIT_EXIT_DISCONNECT);
}

static uint32_t irgen_packed_send_vec(jit_irgen_t *g, mir_value_t n, int arg)
{
   mir_value_t val = mir_get_arg(g->mu, n, arg);
   mir_type_t vt = mir_get_type(g->mu, val);
   const bool is_scalar = mir_get_size(g->mu, vt) <= 64;
   const bool is_vec2 = mir_get_class(g->mu, vt) == MIR_TYPE_VEC2;

   jit_value_t abits = irgen_get_arg_slot(g, n, arg, 0);
   jit_value_t bbits = is_vec2
      ? jit_value_from_int64(0) : irgen_get_arg_slot(g, n, arg, 1);

   j_send(g, 3, abits);
   j_send(g, 4, bbits);
   return (is_scalar ? PACK_SRC_SCALAR : 0) | (is_vec2 ? PACK_SRC_VEC2 : 0);
}

static void irgen_op_force(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t offset = irgen_get_arg_slot(g, n, 0, 1);
   jit_value_t count  = irgen_get_arg(g, n, 1);
   mir_value_t val    = mir_get_arg(g->mu, n, 2);

   if (mir_is_vector(g->mu, val)) {
      j_send(g, 0, shared);
      j_send(g, 1, offset);
      j_send(g, 2, count);
      const uint32_t sflags = irgen_packed_send_vec(g, n, 2);
      j_send(g, 5, jit_value_from_int64(sflags));
      macro_exit(g, JIT_EXIT_FORCE_PACKED);
      return;
   }

   jit_value_t value  = irgen_get_arg(g, n, 2);
   jit_value_t scalar = irgen_is_scalar(g, n, 2);

   j_send(g, 0, shared);
   j_send(g, 1, offset);
   j_send(g, 2, count);
   j_send(g, 3, value);
   j_send(g, 4, scalar);

   macro_exit(g, JIT_EXIT_FORCE);
}

static void irgen_op_release(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t offset = irgen_get_arg_slot(g, n, 0, 1);
   jit_value_t count  = irgen_get_arg(g, n, 1);

   j_send(g, 0, shared);
   j_send(g, 1, offset);
   j_send(g, 2, count);

   macro_exit(g, JIT_EXIT_RELEASE);
}

static void irgen_op_deposit_signal(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t offset = irgen_get_arg_slot(g, n, 0, 1);
   jit_value_t count  = irgen_get_arg(g, n, 1);
   mir_value_t val    = mir_get_arg(g->mu, n, 2);

   if (mir_is_vector(g->mu, val)) {
      j_send(g, 0, shared);
      j_send(g, 1, offset);
      j_send(g, 2, count);
      uint32_t sflags = irgen_packed_send_vec(g, n, 2);
      mir_value_t sig = mir_get_arg(g->mu, n, 0);
      mir_type_t sig_base = mir_get_base(g->mu, mir_get_type(g->mu, sig));
      const mir_class_t sig_cls = mir_get_class(g->mu, sig_base);
      if (sig_cls == MIR_TYPE_VEC4 || sig_cls == MIR_TYPE_VEC2) {
         const int sig_W = mir_get_size(g->mu, sig_base);
         if (sig_W >= 1 && sig_W <= 64) {
            if (sig_cls == MIR_TYPE_VEC4)
               sflags |= PACK_SRC_DST4;
            sflags |= PACK_SRC_WHOLE | ((uint32_t)sig_W << PACK_SRC_WIDTH_SH);
         }
      }
      j_send(g, 5, jit_value_from_int64(sflags));
      macro_exit(g, JIT_EXIT_DEPOSIT_PACKED);
      return;
   }

   jit_value_t value  = irgen_get_arg(g, n, 2);
   jit_value_t scalar = irgen_is_scalar(g, n, 2);

   j_send(g, 0, shared);
   j_send(g, 1, offset);
   j_send(g, 2, count);
   j_send(g, 3, value);
   j_send(g, 4, scalar);

   macro_exit(g, JIT_EXIT_DEPOSIT_SIGNAL);
}

static void irgen_op_sched_deposit(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t offset = irgen_get_arg_slot(g, n, 0, 1);
   jit_value_t count  = irgen_get_arg(g, n, 1);
   mir_value_t val    = mir_get_arg(g->mu, n, 2);
   jit_value_t after  = irgen_get_arg(g, n, 3);

   if (mir_is_vector(g->mu, val)) {
      j_send(g, 0, shared);
      j_send(g, 1, offset);
      j_send(g, 2, count);
      const uint32_t sflags = irgen_packed_send_vec(g, n, 2);
      j_send(g, 5, jit_value_from_int64(sflags));
      j_send(g, 6, after);
      macro_exit(g, JIT_EXIT_SCHED_DEPOSIT_PACKED);
      return;
   }

   jit_value_t value  = irgen_get_arg(g, n, 2);
   jit_value_t scalar = irgen_is_scalar(g, n, 2);

   j_send(g, 0, shared);
   j_send(g, 1, offset);
   j_send(g, 2, count);
   j_send(g, 3, value);
   j_send(g, 4, scalar);
   j_send(g, 5, after);

   macro_exit(g, JIT_EXIT_SCHED_DEPOSIT);
}

static void irgen_op_put_driver(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t offset = irgen_get_arg_slot(g, n, 0, 1);
   jit_value_t count  = irgen_get_arg(g, n, 1);
   mir_value_t val    = mir_get_arg(g->mu, n, 2);

   if (mir_is_vector(g->mu, val)) {
      j_send(g, 0, shared);
      j_send(g, 1, offset);
      j_send(g, 2, count);
      const uint32_t sflags = irgen_packed_send_vec(g, n, 2);
      j_send(g, 5, jit_value_from_int64(sflags));
      macro_exit(g, JIT_EXIT_PUT_DRIVER_PACKED);
      return;
   }

   jit_value_t value  = irgen_get_arg(g, n, 2);
   jit_value_t scalar = irgen_is_scalar(g, n, 2);

   j_send(g, 0, shared);
   j_send(g, 1, offset);
   j_send(g, 2, count);
   j_send(g, 3, value);
   j_send(g, 4, scalar);

   macro_exit(g, JIT_EXIT_PUT_DRIVER);
}

static void irgen_op_sched_event(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t on = mir_get_arg(g->mu, n, 0);
   if (mir_is_signal(g->mu, on)) {
      jit_value_t shared = irgen_get_slot(g, on, 0);
      jit_value_t offset = irgen_get_slot(g, on, 1);
      jit_value_t count = irgen_get_arg(g, n, 1);

      j_send(g, 0, shared);
      j_send(g, 1, offset);
      j_send(g, 2, count);
      macro_exit(g, JIT_EXIT_SCHED_EVENT);
   }
   else {
      jit_value_t trigger = irgen_get_value(g, on);

      j_send(g, 0, trigger);
      macro_exit(g, JIT_EXIT_ENABLE_TRIGGER);
   }
}

static void irgen_op_clear_event(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t on = mir_get_arg(g->mu, n, 0);
   if (mir_is_signal(g->mu, on)) {
      jit_value_t shared = irgen_get_slot(g, on, 0);
      jit_value_t offset = irgen_get_slot(g, on, 1);
      jit_value_t count = irgen_get_arg(g, n, 1);

      j_send(g, 0, shared);
      j_send(g, 1, offset);
      j_send(g, 2, count);
      macro_exit(g, JIT_EXIT_CLEAR_EVENT);
   }
   else {
      jit_value_t trigger = irgen_get_value(g, on);

      j_send(g, 0, trigger);
      macro_exit(g, JIT_EXIT_DISABLE_TRIGGER);
   }
}

static void irgen_op_sched_active(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t on = mir_get_arg(g->mu, n, 0);
   jit_value_t shared = irgen_get_slot(g, on, 0);
   jit_value_t offset = irgen_get_slot(g, on, 1);
   jit_value_t count = irgen_get_arg(g, n, 1);

   j_send(g, 0, shared);
   j_send(g, 1, offset);
   j_send(g, 2, count);
   macro_exit(g, JIT_EXIT_SCHED_ACTIVE);
}

static void irgen_op_event(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t offset = irgen_get_arg_slot(g, n, 0, 1);
   jit_value_t count  = irgen_get_arg(g, n, 1);

   jit_value_t flags = irgen_alloc_temp(g);
   j_load(g, JIT_SZ_32, flags, jit_addr_from_value(shared, 4));

   jit_value_t cachebit = jit_value_from_int64(SIG_F_CACHE_EVENT);
   jit_value_t cacheflag = irgen_alloc_temp(g);
   j_and(g, cacheflag, flags, cachebit);

   irgen_label_t *l_slow = irgen_alloc_label(g);
   irgen_label_t *l_cont = irgen_alloc_label(g);

   j_cmp(g, JIT_CC_EQ, cacheflag, jit_value_from_int64(0));
   j_jump(g, JIT_CC_T, l_slow);

   jit_value_t eventbit = jit_value_from_int64(SIG_F_EVENT_FLAG);
   jit_value_t eventflag = irgen_alloc_temp(g);
   j_and(g, eventflag, flags, eventbit);

   jit_value_t shift = jit_value_from_int64(ilog2(SIG_F_EVENT_FLAG));
   j_asr(g, g->map[n.id], eventflag, shift);

   j_jump(g, JIT_CC_NONE, l_cont);

   irgen_bind_label(g, l_slow);

   j_send(g, 0, shared);
   j_send(g, 1, offset);
   j_send(g, 2, count);
   macro_exit(g, JIT_EXIT_TEST_EVENT);

   j_recv(g, g->map[n.id], 0);

   irgen_bind_label(g, l_cont);
}

static void irgen_op_active(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t offset = irgen_get_arg_slot(g, n, 0, 1);
   jit_value_t count  = irgen_get_arg(g, n, 1);

   j_send(g, 0, shared);
   j_send(g, 1, offset);
   j_send(g, 2, count);
   macro_exit(g, JIT_EXIT_TEST_ACTIVE);

   j_recv(g, g->map[n.id], 0);
}

#define FRAME_MAX_SLOTS 48   // Arguments of the probe exit after the location

static bool irgen_frame_class(jit_irgen_t *g, mir_type_t type, bool is_param,
                              frame_var_t *v)
{
   // Says how the value of a variable or parameter of this type is passed
   // to the probe exit, or false if it is not
   const mir_class_t class = mir_get_class(g->mu, type);
   switch (class) {
   case MIR_TYPE_INT:
   case MIR_TYPE_OFFSET:
      {
         const mir_repr_t repr = mir_get_repr(g->mu, type);
         v->class     = FRAME_INT;
         v->carrier   = is_param ? FRAME_VALUE : FRAME_MEM;
         v->nslots    = 1;
         v->bits      = irgen_repr_bits(repr);
         v->size      = ALIGN_UP(v->bits, 8) / 8;
         v->is_signed = irgen_repr_signed(repr);
         return true;
      }

   case MIR_TYPE_REAL:
      v->class   = FRAME_REAL;
      v->carrier = is_param ? FRAME_VALUE : FRAME_MEM;
      v->nslots  = 1;
      v->bits    = 64;
      return true;

   case MIR_TYPE_VEC2:
   case MIR_TYPE_VEC4:
      v->class     = class == MIR_TYPE_VEC2 ? FRAME_VEC2 : FRAME_VEC4;
      v->carrier   = is_param ? FRAME_SLOTS : FRAME_MEM;
      v->nslots    = is_param ? mir_get_slots(g->mu, type) : 1;
      v->bits      = mir_get_size(g->mu, type);
      v->is_signed = mir_get_signed(g->mu, type);
      return true;

   case MIR_TYPE_UARRAY:
      if (mir_get_class(g->mu, mir_get_elem(g->mu, type)) == MIR_TYPE_SIGNAL)
         return false;

      v->class   = FRAME_UARRAY;
      v->carrier = is_param ? FRAME_SLOTS : FRAME_MEM;
      v->nslots  = is_param ? mir_get_slots(g->mu, type) : 1;
      v->ndims   = mir_get_dims(g->mu, type);
      return true;

   case MIR_TYPE_CARRAY:
      if (is_param)
         return false;
      v->class   = FRAME_CARRAY;
      v->carrier = FRAME_MEM;
      v->nslots  = 1;
      return true;

   case MIR_TYPE_RECORD:
      if (is_param)
         return false;
      v->class   = FRAME_RECORD;
      v->carrier = FRAME_MEM;
      v->nslots  = 1;
      return true;

   case MIR_TYPE_CONTEXT:
      // A class handle (or a virtual interface, which the debugger finds out)
      v->class   = FRAME_OBJECT;
      v->carrier = is_param ? FRAME_VALUE : FRAME_MEM;
      v->nslots  = 1;
      return true;

   case MIR_TYPE_POINTER:
      if (!is_param)
         return false;
      v->class   = FRAME_POINTER;
      v->carrier = FRAME_PTR;
      v->nslots  = 1;
      return true;

   default:
      return false;
   }
}

static frame_layout_t *irgen_frame_layout(jit_irgen_t *g)
{
   // The parameters and variables that the user declared in a subprogram,
   // which the probe passes to the debugger when it is armed
   if (g->have_frame)
      return g->frame;

   g->have_frame = true;

   switch (mir_get_kind(g->mu)) {
   case MIR_UNIT_FUNCTION:
   case MIR_UNIT_PROCEDURE:
      break;
   default:
      return NULL;
   }

   object_t *object = mir_get_object(g->mu);
   if (object == NULL)
      return NULL;

   const int nvars = mir_count_vars(g->mu);
   const int nparams = mir_count_params(g->mu);

   frame_var_t *list LOCAL =
      xmalloc_array(nvars + nparams, sizeof(frame_var_t));
   int count = 0, nslots = 0;

   for (int i = 0; i < nparams && nslots < FRAME_MAX_SLOTS; i++) {
      mir_value_t p = mir_get_param(g->mu, i);
      ident_t name = mir_get_name(g->mu, p);
      if (name == NULL)
         continue;

      // A parameter that is copied to a variable is shown as the variable
      bool copied = false;
      for (int j = 0; j < nvars && !copied; j++)
         copied = mir_get_name(g->mu, mir_get_var(g->mu, j)) == name;

      bool is_param;
      frame_var_t v = { .name = name, .is_param = true };
      if (copied || !frame_find_decl(object, name, &is_param)
          || !irgen_frame_class(g, mir_get_type(g->mu, p), true, &v)
          || nslots + v.nslots > FRAME_MAX_SLOTS)
         continue;

      v.first = 1 + nslots;
      v.index = i;
      nslots += v.nslots;
      list[count++] = v;
   }

   for (int i = 0; i < nvars && nslots < FRAME_MAX_SLOTS; i++) {
      mir_value_t var = mir_get_var(g->mu, i);
      if (mir_get_var_flags(g->mu, var) & MIR_VAR_TEMP)
         continue;

      ident_t name = mir_get_name(g->mu, var);
      if (name == NULL)
         continue;

      bool is_param = false;
      frame_var_t v = { .name = name };
      if (!frame_find_decl(object, name, &is_param)
          || !irgen_frame_class(g, mir_get_var_type(g->mu, var), false, &v)
          || nslots + v.nslots > FRAME_MAX_SLOTS)
         continue;

      v.is_param = is_param;
      v.first = 1 + nslots;
      v.index = i;
      nslots += v.nslots;
      list[count++] = v;
   }

   if (count == 0)
      return NULL;

   frame_layout_t *l = xmalloc_flex(sizeof(frame_layout_t), count,
                                    sizeof(frame_var_t));
   l->count  = count;
   l->nslots = nslots;
   memcpy(l->vars, list, count * sizeof(frame_var_t));

   store_release(&(g->func->frame), l);
   return (g->frame = l);
}

static void irgen_probe_frame(jit_irgen_t *g, frame_layout_t *l)
{
   // The variables of the frame follow the location in the arguments
   for (unsigned i = 0; i < l->count; i++) {
      const frame_var_t *v = &(l->vars[i]);

      if (v->carrier == FRAME_MEM) {
         // The address of the variable
         mir_value_t var = mir_get_var(g->mu, v->index);
         jit_value_t addr = irgen_get_value(g, var);
         if (jit_value_is_addr(addr)) {
            // Held in the context struct: take the address
            jit_value_t tmp = irgen_alloc_temp(g);
            j_lea(g, tmp, addr);
            addr = tmp;
         }
         // else a stack variable: the register holds its address
         j_send(g, v->first, addr);
      }
      else {
         mir_value_t p = mir_get_param(g->mu, v->index);
         for (int k = 0; k < v->nslots; k++)
            j_send(g, v->first + k, irgen_get_slot(g, p, k));
      }
   }
}

static void irgen_op_stmt_probe(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t locus = irgen_get_arg(g, n, 0);
   const uint32_t site = irgen_get_const(g, n, 1);

   // Take the exit only if a breakpoint is set on this statement
   jit_value_t armed = irgen_alloc_reg(g, 1);
   jit_value_t addr = {
      .kind  = JIT_ADDR_ABS,
      .int64 = (intptr_t)&(jit_stmt_armed[site < JIT_STMT_SITES ? site : 0]),
   };
   j_load(g, JIT_SZ_8, armed, addr);

   irgen_label_t *l_skip = irgen_alloc_label(g);

   j_cmp(g, JIT_CC_EQ, armed, jit_value_from_int64(0));
   j_jump(g, JIT_CC_T, l_skip);

   j_send(g, 0, locus);

   frame_layout_t *frame = irgen_frame_layout(g);
   if (frame != NULL)
      irgen_probe_frame(g, frame);

   macro_exit(g, JIT_EXIT_STMT_PROBE);

   irgen_bind_label(g, l_skip);
}

static void irgen_op_debug_out(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t value = irgen_get_arg(g, n, 0);

   j_send(g, 0, value);
   macro_exit(g, JIT_EXIT_DEBUG_OUT);
}

static void irgen_op_last_event(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t offset = irgen_get_arg_slot(g, n, 0, 1);

   jit_value_t count;
   if (mir_count_args(g->mu, n) > 1)
      count = irgen_get_arg(g, n, 1);
   else
      count = jit_value_from_int64(1);

   j_send(g, 0, shared);
   j_send(g, 1, offset);
   j_send(g, 2, count);
   macro_exit(g, JIT_EXIT_LAST_EVENT);

   j_recv(g, g->map[n.id], 0);
}

static void irgen_op_last_active(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t offset = irgen_get_arg_slot(g, n, 0, 1);

   jit_value_t count;
   if (mir_count_args(g->mu, n) > 1)
      count = irgen_get_arg(g, n, 1);
   else
      count = jit_value_from_int64(1);

   j_send(g, 0, shared);
   j_send(g, 1, offset);
   j_send(g, 2, count);
   macro_exit(g, JIT_EXIT_LAST_ACTIVE);

   j_recv(g, g->map[n.id], 0);
}

static void irgen_op_driving(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t offset = irgen_get_arg_slot(g, n, 0, 1);
   jit_value_t count  = irgen_get_arg(g, n, 1);

   j_send(g, 0, shared);
   j_send(g, 1, offset);
   j_send(g, 2, count);

   macro_exit(g, JIT_EXIT_DRIVING);

   j_recv(g, g->map[n.id], 0);
}

static void irgen_op_driving_value(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t offset = irgen_get_arg_slot(g, n, 0, 1);
   jit_value_t count  = irgen_get_arg(g, n, 1);

   j_send(g, 0, shared);
   j_send(g, 1, offset);
   j_send(g, 2, count);

   macro_exit(g, JIT_EXIT_DRIVING_VALUE);

   j_recv(g, g->map[n.id], 0);
}

static void irgen_op_cover_increment(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t counters = irgen_get_arg(g, n, 0);
   uint32_t tag = irgen_get_const(g, n, 1);
   jit_value_t mem = jit_addr_from_value(counters, tag * sizeof(int32_t));

   macro_sadd(g, JIT_SZ_32, mem, jit_value_from_int64(1));
}

static void irgen_op_cover_toggle(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t offset = irgen_get_arg_slot(g, n, 0, 1);
   jit_value_t count  = irgen_get_arg(g, n, 1);
   uint32_t tag = irgen_get_const(g, n, 2);

   j_send(g, 0, shared);
   j_send(g, 1, offset);
   j_send(g, 2, count);
   j_send(g, 3, jit_value_from_int64(tag));
   macro_exit(g, JIT_EXIT_COVER_TOGGLE);
}

static void irgen_op_cover_state(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg(g, n, 0);
   jit_value_t low = irgen_get_arg(g, n, 1);
   uint32_t tag = irgen_get_const(g, n, 2);

   j_send(g, 0, shared);
   j_send(g, 1, low);
   j_send(g, 2, jit_value_from_int64(tag));
   macro_exit(g, JIT_EXIT_COVER_STATE);
}

static void irgen_op_enter_state(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t state = irgen_get_arg(g, n, 0);

   jit_value_t strong;
   if (mir_count_args(g->mu, n) > 1)
      strong = irgen_get_arg(g, n, 1);
   else
      strong = jit_value_from_int64(0);

   j_send(g, 0, state);
   j_send(g, 1, strong);
   macro_exit(g, JIT_EXIT_ENTER_STATE);
}

static void irgen_op_function_trigger(jit_irgen_t *g, mir_value_t n)
{
   jit_handle_t handle = irgen_get_handle(g, n, 0);

   const int nargs = mir_count_args(g->mu, n);

   int nslots = 0;
   for (int i = 1; i < nargs; i++) {
      mir_type_t type = mir_get_type(g->mu, mir_get_arg(g->mu, n, i));
      nslots += mir_get_slots(g->mu, type);
   }

   j_send(g, 0, jit_value_from_handle(handle));
   j_send(g, 1, jit_value_from_int64(nslots));
   irgen_send_args(g, n, 2);

   macro_exit(g, JIT_EXIT_FUNCTION_TRIGGER);

   j_recv(g, g->map[n.id], 0);
}

static void irgen_op_or_trigger(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t left = irgen_get_arg(g, n, 0);
   jit_value_t right = irgen_get_arg(g, n, 1);

   j_send(g, 0, left);
   j_send(g, 1, right);

   macro_exit(g, JIT_EXIT_OR_TRIGGER);

   j_recv(g, g->map[n.id], 0);
}

static void irgen_op_cmp_trigger(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t offset = irgen_get_arg_slot(g, n, 0, 1);
   jit_value_t right = irgen_get_arg(g, n, 1);

   j_send(g, 0, shared);
   j_send(g, 1, offset);
   j_send(g, 2, right);

   macro_exit(g, JIT_EXIT_CMP_TRIGGER);

   j_recv(g, g->map[n.id], 0);
}

static void irgen_op_level_trigger(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t offset = irgen_get_arg_slot(g, n, 0, 1);
   jit_value_t count = irgen_get_arg(g, n, 1);

   j_send(g, 0, shared);
   j_send(g, 1, offset);
   j_send(g, 2, count);

   macro_exit(g, JIT_EXIT_LEVEL_TRIGGER);

   j_recv(g, g->map[n.id], 0);
}

static void irgen_op_add_trigger(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t trigger = irgen_get_arg(g, n, 0);

   j_send(g, 0, trigger);
   macro_exit(g, JIT_EXIT_ADD_TRIGGER);
}

static void irgen_op_bind_foreign(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t spec   = irgen_get_arg(g, n, 0);
   jit_value_t length = irgen_get_arg(g, n, 1);

   jit_value_t locus, region;
   if (mir_count_args(g->mu, n) > 2) {
      locus  = irgen_get_arg(g, n, 2);
      region = irgen_get_arg(g, n, 3);
   }
   else
      locus = region = jit_value_from_int64(0);

   j_send(g, 0, spec);
   j_send(g, 1, length);
   j_send(g, 2, locus);
   j_send(g, 3, region);
   macro_exit(g, JIT_EXIT_BIND_FOREIGN);

   int pslot = 0;
   if (mir_is_null(mir_get_result(g->mu)))
      j_send(g, pslot++, jit_value_from_int64(0));    // Procedure state

   const int nparams = mir_count_params(g->mu);
   for (int i = 0; i < nparams; i++) {
      mir_value_t p = mir_get_param(g->mu, i);
      const int slots = mir_get_slots(g->mu, mir_get_type(g->mu, p));
      if (unlikely(pslot + slots >= JIT_MAX_ARGS))
         fatal("foreign subprogram %s requires more than the maximum supported "
               "%d arguments", istr(mir_get_name(g->mu, MIR_NULL_VALUE)),
               JIT_MAX_ARGS);

      jit_value_t r = irgen_get_value(g, p);
      j_send(g, pslot++, r);
      for (int j = 1; j < slots; j++)
         j_send(g, pslot++, irgen_get_slot(g, p, j));
   }

   macro_reexec(g);
}

static void irgen_op_instance_name(jit_irgen_t *g, mir_value_t n)
{
   irgen_send_args(g, n, 0);

   macro_exit(g, JIT_EXIT_INSTANCE_NAME);

   const int slots = mir_get_slots(g->mu, mir_get_type(g->mu, n));
   for (int i = 0; i < slots; i++)
      j_recv(g, irgen_get_slot(g, n, i), i);
}

static void irgen_op_bind_external(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t locus = irgen_get_arg(g, n, 0);
   mir_value_t scope = mir_get_arg(g->mu, n, 1);

   jit_handle_t handle = JIT_HANDLE_INVALID;
   if (!mir_is_null(scope))
      handle = irgen_get_handle(g, n, 1);

   j_send(g, 0, locus);
   j_send(g, 1, jit_value_from_handle(handle));

   const int nargs = mir_count_args(g->mu, n);
   for (int i = 2; i < nargs; i++)
      j_send(g, i, irgen_get_arg(g, n, i));

   macro_exit(g, JIT_EXIT_BIND_EXTERNAL);

   j_recv(g, g->map[n.id], 0);
}

static void irgen_op_load_packed(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t sig   = mir_get_arg(g->mu, n, 0);
   mir_value_t off_v = mir_get_arg(g->mu, n, 1);
   mir_value_t cnt_v = mir_get_arg(g->mu, n, 2);
   mir_value_t last_v = mir_get_arg(g->mu, n, 3);

   mir_type_t sig_base = mir_get_base(g->mu, mir_get_type(g->mu, sig));
   const int sig_W = mir_get_size(g->mu, sig_base);
   const int nwords = (sig_W + 63) / 64;
   const size_t wbytes = (size_t)nwords * sizeof(uint64_t);
   const bool sig_is4 = mir_get_class(g->mu, sig_base) == MIR_TYPE_VEC4;
   const size_t snapsz = (sig_is4 ? 2 : 1) * wbytes;

   mir_type_t res_t = mir_get_type(g->mu, n);
   const int res_W = mir_get_size(g->mu, res_t);
   const bool res_is4 = mir_get_class(g->mu, res_t) == MIR_TYPE_VEC4;

   jit_value_t shared = irgen_get_arg_slot(g, n, 0, 0);
   jit_value_t abits = irgen_get_slot(g, n, 0);
   jit_value_t bbits = res_is4
      ? irgen_get_slot(g, n, 1) : (jit_value_t){ .kind = JIT_VALUE_INVALID };

   jit_value_t base = irgen_alloc_temp(g);
   int64_t last_c;
   if (mir_get_const(g->mu, last_v, &last_c))
      irgen_lea(g, base, jit_addr_from_value(shared, 8 + (last_c ? snapsz : 0)));
   else {
      jit_value_t data = irgen_alloc_temp(g);
      irgen_lea(g, data, jit_addr_from_value(shared, 8));
      jit_value_t off = irgen_alloc_temp(g);
      j_mul(g, off, irgen_get_value(g, last_v), jit_value_from_int64(snapsz));
      j_add(g, base, data, off);
   }

   int64_t off_c = 0, cnt_c = 0;
   const bool off_known = mir_get_const(g->mu, off_v, &off_c);
   const bool cnt_known = mir_get_const(g->mu, cnt_v, &cnt_c);

   if (sig_W <= 64) {
      if (off_known && cnt_known && off_c == 0 && cnt_c == sig_W
          && res_W == sig_W) {
         j_load(g, JIT_SZ_64, abits, jit_addr_from_value(base, 0));
         if (res_is4) {
            if (sig_is4)
               j_load(g, JIT_SZ_64, bbits, jit_addr_from_value(base, 8));
            else
               j_mov(g, bbits, jit_value_from_int64(0));
         }
         return;
      }

      jit_value_t sa = irgen_alloc_temp(g);
      j_load(g, JIT_SZ_64, sa, jit_addr_from_value(base, 0));

      jit_value_t align = irgen_alloc_temp(g);
      jit_value_t bitpos = irgen_alloc_temp(g);
      j_sub(g, align, jit_value_from_int64(sig_W), irgen_get_value(g, cnt_v));
      j_sub(g, bitpos, align, irgen_get_value(g, off_v));

      jit_value_t mask = irgen_vector_mask(res_W);
      jit_value_t atmp = irgen_alloc_temp(g);
      j_shr(g, atmp, sa, bitpos);
      j_and(g, abits, atmp, mask);

      if (res_is4) {
         if (sig_is4) {
            jit_value_t sb = irgen_alloc_temp(g);
            jit_value_t btmp = irgen_alloc_temp(g);
            j_load(g, JIT_SZ_64, sb, jit_addr_from_value(base, 8));
            j_shr(g, btmp, sb, bitpos);
            j_and(g, bbits, btmp, mask);
         }
         else
            j_mov(g, bbits, jit_value_from_int64(0));
      }
      return;
   }

   if (off_known && cnt_known && off_c == 0 && cnt_c == sig_W
       && res_W == sig_W) {
      g->used_tlab = true;
      jit_value_t cnt = irgen_alloc_temp(g);
      if (res_is4) {
         macro_lalloc(g, abits, jit_value_from_int64(2 * wbytes));
         if (sig_is4) {
            j_mov(g, cnt, jit_value_from_int64(2 * wbytes));
            macro_copy(g, abits, base, cnt);
            j_add(g, bbits, abits, jit_value_from_int64(wbytes));
         }
         else {
            j_mov(g, cnt, jit_value_from_int64(wbytes));
            macro_copy(g, abits, base, cnt);
            j_add(g, bbits, abits, jit_value_from_int64(wbytes));
            macro_bzero(g, jit_addr_from_value(bbits, 0), cnt);
         }
      }
      else {
         j_mov(g, cnt, jit_value_from_int64(wbytes));
         macro_lalloc(g, abits, jit_value_from_int64(wbytes));
         macro_copy(g, abits, base, cnt);
      }
      return;
   }

   if (off_known && cnt_known && cnt_c > 0 && res_W <= 64
       && ((sig_W - (int)off_c - (int)cnt_c) % 64) + (int)cnt_c <= 64) {
      const int lsb = sig_W - (int)off_c - (int)cnt_c;
      const int word = lsb / 64, sh = lsb % 64;
      jit_value_t mask = irgen_vector_mask(res_W);
      jit_value_t sa = irgen_alloc_temp(g);
      j_load(g, JIT_SZ_64, sa, jit_addr_from_value(base, word * 8));
      if (sh > 0)
         j_shr(g, sa, sa, jit_value_from_int64(sh));
      j_and(g, abits, sa, mask);

      if (res_is4) {
         if (sig_is4) {
            jit_value_t sb = irgen_alloc_temp(g);
            j_load(g, JIT_SZ_64, sb,
                   jit_addr_from_value(base, (nwords + word) * 8));
            if (sh > 0)
               j_shr(g, sb, sb, jit_value_from_int64(sh));
            j_and(g, bbits, sb, mask);
         }
         else
            j_mov(g, bbits, jit_value_from_int64(0));
      }
      return;
   }

   g->used_tlab = true;
   jit_value_t full_a = irgen_alloc_temp(g);
   jit_value_t cnt = irgen_alloc_temp(g);
   j_mov(g, cnt, jit_value_from_int64(snapsz));
   macro_lalloc(g, full_a, jit_value_from_int64(snapsz));
   macro_copy(g, full_a, base, cnt);

   jit_value_t full_b;
   if (sig_is4) {
      full_b = irgen_alloc_temp(g);
      j_add(g, full_b, full_a, jit_value_from_int64(wbytes));
   }
   else
      full_b = jit_value_from_int64(0);

   j_send(g, 0, full_a);
   j_send(g, 1, full_b);
   j_send(g, 2, jit_value_from_int64(sig_W));
   j_send(g, 3, irgen_get_value(g, off_v));
   macro_vec4op(g, JIT_VEC_EXTRACT, res_W);

   j_recv(g, abits, 0);
   if (res_is4)
      j_recv(g, bbits, 1);
}

// The offsets of an island load or store are constants for RTL islands;
// --sv-engine=fast passes run-time offsets (port slots, the distance of
// the unknown plane) for some nets
typedef struct {
   int64_t     a_c, b_c;   // Constant part
   jit_value_t a_v, b_v;   // Run-time part or JIT_VALUE_INVALID
   bool        has_b;      // Unknown plane present
} irgen_island_off_t;

static void irgen_island_offsets(jit_irgen_t *g, mir_value_t n,
                                 irgen_island_off_t *o)
{
   o->a_c = o->b_c = 0;
   o->a_v = o->b_v = (jit_value_t){ .kind = JIT_VALUE_INVALID };

   mir_value_t a_arg = mir_get_arg(g->mu, n, 1);
   mir_value_t b_arg = mir_get_arg(g->mu, n, 2);
   if (!mir_get_const(g->mu, a_arg, &(o->a_c)))
      o->a_v = irgen_get_value(g, a_arg);

   if (mir_get_const(g->mu, b_arg, &(o->b_c)))
      o->has_b = o->b_c >= 0;
   else {
      o->b_v = irgen_get_value(g, b_arg);
      o->has_b = true;
   }
}

static jit_value_t irgen_island_plane_addr(jit_irgen_t *g, jit_value_t base,
                                           int64_t off_c, jit_value_t off_v,
                                           int64_t extra)
{
   if (off_v.kind == JIT_VALUE_INVALID)
      return jit_addr_from_value(base, off_c + extra);

   jit_value_t ptr = irgen_alloc_temp(g);
   if (jit_value_is_addr(base)) {
      jit_value_t b = irgen_alloc_temp(g);
      irgen_lea(g, b, base);
      j_add(g, ptr, b, off_v);
   }
   else
      j_add(g, ptr, base, off_v);
   return jit_addr_from_value(ptr, off_c + extra);
}

static void irgen_island_addrs(jit_irgen_t *g, jit_value_t state,
                               const irgen_island_off_t *o,
                               mir_value_t elem_arg, size_t wbytes,
                               jit_value_t *a_addr, jit_value_t *b_addr)
{
   int64_t elem_c = 0;
   if (mir_get_const(g->mu, elem_arg, &elem_c)) {
      const int64_t extra = elem_c * (int64_t)wbytes;
      *a_addr = irgen_island_plane_addr(g, state, o->a_c, o->a_v, extra);
      *b_addr = o->has_b
         ? irgen_island_plane_addr(g, state, o->b_c, o->b_v, extra)
         : (jit_value_t){ .kind = JIT_VALUE_INVALID };
   }
   else {
      jit_value_t elem_v = irgen_get_value(g, elem_arg);
      jit_value_t ebytes = irgen_alloc_temp(g);
      j_mul(g, ebytes, elem_v, jit_value_from_int64(wbytes));
      jit_value_t base = irgen_alloc_temp(g);
      if (jit_value_is_addr(state)) {
         // The state may be a constant array: add to its address in a register
         jit_value_t ptr = irgen_alloc_temp(g);
         irgen_lea(g, ptr, state);
         j_add(g, base, ptr, ebytes);
      }
      else
         j_add(g, base, state, ebytes);
      *a_addr = irgen_island_plane_addr(g, base, o->a_c, o->a_v, 0);
      *b_addr = o->has_b
         ? irgen_island_plane_addr(g, base, o->b_c, o->b_v, 0)
         : (jit_value_t){ .kind = JIT_VALUE_INVALID };
   }
}

// The only use of the vector loaded by N is a part-select or a comparison
// later in its block with nothing that could write the state between them,
// so the vector need not be a copy of the state it was loaded from
static bool irgen_load_by_ref(jit_irgen_t *g, mir_value_t n)
{
   const int nops = mir_count_nodes(g->mu, g->curblock);
   for (int j = g->cur_op + 1; j < nops; j++) {
      mir_value_t m = mir_get_node(g->mu, g->curblock, j);
      const mir_op_t op = mir_get_op(g->mu, m);

      bool uses = false;
      const int nargs = mir_count_args(g->mu, m);
      for (int k = 0; k < nargs; k++) {
         mir_value_t a = mir_get_arg(g->mu, m, k);
         uses |= a.tag == MIR_TAG_NODE && a.id == n.id;
      }

      if (uses) {
         switch (op) {
         case MIR_OP_EXTRACT:
            return mir_get_arg(g->mu, m, 0).id == n.id;
         case MIR_OP_BINARY:
            switch ((mir_vec_op_t)irgen_get_enum(g, m, 0)) {
            case MIR_VEC_CASE_EQ:
            case MIR_VEC_CASE_NEQ:
            case MIR_VEC_LOG_EQ:
            case MIR_VEC_LOG_NEQ:
            case MIR_VEC_LT:
            case MIR_VEC_LEQ:
            case MIR_VEC_GT:
            case MIR_VEC_GEQ:
               return true;
            default:
               return false;
            }
         default:
            return false;
         }
      }

      switch (op) {
      case MIR_OP_ISLAND_LOAD:
      case MIR_OP_ISLAND_LOAD_PACKED:
      case MIR_OP_CONST:
      case MIR_OP_CONST_VEC:
      case MIR_OP_ADD:
      case MIR_OP_COMMENT:
         break;
      default:
         return false;
      }
   }

   return false;
}

static void irgen_op_island_load(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t state = irgen_get_arg(g, n, 0);
   irgen_island_off_t off;
   irgen_island_offsets(g, n, &off);

   mir_type_t res_t = mir_get_type(g->mu, n);
   const int W = mir_get_size(g->mu, res_t);
   const int nwords = (W + 63) / 64;
   const size_t wbytes = (size_t)nwords * sizeof(uint64_t);
   const bool res_is4 = mir_get_class(g->mu, res_t) == MIR_TYPE_VEC4;

   jit_value_t a_addr, b_addr;
   irgen_island_addrs(g, state, &off, mir_get_arg(g->mu, n, 3),
                      wbytes, &a_addr, &b_addr);

   jit_value_t abits = irgen_get_slot(g, n, 0);
   jit_value_t bbits = res_is4
      ? irgen_get_slot(g, n, 1) : (jit_value_t){ .kind = JIT_VALUE_INVALID };

   if (W <= 64) {
      j_load(g, JIT_SZ_64, abits, a_addr);
      if (res_is4) {
         if (off.has_b)
            j_load(g, JIT_SZ_64, bbits, b_addr);
         else
            j_mov(g, bbits, jit_value_from_int64(0));
      }
      return;
   }

   if (g->uses[n.id] == 1 && (off.has_b || !res_is4)
       && irgen_load_by_ref(g, n)) {
      // Only a part-select or comparison that follows reads the vector: no
      // copy
      irgen_lea(g, abits, a_addr);
      if (res_is4)
         irgen_lea(g, bbits, b_addr);
      return;
   }

   g->used_tlab = true;
   jit_value_t aptr = irgen_alloc_temp(g);
   irgen_lea(g, aptr, a_addr);
   jit_value_t cnt = irgen_alloc_temp(g);

   if (res_is4) {
      macro_lalloc(g, abits, jit_value_from_int64(2 * wbytes));
      j_mov(g, cnt, jit_value_from_int64(wbytes));
      macro_copy(g, abits, aptr, cnt);
      j_add(g, bbits, abits, jit_value_from_int64(wbytes));
      if (off.has_b) {
         jit_value_t bptr = irgen_alloc_temp(g);
         irgen_lea(g, bptr, b_addr);
         j_mov(g, cnt, jit_value_from_int64(wbytes));
         macro_copy(g, bbits, bptr, cnt);
      }
      else {
         j_mov(g, cnt, jit_value_from_int64(wbytes));
         macro_bzero(g, jit_addr_from_value(bbits, 0), cnt);
      }
   }
   else {
      macro_lalloc(g, abits, jit_value_from_int64(wbytes));
      j_mov(g, cnt, jit_value_from_int64(wbytes));
      macro_copy(g, abits, aptr, cnt);
   }
}

static void irgen_op_island_store(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t state = irgen_get_arg(g, n, 0);
   irgen_island_off_t off;
   irgen_island_offsets(g, n, &off);

   mir_value_t val = mir_get_arg(g->mu, n, 4);
   mir_type_t val_t = mir_get_type(g->mu, val);
   const int W = mir_get_size(g->mu, val_t);
   const int nwords = (W + 63) / 64;
   const size_t wbytes = (size_t)nwords * sizeof(uint64_t);
   const bool val_is4 = mir_get_class(g->mu, val_t) == MIR_TYPE_VEC4;
   const uint64_t top_mask = (W & 63)
      ? ((UINT64_C(1) << (W & 63)) - 1) : ~UINT64_C(0);

   jit_value_t a_addr, b_addr;
   irgen_island_addrs(g, state, &off, mir_get_arg(g->mu, n, 3),
                      wbytes, &a_addr, &b_addr);

   if (W <= 64) {
      jit_value_t va = irgen_get_arg_slot(g, n, 4, 0);
      if (W < 64) {
         jit_value_t ma = irgen_alloc_temp(g);
         j_and(g, ma, va, jit_value_from_int64(top_mask));
         va = ma;
      }
      j_store(g, JIT_SZ_64, va, a_addr);

      if (off.has_b) {
         if (val_is4) {
            jit_value_t vb = irgen_get_arg_slot(g, n, 4, 1);
            if (W < 64) {
               jit_value_t mb = irgen_alloc_temp(g);
               j_and(g, mb, vb, jit_value_from_int64(top_mask));
               vb = mb;
            }
            j_store(g, JIT_SZ_64, vb, b_addr);
         }
         else
            j_store(g, JIT_SZ_64, jit_value_from_int64(0), b_addr);
      }
      return;
   }

   jit_value_t aptr = irgen_alloc_temp(g);
   irgen_lea(g, aptr, a_addr);
   jit_value_t cnt = irgen_alloc_temp(g);
   j_mov(g, cnt, jit_value_from_int64(wbytes));
   macro_copy(g, aptr, irgen_get_arg_slot(g, n, 4, 0), cnt);
   if (W & 63) {
      jit_value_t la = jit_addr_from_value(aptr, (nwords - 1) * 8);
      jit_value_t lw = irgen_alloc_temp(g);
      j_load(g, JIT_SZ_64, lw, la);
      j_and(g, lw, lw, jit_value_from_int64(top_mask));
      j_store(g, JIT_SZ_64, lw, la);
   }

   if (off.has_b) {
      jit_value_t bptr = irgen_alloc_temp(g);
      irgen_lea(g, bptr, b_addr);
      j_mov(g, cnt, jit_value_from_int64(wbytes));
      if (val_is4) {
         macro_copy(g, bptr, irgen_get_arg_slot(g, n, 4, 1), cnt);
         if (W & 63) {
            jit_value_t lb = jit_addr_from_value(bptr, (nwords - 1) * 8);
            jit_value_t lbw = irgen_alloc_temp(g);
            j_load(g, JIT_SZ_64, lbw, lb);
            j_and(g, lbw, lbw, jit_value_from_int64(top_mask));
            j_store(g, JIT_SZ_64, lbw, lb);
         }
      }
      else
         macro_bzero(g, jit_addr_from_value(bptr, 0), cnt);
   }
}

static size_t irgen_island_packed_size(int W, jit_size_t *jsz)
{
   if (W <= 8) {
      *jsz = JIT_SZ_8;
      return 1;
   }
   else if (W <= 16) {
      *jsz = JIT_SZ_16;
      return 2;
   }
   else if (W <= 32) {
      *jsz = JIT_SZ_32;
      return 4;
   }
   else if (W <= 64) {
      *jsz = JIT_SZ_64;
      return 8;
   }
   else {
      *jsz = JIT_SZ_64;
      return (size_t)((W + 63) / 64) * sizeof(uint64_t);
   }
}

static void irgen_op_island_load_packed(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t state = irgen_get_arg(g, n, 0);
   irgen_island_off_t off;
   irgen_island_offsets(g, n, &off);

   mir_type_t res_t = mir_get_type(g->mu, n);
   const int W = mir_get_size(g->mu, res_t);
   jit_size_t jsz;
   const size_t esz = irgen_island_packed_size(W, &jsz);
   const bool res_is4 = mir_get_class(g->mu, res_t) == MIR_TYPE_VEC4;

   jit_value_t a_addr, b_addr;
   irgen_island_addrs(g, state, &off, mir_get_arg(g->mu, n, 3),
                      esz, &a_addr, &b_addr);

   jit_value_t abits = irgen_get_slot(g, n, 0);
   jit_value_t bbits = res_is4
      ? irgen_get_slot(g, n, 1) : (jit_value_t){ .kind = JIT_VALUE_INVALID };

   if (W <= 64) {
      j_uload(g, jsz, abits, a_addr);
      if (res_is4) {
         if (off.has_b)
            j_uload(g, jsz, bbits, b_addr);
         else
            j_mov(g, bbits, jit_value_from_int64(0));
      }
      return;
   }

   if (g->uses[n.id] == 1 && (off.has_b || !res_is4)
       && irgen_load_by_ref(g, n)) {
      irgen_lea(g, abits, a_addr);
      if (res_is4)
         irgen_lea(g, bbits, b_addr);
      return;
   }

   g->used_tlab = true;
   jit_value_t aptr = irgen_alloc_temp(g);
   irgen_lea(g, aptr, a_addr);
   jit_value_t cnt = irgen_alloc_temp(g);

   if (res_is4) {
      macro_lalloc(g, abits, jit_value_from_int64(2 * esz));
      j_mov(g, cnt, jit_value_from_int64(esz));
      macro_copy(g, abits, aptr, cnt);
      j_add(g, bbits, abits, jit_value_from_int64(esz));
      if (off.has_b) {
         jit_value_t bptr = irgen_alloc_temp(g);
         irgen_lea(g, bptr, b_addr);
         j_mov(g, cnt, jit_value_from_int64(esz));
         macro_copy(g, bbits, bptr, cnt);
      }
      else {
         j_mov(g, cnt, jit_value_from_int64(esz));
         macro_bzero(g, jit_addr_from_value(bbits, 0), cnt);
      }
   }
   else {
      macro_lalloc(g, abits, jit_value_from_int64(esz));
      j_mov(g, cnt, jit_value_from_int64(esz));
      macro_copy(g, abits, aptr, cnt);
   }
}

static void irgen_op_island_store_packed(jit_irgen_t *g, mir_value_t n)
{
   jit_value_t state = irgen_get_arg(g, n, 0);
   irgen_island_off_t off;
   irgen_island_offsets(g, n, &off);

   mir_value_t val = mir_get_arg(g->mu, n, 4);
   mir_type_t val_t = mir_get_type(g->mu, val);
   const int W = mir_get_size(g->mu, val_t);
   const int nwords = (W + 63) / 64;
   jit_size_t jsz;
   const size_t esz = irgen_island_packed_size(W, &jsz);
   const bool val_is4 = mir_get_class(g->mu, val_t) == MIR_TYPE_VEC4;
   const uint64_t top_mask = (W & 63)
      ? ((UINT64_C(1) << (W & 63)) - 1) : ~UINT64_C(0);

   jit_value_t a_addr, b_addr;
   irgen_island_addrs(g, state, &off, mir_get_arg(g->mu, n, 3),
                      esz, &a_addr, &b_addr);

   if (W <= 64) {
      jit_value_t va = irgen_get_arg_slot(g, n, 4, 0);
      if (W < 64) {
         jit_value_t ma = irgen_alloc_temp(g);
         j_and(g, ma, va, jit_value_from_int64(top_mask));
         va = ma;
      }
      j_store(g, jsz, va, a_addr);

      if (off.has_b) {
         if (val_is4) {
            jit_value_t vb = irgen_get_arg_slot(g, n, 4, 1);
            if (W < 64) {
               jit_value_t mb = irgen_alloc_temp(g);
               j_and(g, mb, vb, jit_value_from_int64(top_mask));
               vb = mb;
            }
            j_store(g, jsz, vb, b_addr);
         }
         else
            j_store(g, jsz, jit_value_from_int64(0), b_addr);
      }
      return;
   }

   jit_value_t aptr = irgen_alloc_temp(g);
   irgen_lea(g, aptr, a_addr);
   jit_value_t cnt = irgen_alloc_temp(g);
   j_mov(g, cnt, jit_value_from_int64(esz));
   macro_copy(g, aptr, irgen_get_arg_slot(g, n, 4, 0), cnt);
   if (W & 63) {
      jit_value_t la = jit_addr_from_value(aptr, (nwords - 1) * 8);
      jit_value_t lw = irgen_alloc_temp(g);
      j_load(g, JIT_SZ_64, lw, la);
      j_and(g, lw, lw, jit_value_from_int64(top_mask));
      j_store(g, JIT_SZ_64, lw, la);
   }

   if (off.has_b) {
      jit_value_t bptr = irgen_alloc_temp(g);
      irgen_lea(g, bptr, b_addr);
      j_mov(g, cnt, jit_value_from_int64(esz));
      if (val_is4) {
         macro_copy(g, bptr, irgen_get_arg_slot(g, n, 4, 1), cnt);
         if (W & 63) {
            jit_value_t lb = jit_addr_from_value(bptr, (nwords - 1) * 8);
            jit_value_t lbw = irgen_alloc_temp(g);
            j_load(g, JIT_SZ_64, lbw, lb);
            j_and(g, lbw, lbw, jit_value_from_int64(top_mask));
            j_store(g, JIT_SZ_64, lbw, lb);
         }
      }
      else
         macro_bzero(g, jit_addr_from_value(bptr, 0), cnt);
   }
}

static void irgen_op_pack(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg = mir_get_arg(g->mu, n, 0);
   jit_value_t unpacked = irgen_get_value(g, arg);

   jit_value_t abits = irgen_get_slot(g, n, 0);

   jit_value_t bbits = { .kind = JIT_VALUE_INVALID };
   if (mir_is(g->mu, n, MIR_TYPE_VEC4))
      bbits = irgen_get_slot(g, n, 1);

   if (mir_is(g->mu, arg, MIR_TYPE_POINTER)) {
      const int size = mir_get_size(g->mu, mir_get_type(g->mu, n));
      macro_pack(g, unpacked, jit_value_from_int64(size));

      j_recv(g, abits, 0);
      if (bbits.kind != JIT_VALUE_INVALID)
         j_recv(g, bbits, 1);
   }
   else if (bbits.kind == JIT_VALUE_INVALID)
      j_and(g, abits, unpacked, jit_value_from_int64(1));
   else {
      jit_value_t one = jit_value_from_int64(1);
      j_asr(g, bbits, unpacked, one);
      j_and(g, abits, unpacked, one);
      j_and(g, bbits, bbits, one);
   }
}

static void irgen_op_unpack(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg = mir_get_arg(g->mu, n, 0);

   jit_value_t strength = jit_value_from_int64(irgen_get_enum(g, n, 1));

   jit_value_t abits = irgen_get_value(g, arg), bbits;
   if (mir_is(g->mu, arg, MIR_TYPE_REAL) && mir_is_scalar(g->mu, n)) {
      // The value of a real net is the bits of the double
      j_mov(g, g->map[n.id], abits);
      return;
   }
   else if (mir_is(g->mu, arg, MIR_TYPE_VEC4))
      bbits = irgen_get_slot(g, arg, 1);
   else
      bbits = jit_value_from_int64(0);

   if (mir_is_scalar(g->mu, n)) {
      jit_value_t result = g->map[n.id];
      j_shl(g, result, bbits, jit_value_from_int64(1));
      j_or(g, result, abits, result);
      j_or(g, result, result, strength);
   }
   else {
      const int size = mir_get_size(g->mu, mir_get_type(g->mu, arg));
      jit_value_t dest = irgen_get_arg(g, n, 2);
      j_send(g, 0, dest);
      j_send(g, 1, jit_value_from_int64(size));
      j_send(g, 2, strength);
      macro_unpack(g, abits, bbits);
   }
}

static jit_cc_t irgen_vector_cmp(mir_vec_op_t op, bool issigned)
{
   switch (op) {
   case MIR_VEC_LT:      return issigned ? JIT_CC_LT : JIT_CC_C;
   case MIR_VEC_LEQ:     return issigned ? JIT_CC_LE : JIT_CC_NO;
   case MIR_VEC_GT:      return issigned ? JIT_CC_GT : JIT_CC_O;
   case MIR_VEC_GEQ:     return issigned ? JIT_CC_GE : JIT_CC_NC;
   case MIR_VEC_LOG_EQ:  return JIT_CC_EQ;
   case MIR_VEC_LOG_NEQ: return JIT_CC_NE;
   default: should_not_reach_here();
   }
}

static jit_value_t irgen_arith_xbits(jit_irgen_t *g, jit_value_t left,
                                     jit_value_t right, jit_value_t mask)
{
   jit_value_t or = irgen_alloc_temp(g);
   j_or(g, or, left, right);
   jit_value_t zero = jit_value_from_int64(0);
   j_cmp(g, JIT_CC_NE, or, zero);
   jit_value_t result = irgen_alloc_temp(g);
   j_csel(g, result, mask, zero);
   return result;
}

static void irgen_binary_body(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t left = mir_get_arg(g->mu, n, 1);
   mir_value_t right = mir_get_arg(g->mu, n, 2);

   jit_value_t aleft = irgen_get_value(g, left);
   jit_value_t aright = irgen_get_value(g, right);

   const bool is_vec4 = mir_is(g->mu, left, MIR_TYPE_VEC4);

   jit_value_t bleft, bright, xbits;
   if (is_vec4) {
      bleft = irgen_get_slot(g, left, 1);
      bright = irgen_get_slot(g, right, 1);
      xbits = jit_value_from_int64(0);
   }
   else
      xbits = bleft = bright = jit_value_from_int64(0);

   mir_type_t type = mir_get_type(g->mu, left);
   const bool issigned = mir_get_signed(g->mu, type);
   const int size = mir_get_size(g->mu, type);
   assert(mir_get_size(g->mu, mir_get_type(g->mu, right)) == size);

   const mir_vec_op_t op = irgen_get_enum(g, n, 0);

   if (size > 64 && (size + 63) / 64 <= WIDE_INLINE_WORDS
       && (op == MIR_VEC_CASE_EQ || op == MIR_VEC_CASE_NEQ)) {
      // Case equality of wide values: every word of both planes
      // (__nvc_vec4op compares whole words too)
      jit_value_t acc = irgen_alloc_temp(g);
      j_mov(g, acc, jit_value_from_int64(0));
      const unsigned temps = g->next_temp;
      for (int i = 0; i < (size + 63) / 64; i++) {
         jit_value_t diff = irgen_alloc_temp(g);
         j_xor(g, diff, irgen_wide_word(g, aleft, i),
               irgen_wide_word(g, aright, i));
         j_or(g, acc, acc, diff);
         if (is_vec4) {
            j_xor(g, diff, irgen_wide_word(g, bleft, i),
                  irgen_wide_word(g, bright, i));
            j_or(g, acc, acc, diff);
         }
         g->next_temp = temps;   // Words and difference are dead
      }

      j_cmp(g, op == MIR_VEC_CASE_EQ ? JIT_CC_EQ : JIT_CC_NE, acc,
            jit_value_from_int64(0));
      j_cset(g, irgen_get_slot(g, n, 0));
      if (is_vec4)
         j_mov(g, irgen_get_slot(g, n, 1), jit_value_from_int64(0));
      return;
   }

   if (size > 64
       && (op == MIR_VEC_CASE_EQ || op == MIR_VEC_CASE_NEQ
           || (!is_vec4 && (op == MIR_VEC_LOG_EQ || op == MIR_VEC_LOG_NEQ)))) {
      // Equality of values wider than WIDE_INLINE_WORDS words: a loop
      // over the words of both planes.  Two-state values have no unknown
      // bits, so logical and case equality are the same.  The commit of
      // a wide register or packed memory compares it with its next value
      // in every flip-flop sample, which a call of __nvc_vec4op made
      // several times slower
      const int nbytes = ((size + 63) / 64) * 8;
      const bool eq = op == MIR_VEC_CASE_EQ || op == MIR_VEC_LOG_EQ;
      const bool bplanes = is_vec4
         && !(bleft.kind == JIT_VALUE_INT64 && bleft.int64 == 0
              && bright.kind == JIT_VALUE_INT64 && bright.int64 == 0);

      jit_value_t acc = irgen_alloc_temp(g);
      jit_value_t off = irgen_alloc_temp(g);
      j_mov(g, acc, jit_value_from_int64(0));
      j_mov(g, off, jit_value_from_int64(0));

      irgen_label_t *l_loop = irgen_alloc_label(g);
      irgen_bind_label(g, l_loop);

      const unsigned temps = g->next_temp;
      const jit_value_t ptrs[2][2] = {
         { aleft, aright }, { bleft, bright }
      };
      for (int pl = 0; pl < (bplanes ? 2 : 1); pl++) {
         jit_value_t w[2];
         for (int s = 0; s < 2; s++) {
            w[s] = irgen_alloc_temp(g);
            if (ptrs[pl][s].kind == JIT_VALUE_INT64 && ptrs[pl][s].int64 == 0)
               j_mov(g, w[s], jit_value_from_int64(0));
            else {
               jit_value_t addr = irgen_alloc_temp(g);
               j_add(g, addr, ptrs[pl][s], off);
               j_load(g, JIT_SZ_64, w[s], jit_addr_from_value(addr, 0));
            }
         }
         j_xor(g, w[0], w[0], w[1]);
         j_or(g, acc, acc, w[0]);
      }
      g->next_temp = temps;

      j_add(g, off, off, jit_value_from_int64(8));
      j_cmp(g, JIT_CC_LT, off, jit_value_from_int64(nbytes));
      j_jump(g, JIT_CC_T, l_loop);

      j_cmp(g, eq ? JIT_CC_EQ : JIT_CC_NE, acc, jit_value_from_int64(0));
      j_cset(g, irgen_get_slot(g, n, 0));
      if (is_vec4)
         j_mov(g, irgen_get_slot(g, n, 1), jit_value_from_int64(0));
      return;
   }

   if (size > 64 && (size + 63) / 64 <= WIDE_INLINE_WORDS
       && (op == MIR_VEC_LT || op == MIR_VEC_LEQ || op == MIR_VEC_GT
           || op == MIR_VEC_GEQ || op == MIR_VEC_LOG_EQ
           || op == MIR_VEC_LOG_NEQ || op == MIR_VEC_CASEX_EQ
           || op == MIR_VEC_CASEZ_EQ)) {
      // Comparison of vectors in memory, a word at a time (as the
      // comparisons of __nvc_vec4op)
      const int nwords = (size + 63) / 64;
      const jit_value_t zero = jit_value_from_int64(0);
      const jit_value_t all = jit_value_from_int64(~UINT64_C(0));
      jit_value_t ares = irgen_get_slot(g, n, 0);
      jit_value_t bres = is_vec4 ? irgen_get_slot(g, n, 1)
         : (jit_value_t){ .kind = JIT_VALUE_INVALID };

      jit_value_t unknown = irgen_alloc_temp(g), diff = irgen_alloc_temp(g);
      j_mov(g, unknown, zero);
      j_mov(g, diff, zero);

      if (op == MIR_VEC_LOG_EQ || op == MIR_VEC_LOG_NEQ
          || op == MIR_VEC_CASEX_EQ || op == MIR_VEC_CASEZ_EQ) {
         const unsigned temps = g->next_temp;
         for (int i = 0; i < nwords; i++) {
            jit_value_t la = irgen_wide_word(g, aleft, i);
            jit_value_t ra = irgen_wide_word(g, aright, i);
            jit_value_t lb = irgen_wide_word(g, bleft, i);
            jit_value_t rb = irgen_wide_word(g, bright, i);

            jit_value_t x = irgen_alloc_temp(g), um = irgen_alloc_temp(g);
            j_xor(g, x, la, ra);
            if (op == MIR_VEC_CASEZ_EQ) {
               // High impedance bits of either side match anything
               jit_value_t t = irgen_alloc_temp(g);
               j_xor(g, um, la, all);
               j_and(g, um, um, lb);
               j_xor(g, t, ra, all);
               j_and(g, t, t, rb);
               j_or(g, um, um, t);
               jit_value_t y = irgen_alloc_temp(g);
               j_xor(g, y, lb, rb);
               j_or(g, x, x, y);
            }
            else
               j_or(g, um, lb, rb);

            j_xor(g, um, um, all);               // Bits that are compared
            j_and(g, x, x, um);
            j_or(g, diff, diff, x);
            if (op == MIR_VEC_LOG_EQ || op == MIR_VEC_LOG_NEQ) {
               j_xor(g, um, um, all);
               j_or(g, unknown, unknown, um);
            }
            g->next_temp = temps;
         }

         if (op == MIR_VEC_LOG_EQ || op == MIR_VEC_LOG_NEQ) {
            // A known difference decides, else unknown bits make it unknown
            const bool eq = op == MIR_VEC_LOG_EQ;
            jit_value_t x = irgen_alloc_temp(g), u = irgen_alloc_temp(g);
            j_cmp(g, JIT_CC_NE, unknown, zero);
            j_csel(g, x, jit_value_from_int64(1),
                   jit_value_from_int64(eq ? 1 : 0));
            j_cmp(g, JIT_CC_NE, diff, zero);
            j_csel(g, ares, jit_value_from_int64(eq ? 0 : 1), x);
            if (is_vec4) {
               j_cmp(g, JIT_CC_NE, unknown, zero);
               j_cset(g, u);
               j_cmp(g, JIT_CC_NE, diff, zero);
               j_csel(g, bres, zero, u);
            }
         }
         else {
            j_cmp(g, JIT_CC_EQ, diff, zero);
            j_cset(g, ares);
            if (is_vec4)
               j_mov(g, bres, zero);
         }
         return;
      }

      // Ordering of the values when no bit is unknown
      const bool swap = op == MIR_VEC_GT || op == MIR_VEC_LEQ;
      jit_value_t less = irgen_alloc_temp(g);
      j_mov(g, less, zero);
      const unsigned temps = g->next_temp;
      for (int i = 0; i < nwords; i++) {
         jit_value_t x = irgen_alloc_temp(g), y = irgen_alloc_temp(g);
         j_mov(g, x, irgen_wide_word(g, swap ? aright : aleft, i));
         j_mov(g, y, irgen_wide_word(g, swap ? aleft : aright, i));
         if (is_vec4) {
            j_or(g, unknown, unknown, irgen_wide_word(g, bleft, i));
            j_or(g, unknown, unknown, irgen_wide_word(g, bright, i));
         }
         if (issigned && i == nwords - 1) {
            const uint64_t sign = UINT64_C(1) << ((size - 1) % 64);
            j_xor(g, x, x, jit_value_from_int64(sign));
            j_xor(g, y, y, jit_value_from_int64(sign));
         }

         jit_value_t lt = irgen_alloc_temp(g), eq = irgen_alloc_temp(g);
         j_cmp(g, JIT_CC_C, x, y);
         j_cset(g, lt);
         j_cmp(g, JIT_CC_EQ, x, y);
         j_cset(g, eq);
         j_and(g, eq, eq, less);
         j_or(g, less, lt, eq);
         g->next_temp = temps;
      }

      if (op == MIR_VEC_LEQ || op == MIR_VEC_GEQ)
         j_xor(g, less, less, jit_value_from_int64(1));

      if (is_vec4) {
         j_cmp(g, JIT_CC_NE, unknown, zero);
         j_csel(g, ares, jit_value_from_int64(1), less);
         j_cmp(g, JIT_CC_NE, unknown, zero);
         j_cset(g, bres);
      }
      else
         j_mov(g, ares, less);
      return;
   }

   if (size > 64 && (size + 63) / 64 <= ARITH_INLINE_WORDS
       && (op == MIR_VEC_ADD || op == MIR_VEC_SUB)) {
      const int nwords = (size + 63) / 64;
      jit_value_t ares = irgen_get_slot(g, n, 0);
      jit_value_t bres = is_vec4 ? irgen_get_slot(g, n, 1)
         : (jit_value_t){ .kind = JIT_VALUE_INVALID };
      irgen_alloc_wide(g, ares, bres, nwords);
      irgen_wide_addsub(g, ares, bres, aleft, bleft, aright, bright, size,
                        op == MIR_VEC_SUB);
      return;
   }

   if (size > 64 && (size + 63) / 64 <= WIDE_INLINE_WORDS
       && (op == MIR_VEC_BIT_AND || op == MIR_VEC_BIT_OR
           || op == MIR_VEC_BIT_XOR)) {
      // Bitwise operation of vectors in memory, a word at a time (as
      // vec4_and2, vec4_or2 and vec4_xor2)
      const int nwords = (size + 63) / 64;
      jit_value_t ares = irgen_get_slot(g, n, 0);
      jit_value_t bres = is_vec4 ? irgen_get_slot(g, n, 1)
         : (jit_value_t){ .kind = JIT_VALUE_INVALID };
      irgen_alloc_wide(g, ares, bres, nwords);

      const unsigned temps = g->next_temp;
      for (int i = 0; i < nwords; i++) {
         jit_value_t la = irgen_wide_word(g, aleft, i);
         jit_value_t ra = irgen_wide_word(g, aright, i);
         jit_value_t a = irgen_alloc_temp(g);
         if (!is_vec4) {
            if (op == MIR_VEC_BIT_AND)
               j_and(g, a, la, ra);
            else if (op == MIR_VEC_BIT_OR)
               j_or(g, a, la, ra);
            else
               j_xor(g, a, la, ra);
            j_store(g, JIT_SZ_64, a, jit_addr_from_value(ares, i * 8));
            g->next_temp = temps;
            continue;
         }

         jit_value_t lb = irgen_wide_word(g, bleft, i);
         jit_value_t rb = irgen_wide_word(g, bright, i);
         jit_value_t b = irgen_alloc_temp(g);
         jit_value_t t1 = irgen_alloc_temp(g), t2 = irgen_alloc_temp(g);
         switch (op) {
         case MIR_VEC_BIT_AND:
            j_or(g, t1, la, lb);                // Left may be one
            j_or(g, t2, ra, rb);                // Right may be one
            j_and(g, t2, lb, t2);
            j_and(g, t1, rb, t1);
            j_or(g, b, t1, t2);
            j_and(g, a, la, ra);
            j_or(g, a, a, b);
            break;
         case MIR_VEC_BIT_OR:
            j_xor(g, t1, lb, jit_value_from_int64(~UINT64_C(0)));
            j_and(g, t1, la, t1);               // Left is known one
            j_xor(g, t2, rb, jit_value_from_int64(~UINT64_C(0)));
            j_and(g, t2, ra, t2);               // Right is known one
            j_xor(g, t1, t1, jit_value_from_int64(~UINT64_C(0)));
            j_xor(g, t2, t2, jit_value_from_int64(~UINT64_C(0)));
            j_and(g, t1, rb, t1);
            j_and(g, t2, lb, t2);
            j_or(g, b, t1, t2);
            j_or(g, a, la, ra);
            j_or(g, a, a, b);
            break;
         default:
            j_or(g, b, lb, rb);
            j_xor(g, a, la, ra);
            j_or(g, a, a, b);
            break;
         }

         j_store(g, JIT_SZ_64, a, jit_addr_from_value(ares, i * 8));
         j_store(g, JIT_SZ_64, b, jit_addr_from_value(bres, i * 8));
         g->next_temp = temps;
      }
      return;
   }

   bool call_runtime = size > 64 || op == MIR_VEC_EXP || op == MIR_VEC_SEXP;
   if (size == 64 && (op == MIR_VEC_DIV || op == MIR_VEC_MOD))
      call_runtime = true;  // Division corner case and unsigned values above 2^63

   if (call_runtime) {
      jit_vec_op_t jop;
      switch (op) {
      case MIR_VEC_ADD:      jop = JIT_VEC_ADD; break;
      case MIR_VEC_SUB:      jop = JIT_VEC_SUB; break;
      case MIR_VEC_MUL:      jop = JIT_VEC_MUL; break;
      case MIR_VEC_DIV:      jop = issigned ? JIT_VEC_SDIV : JIT_VEC_DIV; break;
      case MIR_VEC_MOD:      jop = issigned ? JIT_VEC_SMOD : JIT_VEC_MOD; break;
      case MIR_VEC_SLL:      jop = JIT_VEC_SHL; break;
      case MIR_VEC_SRL:      jop = JIT_VEC_SHR; break;
      case MIR_VEC_SRA:      jop = JIT_VEC_ASR; break;
      case MIR_VEC_CASE_EQ:  jop = JIT_VEC_CASE_EQ; break;
      case MIR_VEC_CASE_NEQ: jop = JIT_VEC_CASE_NEQ; break;
      case MIR_VEC_CASEX_EQ: jop = JIT_VEC_CASEX_EQ; break;
      case MIR_VEC_CASEZ_EQ: jop = JIT_VEC_CASEZ_EQ; break;
      case MIR_VEC_EXP:      jop = JIT_VEC_EXP; break;
      case MIR_VEC_SEXP:     jop = issigned ? JIT_VEC_SSEXP : JIT_VEC_SEXP; break;
      case MIR_VEC_LOG_EQ:   jop = JIT_VEC_LOG_EQ; break;
      case MIR_VEC_LOG_NEQ:  jop = JIT_VEC_LOG_NEQ; break;
      case MIR_VEC_LOG_AND:  jop = JIT_VEC_LOG_AND; break;
      case MIR_VEC_LOG_OR:   jop = JIT_VEC_LOG_OR; break;
      case MIR_VEC_BIT_AND:  jop = JIT_VEC_AND2; break;
      case MIR_VEC_BIT_OR:   jop = JIT_VEC_OR2; break;
      case MIR_VEC_BIT_XOR:  jop = JIT_VEC_XOR2; break;
      case MIR_VEC_LT:       jop = issigned ? JIT_VEC_SLT : JIT_VEC_ULT; break;
      case MIR_VEC_LEQ:      jop = issigned ? JIT_VEC_SLE : JIT_VEC_ULE; break;
      case MIR_VEC_GT:       jop = issigned ? JIT_VEC_SGT : JIT_VEC_UGT; break;
      case MIR_VEC_GEQ:      jop = issigned ? JIT_VEC_SGE : JIT_VEC_UGE; break;
      default:               should_not_reach_here();
      }

      j_send(g, 0, aleft);
      j_send(g, 1, bleft);
      j_send(g, 2, aright);
      j_send(g, 3, bright);

      // A two-state result takes the value plane only: the runtime turns
      // its unknown bits (division by zero, zero to a negative power)
      // into 0
      if (!is_vec4)
         jop |= JIT_VEC_F_TWO_STATE;

      macro_vec4op(g, jop, size);

      j_recv(g, irgen_get_slot(g, n, 0), 0);

      if (is_vec4)
         j_recv(g, irgen_get_slot(g, n, 1), 1);
      else if (size <= 64 && (op == MIR_VEC_DIV || op == MIR_VEC_MOD)) {
         // Division by zero is unknown which is zero in a two-state result
         jit_value_t slot = irgen_get_slot(g, n, 0);
         j_cmp(g, JIT_CC_EQ, aright, jit_value_from_int64(0));
         j_csel(g, slot, jit_value_from_int64(0), slot);
      }

      return;
   }

   jit_value_t mask = irgen_vector_mask(size);

   if (!is_vec4 && op != MIR_VEC_DIV && op != MIR_VEC_MOD) {
      jit_value_t res = irgen_get_slot(g, n, 0);
      jit_value_t ml = aleft, mr = aright;
      if (size < 64) {
         ml = irgen_alloc_temp(g);
         j_and(g, ml, aleft, mask);
         mr = irgen_alloc_temp(g);
         j_and(g, mr, aright, mask);
      }
      switch (op) {
      case MIR_VEC_BIT_AND:
         j_and(g, res, ml, mr);
         return;
      case MIR_VEC_BIT_OR:
         j_or(g, res, ml, mr);
         return;
      case MIR_VEC_BIT_XOR:
         j_xor(g, res, ml, mr);
         return;
      case MIR_VEC_ADD:
         j_add(g, res, aleft, aright);
         if (size < 64) j_and(g, res, res, mask);
         return;
      case MIR_VEC_SUB:
         j_sub(g, res, aleft, aright);
         if (size < 64) j_and(g, res, res, mask);
         return;
      case MIR_VEC_MUL:
         j_mul(g, res, aleft, aright);
         if (size < 64) j_and(g, res, res, mask);
         return;
      case MIR_VEC_SLL:
         j_shl(g, res, aleft, mr);
         if (size < 64) j_and(g, res, res, mask);
         return;
      case MIR_VEC_SRL:
         j_shr(g, res, ml, mr);
         return;
      case MIR_VEC_SRA:
         if (issigned)
            ml = irgen_sign_extend(g, aleft, size);
         j_asr(g, res, ml, mr);
         if (size < 64) j_and(g, res, res, mask);
         return;
      case MIR_VEC_CASE_EQ:
      case MIR_VEC_CASEX_EQ:
      case MIR_VEC_CASEZ_EQ:
      case MIR_VEC_LOG_EQ:
         j_cmp(g, JIT_CC_EQ, ml, mr);
         j_cset(g, res);
         return;
      case MIR_VEC_CASE_NEQ:
      case MIR_VEC_LOG_NEQ:
         j_cmp(g, JIT_CC_NE, ml, mr);
         j_cset(g, res);
         return;
      case MIR_VEC_LT:
      case MIR_VEC_LEQ:
      case MIR_VEC_GT:
      case MIR_VEC_GEQ:
         if (issigned) {
            ml = irgen_sign_extend(g, aleft, size);
            mr = irgen_sign_extend(g, aright, size);
         }
         j_cmp(g, irgen_vector_cmp(op, issigned), ml, mr);
         j_cset(g, res);
         return;
      case MIR_VEC_LOG_AND:
         j_cmp(g, JIT_CC_NE, ml, jit_value_from_int64(0));
         j_ccmp(g, JIT_CC_NE, mr, jit_value_from_int64(0));
         j_cset(g, res);
         return;
      case MIR_VEC_LOG_OR:
         {
            jit_value_t comb = irgen_alloc_temp(g);
            j_or(g, comb, ml, mr);
            j_cmp(g, JIT_CC_NE, comb, jit_value_from_int64(0));
            j_cset(g, res);
            return;
         }
      default:
         break;
      }
   }

   jit_value_t abits = irgen_alloc_temp(g), tmp = irgen_alloc_temp(g);
   switch (op) {
   case MIR_VEC_LOG_AND:
      {
         jit_value_t lknown1 = irgen_alloc_temp(g);
         j_xor(g, lknown1, bleft, mask);
         j_and(g, lknown1, lknown1, aleft);

         jit_value_t rknown1 = irgen_alloc_temp(g);
         j_xor(g, rknown1, bright, mask);
         j_and(g, rknown1, rknown1, aright);

         jit_value_t lmaybe1 = irgen_alloc_temp(g);
         j_or(g, lmaybe1, aleft, bleft);

         jit_value_t rmaybe1 = irgen_alloc_temp(g);
         j_or(g, rmaybe1, aright, bright);

         jit_value_t ltrue = irgen_alloc_temp(g);
         j_cmp(g, JIT_CC_NE, lknown1, jit_value_from_int64(0));
         j_cset(g, ltrue);

         jit_value_t rtrue = irgen_alloc_temp(g);
         j_cmp(g, JIT_CC_NE, rknown1, jit_value_from_int64(0));
         j_cset(g, rtrue);

         jit_value_t lfalse = irgen_alloc_temp(g);
         j_cmp(g, JIT_CC_EQ, lmaybe1, jit_value_from_int64(0));
         j_cset(g, lfalse);

         jit_value_t rfalse = irgen_alloc_temp(g);
         j_cmp(g, JIT_CC_EQ, rmaybe1, jit_value_from_int64(0));
         j_cset(g, rfalse);

         jit_value_t is_false = irgen_alloc_temp(g);
         j_or(g, is_false, lfalse, rfalse);

         jit_value_t is_true = irgen_alloc_temp(g);
         j_and(g, is_true, ltrue, rtrue);

         jit_value_t known = irgen_alloc_temp(g);
         j_or(g, known, is_true, is_false);

         xbits = irgen_alloc_temp(g);
         j_xor(g, xbits, known, jit_value_from_int64(1));
         j_or(g, abits, is_true, xbits);
      }
      break;
   case MIR_VEC_LOG_OR:
      {
         jit_value_t lknown1 = irgen_alloc_temp(g);
         j_xor(g, lknown1, bleft, mask);
         j_and(g, lknown1, lknown1, aleft);

         jit_value_t rknown1 = irgen_alloc_temp(g);
         j_xor(g, rknown1, bright, mask);
         j_and(g, rknown1, rknown1, aright);

         jit_value_t lmaybe1 = irgen_alloc_temp(g);
         j_or(g, lmaybe1, aleft, bleft);

         jit_value_t rmaybe1 = irgen_alloc_temp(g);
         j_or(g, rmaybe1, aright, bright);

         jit_value_t ltrue = irgen_alloc_temp(g);
         j_cmp(g, JIT_CC_NE, lknown1, jit_value_from_int64(0));
         j_cset(g, ltrue);

         jit_value_t rtrue = irgen_alloc_temp(g);
         j_cmp(g, JIT_CC_NE, rknown1, jit_value_from_int64(0));
         j_cset(g, rtrue);

         jit_value_t lfalse = irgen_alloc_temp(g);
         j_cmp(g, JIT_CC_EQ, lmaybe1, jit_value_from_int64(0));
         j_cset(g, lfalse);

         jit_value_t rfalse = irgen_alloc_temp(g);
         j_cmp(g, JIT_CC_EQ, rmaybe1, jit_value_from_int64(0));
         j_cset(g, rfalse);

         jit_value_t is_true = irgen_alloc_temp(g);
         j_or(g, is_true, ltrue, rtrue);

         jit_value_t is_false = irgen_alloc_temp(g);
         j_and(g, is_false, lfalse, rfalse);

         jit_value_t known = irgen_alloc_temp(g);
         j_or(g, known, is_true, is_false);

         xbits = irgen_alloc_temp(g);
         j_xor(g, xbits, known, jit_value_from_int64(1));
         j_or(g, abits, is_true, xbits);
      }
      break;
   case MIR_VEC_BIT_AND:
      {
         jit_value_t rmaybe1 = irgen_alloc_temp(g);
         j_or(g, rmaybe1, aright, bright);
         j_and(g, tmp, bleft, rmaybe1);

         jit_value_t lmaybe1 = irgen_alloc_temp(g);
         j_or(g, lmaybe1, aleft, bleft);
         jit_value_t runknown = irgen_alloc_temp(g);
         j_and(g, runknown, bright, lmaybe1);

         j_and(g, abits, aleft, aright);
         j_or(g, tmp, tmp, runknown);
         xbits = tmp;
      }
      break;
   case MIR_VEC_BIT_OR:
      {
         jit_value_t rknown1 = irgen_alloc_temp(g);
         j_xor(g, rknown1, bright, mask);
         j_and(g, rknown1, rknown1, aright);

         jit_value_t rnot1 = irgen_alloc_temp(g);
         j_xor(g, rnot1, rknown1, mask);
         j_and(g, tmp, bleft, rnot1);

         jit_value_t lknown1 = irgen_alloc_temp(g);
         j_xor(g, lknown1, bleft, mask);
         j_and(g, lknown1, lknown1, aleft);

         jit_value_t lnot1 = irgen_alloc_temp(g);
         j_xor(g, lnot1, lknown1, mask);

         jit_value_t runknown = irgen_alloc_temp(g);
         j_and(g, runknown, bright, lnot1);

         j_or(g, abits, aleft, aright);
         j_or(g, tmp, tmp, runknown);
         xbits = tmp;
      }
      break;
   case MIR_VEC_BIT_XOR:
      j_xor(g, abits, aleft, aright);
      j_or(g, tmp, bleft, bright);
      xbits = tmp;
      break;
   case MIR_VEC_ADD:
      j_add(g, abits, aleft, aright);
      j_and(g, abits, abits, mask);
      xbits = irgen_arith_xbits(g, bleft, bright, mask);
      break;
   case MIR_VEC_SUB:
      j_sub(g, abits, aleft, aright);
      j_and(g, abits, abits, mask);
      xbits = irgen_arith_xbits(g, bleft, bright, mask);
      break;
   case MIR_VEC_MUL:
      j_mul(g, abits, aleft, aright);
      j_and(g, abits, abits, mask);
      xbits = irgen_arith_xbits(g, bleft, bright, mask);
      break;
   case MIR_VEC_DIV:
   case MIR_VEC_MOD:
      {
         irgen_label_t *l_skip = irgen_alloc_label(g);
         jit_value_t atmp = irgen_alloc_temp(g), btmp = irgen_alloc_temp(g);
         jit_value_t unknown = is_vec4 ? mask : jit_value_from_int64(0);
         j_mov(g, atmp, unknown);
         j_mov(g, btmp, unknown);
         j_cmp(g, JIT_CC_EQ, aright, jit_value_from_int64(0));
         j_jump(g, JIT_CC_T, l_skip);

         jit_value_t aresult = irgen_alloc_temp(g);
         if (issigned) {
            jit_value_t sle = irgen_sign_extend(g, aleft, size);
            jit_value_t sre = irgen_sign_extend(g, aright, size);
            if (op == MIR_VEC_DIV)
               j_div(g, aresult, sle, sre);
            else
               j_rem(g, aresult, sle, sre);
         }
         else if (op == MIR_VEC_DIV)
            j_div(g, aresult, aleft, aright);
         else
            j_rem(g, aresult, aleft, aright);

         jit_value_t bresult = irgen_arith_xbits(g, bleft, bright, mask);

         j_mov(g, atmp, aresult);
         j_mov(g, btmp, bresult);

         irgen_bind_label(g, l_skip);

         abits = atmp;
         xbits = btmp;

         j_and(g, abits, abits, mask);
      }
      break;
   case MIR_VEC_CASE_EQ:
      j_cmp(g, JIT_CC_EQ, aleft, aright);
      if (is_vec4) j_ccmp(g, JIT_CC_EQ, bleft, bright);
      j_cset(g, abits);
      break;
   case MIR_VEC_CASE_NEQ:
      j_cmp(g, JIT_CC_EQ, aleft, aright);
      if (is_vec4) j_ccmp(g, JIT_CC_EQ, bleft, bright);
      j_cset(g, abits);
      j_not(g, abits, abits);
      break;
   case MIR_VEC_CASEX_EQ:
      {
         jit_value_t mask = irgen_alloc_temp(g);
         j_or(g, mask, bleft, bright);
         jit_value_t lcmp = irgen_alloc_temp(g);
         j_or(g, lcmp, aleft, mask);
         jit_value_t rcmp = irgen_alloc_temp(g);
         j_or(g, rcmp, aright, mask);
         j_cmp(g, JIT_CC_EQ, lcmp, rcmp);
         j_cset(g, abits);
      }
      break;
   case MIR_VEC_CASEZ_EQ:
      {
         jit_value_t zleft = irgen_alloc_temp(g);
         j_xor(g, zleft, aleft, mask);
         j_and(g, zleft, zleft, bleft);

         jit_value_t zright = irgen_alloc_temp(g);
         j_xor(g, zright, aright, mask);
         j_and(g, zright, zright, bright);

         jit_value_t zmask = irgen_alloc_temp(g);
         j_or(g, zmask, zleft, zright);

         jit_value_t lcmpa = irgen_alloc_temp(g);
         j_or(g, lcmpa, aleft, zmask);
         jit_value_t rcmpa = irgen_alloc_temp(g);
         j_or(g, rcmpa, aright, zmask);

         jit_value_t nzmask = irgen_alloc_temp(g);
         j_xor(g, nzmask, zmask, mask);
         jit_value_t lcmpb = irgen_alloc_temp(g);
         j_and(g, lcmpb, bleft, nzmask);
         jit_value_t rcmpb = irgen_alloc_temp(g);
         j_and(g, rcmpb, bright, nzmask);

         j_cmp(g, JIT_CC_EQ, lcmpa, rcmpa);
         j_ccmp(g, JIT_CC_EQ, lcmpb, rcmpb);
         j_cset(g, abits);
      }
      break;
   case MIR_VEC_LT:
   case MIR_VEC_LEQ:
   case MIR_VEC_GT:
   case MIR_VEC_GEQ:
      if (issigned) {
         aleft = irgen_sign_extend(g, aleft, size);
         aright = irgen_sign_extend(g, aright, size);
      }
      j_cmp(g, irgen_vector_cmp(op, issigned), aleft, aright);
      j_cset(g, abits);
      xbits = irgen_arith_xbits(g, bleft, bright, jit_value_from_int64(1));
      break;
   case MIR_VEC_LOG_EQ:
   case MIR_VEC_LOG_NEQ:
      {
         jit_value_t unknown = irgen_alloc_temp(g);
         j_or(g, unknown, bleft, bright);
         j_and(g, unknown, unknown, mask);

         jit_value_t known = irgen_alloc_temp(g);
         j_xor(g, known, unknown, mask);

         jit_value_t known_diff = irgen_alloc_temp(g);
         j_xor(g, known_diff, aleft, aright);
         j_and(g, known_diff, known_diff, known);

         jit_value_t has_diff = irgen_alloc_temp(g);
         j_cmp(g, JIT_CC_NE, known_diff, jit_value_from_int64(0));
         j_cset(g, has_diff);

         jit_value_t has_unknown = irgen_alloc_temp(g);
         j_cmp(g, JIT_CC_NE, unknown, jit_value_from_int64(0));
         j_cset(g, has_unknown);

         jit_value_t known_result = jit_value_from_int64(op == MIR_VEC_LOG_NEQ);
         jit_value_t no_diff_result =
            jit_value_from_int64(op == MIR_VEC_LOG_EQ);

         jit_value_t unknown_or_equal = irgen_alloc_temp(g);
         j_cmp(g, JIT_CC_NE, has_unknown, jit_value_from_int64(0));
         j_csel(g, unknown_or_equal, jit_value_from_int64(1), no_diff_result);

         j_cmp(g, JIT_CC_NE, has_diff, jit_value_from_int64(0));
         j_csel(g, abits, known_result, unknown_or_equal);

         xbits = irgen_alloc_temp(g);
         j_cmp(g, JIT_CC_NE, has_diff, jit_value_from_int64(0));
         j_csel(g, xbits, jit_value_from_int64(0), has_unknown);
      }
      break;
   case MIR_VEC_SLL:
   case MIR_VEC_SRL:
   case MIR_VEC_SRA:
      {
         // The unknown bits move with the others unless the amount is unknown
         jit_value_t bshift = bleft;
         if (op == MIR_VEC_SRA) {
            assert(issigned);
            aleft = irgen_sign_extend(g, aleft, size);
            bshift = irgen_sign_extend(g, bleft, size);
         }

         xbits = irgen_alloc_temp(g);
         if (op == MIR_VEC_SLL) {
            j_shl(g, abits, aleft, aright);
            j_shl(g, xbits, bshift, aright);
         }
         else if (op == MIR_VEC_SRL) {
            j_shr(g, abits, aleft, aright);
            j_shr(g, xbits, bshift, aright);
         }
         else {
            j_asr(g, abits, aleft, aright);
            j_asr(g, xbits, bshift, aright);
         }

         j_and(g, abits, abits, mask);
         j_and(g, xbits, xbits, mask);

         j_cmp(g, JIT_CC_NE, bright, jit_value_from_int64(0));
         j_csel(g, abits, mask, abits);
         j_cmp(g, JIT_CC_NE, bright, jit_value_from_int64(0));
         j_csel(g, xbits, mask, xbits);

         if (is_vec4) {
            j_mov(g, irgen_get_slot(g, n, 0), abits);
            j_mov(g, irgen_get_slot(g, n, 1), xbits);
         }
         else
            j_mov(g, irgen_get_slot(g, n, 0), abits);
         return;
      }
   default:
      should_not_reach_here();
   }

   j_or(g, abits, abits, xbits);
   j_mov(g, irgen_get_slot(g, n, 0), abits);

   if (is_vec4)
      j_mov(g, irgen_get_slot(g, n, 1), xbits);
}

static void irgen_op_binary(jit_irgen_t *g, mir_value_t n)
{
   irgen_binary_body(g, n);

   // Comparisons return a vec4 even when both operands are vec2
   if (mir_is(g->mu, n, MIR_TYPE_VEC4)
       && !mir_is(g->mu, mir_get_arg(g->mu, n, 1), MIR_TYPE_VEC4))
      j_mov(g, irgen_get_slot(g, n, 1), jit_value_from_int64(0));
}

static void irgen_op_unary(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg1 = mir_get_arg(g->mu, n, 1);

   const mir_vec_op_t op = irgen_get_enum(g, n, 0);
   const int isize = mir_get_size(g->mu, mir_get_type(g->mu, arg1));

   jit_value_t input = irgen_get_value(g, arg1);

   jit_value_t xbits;
   if (mir_is(g->mu, arg1, MIR_TYPE_VEC4))
      xbits = irgen_get_slot(g, arg1, 1);
   else
      xbits = jit_value_from_int64(0);

   jit_value_t abits = irgen_get_slot(g, n, 0);

   jit_value_t bbits = { .kind = JIT_VALUE_INVALID };
   if (mir_is(g->mu, n, MIR_TYPE_VEC4))
      bbits = irgen_get_slot(g, n, 1);

   const int inwords = (isize + 63) / 64;
   if (isize > 64 && inwords <= WIDE_INLINE_WORDS
       && (op == MIR_VEC_BIT_NOT || op == MIR_VEC_BIT_AND
           || op == MIR_VEC_BIT_OR || op == MIR_VEC_BIT_XOR
           || op == MIR_VEC_LOG_NOT
           || (op == MIR_VEC_SUB && inwords <= ARITH_INLINE_WORDS))) {
      // Operations of a vector in memory a word at a time (as vec4_inv,
      // vec4_not and the reductions of __nvc_vec4op)
      const bool is4 = mir_is(g->mu, arg1, MIR_TYPE_VEC4);
      const jit_value_t all = jit_value_from_int64(~UINT64_C(0));

      if (op == MIR_VEC_SUB) {
         // Negation is a subtraction from zero
         jit_value_t bres = bbits;
         irgen_alloc_wide(g, abits, bres, inwords);
         irgen_wide_addsub(g, abits, bres, jit_value_from_int64(0),
                           jit_value_from_int64(0), input, xbits, isize,
                           true);
         return;
      }

      if (op == MIR_VEC_BIT_NOT) {
         jit_value_t bres = bbits;
         irgen_alloc_wide(g, abits, bres, inwords);

         const unsigned temps = g->next_temp;
         for (int i = 0; i < inwords; i++) {
            jit_value_t a = irgen_alloc_temp(g);
            j_xor(g, a, irgen_wide_word(g, input, i), all);
            j_and(g, a, a, irgen_word_mask(isize, i));
            jit_value_t b = irgen_wide_word(g, xbits, i);
            if (is4)
               j_or(g, a, a, b);
            j_store(g, JIT_SZ_64, a, jit_addr_from_value(abits, i * 8));
            if (bbits.kind == JIT_VALUE_REG) {
               jit_value_t bw = irgen_alloc_temp(g);
               j_mov(g, bw, b);
               j_store(g, JIT_SZ_64, bw, jit_addr_from_value(bbits, i * 8));
            }
            g->next_temp = temps;
         }
         return;
      }

      // The words of the unknown plane reduced with or and the first
      // word which decides the result
      jit_value_t decided = irgen_alloc_temp(g);
      jit_value_t unknown = irgen_alloc_temp(g);
      jit_value_t parity = irgen_alloc_temp(g);
      j_mov(g, decided, jit_value_from_int64(0));
      j_mov(g, unknown, jit_value_from_int64(0));
      j_mov(g, parity, jit_value_from_int64(0));
      const unsigned temps = g->next_temp;
      for (int i = 0; i < inwords; i++) {
         jit_value_t a = irgen_wide_word(g, input, i);
         jit_value_t b = irgen_wide_word(g, xbits, i);
         jit_value_t known = irgen_alloc_temp(g), t = irgen_alloc_temp(g);
         j_xor(g, known, b, all);
         j_and(g, known, known, irgen_word_mask(isize, i));
         if (op == MIR_VEC_BIT_AND) {
            j_xor(g, t, a, all);                 // Zero bits
            j_and(g, t, t, known);
            j_or(g, decided, decided, t);
         }
         else if (op == MIR_VEC_BIT_XOR)
            j_xor(g, parity, parity, a);
         else if (op == MIR_VEC_LOG_NOT) {
            j_and(g, t, a, known);
            j_or(g, decided, decided, t);
         }
         else {
            j_and(g, t, a, known);
            j_or(g, decided, decided, t);
         }
         if (is4)
            j_or(g, unknown, unknown, b);
         g->next_temp = temps;
      }

      jit_value_t ra = abits;
      jit_value_t rb = bbits.kind == JIT_VALUE_REG ? bbits : irgen_alloc_temp(g);
      const jit_value_t zero = jit_value_from_int64(0);
      if (op == MIR_VEC_BIT_XOR) {
         for (int shift = 32; shift > 0; shift /= 2) {
            jit_value_t t = irgen_alloc_temp(g);
            j_shr(g, t, parity, jit_value_from_int64(shift));
            j_xor(g, parity, parity, t);
         }
         j_and(g, parity, parity, jit_value_from_int64(1));
         j_cmp(g, JIT_CC_NE, unknown, zero);
         j_cset(g, rb);
         j_or(g, ra, parity, rb);
      }
      else if (op == MIR_VEC_LOG_NOT) {
         // Zero if any bit is known to be one, unknown if any is unknown
         jit_value_t x = irgen_alloc_temp(g);
         j_cmp(g, JIT_CC_NE, unknown, zero);
         j_cset(g, x);
         j_cmp(g, JIT_CC_NE, decided, zero);
         j_csel(g, rb, zero, x);
         jit_value_t one = irgen_alloc_temp(g);
         j_cmp(g, JIT_CC_NE, decided, zero);
         j_csel(g, one, zero, jit_value_from_int64(1));
         j_or(g, ra, one, rb);
      }
      else {
         // A known bit decides the result whatever the others are
         const bool is_and = op == MIR_VEC_BIT_AND;
         jit_value_t x = irgen_alloc_temp(g);
         j_cmp(g, JIT_CC_NE, unknown, zero);
         j_csel(g, x, jit_value_from_int64(1),
                jit_value_from_int64(is_and ? 1 : 0));
         j_cmp(g, JIT_CC_NE, decided, zero);
         j_csel(g, ra, jit_value_from_int64(is_and ? 0 : 1), x);

         jit_value_t u = irgen_alloc_temp(g);
         j_cmp(g, JIT_CC_NE, unknown, zero);
         j_cset(g, u);
         j_cmp(g, JIT_CC_NE, decided, zero);
         j_csel(g, rb, zero, u);
      }
      return;
   }
   else if (isize > 64) {
      static const jit_vec_op_t map[] = {
         [MIR_VEC_BIT_NOT] = JIT_VEC_NOT,
         [MIR_VEC_BIT_AND] = JIT_VEC_AND1,
         [MIR_VEC_BIT_OR] = JIT_VEC_OR1,
         [MIR_VEC_BIT_XOR] = JIT_VEC_XOR1,
         [MIR_VEC_LOG_NOT] = JIT_VEC_LOG_NOT,
         [MIR_VEC_SUB] = JIT_VEC_NEGATE,
      };
      assert(op < ARRAY_LEN(map) && map[op] != 0);

      j_send(g, 0, input);
      j_send(g, 1, xbits);
      j_send(g, 2, jit_value_from_int64(0));
      j_send(g, 3, jit_value_from_int64(0));

      macro_vec4op(g, map[op], isize);

      j_recv(g, abits, 0);

      if (bbits.kind != JIT_VALUE_INVALID)
         j_recv(g, bbits, 1);

      return;
   }

   jit_value_t imask = irgen_vector_mask(isize);
   if (!mir_is(g->mu, arg1, MIR_TYPE_VEC4) && bbits.kind == JIT_VALUE_INVALID) {
      jit_value_t minp = input;
      if (isize < 64) {
         minp = irgen_alloc_temp(g);
         j_and(g, minp, input, imask);
      }
      switch (op) {
      case MIR_VEC_BIT_NOT:
         j_xor(g, abits, minp, imask);
         return;
      case MIR_VEC_LOG_NOT:
         j_cmp(g, JIT_CC_EQ, minp, jit_value_from_int64(0));
         j_cset(g, abits);
         return;
      case MIR_VEC_SUB:
         j_neg(g, abits, input);
         if (isize < 64) j_and(g, abits, abits, imask);
         return;
      case MIR_VEC_BIT_OR:
         j_cmp(g, JIT_CC_NE, minp, jit_value_from_int64(0));
         j_cset(g, abits);
         return;
      case MIR_VEC_BIT_AND:
         j_cmp(g, JIT_CC_EQ, minp, imask);
         j_cset(g, abits);
         return;
      default:
         break;
      }
   }

   jit_value_t tmp = irgen_alloc_temp(g);

   switch (op) {
   case MIR_VEC_BIT_NOT:
      j_xor(g, abits, input, imask);
      break;
   case MIR_VEC_LOG_NOT:
      {
         jit_value_t known_ones = irgen_alloc_temp(g);
         j_xor(g, known_ones, xbits, imask);
         j_and(g, known_ones, known_ones, input);

         j_cmp(g, JIT_CC_EQ, known_ones, jit_value_from_int64(0));
         j_cset(g, abits);

         j_and(g, tmp, xbits, imask);
         j_cmp(g, JIT_CC_NE, tmp, jit_value_from_int64(0));
         j_cset(g, tmp);
         xbits = irgen_alloc_temp(g);
         j_and(g, xbits, abits, tmp);
      }
      break;
   case MIR_VEC_SUB:
      j_neg(g, abits, input);
      j_and(g, abits, abits, imask);

      if (mir_is(g->mu, arg1, MIR_TYPE_VEC4)) {
         // Any unknown bit makes the whole result unknown
         j_and(g, tmp, xbits, imask);
         j_cmp(g, JIT_CC_NE, tmp, jit_value_from_int64(0));
         j_cset(g, tmp);
         j_neg(g, tmp, tmp);
         xbits = irgen_alloc_temp(g);
         j_and(g, xbits, tmp, imask);
      }
      break;
   case MIR_VEC_BIT_OR:
      {
         jit_value_t known_ones = irgen_alloc_temp(g);
         j_xor(g, known_ones, xbits, imask);
         j_and(g, known_ones, known_ones, input);

         j_cmp(g, JIT_CC_NE, known_ones, jit_value_from_int64(0));
         j_cset(g, abits);

         j_and(g, tmp, xbits, imask);
         j_cmp(g, JIT_CC_NE, tmp, jit_value_from_int64(0));
         j_cset(g, tmp);

         jit_value_t no_known_ones = irgen_alloc_temp(g);
         j_xor(g, no_known_ones, abits, jit_value_from_int64(1));
         xbits = irgen_alloc_temp(g);
         j_and(g, xbits, no_known_ones, tmp);
      }
      break;
   case MIR_VEC_BIT_AND:
      j_or(g, tmp, input, xbits);
      j_cmp(g, JIT_CC_EQ, tmp, imask);
      j_cset(g, abits);

      j_and(g, tmp, xbits, imask);
      j_cmp(g, JIT_CC_NE, tmp, jit_value_from_int64(0));
      j_cset(g, tmp);
      xbits = irgen_alloc_temp(g);
      j_and(g, xbits, abits, tmp);
      break;
   case MIR_VEC_BIT_XOR:
      {
         jit_value_t tmp = irgen_alloc_temp(g);
         j_and(g, abits, input, imask);
         for (int shift = 32; shift > 0; shift /= 2) {
            if (shift <= isize) {
               j_shr(g, tmp, abits, jit_value_from_int64(shift));
               j_xor(g, abits, tmp, abits);
            }
         }

         j_and(g, tmp, xbits, imask);
         j_cmp(g, JIT_CC_NE, tmp, jit_value_from_int64(0));
         xbits = irgen_alloc_temp(g);
         j_cset(g, xbits);
      }
      break;
   default:
      should_not_reach_here();
   }

   j_or(g, abits, abits, xbits);

   const int osize = mir_get_size(g->mu, mir_get_type(g->mu, n));
   if (osize != isize) {
      j_and(g, abits, abits, irgen_vector_mask(osize));

      if (bbits.kind != JIT_VALUE_INVALID)
         j_and(g, bbits, xbits, irgen_vector_mask(osize));
   }
   else if (bbits.kind != JIT_VALUE_INVALID)
      j_mov(g, bbits, xbits);
}

static void irgen_op_test(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg = mir_get_arg(g->mu, n, 0);

   jit_value_t abits = irgen_get_value(g, arg);
   jit_value_t zero = jit_value_from_int64(0);

   const int size = mir_get_size(g->mu, mir_get_type(g->mu, arg));
   if (size > 64 && (size + 63) / 64 <= WIDE_INLINE_WORDS) {
      // True if any bit is known to be one, or for a two-state value if any
      // bit is one
      const bool is4 = mir_is(g->mu, arg, MIR_TYPE_VEC4);
      jit_value_t bptr = is4 ? irgen_get_slot(g, arg, 1) : zero;
      jit_value_t acc = irgen_alloc_temp(g);
      j_mov(g, acc, zero);
      const unsigned temps = g->next_temp;
      for (int i = 0; i < (size + 63) / 64; i++) {
         jit_value_t w = irgen_wide_word(g, abits, i);
         if (is4) {
            jit_value_t t = irgen_alloc_temp(g);
            j_xor(g, t, irgen_wide_word(g, bptr, i),
                  jit_value_from_int64(~UINT64_C(0)));
            j_and(g, t, t, w);
            w = t;
         }
         j_or(g, acc, acc, w);
         g->next_temp = temps;
      }
      j_cmp(g, JIT_CC_NE, acc, zero);
   }
   else if (size > 64 && mir_is(g->mu, arg, MIR_TYPE_VEC4)) {
      // Reduction or of the bits which is one if any is known to be one
      j_send(g, 0, abits);
      j_send(g, 1, irgen_get_slot(g, arg, 1));
      j_send(g, 2, zero);
      j_send(g, 3, zero);
      macro_vec4op(g, JIT_VEC_OR1, size);

      jit_value_t ra = irgen_alloc_temp(g), rb = irgen_alloc_temp(g);
      j_recv(g, ra, 0);
      j_recv(g, rb, 1);
      j_cmp(g, JIT_CC_NE, ra, zero);
      j_ccmp(g, JIT_CC_EQ, rb, zero);
   }
   else if (size > 64) {
      // A wide two-state value is held in memory so the address is not the
      // value: true unless every bit is zero
      j_send(g, 0, abits);
      j_send(g, 1, zero);
      j_send(g, 2, zero);
      j_send(g, 3, zero);
      macro_vec4op(g, JIT_VEC_LOG_NOT, size);

      jit_value_t ra = irgen_alloc_temp(g);
      j_recv(g, ra, 0);
      j_cmp(g, JIT_CC_EQ, ra, zero);
   }
   else if (mir_is(g->mu, arg, MIR_TYPE_VEC4)) {
      // True if any bit is known to be one
      jit_value_t bbits = irgen_get_slot(g, arg, 1);
      jit_value_t known = irgen_alloc_temp(g);
      j_xor(g, known, bbits, jit_value_from_int64(-1));
      j_and(g, known, known, abits);
      j_cmp(g, JIT_CC_NE, known, zero);
   }
   else
      j_cmp(g, JIT_CC_NE, abits, zero);

   j_cset(g, g->map[n.id]);
   g->flags = n;
}

static void irgen_op_defined(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg = mir_get_arg(g->mu, n, 0);
   assert(mir_is(g->mu, arg, MIR_TYPE_VEC4));

   const int size = mir_get_size(g->mu, mir_get_type(g->mu, arg));
   jit_value_t bbits = irgen_get_slot(g, arg, 1);

   if (size > 64 && (size + 63) / 64 <= WIDE_INLINE_WORDS) {
      jit_value_t acc = irgen_alloc_temp(g);
      j_mov(g, acc, jit_value_from_int64(0));
      const unsigned temps = g->next_temp;
      for (int i = 0; i < (size + 63) / 64; i++) {
         j_or(g, acc, acc, irgen_wide_word(g, bbits, i));
         g->next_temp = temps;
      }
      j_cmp(g, JIT_CC_EQ, acc, jit_value_from_int64(0));
      j_cset(g, g->map[n.id]);
      g->flags = n;
   }
   else if (size > 64) {
      j_send(g, 0, bbits);
      macro_vec4op(g, JIT_VEC_DEFINED, size);
      j_recv(g, g->map[n.id], 0);
   }
   else {
      jit_value_t zero = jit_value_from_int64(0);
      j_cmp(g, JIT_CC_EQ, bbits, zero);
      j_cset(g, g->map[n.id]);
      g->flags = n;
   }
}

static void irgen_op_insert(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg0 = mir_get_arg(g->mu, n, 0);
   mir_value_t arg1 = mir_get_arg(g->mu, n, 1);

   jit_value_t part = irgen_get_value(g, arg0);
   jit_value_t full = irgen_get_value(g, arg1);
   jit_value_t pos  = irgen_get_arg(g, n, 2);

   const int part_size = mir_get_size(g->mu, mir_get_type(g->mu, arg0));
   const int full_size = mir_get_size(g->mu, mir_get_type(g->mu, arg1));
   assert(part_size <= full_size);

   jit_value_t abits = irgen_get_slot(g, n, 0);

   jit_value_t bbits = { .kind = JIT_VALUE_INVALID }, bpart, bfull;
   if (mir_is(g->mu, n, MIR_TYPE_VEC4)) {
      bbits = irgen_get_slot(g, n, 1);
      bpart = mir_is(g->mu, arg0, MIR_TYPE_VEC4)
         ? irgen_get_slot(g, arg0, 1) : jit_value_from_int64(0);
      bfull = mir_is(g->mu, arg1, MIR_TYPE_VEC4)
         ? irgen_get_slot(g, arg1, 1) : jit_value_from_int64(0);
   }

   const int full_words = (full_size + 63) / 64;
   const int part_words = (part_size + 63) / 64;
   const bool is_const = pos.kind == JIT_VALUE_INT64;
   if (full_size > 64 && part_words <= WIDE_INLINE_WORDS
       && (full_words <= WIDE_INLINE_WORDS || part_size <= 64)
       && (is_const ? (pos.int64 >= 0 && pos.int64 <= full_size - part_size)
           : part_size <= 64)) {
      // A copy of the value in memory with the part stored over it (as
      // __nvc_vec4op), at a constant position or for a part of at most one
      // word at a run-time position
      const size_t wbytes = full_words * sizeof(uint64_t);
      const int nplanes = bbits.kind != JIT_VALUE_INVALID ? 2 : 1;
      const int bitpos = is_const ? full_size - part_size - pos.int64 : 0;

      // A value made in this block by another insert or a load from the
      // island state is a fresh copy: when this insert is its only use it
      // is updated in place (a concatenation fills one buffer)
      const bool in_place = arg1.tag == MIR_TAG_NODE
         && g->uses[arg1.id] == 1
         && g->def_block[arg1.id] == g->curblock.id
         && (mir_get_op(g->mu, arg1) == MIR_OP_INSERT
             || mir_get_op(g->mu, arg1) == MIR_OP_ISLAND_LOAD
             || mir_get_op(g->mu, arg1) == MIR_OP_ISLAND_LOAD_PACKED)
         && (nplanes == 1 || mir_is(g->mu, arg1, MIR_TYPE_VEC4));

      if (in_place) {
         j_mov(g, abits, full);
         if (nplanes == 2)
            j_mov(g, bbits, bfull);
      }
      else {
         g->used_tlab = true;
         macro_lalloc(g, abits, jit_value_from_int64(nplanes * wbytes));
         if (nplanes == 2)
            j_add(g, bbits, abits, jit_value_from_int64(wbytes));
      }

      if (!is_const || full_words > WIDE_INLINE_WORDS) {
         // The words the part lands in are not known, or there are too many
         // words to move one at a time, so copy the value and merge the
         // part into the copy
         const unsigned temps0 = g->next_temp;
         jit_value_t cnt = irgen_alloc_temp(g);
         for (int p = 0; p < nplanes; p++) {
            jit_value_t src = p == 0 ? full : bfull;
            jit_value_t dst = p == 0 ? abits : bbits;
            if (!in_place) {
               j_mov(g, cnt, jit_value_from_int64(wbytes));
               if (src.kind == JIT_VALUE_INT64 && src.int64 == 0)
                  macro_bzero(g, jit_addr_from_value(dst, 0), cnt);
               else
                  macro_copy(g, dst, src, cnt);
            }
         }

         const uint64_t lmask = part_size < 64
            ? ~UINT64_C(0) >> (64 - part_size) : ~UINT64_C(0);

         jit_value_t bpos = irgen_alloc_temp(g);
         if (is_const)
            j_mov(g, bpos, jit_value_from_int64(bitpos));
         else
            j_sub(g, bpos, jit_value_from_int64(full_size - part_size), pos);

         jit_value_t word = irgen_alloc_temp(g);
         j_shr(g, word, bpos, jit_value_from_int64(6));

         jit_value_t shift = irgen_alloc_temp(g);
         j_and(g, shift, bpos, jit_value_from_int64(63));

         jit_value_t back = irgen_alloc_temp(g);
         j_sub(g, back, jit_value_from_int64(64), shift);

         jit_value_t next = irgen_alloc_temp(g);
         j_add(g, next, word, jit_value_from_int64(1));

         jit_value_t lo_idx = irgen_clamp_word(g, word, full_words);
         jit_value_t hi_idx = irgen_clamp_word(g, next, full_words);

         const unsigned temps1 = g->next_temp;
         for (int p = 0; p < nplanes; p++) {
            jit_value_t dst = p == 0 ? abits : bbits;
            g->next_temp = temps1;

            jit_value_t bits = irgen_alloc_temp(g);
            j_and(g, bits, p == 0 ? part : bpart, jit_value_from_int64(lmask));

            jit_value_t lo_addr = irgen_word_addr(g, dst, lo_idx);
            jit_value_t cur = irgen_alloc_temp(g);
            j_load(g, JIT_SZ_64, cur, jit_addr_from_value(lo_addr, 0));

            jit_value_t mask = irgen_alloc_temp(g);
            j_shl(g, mask, jit_value_from_int64(lmask), shift);
            j_xor(g, mask, mask, jit_value_from_int64(~UINT64_C(0)));
            j_and(g, cur, cur, mask);

            jit_value_t moved = irgen_alloc_temp(g);
            j_shl(g, moved, bits, shift);
            j_or(g, cur, cur, moved);
            j_store(g, JIT_SZ_64, cur, jit_addr_from_value(lo_addr, 0));

            // The bits above the first word, if any, are in the next
            jit_value_t hi_addr = irgen_word_addr(g, dst, hi_idx);
            jit_value_t hcur = irgen_alloc_temp(g);
            j_load(g, JIT_SZ_64, hcur, jit_addr_from_value(hi_addr, 0));

            jit_value_t hmask = irgen_alloc_temp(g);
            j_shr(g, hmask, jit_value_from_int64(lmask), back);
            j_xor(g, hmask, hmask, jit_value_from_int64(~UINT64_C(0)));
            j_and(g, hcur, hcur, hmask);

            jit_value_t hmoved = irgen_alloc_temp(g);
            j_shr(g, hmoved, bits, back);
            j_or(g, hcur, hcur, hmoved);
            j_store(g, JIT_SZ_64, hcur, jit_addr_from_value(hi_addr, 0));
         }
         g->next_temp = temps0;
         return;
      }

      const unsigned temps = g->next_temp;
      for (int p = 0; p < nplanes; p++) {
         jit_value_t src = p == 0 ? full : bfull;
         jit_value_t dst = p == 0 ? abits : bbits;
         jit_value_t partp = p == 0 ? part : bpart;
         for (int i = 0; i < full_words; i++) {
            // The part of the word that the part covers and the bits of the
            // part that land in it
            uint64_t covered = 0;
            for (int j = 0; j < part_words; j++) {
               const int nbits = MIN(part_size - 64 * j, 64);
               const uint64_t lmask = nbits < 64
                  ? ~UINT64_C(0) >> (64 - nbits) : ~UINT64_C(0);
               const int opos = bitpos + 64 * j;
               const int word = opos / 64, shift = opos % 64;
               if (word == i)
                  covered |= lmask << shift;
               if (word + 1 == i && shift + nbits > 64)
                  covered |= lmask >> (64 - shift);
            }

            if (covered == 0 && in_place)
               continue;

            jit_value_t w = irgen_wide_word(g, src, i);
            if (covered != 0) {
               jit_value_t merged = irgen_alloc_temp(g);
               j_and(g, merged, w, jit_value_from_int64(~covered));
               for (int j = 0; j < part_words; j++) {
                  const int nbits = MIN(part_size - 64 * j, 64);
                  const uint64_t lmask = nbits < 64
                     ? ~UINT64_C(0) >> (64 - nbits) : ~UINT64_C(0);
                  const int opos = bitpos + 64 * j;
                  const int word = opos / 64, shift = opos % 64;
                  if (word != i && !(word + 1 == i && shift + nbits > 64))
                     continue;

                  jit_value_t pj = part_size <= 64
                     ? partp : irgen_wide_word(g, partp, j);
                  jit_value_t bits = irgen_alloc_temp(g);
                  j_and(g, bits, pj, jit_value_from_int64(lmask));

                  jit_value_t moved = irgen_alloc_temp(g);
                  if (word == i) {
                     if (shift == 0)
                        j_mov(g, moved, bits);
                     else
                        j_shl(g, moved, bits, jit_value_from_int64(shift));
                  }
                  else
                     j_shr(g, moved, bits, jit_value_from_int64(64 - shift));
                  j_or(g, merged, merged, moved);
               }
               w = merged;
            }
            j_store(g, JIT_SZ_64, w, jit_addr_from_value(dst, i * 8));
            g->next_temp = temps;
         }
      }
      return;
   }
   else if (full_size > 64) {
      if (bbits.kind == JIT_VALUE_INVALID)
         bpart = bfull = jit_value_from_int64(0);

      j_send(g, 0, full);
      j_send(g, 1, bfull);
      j_send(g, 2, part);
      j_send(g, 3, bpart);
      j_send(g, 4, jit_value_from_int64(part_size));
      j_send(g, 5, pos);

      macro_vec4op(g, JIT_VEC_INSERT, full_size);

      j_recv(g, abits, 0);

      if (bbits.kind != JIT_VALUE_INVALID)
         j_recv(g, bbits, 1);

      return;
   }

   jit_value_t align = jit_value_from_int64(full_size - part_size);
   jit_value_t bitpos = irgen_alloc_temp(g);
   j_sub(g, bitpos, align, pos);
   jit_value_t mask = irgen_alloc_temp(g);
   j_shl(g, mask, irgen_vector_mask(part_size), bitpos);
   jit_value_t nmask = irgen_alloc_temp(g);
   j_xor(g, nmask, mask, jit_value_from_int64(~UINT64_C(0)));
   j_shl(g, abits, part, bitpos);

   jit_value_t amask = irgen_alloc_temp(g);
   j_and(g, amask, full, nmask);
   j_or(g, abits, amask, abits);
   if (full_size < 64)
      j_and(g, abits, abits, irgen_vector_mask(full_size));

   if (bbits.kind != JIT_VALUE_INVALID) {
      jit_value_t bmask = irgen_alloc_temp(g);
      j_shl(g, bbits, bpart, bitpos);
      j_and(g, bmask, bfull, nmask);
      j_or(g, bbits, bmask, bbits);
      if (full_size < 64)
         j_and(g, bbits, bbits, irgen_vector_mask(full_size));
   }
}

static void irgen_op_extract(jit_irgen_t *g, mir_value_t n)
{
   mir_value_t arg0 = mir_get_arg(g->mu, n, 0);

   jit_value_t full = irgen_get_value(g, arg0);
   jit_value_t pos = irgen_get_arg(g, n, 1);

   jit_value_t abits = irgen_get_slot(g, n, 0);

   jit_value_t bfull, bbits = { .kind = JIT_VALUE_INVALID };
   if (mir_is(g->mu, n, MIR_TYPE_VEC4)) {
      bfull = irgen_get_slot(g, arg0, 1);
      bbits = irgen_get_slot(g, n, 1);
   }
   else
      bfull = jit_value_from_int64(0);

   mir_type_t type = mir_get_type(g->mu, n);
   const int size = mir_get_size(g->mu, type);

   const int arg_size = mir_get_size(g->mu, mir_get_type(g->mu, arg0));
   if (arg_size > 64 && size <= 64 && pos.kind == JIT_VALUE_INT64
       && pos.int64 >= 0 && pos.int64 <= arg_size - size) {
      // At most two words of the value in memory (as __nvc_vec4op)
      const int bitpos = arg_size - size - pos.int64;
      const int word = bitpos / 64, shift = bitpos % 64;
      const bool spans = shift != 0 && size > 64 - shift;
      const int nplanes = bbits.kind != JIT_VALUE_INVALID ? 2 : 1;
      for (int p = 0; p < nplanes; p++) {
         jit_value_t src = p == 0 ? full : bfull;
         jit_value_t dst = p == 0 ? abits : bbits;
         jit_value_t lo = irgen_wide_word(g, src, word);
         j_shr(g, dst, lo, jit_value_from_int64(shift));
         if (spans) {
            jit_value_t hi = irgen_wide_word(g, src, word + 1);
            jit_value_t up = irgen_alloc_temp(g);
            j_shl(g, up, hi, jit_value_from_int64(64 - shift));
            j_or(g, dst, dst, up);
         }
         if (size < 64)
            j_and(g, dst, dst, irgen_vector_mask(size));
      }
      return;
   }
   else if (arg_size > 64
            && (size > 64 ? (arg_size + 63) / 64 <= WIDE_INLINE_WORDS
                && (size + 63) / 64 <= WIDE_INLINE_WORDS : true)
            && (pos.kind != JIT_VALUE_INT64
                || (pos.int64 >= 0 && pos.int64 <= arg_size - size))) {
      // Any position of a value in memory, a run-time one included, and a
      // result of more than one word (as __nvc_vec4op)
      const int arg_words = (arg_size + 63) / 64, res_words = (size + 63) / 64;
      const int nplanes = bbits.kind != JIT_VALUE_INVALID ? 2 : 1;
      const bool is_const = pos.kind == JIT_VALUE_INT64;
      const int64_t cbit = is_const ? arg_size - size - pos.int64 : 0;

      jit_value_t rbit = { .kind = JIT_VALUE_INVALID };
      if (!is_const) {
         rbit = irgen_alloc_temp(g);
         j_sub(g, rbit, jit_value_from_int64(arg_size - size), pos);
      }

      if (size > 64) {
         const size_t wbytes = res_words * sizeof(uint64_t);
         g->used_tlab = true;
         macro_lalloc(g, abits, jit_value_from_int64(nplanes * wbytes));
         if (nplanes == 2)
            j_add(g, bbits, abits, jit_value_from_int64(wbytes));
      }

      for (int p = 0; p < nplanes; p++) {
         jit_value_t src = p == 0 ? full : bfull;
         jit_value_t dst = p == 0 ? abits : bbits;
         const unsigned temps = g->next_temp;
         for (int i = 0; i < res_words; i++) {
            const int chunk = MIN(size - 64 * i, 64);
            if (size <= 64)
               irgen_funnel_word(g, dst, src, arg_words, is_const, cbit,
                                 rbit, i, chunk);
            else {
               jit_value_t w = irgen_alloc_temp(g);
               irgen_funnel_word(g, w, src, arg_words, is_const, cbit, rbit,
                                 i, chunk);
               j_store(g, JIT_SZ_64, w, jit_addr_from_value(dst, i * 8));
            }
            g->next_temp = temps;
         }
      }
      return;
   }
   else if (arg_size > 64) {
      j_send(g, 0, full);
      j_send(g, 1, bfull);
      j_send(g, 2, jit_value_from_int64(arg_size));
      j_send(g, 3, pos);

      macro_vec4op(g, JIT_VEC_EXTRACT, size);

      j_recv(g, abits, 0);

      if (bbits.kind != JIT_VALUE_INVALID)
         j_recv(g, bbits, 1);

      return;
   }

   jit_value_t bitpos = irgen_alloc_temp(g);
   j_sub(g, bitpos, jit_value_from_int64(arg_size - size), pos);

   jit_value_t mask = irgen_vector_mask(size);
   jit_value_t ashift = irgen_alloc_temp(g);
   j_shr(g, ashift, full, bitpos);
   j_and(g, abits, ashift, mask);

   if (bbits.kind != JIT_VALUE_INVALID) {
      jit_value_t bshift = irgen_alloc_temp(g);
      j_shr(g, bshift, bfull, bitpos);
      j_and(g, bbits, bshift, mask);
   }
}

static void irgen_op_get_counters(jit_irgen_t *g, mir_value_t n)
{
   jit_handle_t handle = irgen_get_handle(g, n, 0);

   j_send(g, 0, jit_value_from_handle(handle));
   macro_exit(g, JIT_EXIT_GET_COUNTERS);
   j_recv(g, g->map[n.id], 0);
}

static bool mir_op_is_signal_only(mir_unit_t *mu, mir_value_t n,
                                  bool *is_jit_call);

static void irgen_block(jit_irgen_t *g, mir_block_t block)
{
   irgen_bind_label(g, g->blocks[block.id]);

   g->flags = MIR_NULL_VALUE;
   g->curblock = block;

   bool block_dirty = false;
   int hdr_loop_idx = -1, prehdr_loop_idx = -1;
   if (g->n_trim_loops > 0 && g->statereg.kind != JIT_VALUE_INVALID) {
      for (unsigned k = 0; k < g->n_trim_loops; k++) {
         if (g->trim_loops[k].hdr == block.id)
            hdr_loop_idx = (int)k;
         if (g->trim_loops[k].prehdr == block.id)
            prehdr_loop_idx = (int)k;
      }
   }
   bool hdr_trimmed = false;

   const int nops = mir_count_nodes(g->mu, block);
   for (int i = 0; i < nops; i++, g->next_temp = 0) {
      mir_value_t n = mir_get_node(g->mu, block, i);
      g->cur_op = i;

      const mir_op_t op = mir_get_op(g->mu, n);
      if (op == MIR_OP_COMMENT || op == MIR_OP_CONSUME)
         continue;

      if (hdr_loop_idx >= 0 && !hdr_trimmed && op != MIR_OP_PHI) {
         hdr_trimmed = true;
         jit_value_t wm = irgen_alloc_temp(g);
         const size_t off = g->trim_loop_off + (size_t)hdr_loop_idx * sizeof(uint32_t);
         j_load(g, JIT_SZ_32, wm, jit_addr_from_value(g->statereg, off));
         macro_trim_to(g, wm);
         g->next_temp = 0;
      }

      if (prehdr_loop_idx >= 0 && i == nops - 1 && op == MIR_OP_JUMP) {
         jit_value_t wm = irgen_alloc_temp(g);
         const size_t off = g->trim_loop_off + (size_t)prehdr_loop_idx * sizeof(uint32_t);
         macro_get_tlab_alloc(g, wm);
         j_store(g, JIT_SZ_32, wm, jit_addr_from_value(g->statereg, off));
         g->next_temp = 0;
      }

      if (!g->signal_only && !g->no_mem_dirty && !block_dirty) {
         bool is_jit_call = false;
         if (!mir_op_is_signal_only(g->mu, n, &is_jit_call) && !is_jit_call) {
            macro_mem_dirty(g);
            block_dirty = true;
         }
      }

#ifdef DEBUG
      mir_set_cursor(g->mu, block, i);
      irgen_emit_debuginfo(g, n);
#endif

      switch (op) {
      case MIR_OP_CONST:
      case MIR_OP_CONST_ARRAY:
      case MIR_OP_CONST_BYTES:
      case MIR_OP_CONST_REAL:
      case MIR_OP_CONST_RECORD:
      case MIR_OP_CONST_REP:
      case MIR_OP_NULL:
      case MIR_OP_DEBUG_LOCUS:
      case MIR_OP_ADDRESS_OF:
         assert(g->map[n.id].kind != JIT_VALUE_INVALID);
         break;
      case MIR_OP_CONST_VEC:
         irgen_op_const_vec(g, n);
         break;
      case MIR_OP_TRAP_ADD:
         irgen_op_trap_add(g, n);
         break;
      case MIR_OP_NOT:
         irgen_op_not(g, n);
         break;
      case MIR_OP_AND:
         irgen_op_and(g, n);
         break;
      case MIR_OP_OR:
         irgen_op_or(g, n);
         break;
      case MIR_OP_XOR:
         irgen_op_xor(g, n);
         break;
      case MIR_OP_ADD:
         irgen_op_add(g, n);
         break;
      case MIR_OP_TRAP_MUL:
         irgen_op_trap_mul(g, n);
         break;
      case MIR_OP_MUL:
         irgen_op_mul(g, n);
         break;
      case MIR_OP_DIV:
         irgen_op_div(g, n);
         break;
      case MIR_OP_EXP:
         irgen_op_exp(g, n);
         break;
      case MIR_OP_TRAP_EXP:
         irgen_op_trap_exp(g, n);
         break;
      case MIR_OP_SUB:
         irgen_op_sub(g, n);
         break;
      case MIR_OP_TRAP_SUB:
         irgen_op_trap_sub(g, n);
         break;
      case MIR_OP_NEG:
         irgen_op_neg(g, n);
         break;
      case MIR_OP_TRAP_NEG:
         irgen_op_trap_neg(g, n);
         break;
      case MIR_OP_ABS:
         irgen_op_abs(g, n);
         break;
      case MIR_OP_MOD:
         irgen_op_mod(g, n);
         break;
      case MIR_OP_REM:
         irgen_op_rem(g, n);
         break;
      case MIR_OP_CMP:
         irgen_op_cmp(g, n);
         break;
      case MIR_OP_RETURN:
         irgen_op_return(g, n);
         break;
      case MIR_OP_STORE:
         irgen_op_store(g, n);
         break;
      case MIR_OP_LOAD:
         irgen_op_load(g, n);
         break;
      case MIR_OP_WRAP:
         irgen_op_wrap(g, n);
         break;
      case MIR_OP_UARRAY_LEFT:
         irgen_op_uarray_left(g, n);
         break;
      case MIR_OP_UARRAY_RIGHT:
         irgen_op_uarray_right(g, n);
         break;
      case MIR_OP_UARRAY_DIR:
         irgen_op_uarray_dir(g, n);
         break;
      case MIR_OP_UARRAY_LEN:
         irgen_op_uarray_len(g, n);
         break;
      case MIR_OP_UNWRAP:
         irgen_op_unwrap(g, n);
         break;
      case MIR_OP_CAST:
         irgen_op_cast(g, n);
         break;
      case MIR_OP_RANGE_NULL:
         irgen_op_range_null(g, n);
         break;
      case MIR_OP_RANGE_LENGTH:
         irgen_op_range_length(g, n);
         break;
      case MIR_OP_COND:
         irgen_op_cond(g, n);
         break;
      case MIR_OP_SELECT:
         irgen_op_select(g, n);
         break;
      case MIR_OP_TERNARY:
         irgen_op_ternary(g, n);
         break;
      case MIR_OP_JUMP:
         irgen_op_jump(g, n);
         break;
      case MIR_OP_ARRAY_REF:
         irgen_op_array_ref(g, n);
         break;
      case MIR_OP_TABLE_REF:
         irgen_op_table_ref(g, n);
         break;
      case MIR_OP_CONTEXT_UPREF:
         irgen_op_context_upref(g, n);
         break;
      case MIR_OP_FCALL:
      case MIR_OP_INSTANCE_INIT:
         irgen_op_fcall(g, n);
         break;
      case MIR_OP_PCALL:
         irgen_op_pcall(g, n);
         break;
      case MIR_OP_RESUME:
         irgen_op_resume(g, n);
         break;
      case MIR_OP_SYSCALL:
         irgen_op_syscall(g, n);
         break;
      case MIR_OP_WAIT:
         irgen_op_wait(g, n);
         break;
      case MIR_OP_SCHED_PROCESS:
         irgen_op_sched_process(g, n);
         break;
      case MIR_OP_SCHED_INACTIVE:
         irgen_op_sched_inactive(g, n);
         break;
      case MIR_OP_COPY:
         irgen_op_copy(g, n);
         break;
      case MIR_OP_SET:
         irgen_op_set(g, n);
         break;
      case MIR_OP_VAR_UPREF:
         irgen_op_var_upref(g, n);
         break;
      case MIR_OP_INDEX_CHECK:
         irgen_op_index_check(g, n);
         break;
      case MIR_OP_DIR_CHECK:
         irgen_op_dir_check(g, n);
         break;
      case MIR_OP_RANGE_CHECK:
         irgen_op_range_check(g, n);
         break;
      case MIR_OP_PACKAGE_INIT:
         irgen_op_package_init(g, n);
         break;
      case MIR_OP_LINK_PACKAGE:
         irgen_op_link_package(g, n);
         break;
      case MIR_OP_LINK_VAR:
         irgen_op_link_var(g, n);
         break;
      case MIR_OP_RECORD_REF:
         irgen_op_record_ref(g, n);
         break;
      case MIR_OP_NEW:
         irgen_op_new(g, n);
         break;
      case MIR_OP_ALLOC:
         irgen_op_alloc(g, n);
         break;
      case MIR_OP_ALL:
         irgen_op_all(g, n);
         break;
      case MIR_OP_EXPONENT_CHECK:
         irgen_op_exponent_check(g, n);
         break;
      case MIR_OP_NULL_CHECK:
         irgen_op_null_check(g, n);
         break;
      case MIR_OP_ZERO_CHECK:
         irgen_op_zero_check(g, n);
         break;
      case MIR_OP_LENGTH_CHECK:
         irgen_op_length_check(g, n);
         break;
      case MIR_OP_CLOSURE:
         irgen_op_closure(g, n);
         break;
      case MIR_OP_RESOLUTION_WRAPPER:
         irgen_op_resolution_wrapper(g, n);
         break;
      case MIR_OP_INIT_SIGNAL:
         irgen_op_init_signal(g, n);
         break;
      case MIR_OP_ALIAS_SIGNAL:
         irgen_op_alias_signal(g, n);
         break;
      case MIR_OP_MAP_SIGNAL:
         irgen_op_map_signal(g, n);
         break;
      case MIR_OP_MAP_CONST:
         irgen_op_map_const(g, n);
         break;
      case MIR_OP_RESOLVE_SIGNAL:
         irgen_op_resolve_signal(g, n);
         break;
      case MIR_OP_UNREACHABLE:
         irgen_op_unreachable(g, n);
         break;
      case MIR_OP_REPORT:
         irgen_op_report(g, n);
         break;
      case MIR_OP_TCHECK:
         irgen_op_tcheck(g, n);
         break;
      case MIR_OP_ASSERT:
         irgen_op_assert(g, n);
         break;
      case MIR_OP_CASE:
         irgen_op_case(g, n);
         break;
      case MIR_OP_PROTECTED_INIT:
         irgen_op_protected_init(g, n);
         break;
      case MIR_OP_REFLECT_VALUE:
         irgen_op_reflect_value(g, n);
         break;
      case MIR_OP_REFLECT_SUBTYPE:
         irgen_op_reflect_subtype(g, n);
         break;
      case MIR_OP_PROCESS_INIT:
         irgen_op_process_init(g, n);
         break;
      case MIR_OP_FILE_OPEN:
         irgen_op_file_open(g, n);
         break;
      case MIR_OP_FILE_READ:
         irgen_op_file_read(g, n);
         break;
      case MIR_OP_FILE_WRITE:
         irgen_op_file_write(g, n);
         break;
      case MIR_OP_PACKAGE_SCOPE:
         irgen_op_package_scope(g, n);
         break;
      case MIR_OP_ARRAY_SCOPE:
         irgen_op_array_scope(g, n);
         break;
      case MIR_OP_RECORD_SCOPE:
         irgen_op_record_scope(g, n);
         break;
      case MIR_OP_POP_SCOPE:
         irgen_op_pop_scope(g, n);
         break;
      case MIR_OP_DRIVE_SIGNAL:
         irgen_op_drive_signal(g, n);
         break;
      case MIR_OP_TRANSFER_SIGNAL:
         irgen_op_transfer_signal(g, n);
         break;
      case MIR_OP_RESOLVED:
         irgen_op_resolved(g, n);
         break;
      case MIR_OP_LAST_VALUE:
         irgen_op_last_value(g, n);
         break;
      case MIR_OP_SCHED_WAVEFORM:
         irgen_op_sched_waveform(g, n);
         break;
      case MIR_OP_DISCONNECT:
         irgen_op_disconnect(g, n);
         break;
      case MIR_OP_FORCE:
         irgen_op_force(g, n);
         break;
      case MIR_OP_RELEASE:
         irgen_op_release(g, n);
         break;
      case MIR_OP_DEPOSIT_SIGNAL:
         irgen_op_deposit_signal(g, n);
         break;
      case MIR_OP_SCHED_DEPOSIT:
         irgen_op_sched_deposit(g, n);
         break;
      case MIR_OP_PUT_DRIVER:
         irgen_op_put_driver(g, n);
         break;
      case MIR_OP_EVENT:
         irgen_op_event(g, n);
         break;
      case MIR_OP_ACTIVE:
         irgen_op_active(g, n);
         break;
      case MIR_OP_SCHED_EVENT:
         irgen_op_sched_event(g, n);
         break;
      case MIR_OP_CLEAR_EVENT:
         irgen_op_clear_event(g, n);
         break;
      case MIR_OP_SCHED_ACTIVE:
         irgen_op_sched_active(g, n);
         break;
      case MIR_OP_STMT_PROBE:
         irgen_op_stmt_probe(g, n);
         break;
      case MIR_OP_DEBUG_OUT:
         irgen_op_debug_out(g, n);
         break;
      case MIR_OP_LAST_EVENT:
         irgen_op_last_event(g, n);
         break;
      case MIR_OP_LAST_ACTIVE:
         irgen_op_last_active(g, n);
         break;
      case MIR_OP_DRIVING:
         irgen_op_driving(g, n);
         break;
      case MIR_OP_DRIVING_VALUE:
         irgen_op_driving_value(g, n);
         break;
      case MIR_OP_COVER_STMT:
      case MIR_OP_COVER_BRANCH:
      case MIR_OP_COVER_EXPR:
         irgen_op_cover_increment(g, n);
         break;
      case MIR_OP_COVER_TOGGLE:
         irgen_op_cover_toggle(g, n);
         break;
      case MIR_OP_COVER_STATE:
         irgen_op_cover_state(g, n);
         break;
      case MIR_OP_ENTER_STATE:
         irgen_op_enter_state(g, n);
         break;
      case MIR_OP_FUNCTION_TRIGGER:
         irgen_op_function_trigger(g, n);
         break;
      case MIR_OP_OR_TRIGGER:
         irgen_op_or_trigger(g, n);
         break;
      case MIR_OP_CMP_TRIGGER:
         irgen_op_cmp_trigger(g, n);
         break;
      case MIR_OP_LEVEL_TRIGGER:
         irgen_op_level_trigger(g, n);
         break;
      case MIR_OP_ADD_TRIGGER:
         irgen_op_add_trigger(g, n);
         break;
      case MIR_OP_BIND_FOREIGN:
         irgen_op_bind_foreign(g, n);
         break;
      case MIR_OP_INSTANCE_NAME:
         irgen_op_instance_name(g, n);
         break;
      case MIR_OP_BIND_EXTERNAL:
         irgen_op_bind_external(g, n);
         break;
      case MIR_OP_PACK:
         irgen_op_pack(g, n);
         break;
      case MIR_OP_UNPACK:
         irgen_op_unpack(g, n);
         break;
      case MIR_OP_BINARY:
         irgen_op_binary(g, n);
         break;
      case MIR_OP_UNARY:
         irgen_op_unary(g, n);
         break;
      case MIR_OP_INSERT:
         irgen_op_insert(g, n);
         break;
      case MIR_OP_EXTRACT:
         irgen_op_extract(g, n);
         break;
      case MIR_OP_TEST:
         irgen_op_test(g, n);
         break;
      case MIR_OP_DEFINED:
         irgen_op_defined(g, n);
         break;
      case MIR_OP_GET_COUNTERS:
         irgen_op_get_counters(g, n);
         break;
      case MIR_OP_LOAD_PACKED:
         irgen_op_load_packed(g, n);
         break;
      case MIR_OP_ISLAND_LOAD:
         irgen_op_island_load(g, n);
         break;
      case MIR_OP_ISLAND_LOAD_PACKED:
         irgen_op_island_load_packed(g, n);
         break;
      case MIR_OP_ISLAND_STORE:
         irgen_op_island_store(g, n);
         break;
      case MIR_OP_ISLAND_STORE_PACKED:
         irgen_op_island_store_packed(g, n);
         break;
      default:
         DEBUG_ONLY(mir_dump(g->mu));
         fatal_trace("cannot generate JIT IR for MIR op %s", mir_op_string(op));
      }
   }

   DEBUG_ONLY(if (nops == 0) j_trap(g));
}

static bool irgen_temp_in_state(jit_irgen_t *g, mir_value_t var)
{
   // A large temporary of a unit that is re-entered after each wait
   // would be reallocated on the heap at every resume
   switch (mir_get_kind(g->mu)) {
   case MIR_UNIT_PROCEDURE:
      break;
   case MIR_UNIT_PROCESS:
      if (g->stateless)
         return false;
      break;
   default:
      return false;
   }

   const mir_var_flags_t flags = mir_get_var_flags(g->mu, var);
   if ((flags & (MIR_VAR_TEMP | MIR_VAR_HEAP)) != MIR_VAR_TEMP)
      return false;

   return irgen_size_bytes(g, mir_get_var_type(g->mu, var)) > MAX_STACK_ALLOC;
}

static void irgen_stack_vars(jit_irgen_t *g)
{
   bool all_on_stack;
   switch (mir_get_kind(g->mu)) {
   case MIR_UNIT_PROCESS:
   case MIR_UNIT_PROPERTY:
      all_on_stack = g->stateless;
      break;
   case MIR_UNIT_INSTANCE:
   case MIR_UNIT_PROCEDURE:
   case MIR_UNIT_PACKAGE:
   case MIR_UNIT_PROTECTED:
      all_on_stack = false;
      break;
   default:
      all_on_stack = !g->needs_context;
      break;
   }

   const int nvars = mir_count_vars(g->mu);
   for (int i = 0; i < nvars; i++) {
      mir_value_t var = mir_get_var(g->mu, i);
      const mir_var_flags_t flags = mir_get_var_flags(g->mu, var);
      if (!all_on_stack && !(flags & MIR_VAR_TEMP))
         continue;
      else if (irgen_temp_in_state(g, var))
         continue;

      g->vars[i] = irgen_alloc_reg(g, 1);

      mir_type_t type = mir_get_var_type(g->mu, var);
      const int sz = irgen_size_bytes(g, type);
      if ((flags & MIR_VAR_HEAP) || sz > MAX_STACK_ALLOC) {
         macro_lalloc(g, g->vars[i], jit_value_from_int64(sz));
         g->used_tlab = true;
      }
      else
         macro_salloc(g, g->vars[i], sz);
   }
}

static void irgen_context_struct(jit_irgen_t *g)
{
   const mir_unit_kind_t kind = mir_get_kind(g->mu);
   size_t sz = 0;
   sz += sizeof(void *);   // Context parameter
   if (kind == MIR_UNIT_PROCESS || kind == MIR_UNIT_PROCEDURE) {
      sz += sizeof(void *);   // Suspended procedure state
      sz += sizeof(int32_t);  // State number
      if (kind == MIR_UNIT_PROCEDURE)
         sz += sizeof(uint32_t);  // Saved TLAB watermark on initial entry
   }

   const int nvars = mir_count_vars(g->mu);
   link_tab_t *linktab = xmalloc_array(nvars, sizeof(link_tab_t));

   if (g->statereg.kind == JIT_VALUE_INVALID)
      g->statereg = irgen_alloc_reg(g, 1);

   for (int i = 0; i < nvars; i++) {
      mir_value_t var = mir_get_var(g->mu, i);
      if (irgen_temp_in_state(g, var)) {
         mir_type_t type = mir_get_var_type(g->mu, var);
         sz = ALIGN_UP(sz, irgen_align_of(g, type));
         linktab[i].name = NULL;
         linktab[i].offset = PTRDIFF_MAX;
         g->vars[i] = jit_addr_from_value(g->statereg, sz);
         sz += irgen_size_bytes(g, type);
      }
      else if (mir_get_var_flags(g->mu, var) & MIR_VAR_TEMP) {
         linktab[i].name = NULL;
         linktab[i].offset = PTRDIFF_MAX;
      }
      else {
         mir_type_t type = mir_get_var_type(g->mu, var);
         const int align = irgen_align_of(g, type);
         sz = ALIGN_UP(sz, align);
         linktab[i].name = mir_get_name(g->mu, var);
         linktab[i].offset = sz;
         g->vars[i] = jit_addr_from_value(g->statereg, sz);
         sz += irgen_size_bytes(g, type);
      }
   }

   if (g->n_trim_loops > 0) {
      sz = ALIGN_UP(sz, sizeof(uint32_t));
      g->trim_loop_off = sz;
      sz += g->n_trim_loops * sizeof(uint32_t);
   }

   if (kind == MIR_UNIT_PROTECTED || kind == MIR_UNIT_PACKAGE) {
      // Protected types must always be allocated on the global heap
      // as the result may be stored in an access.  A package may be first
      // used by a running process and it outlives that process.
      macro_galloc(g, g->statereg, jit_value_from_int64(sz));
   }
   else {
      macro_lalloc(g, g->statereg, jit_value_from_int64(sz));
      g->used_tlab = true;
   }

   // Publish the variable offset table early to handle circular references
   // This may be read by another thread while in the COMPILING state
   g->func->nvars = nvars;
   store_release(&(g->func->linktab), linktab);
}

static void irgen_params(jit_irgen_t *g, int first)
{
   // We never need more than the first few argument types
   ffi_type_t types[7];
   types[first] = FFI_POINTER;
   types[0] = FFI_VOID;

   jit_value_t spill = { .kind = JIT_VALUE_INVALID };
   int32_t spilloff = 0;

   const int nparams = mir_count_params(g->mu);
   g->params = xmalloc_array(nparams, sizeof(jit_value_t));

   for (int i = 0, pslot = first; i < nparams; i++) {
      mir_value_t p = mir_get_param(g->mu, i);
      mir_type_t type = mir_get_type(g->mu, p);
      int slots = mir_get_slots(g->mu, type);

      g->params[p.id] = irgen_alloc_reg(g, slots);

      if (pslot + slots >= JIT_MAX_ARGS - 1) {
         // Large number of arguments spill to the heap
         if (spill.kind == JIT_VALUE_INVALID) {
            spill = irgen_alloc_temp(g);
            j_recv(g, spill, JIT_MAX_ARGS - 1);
            pslot = JIT_MAX_ARGS;
         }

         for (int i = 0; i < slots; i++, spilloff += sizeof(jit_scalar_t)) {
            jit_value_t slot = irgen_get_slot(g, p, i);
            jit_value_t ptr = jit_addr_from_value(spill, spilloff);
            j_load(g, JIT_SZ_64, slot, ptr);
         }
      }
      else {
         for (int i = 0; i < slots; i++) {
            jit_value_t slot = irgen_get_slot(g, p, i);
            j_recv(g, slot, pslot++);
         }
      }

      if (i + first + 1 < ARRAY_LEN(types))
         types[i + first + 1] = irgen_ffi_type(g, type);
   }

   mir_unit_kind_t kind = mir_get_kind(g->mu);
   if (kind == MIR_UNIT_FUNCTION || kind == MIR_UNIT_THUNK) {
      mir_type_t rtype = mir_get_result(g->mu);
      if (!mir_is_null(rtype))
         types[0] = irgen_ffi_type(g, rtype);
   }

   const int ntypes = MIN(ARRAY_LEN(types), first + nparams + 1);
   g->spec = ffi_spec_new(types, ntypes);
}

static int irgen_count_param_slots(jit_irgen_t *g)
{
   int nslots = 0;
   const int nparams = mir_count_params(g->mu);
   for (int i = 0; i < nparams; i++) {
      mir_type_t ptype = mir_get_type(g->mu, mir_get_param(g->mu, i));
      nslots += mir_get_slots(g->mu, ptype);
   }
   return nslots;
}

static void irgen_jump_table(jit_irgen_t *g)
{
   const bool is_process = (mir_get_kind(g->mu) == MIR_UNIT_PROCESS);

   g->statereg = irgen_alloc_reg(g, 1);
   j_recv(g, g->statereg, is_process ? irgen_count_param_slots(g) + 1 : 0);

   irgen_label_t *cont = irgen_alloc_label(g);
   j_cmp(g, JIT_CC_EQ, g->statereg, jit_value_from_int64(0));
   j_jump(g, JIT_CC_T, cont);

   jit_value_t state_ptr = irgen_state_ptr(g);
   jit_value_t state = irgen_alloc_temp(g);
   j_load(g, JIT_SZ_32, state, state_ptr);

   const int nblocks = mir_count_blocks(g->mu);

   bit_mask_t have;
   mask_init(&have, nblocks);

   for (int i = 0; i < nblocks; i++) {
      mir_block_t b = mir_get_block(g->mu, i);

      const int num_nodes = mir_count_nodes(g->mu, b);
      if (num_nodes == 0)
         continue;

      mir_value_t last = mir_get_node(g->mu, b, num_nodes - 1);

      mir_block_t target = MIR_NULL_BLOCK;
      const mir_op_t last_op = mir_get_op(g->mu, last);

      if (last_op == MIR_OP_WAIT || last_op == MIR_OP_PCALL)
         target = mir_cast_block(mir_get_arg(g->mu, last, 0));
      else if (is_process && last_op == MIR_OP_RETURN)
         target = mir_get_block(g->mu, 1);

      if (mir_is_null(target) || mask_test(&have, target.id))
         continue;

      macro_case(g, state, jit_value_from_int64(target.id),
                 g->blocks[target.id]);

      mask_set(&have, target.id);
   }

   DEBUG_ONLY(j_trap(g));

   irgen_bind_label(g, cont);
   mask_free(&have);
}

static void irgen_analyse(jit_irgen_t *g)
{
   // A process is stateless if it has no non-temporary variables and
   // all wait statements resume at the initial block
   const mir_unit_kind_t kind = mir_get_kind(g->mu);
   g->stateless = (kind == MIR_UNIT_PROCESS || kind == MIR_UNIT_PROPERTY);

   const int nvars = mir_count_vars(g->mu);
   for (int i = 0; i < nvars; i++) {
      mir_value_t var = mir_get_var(g->mu, i);
      if (!(mir_get_var_flags(g->mu, var) & MIR_VAR_TEMP)) {
         g->stateless = false;
         break;
      }
   }

   const int nblocks = mir_count_blocks(g->mu);
   for (int i = 0; i < nblocks; i++) {
      mir_block_t b = mir_get_block(g->mu, i);

      const int nops = mir_count_nodes(g->mu, b);
      for (int j = 0; j < nops; j++) {
         mir_value_t n = mir_get_node(g->mu, b, j);
         const mir_op_t op = mir_get_op(g->mu, n);
         if (j == nops - 1 && op == MIR_OP_WAIT) {
            mir_block_t target = mir_cast_block(mir_get_arg(g->mu, n, 0));
            if (target.id != 1) {
               // This a kludge: remove it when MIR optimises better
               if (mir_count_nodes(g->mu, target) != 1)
                  g->stateless = false;
               else {
                  mir_value_t n0 = mir_get_node(g->mu, target, 0);
                  if (mir_get_op(g->mu, n0) != MIR_OP_JUMP)
                     g->stateless = false;
                  else if (mir_cast_block(mir_get_arg(g->mu, n0, 0)).id != 1)
                     g->stateless = false;
               }
            }
         }
         else if (j == nops - 1 && op == MIR_OP_PCALL)
            g->stateless = false;
         else if (op == MIR_OP_CONTEXT_UPREF) {
            const int hops = irgen_get_const(g, n, 0);
            if (hops == 0) {
               g->needs_context = true;
               g->stateless = false;
            }
         }
      }
   }
}

static void irgen_instance_entry(jit_irgen_t *g)
{
   const ffi_type_t types[] = { FFI_POINTER, FFI_POINTER };
   g->spec = ffi_spec_new(types, ARRAY_LEN(types));

   irgen_params(g, 1);
   irgen_stack_vars(g);
   irgen_context_struct(g);

   // Stash context pointer
   jit_value_t context = irgen_alloc_temp(g);
   j_recv(g, context, 0);
   j_store(g, JIT_SZ_PTR, context, jit_addr_from_value(g->statereg, 0));
}

static void irgen_process_entry(jit_irgen_t *g)
{
   const ffi_type_t types[] = { FFI_POINTER, FFI_POINTER, FFI_POINTER };
   g->spec = ffi_spec_new(types, ARRAY_LEN(types));

   irgen_params(g, 1);
   irgen_stack_vars(g);

   if (g->stateless) {
      g->contextarg = irgen_alloc_reg(g, 1);
      j_recv(g, g->contextarg, 0);

      jit_value_t state = irgen_alloc_temp(g);
      j_recv(g, state, irgen_count_param_slots(g) + 1);
      j_cmp(g, JIT_CC_EQ, state, jit_null_ptr());
      j_jump(g, JIT_CC_F, g->blocks[1]);
   }
   else {
      irgen_jump_table(g);
      irgen_context_struct(g);

      // Stash context pointer
      jit_value_t context = irgen_alloc_temp(g);
      j_recv(g, context, 0);
      j_store(g, JIT_SZ_PTR, context, jit_addr_from_value(g->statereg, 0));
      j_store(g, JIT_SZ_PTR, jit_value_from_int64(0), irgen_pcall_ptr(g));
   }
}

static void irgen_property_entry(jit_irgen_t *g)
{
   irgen_params(g, 1);
   irgen_stack_vars(g);

   jit_value_t state = irgen_alloc_reg(g, 1);
   j_recv(g, state, 0);
   j_cmp(g, JIT_CC_EQ, state, jit_null_ptr());
   j_jump(g, JIT_CC_F, g->blocks[1]);

   if (g->stateless)
      g->contextarg = g->params[0];
   else {
      g->statereg = state;

      irgen_context_struct(g);

      // Stash context pointer
      jit_value_t context = jit_addr_from_value(g->statereg, 0);
      j_store(g, JIT_SZ_PTR, g->params[0], context);
   }
}

static void irgen_function_entry(jit_irgen_t *g)
{
   const bool is_procedure = mir_is_null(mir_get_result(g->mu));
   const int first_param = is_procedure ? 1 : 0;
   irgen_params(g, first_param);

   irgen_stack_vars(g);

   if (g->needs_context)
      irgen_context_struct(g);

   if (g->statereg.kind != JIT_VALUE_INVALID && mir_get_parent(g->mu) != NULL) {
      // Stash context pointer
      j_store(g, JIT_SZ_PTR, g->params[0], jit_addr_from_value(g->statereg, 0));
   }
}

static void irgen_procedure_entry(jit_irgen_t *g)
{
   irgen_stack_vars(g);
   irgen_jump_table(g);
   irgen_params(g, 1);
   irgen_context_struct(g);

   // Stash context pointer and initial TLAB watermark
   j_store(g, JIT_SZ_PTR, g->params[0], jit_addr_from_value(g->statereg, 0));
   j_store(g, JIT_SZ_PTR, jit_value_from_int64(0), irgen_pcall_ptr(g));
   {
      jit_value_t wm = irgen_alloc_temp(g);
      macro_get_watermark(g, wm);
      j_store(g, JIT_SZ_32, wm,
              jit_addr_from_value(g->statereg,
                                  2 * sizeof(void *) + sizeof(int32_t)));
   }
}

static void irgen_thunk_entry(jit_irgen_t *g)
{
   g->contextarg = irgen_alloc_reg(g, 1);
   j_recv(g, g->contextarg, 0);
   irgen_stack_vars(g);

   if (g->needs_context)
      irgen_context_struct(g);
}

static void irgen_package_entry(jit_irgen_t *g)
{
   const bool is_top_level = mir_get_parent(g->mu) == NULL;

   if (is_top_level) {
      // It's harmless to initialise a package multiple times, just return
      // the existing context pointer
      irgen_label_t *cont = irgen_alloc_label(g);
      jit_value_t priv = irgen_alloc_temp(g);
      macro_getpriv(g, priv, g->func->handle);
      j_cmp(g, JIT_CC_EQ, priv, jit_value_from_int64(0));
      j_jump(g, JIT_CC_T, cont);
      j_send(g, 0, priv);
      j_ret(g);
      irgen_bind_label(g, cont);
   }

   irgen_stack_vars(g);
   irgen_context_struct(g);

   // Stash context pointer
   jit_value_t context = irgen_alloc_temp(g);
   j_recv(g, context, 0);
   j_store(g, JIT_SZ_PTR, context, jit_addr_from_value(g->statereg, 0));

   if (is_top_level)
      macro_putpriv(g, g->func->handle, g->statereg);
}

static void irgen_protected_entry(jit_irgen_t *g)
{
   const ffi_type_t types[] = { FFI_POINTER };
   g->spec = ffi_spec_new(types, ARRAY_LEN(types));

   irgen_params(g, 1);
   irgen_stack_vars(g);
   irgen_context_struct(g);

   // Stash context pointer
   jit_value_t context = irgen_alloc_temp(g);
   j_recv(g, context, 0);
   j_store(g, JIT_SZ_PTR, context, jit_addr_from_value(g->statereg, 0));
}

static void irgen_preallocate(jit_irgen_t *g, mir_block_t block)
{
   g->blocks[block.id] = irgen_alloc_label(g);

   const unsigned num_vregs = mir_count_vregs(g->mu);
   jit_value_t *vregs LOCAL = xmalloc_array(num_vregs, sizeof(jit_value_t));
   for (unsigned i = 0; i < num_vregs; i++)
      vregs[i].kind = JIT_VALUE_INVALID;

   const int nops = mir_count_nodes(g->mu, block);
   for (int i = 0; i < nops; i++) {
      DEBUG_ONLY(mir_set_cursor(g->mu, block, i));
      mir_value_t n = mir_get_node(g->mu, block, i);

      switch (mir_get_op(g->mu, n)) {
      case MIR_OP_CONST:
         irgen_op_const(g, n);
         break;
      case MIR_OP_CONST_REAL:
         irgen_op_const_real(g, n);
         break;
      case MIR_OP_CONST_ARRAY:
         irgen_op_const_array(g, n);
         break;
      case MIR_OP_CONST_BYTES:
         irgen_op_const_bytes(g, n);
         break;
      case MIR_OP_CONST_REP:
         irgen_op_const_rep(g, n);
         break;
      case MIR_OP_CONST_RECORD:
         irgen_op_const_record(g, n);
         break;
      case MIR_OP_NULL:
         irgen_op_null(g, n);
         break;
      case MIR_OP_DEBUG_LOCUS:
         irgen_op_debug_locus(g, n);
         break;
      case MIR_OP_ADDRESS_OF:
         irgen_op_address_of(g, n);
         break;
      default:
         {
            mir_type_t type = mir_get_type(g->mu, n);
            if (mir_is_null(type))
               g->map[n.id].kind = JIT_VALUE_INVALID;
            else {
               mir_vreg_t vreg = mir_get_vreg(g->mu, n);
               assert(vreg.first != MIR_VREG_MAX);
               assert(vreg.first < num_vregs);
               assert(vreg.width > 0);

               if (vregs[vreg.first].kind == JIT_VALUE_INVALID)
                  vregs[vreg.first] = irgen_alloc_reg(g, vreg.width);

               g->map[n.id] = vregs[vreg.first];
            }
         }
         break;
      }
   }
}

static bool mir_is_private_dest(mir_unit_t *mu, mir_value_t dst)
{
   for (;;) {
      if (dst.tag == MIR_TAG_VAR)
         return !(mir_get_var_flags(mu, dst) & MIR_VAR_HEAP);
      if (dst.tag != MIR_TAG_NODE)
         return false;

      const mir_op_t op = mir_get_op(mu, dst);
      if (op == MIR_OP_ARRAY_REF || op == MIR_OP_RECORD_REF)
         dst = mir_get_arg(mu, dst, 0);
      else
         return false;
   }
}

static bool mir_op_is_signal_only(mir_unit_t *mu, mir_value_t n,
                                  bool *is_jit_call)
{
   if (is_jit_call != NULL)
      *is_jit_call = false;

   switch (mir_get_op(mu, n)) {
   case _MIR_DELETED_OP:
   case MIR_OP_COMMENT:
   case MIR_OP_CONSUME:
   case MIR_OP_RETURN:
   case MIR_OP_JUMP:
   case MIR_OP_COND:
   case MIR_OP_CASE:
   case MIR_OP_PHI:
   case MIR_OP_SELECT:
   case MIR_OP_TERNARY:
   case MIR_OP_WAIT:
   case MIR_OP_CONST:
   case MIR_OP_CONST_REAL:
   case MIR_OP_CONST_ARRAY:
   case MIR_OP_CONST_REP:
   case MIR_OP_CONST_RECORD:
   case MIR_OP_CONST_VEC:
   case MIR_OP_NULL:
   case MIR_OP_DEBUG_LOCUS:
   case MIR_OP_ADD:
   case MIR_OP_SUB:
   case MIR_OP_MUL:
   case MIR_OP_DIV:
   case MIR_OP_REM:
   case MIR_OP_MOD:
   case MIR_OP_EXP:
   case MIR_OP_AND:
   case MIR_OP_OR:
   case MIR_OP_XOR:
   case MIR_OP_NOT:
   case MIR_OP_NEG:
   case MIR_OP_ABS:
   case MIR_OP_CMP:
   case MIR_OP_CAST:
   case MIR_OP_TRAP_ADD:
   case MIR_OP_TRAP_SUB:
   case MIR_OP_TRAP_MUL:
   case MIR_OP_TRAP_EXP:
   case MIR_OP_TRAP_NEG:
   case MIR_OP_RANGE_CHECK:
   case MIR_OP_INDEX_CHECK:
   case MIR_OP_NULL_CHECK:
   case MIR_OP_LENGTH_CHECK:
   case MIR_OP_ZERO_CHECK:
   case MIR_OP_EXPONENT_CHECK:
   case MIR_OP_DIR_CHECK:
   case MIR_OP_RANGE_LENGTH:
   case MIR_OP_RANGE_NULL:
   case MIR_OP_BINARY:
   case MIR_OP_UNARY:
   case MIR_OP_INSERT:
   case MIR_OP_TEST:
   case MIR_OP_DEFINED:
   case MIR_OP_EXTRACT:
   case MIR_OP_PACK:
   case MIR_OP_WRAP:
   case MIR_OP_UNWRAP:
   case MIR_OP_UARRAY_LEN:
   case MIR_OP_UARRAY_LEFT:
   case MIR_OP_UARRAY_RIGHT:
   case MIR_OP_UARRAY_DIR:
   case MIR_OP_ARRAY_REF:
   case MIR_OP_TABLE_REF:
   case MIR_OP_RECORD_REF:
   case MIR_OP_ADDRESS_OF:
   case MIR_OP_ALL:
   case MIR_OP_LOAD:
   case MIR_OP_VAR_UPREF:
   case MIR_OP_CONTEXT_UPREF:
   case MIR_OP_LINK_VAR:
   case MIR_OP_LINK_PACKAGE:
   case MIR_OP_RESOLVED:
   case MIR_OP_LAST_VALUE:
   case MIR_OP_EVENT:
   case MIR_OP_ACTIVE:
   case MIR_OP_LAST_EVENT:
   case MIR_OP_LAST_ACTIVE:
   case MIR_OP_DRIVING:
   case MIR_OP_DRIVING_VALUE:
   case MIR_OP_DRIVE_SIGNAL:
   case MIR_OP_SCHED_WAVEFORM:
   case MIR_OP_SCHED_EVENT:
   case MIR_OP_CLEAR_EVENT:
   case MIR_OP_SCHED_PROCESS:
   case MIR_OP_SCHED_INACTIVE:
   case MIR_OP_SCHED_ACTIVE:
   case MIR_OP_SCHED_DEPOSIT:
   case MIR_OP_DEPOSIT_SIGNAL:
   case MIR_OP_LOAD_PACKED:
   case MIR_OP_ISLAND_LOAD:
   case MIR_OP_ISLAND_STORE:
   case MIR_OP_ISLAND_LOAD_PACKED:
   case MIR_OP_ISLAND_STORE_PACKED:
   case MIR_OP_PUT_DRIVER:
   case MIR_OP_FORCE:
   case MIR_OP_RELEASE:
   case MIR_OP_DISCONNECT:
   case MIR_OP_TRANSFER_SIGNAL:
   case MIR_OP_OR_TRIGGER:
   case MIR_OP_CMP_TRIGGER:
   case MIR_OP_LEVEL_TRIGGER:
   case MIR_OP_ADD_TRIGGER:
   case MIR_OP_COVER_STMT:
   case MIR_OP_COVER_BRANCH:
   case MIR_OP_COVER_TOGGLE:
   case MIR_OP_COVER_EXPR:
   case MIR_OP_COVER_STATE:
   case MIR_OP_UNREACHABLE:
   case MIR_OP_ASSERT:
   case MIR_OP_REPORT:
   case MIR_OP_DEBUG_OUT:
   case MIR_OP_GET_COUNTERS:
   case MIR_OP_ENTER_STATE:
   case MIR_OP_POP_SCOPE:
   case MIR_OP_PACKAGE_SCOPE:
   case MIR_OP_ARRAY_SCOPE:
   case MIR_OP_RECORD_SCOPE:
      return true;

   case MIR_OP_STORE:
   case MIR_OP_COPY:
   case MIR_OP_SET:
      return mir_is_private_dest(mu, mir_get_arg(mu, n, 0));

   case MIR_OP_UNPACK:
      {
         mir_value_t tmp = mir_get_arg(mu, n, 2);
         return mir_is_null(tmp) || mir_is_private_dest(mu, tmp);
      }

   case MIR_OP_FCALL:
      {
         ident_t fn = mir_get_name(mu, mir_get_arg(mu, n, 0));
         if (fn == ident_new("__sv_poll_watch_sig")
             || fn == ident_new("__sv_poll_watch")
             || fn == ident_new("__sv_poll_wait")
             || fn == ident_new("__sv_poll_fired")
             || fn == ident_new("__sv_reactive_yield")
             || fn == ident_new("__sv_sva_yield")
             || fn == ident_new("__sv_event_trigger"))
            return true;

         if (is_jit_call != NULL)
            *is_jit_call = jit_bind_intrinsic(fn) == NULL;
         return false;
      }

   case MIR_OP_PCALL:
      if (is_jit_call != NULL) {
         ident_t fn = mir_get_name(mu, mir_get_arg(mu, n, 1));
         *is_jit_call = jit_bind_intrinsic(fn) == NULL;
      }
      return false;

   case MIR_OP_RESUME:
      if (is_jit_call != NULL) {
         ident_t fn = mir_get_name(mu, mir_get_arg(mu, n, 0));
         *is_jit_call = jit_bind_intrinsic(fn) == NULL;
      }
      return false;

   case MIR_OP_SYSCALL:
      if (mir_count_args(mu, n) == 2) {
         ident_t fn = mir_get_name(mu, mir_get_arg(mu, n, 0));
         if (fn == ident_new("$time")
             || fn == ident_new("$stime")
             || fn == ident_new("$realtime"))
            return true;
      }
      return false;

   default:
      return false;
   }
}

static bool mir_unit_is_signal_only(mir_unit_t *mu)
{
   if (mir_get_kind(mu) != MIR_UNIT_PROCESS)
      return false;

   const int nblocks = mir_count_blocks(mu);
   for (int b = 0; b < nblocks; b++) {
      mir_block_t block = mir_get_block(mu, b);
      const int nops = mir_count_nodes(mu, block);
      for (int i = 0; i < nops; i++) {
         mir_value_t n = mir_get_node(mu, block, i);
         if (!mir_op_is_signal_only(mu, n, NULL))
            return false;
      }
   }

   return true;
}

static bool irgen_type_may_hold_tlab_ptr_depth(mir_unit_t *mu, mir_type_t type,
                                               int depth)
{
   if (mir_is_null(type))
      return false;
   if (depth > 8)
      return true;

   switch (mir_get_class(mu, type)) {
   case MIR_TYPE_INT:
   case MIR_TYPE_OFFSET:
   case MIR_TYPE_REAL:
   case MIR_TYPE_SIGNAL:
   case MIR_TYPE_TRIGGER:
   case MIR_TYPE_LOCUS:
   case MIR_TYPE_RESOLUTION:
      return false;
   case MIR_TYPE_VEC2:
   case MIR_TYPE_VEC4:
      return mir_get_size(mu, type) > 64;
   case MIR_TYPE_CARRAY:
      return irgen_type_may_hold_tlab_ptr_depth(mu, mir_get_elem(mu, type),
                                                depth + 1);
   case MIR_TYPE_RECORD:
      {
         size_t nfields;
         const mir_type_t *fields = mir_get_fields(mu, type, &nfields);
         for (size_t i = 0; i < nfields; i++) {
            if (irgen_type_may_hold_tlab_ptr_depth(mu, fields[i], depth + 1))
               return true;
         }
         return false;
      }
   default:
      return true;
   }
}

static bool irgen_type_may_hold_tlab_ptr(mir_unit_t *mu, mir_type_t type)
{
   return irgen_type_may_hold_tlab_ptr_depth(mu, type, 0);
}

static void irgen_find_trim_loops(jit_irgen_t *g)
{
   const mir_unit_kind_t kind = mir_get_kind(g->mu);
   if (kind != MIR_UNIT_PROCESS && kind != MIR_UNIT_PROCEDURE)
      return;
   if (kind == MIR_UNIT_PROCESS && g->stateless)
      return;

   const int nblocks = mir_count_blocks(g->mu);
   if (nblocks < 3 || nblocks > 4096)
      return;

   // Skip if irgen_stack_vars allocates any MIR_VAR_TEMP on TLAB at every
   // process or procedure resume, since trimming to a pre-loop watermark
   // could overlap it.
   const int nvars = mir_count_vars(g->mu);
   for (int i = 0; i < nvars; i++) {
      mir_value_t var = mir_get_var(g->mu, i);
      const mir_var_flags_t flags = mir_get_var_flags(g->mu, var);
      if (!(flags & MIR_VAR_TEMP) || irgen_temp_in_state(g, var))
         continue;
      mir_type_t type = mir_get_var_type(g->mu, var);
      const int sz = irgen_size_bytes(g, type);
      if ((flags & MIR_VAR_HEAP) || sz > MAX_STACK_ALLOC)
         return;
   }

   uint32_t *pred_cnt = xcalloc_array(nblocks, sizeof(uint32_t));
   uint8_t *is_wait_target = xcalloc_array(nblocks, sizeof(uint8_t));

   for (int b = 0; b < nblocks; b++) {
      mir_block_t blk = mir_get_block(g->mu, b);
      const int nops = mir_count_nodes(g->mu, blk);
      if (nops == 0)
         continue;
      mir_value_t last = mir_get_node(g->mu, blk, nops - 1);
      switch (mir_get_op(g->mu, last)) {
      case MIR_OP_JUMP:
         pred_cnt[mir_get_arg(g->mu, last, 0).id]++;
         break;
      case MIR_OP_WAIT:
      case MIR_OP_PCALL:
         {
            uint32_t tid = mir_get_arg(g->mu, last, 0).id;
            pred_cnt[tid]++;
            is_wait_target[tid] = 1;
         }
         break;
      case MIR_OP_COND:
         pred_cnt[mir_get_arg(g->mu, last, 1).id]++;
         pred_cnt[mir_get_arg(g->mu, last, 2).id]++;
         break;
      case MIR_OP_CASE:
         {
            const int nargs = mir_count_args(g->mu, last);
            pred_cnt[mir_get_arg(g->mu, last, 1).id]++;
            for (int k = 2; k + 1 < nargs; k += 2)
               pred_cnt[mir_get_arg(g->mu, last, k + 1).id]++;
         }
         break;
      default:
         break;
      }
   }

   uint32_t *pred_off = xmalloc_array(nblocks + 1, sizeof(uint32_t));
   pred_off[0] = 0;
   for (int b = 0; b < nblocks; b++)
      pred_off[b + 1] = pred_off[b] + pred_cnt[b];

   uint32_t *pred_ids = xmalloc_array(MAX(pred_off[nblocks], 1u), sizeof(uint32_t));
   memset(pred_cnt, 0, nblocks * sizeof(uint32_t));

   for (int b = 0; b < nblocks; b++) {
      mir_block_t blk = mir_get_block(g->mu, b);
      const int nops = mir_count_nodes(g->mu, blk);
      if (nops == 0)
         continue;
      mir_value_t last = mir_get_node(g->mu, blk, nops - 1);
      switch (mir_get_op(g->mu, last)) {
      case MIR_OP_JUMP:
      case MIR_OP_WAIT:
      case MIR_OP_PCALL:
         {
            uint32_t tid = mir_get_arg(g->mu, last, 0).id;
            pred_ids[pred_off[tid] + pred_cnt[tid]++] = (uint32_t)b;
         }
         break;
      case MIR_OP_COND:
         {
            uint32_t t1 = mir_get_arg(g->mu, last, 1).id;
            uint32_t t2 = mir_get_arg(g->mu, last, 2).id;
            pred_ids[pred_off[t1] + pred_cnt[t1]++] = (uint32_t)b;
            pred_ids[pred_off[t2] + pred_cnt[t2]++] = (uint32_t)b;
         }
         break;
      case MIR_OP_CASE:
         {
            const int nargs = mir_count_args(g->mu, last);
            uint32_t def = mir_get_arg(g->mu, last, 1).id;
            pred_ids[pred_off[def] + pred_cnt[def]++] = (uint32_t)b;
            for (int k = 2; k + 1 < nargs; k += 2) {
               uint32_t tid = mir_get_arg(g->mu, last, k + 1).id;
               pred_ids[pred_off[tid] + pred_cnt[tid]++] = (uint32_t)b;
            }
         }
         break;
      default:
         break;
      }
   }

   uint8_t *in_loop = xmalloc_array(nblocks, sizeof(uint8_t));
   uint32_t *work = xmalloc_array(nblocks, sizeof(uint32_t));

   for (int hdr = 1; hdr < nblocks && g->n_trim_loops < MAX_TRIM_LOOPS; hdr++) {
      if (is_wait_target[hdr])
         continue;

      uint32_t n_entry = 0, n_back = 0, prehdr = 0;
      for (uint32_t pi = pred_off[hdr]; pi < pred_off[hdr + 1]; pi++) {
         uint32_t p = pred_ids[pi];
         if (p < (uint32_t)hdr) {
            n_entry++;
            prehdr = p;
         }
         else
            n_back++;
      }

      if (n_entry != 1 || n_back == 0)
         continue;
      if (kind == MIR_UNIT_PROCESS && prehdr == 0)
         continue;

      // prehdr must end in an unconditional jump to hdr
      mir_block_t preblk = mir_get_block(g->mu, prehdr);
      const int pre_nops = mir_count_nodes(g->mu, preblk);
      if (pre_nops == 0)
         continue;
      mir_value_t pre_last = mir_get_node(g->mu, preblk, pre_nops - 1);
      if (mir_get_op(g->mu, pre_last) != MIR_OP_JUMP
          || mir_get_arg(g->mu, pre_last, 0).id != (uint32_t)hdr)
         continue;

      // Avoid duplicate prehdr/hdr
      bool dup = false;
      for (unsigned k = 0; k < g->n_trim_loops; k++) {
         if (g->trim_loops[k].prehdr == prehdr || g->trim_loops[k].hdr == (uint32_t)hdr) {
            dup = true;
            break;
         }
      }
      if (dup)
         continue;

      // Backward BFS from backedge sources to find natural loop body
      memset(in_loop, 0, nblocks);
      in_loop[hdr] = 1;
      int whead = 0, wtail = 0;
      for (uint32_t pi = pred_off[hdr]; pi < pred_off[hdr + 1]; pi++) {
         uint32_t p = pred_ids[pi];
         if (p >= (uint32_t)hdr && !in_loop[p]) {
            in_loop[p] = 1;
            work[wtail++] = p;
         }
      }

      bool valid_natural = true;
      while (whead < wtail && valid_natural) {
         uint32_t b = work[whead++];
         if (b <= prehdr) {
            valid_natural = false;
            break;
         }
         for (uint32_t pi = pred_off[b]; pi < pred_off[b + 1]; pi++) {
            uint32_t p = pred_ids[pi];
            if (!in_loop[p]) {
               if (p < (uint32_t)hdr) {
                  valid_natural = false;
                  break;
               }
               in_loop[p] = 1;
               work[wtail++] = p;
            }
         }
      }
      if (!valid_natural)
         continue;

      // Check PHIs at hdr and stores/tlab ops inside loop
      bool safe = true, has_tlab_op = false;
      mir_block_t hdrblk = mir_get_block(g->mu, hdr);
      const int hdr_nops = mir_count_nodes(g->mu, hdrblk);
      for (int i = 0; i < hdr_nops; i++) {
         mir_value_t n = mir_get_node(g->mu, hdrblk, i);
         if (mir_get_op(g->mu, n) == MIR_OP_PHI
             && irgen_type_may_hold_tlab_ptr(g->mu, mir_get_type(g->mu, n))) {
            safe = false;
            break;
         }
      }
      if (!safe)
         continue;

      for (int b = hdr; b < nblocks && safe; b++) {
         if (!in_loop[b])
            continue;
         mir_block_t blk = mir_get_block(g->mu, b);
         const int nops = mir_count_nodes(g->mu, blk);
         for (int i = 0; i < nops; i++) {
            mir_value_t n = mir_get_node(g->mu, blk, i);
            const mir_op_t op = mir_get_op(g->mu, n);
            switch (op) {
            case MIR_OP_FCALL:
            case MIR_OP_PCALL:
            case MIR_OP_ALLOC:
            case MIR_OP_UNPACK:
            case MIR_OP_WRAP:
            case MIR_OP_REPORT:
            case MIR_OP_ASSERT:
            case MIR_OP_DEBUG_OUT:
               has_tlab_op = true;
               break;
            case MIR_OP_STORE:
               {
                  mir_value_t val = mir_get_arg(g->mu, n, 1);
                  if (irgen_type_may_hold_tlab_ptr(g->mu, mir_get_type(g->mu, val)))
                     safe = false;
               }
               break;
            case MIR_OP_COPY:
               if (irgen_type_may_hold_tlab_ptr(g->mu, mir_get_type(g->mu, n)))
                  safe = false;
               break;
            default:
               break;
            }
            if (!safe)
               break;
         }
      }
      if (!safe || !has_tlab_op)
         continue;

      // Ensure no TLAB-pointer value defined inside the loop escapes outside
      for (int b = 0; b < nblocks && safe; b++) {
         if (in_loop[b])
            continue;
         mir_block_t blk = mir_get_block(g->mu, b);
         const int nops = mir_count_nodes(g->mu, blk);
         for (int i = 0; i < nops && safe; i++) {
            mir_value_t n = mir_get_node(g->mu, blk, i);
            const int nargs = mir_count_args(g->mu, n);
            for (int k = 0; k < nargs; k++) {
               mir_value_t a = mir_get_arg(g->mu, n, k);
               if (a.tag == MIR_TAG_NODE && in_loop[g->def_block[a.id]]
                   && irgen_type_may_hold_tlab_ptr(g->mu, mir_get_type(g->mu, a))) {
                  safe = false;
                  break;
               }
            }
         }
      }
      if (!safe)
         continue;

      g->trim_loops[g->n_trim_loops++] = (trim_loop_t){
         .prehdr = prehdr,
         .hdr    = (uint32_t)hdr,
      };
   }

   free(work);
   free(in_loop);
   free(pred_ids);
   free(pred_off);
   free(is_wait_target);
   free(pred_cnt);
}

void jit_irgen(jit_func_t *f, mir_unit_t *mu)
{
   assert(load_acquire(&f->state) == JIT_FUNC_COMPILING);
   assert(f->irbuf == NULL);
   assert(f->linktab == NULL);

   const bool had_live_cpool = (f->cpool != NULL);
   const size_t live_cpoolsz = f->cpoolsz;
   const ffi_spec_t saved_spec = f->spec;
   (void)live_cpoolsz;

   f->nirs    = 0;
   f->nregs   = 0;
   f->framesz = 0;

   const bool debug_log = opt_get_int(OPT_JIT_LOG) && f->name != NULL;
   const uint64_t start_ticks = debug_log ? get_timestamp_us() : 0;

   const int num_nodes = mir_count_nodes(mu, MIR_NULL_BLOCK);

   jit_irgen_t *g = xcalloc(sizeof(jit_irgen_t));
   g->func = f;
   g->map  = xcalloc_array(num_nodes, sizeof(jit_value_t));
   g->mu   = mu;

   // Pre-size irbuf to avoid repeated reallocs on large units
   const unsigned init_bufsz = MAX(256u, (unsigned)num_nodes * 2u);
   f->irbuf = xmalloc_array(init_bufsz, sizeof(jit_ir_t));
   g->bufsz = init_bufsz;

   const int nblocks = mir_count_blocks(g->mu);
   g->blocks = xmalloc_array(nblocks, sizeof(irgen_label_t *));

   for (int i = 0; i < nblocks; i++)
      irgen_preallocate(g, mir_get_block(g->mu, i));

   const int nvars = mir_count_vars(g->mu);
   g->vars = xmalloc_array(nvars, sizeof(jit_value_t));

   for (int i = 0; i < nvars; i++)
      g->vars[i].kind = JIT_VALUE_INVALID;

   irgen_analyse(g);

   g->uses = xcalloc_array(num_nodes, sizeof(uint8_t));
   g->def_block = xmalloc_array(num_nodes, sizeof(uint32_t));
   for (int i = 0; i < nblocks; i++) {
      mir_block_t b = mir_get_block(g->mu, i);
      const int nops = mir_count_nodes(g->mu, b);
      for (int j = 0; j < nops; j++) {
         mir_value_t n = mir_get_node(g->mu, b, j);
         g->def_block[n.id] = b.id;
         const int nargs = mir_count_args(g->mu, n);
         for (int k = 0; k < nargs; k++) {
            mir_value_t a = mir_get_arg(g->mu, n, k);
            if (a.tag == MIR_TAG_NODE && g->uses[a.id] < 2)
               g->uses[a.id]++;
         }
      }
   }

   irgen_find_trim_loops(g);

   switch (mir_get_kind(g->mu)) {
   case MIR_UNIT_INSTANCE:
      irgen_instance_entry(g);
      break;
   case MIR_UNIT_PROCESS:
      irgen_process_entry(g);
      break;
   case MIR_UNIT_FUNCTION:
      irgen_function_entry(g);
      break;
   case MIR_UNIT_PROCEDURE:
      irgen_procedure_entry(g);
      break;
   case MIR_UNIT_THUNK:
      irgen_thunk_entry(g);
      break;
   case MIR_UNIT_PACKAGE:
      irgen_package_entry(g);
      break;
   case MIR_UNIT_PROTECTED:
      irgen_protected_entry(g);
      break;
   case MIR_UNIT_PROPERTY:
      irgen_property_entry(g);
      break;
   default:
      should_not_reach_here();
   }

   object_t *obj = mir_get_object(mu);
   tree_t tree = obj != NULL ? tree_from_object(obj) : NULL;
   const bool vhdl_only = tree != NULL
      && (mir_get_kind(mu) == MIR_UNIT_PROCESS
          || tree_kind(tree) == T_FUNC_BODY
          || tree_kind(tree) == T_PROC_BODY
          || tree_kind(tree) == T_PACKAGE
          || tree_kind(tree) == T_PACK_BODY
          || tree_kind(tree) == T_PACK_INST
          || tree_kind(tree) == T_PROT_BODY);

   g->signal_only = vhdl_only || mir_unit_is_signal_only(mu);

   // The runtime resets the TLAB after a svsim chunk function for what it
   // allocates, not for what it writes
   g->no_mem_dirty = f->name != NULL && strstr(istr(f->name), ".$svsim_");

   for (int i = 0; i < nblocks; i++)
      irgen_block(g, mir_get_block(mu, i));

   f->nregs       = g->next_reg;
   f->object      = mir_get_object(g->mu);
   f->signal_only = g->signal_only;

   if (had_live_cpool) {
      assert(g->cpoolptr == live_cpoolsz);
      assert(live_cpoolsz == 0
             || memcmp(f->cpool, g->cpool, live_cpoolsz) == 0);
      free(g->cpool);
      g->cpool = NULL;
   }
   else {
      f->cpool   = g->cpool;
      f->cpoolsz = g->cpoolptr;
   }

   if (!ffi_spec_valid(saved_spec))
      f->spec = g->spec;
   else {
      assert(saved_spec.count > 0 && saved_spec.count == g->spec.count);
      assert(memcmp(saved_spec.embed, g->spec.embed, saved_spec.count) == 0);
   }

   for (irgen_label_t *it = g->labels, *tmp; it; it = tmp) {
      assert(it->label < g->func->nirs);
      if (it->uses > 0)
         g->func->irbuf[it->label].target = 1;
      tmp = it->next;
      free(it);
   }
   g->labels = NULL;

   if (mir_get_kind(mu) != MIR_UNIT_THUNK) {
      const bool is_svcore = (f->name != NULL
                              && strstr(istr(f->name), ".$svsim_core_") != NULL);
      if (!is_svcore) {
         jit_do_mem2reg(f);
         jit_do_lvn(f);
      }
      jit_do_cprop(f);
      jit_do_dce(f);
      jit_delete_nops(f);
   }

   if (f->nirs < g->bufsz - 64 && f->nirs < (g->bufsz * 3u) / 4u)
      f->irbuf = xrealloc_array(f->irbuf, MAX(f->nirs, 1), sizeof(jit_ir_t));

   // Function can be executed immediately after this store
   store_release(&(f->state), JIT_FUNC_READY);

   if (opt_get_verbose(OPT_JIT_VERBOSE, istr(f->name))) {
#ifdef DEBUG
      jit_dump_interleaved(f, mu);
#else
      jit_dump(f);
#endif
   }

   if (debug_log) {
      const int ticks = get_timestamp_us() - start_ticks;
      diag_t *d = diag_new(DIAG_DEBUG, NULL);
      diag_printf(d, "%s: %d instructions", istr(f->name), f->nirs);
      if (f->cpoolsz > 0)
         diag_printf(d, "; %d cpool bytes", f->cpoolsz);
      diag_printf(d, " [%d us]", ticks);
      diag_emit(d);
   }

   ACLEAR(g->temps);
   free(g->blocks);
   free(g->map);
   free(g->uses);
   free(g->def_block);
   free(g->vars);
   free(g->params);
   free(g);
}

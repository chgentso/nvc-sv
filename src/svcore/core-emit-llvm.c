//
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

// Direct core_bc -> LLVM C API backend for svcore leaf functions.
// Intentionally zero vlog-node.h / tree.h / mir-unit.h / core-ir.h includes.

#include "util.h"
#include "ident.h"
#include "jit/jit-cache.h"
#include "jit/jit-code.h"
#include "option.h"
#include "svcore/core-bc.h"
#include "thread.h"

#ifdef HAVE_GIT_SHA
#include "gitsha.h"
#endif

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <llvm-c/Analysis.h>
#include <llvm-c/Core.h>
#include <llvm-c/Target.h>
#include <llvm-c/TargetMachine.h>
#if LLVM_HAS_PASS_BUILDER
#include <llvm-c/Transforms/PassBuilder.h>
#endif

#if defined ARCH_X86_64 || defined ARCH_ARM64
#define SVCORE_CODE_MODEL LLVMCodeModelSmall
#else
#define SVCORE_CODE_MODEL LLVMCodeModelLarge
#endif

#define SVCORE_LLVM_HUGE_IRS 24000u

typedef struct {
   LLVMValueRef *a;
   LLVMValueRef *b;      // NULL in 2s mode
   LLVMValueRef  is_x;   // i1 in 2s mode (NULL if statically known 2s)
   uint32_t      width;
   uint32_t      nw;
   bool          is_2s;
} lv_val_t;

typedef struct {
   LLVMContextRef    ctx;
   LLVMModuleRef     mod;
   LLVMBuilderRef    b;
   LLVMValueRef      fn;

   LLVMTypeRef       t_i1;
   LLVMTypeRef       t_i8;
   LLVMTypeRef       t_i16;
   LLVMTypeRef       t_i32;
   LLVMTypeRef       t_i64;
   LLVMTypeRef       t_ptr;

   LLVMValueRef      c0;
   LLVMValueRef      c1;
   LLVMValueRef      call1;
   LLVMValueRef      c_false;
   LLVMValueRef      c_true;
   LLVMValueRef      c_i32_0;
   LLVMValueRef      c_i32_1;

   // Function parameters (fixed positional C-ABI)
   LLVMValueRef      p_state_a;
   LLVMValueRef      p_state_b;
   LLVMValueRef      p_next_a;
   LLVMValueRef      p_next_b;
   LLVMValueRef      p_mem_a;
   LLVMValueRef      p_mem_b;
   LLVMValueRef      p_mem_clean;
   LLVMValueRef      p_wdirty_bmap;
   LLVMValueRef      p_wdirty_list;
   LLVMValueRef      p_smap;

   // Metadata
   unsigned          md_inv_kind;
   LLVMMetadataRef   md_inv_node;
   unsigned          md_prof_kind;
   LLVMMetadataRef   md_cold_taken;
   LLVMMetadataRef   md_hot_taken;

   // Cached smap[] loads (rank -> i64 offset value, dominating entry_bb only)
   LLVMValueRef     *smap_cache;
   uint32_t          n_smap;
   uint32_t          branch_depth;

   // Shape state
   const core_bc_view_t    *view;
   const core_bc_shape_t   *sh;
   const core_bc_ins_t     *ins;
   const uint32_t          *u32p;
   const uint64_t          *u64p;
   const core_bc_scc_out_t *scc_outs;
   bool              is_4s;
   bool              is_vhdl;
   bool              wdirty;
   bool              use_smap;
   bool              two_state_reg;
   bool              track_changed;
   uint32_t          tbl_seq;

   LLVMBasicBlockRef bail_bb;
   LLVMBasicBlockRef trap_bail_bb[8];
   LLVMValueRef      any_out_b;
   LLVMValueRef      any_out_u;
   LLVMValueRef      any_ieee_warn;
   LLVMValueRef      any_vhdl_trap;
   LLVMValueRef      any_chg;
   LLVMValueRef      any_b_chg;
   LLVMValueRef      chg_grp[CORE_BC_MAX_CHG_GROUPS];
   LLVMValueRef      mw_en_mask;

   // Virtual registers (pure SSA, zero per-vertex allocas!)
   lv_val_t         *regs;
   LLVMValueRef     *wbuf;

   // SCC phi slots
   LLVMValueRef     *scc_init_a;
   LLVMValueRef     *scc_init_b;
   LLVMValueRef     *scc_phi_a;
   LLVMValueRef     *scc_phi_b;
} lv_ctx_t;

////////////////////////////////////////////////////////////////////////////////
// Cache Key & Opt-Tier Helpers

static bool svcore_want_optsize(bool hot)
{
   if (!hot)
      return false;
   const char *env = getenv("NVC_SVCORE_LLVM_OPT");
   return env != NULL && (strcmp(env, "Os") == 0 || strcmp(env, "os") == 0);
}

static const char *svcore_opt_pipeline(bool hot, bool cold_o0,
                                       LLVMCodeGenOptLevel *cg_out)
{
   if (cold_o0) {
      *cg_out = LLVMCodeGenLevelNone;
      return NULL;   // Skip LLVMRunPasses completely (~8-10x faster compile)
   }
   if (!hot) {
      *cg_out = LLVMCodeGenLevelNone;
      return "default<O0>,function(early-cse)";
   }
   const char *env = getenv("NVC_SVCORE_LLVM_OPT");
   if (env != NULL && *env != '\0') {
      if (strcmp(env, "Os") == 0 || strcmp(env, "os") == 0) {
         // LLVM 23 removed "default<Os>"; use O2 + optsize attribute instead.
         *cg_out = LLVMCodeGenLevelDefault;
         return "default<O2>";
      }
      if (strcmp(env, "O1") == 0 || strcmp(env, "o1") == 0) {
         *cg_out = LLVMCodeGenLevelLess;
         return "default<O1>";
      }
      if (strcmp(env, "O3") == 0 || strcmp(env, "o3") == 0) {
         *cg_out = LLVMCodeGenLevelAggressive;
         return "default<O3>";
      }
      if (strcmp(env, "O0") == 0 || strcmp(env, "o0") == 0) {
         *cg_out = LLVMCodeGenLevelNone;
         return "default<O0>,function(early-cse)";
      }
   }
   *cg_out = LLVMCodeGenLevelDefault;
   return "default<O2>";
}

const char *svcore_llvm_opt_tier_name(bool hot)
{
   LLVMCodeGenOptLevel cg;
   const char *p = svcore_opt_pipeline(hot, false, &cg);
   return p ? p : "O0";
}

static bool svcore_should_opt_hot(const core_bc_shape_t *sh, bool force_hot)
{
   if (opt_get_int(OPT_FAST_COMPILE))
      return false;
   if (sh->est_irs > SVCORE_LLVM_HUGE_IRS && !force_hot)
      return false;
   const char *env = getenv("NVC_SVCORE_LLVM_OPT");
   if (env != NULL && (strcmp(env, "O0") == 0 || strcmp(env, "o0") == 0))
      return false;
   return true;
}

static void svcore_get_target_info(jit_cache_t *cache,
                                   const char **triple_out,
                                   const char **cpu_out,
                                   const char **features_out)
{
   if (cache != NULL) {
      jit_cache_target_info(cache, triple_out, cpu_out, features_out);
      if (*triple_out != NULL && (*triple_out)[0] != '\0')
         return;
   }
   static char *s_triple = NULL;
   static char *s_cpu = NULL;
   static char *s_features = NULL;
   INIT_ONCE({
      jit_llvm_native_setup();
      char *t = LLVMGetDefaultTargetTriple();
      char *c = LLVMGetHostCPUName();
      char *f = LLVMGetHostCPUFeatures();
      s_triple   = xstrdup(t ? t : "");
      s_cpu      = xstrdup(c ? c : "");
      s_features = xstrdup(f ? f : "");
      LLVMDisposeMessage(t);
      LLVMDisposeMessage(c);
      LLVMDisposeMessage(f);
   });
   *triple_out   = s_triple;
   *cpu_out      = s_cpu;
   *features_out = s_features;
}

static void svcore_make_cache_key(jit_cache_t *cache,
                                  const core_bc_shape_t *sh, bool is_4s,
                                  bool wdirty, bool hot, bool cold_o0,
                                  jit_cache_key_t *key_out)
{
   LLVMCodeGenOptLevel cg = LLVMCodeGenLevelDefault;
   const char *pipe = svcore_opt_pipeline(hot, cold_o0, &cg);
   const char *pipe_key = pipe ? pipe : "cold-O0";
   const uint8_t spec_byte = (uint8_t)((is_4s ? 1u : 0u)
                                       | (wdirty ? 2u : 0u)
                                       | (hot ? 4u : 0u)
                                       | (svcore_want_optsize(hot) ? 8u : 0u)
                                       | (cold_o0 ? 16u : 0u));
   const uint32_t preserve_fp =
#ifdef PRESERVE_FRAME_POINTER
      1u;
#else
      0u;
#endif
#define SVCORE_RELOC_MODE LLVMRelocPIC

   if (cache != NULL) {
      jit_cache_svcore_key(cache, SVCORE_DIRECT_ABI_VERSION,
                           (uint32_t)SVCORE_CODE_MODEL,
                           (uint32_t)SVCORE_RELOC_MODE,
                           (uint8_t)preserve_fp, pipe_key,
                           spec_byte, (uint8_t)sh->kind,
                           sh->digest, key_out);
      return;
   }

   const char *triple = NULL, *cpu = NULL, *features = NULL;
   svcore_get_target_info(NULL, &triple, &cpu, &features);

   char *prefix LOCAL = xasprintf(
      "NVC_SVCORE_LLVM_V1:%u:" PACKAGE_VERSION ":" NVC_SV_VERSION ":"
      LLVM_VERSION
#ifdef HAVE_GIT_SHA
      ":" GIT_SHA
#endif
      ":%s:%s:%s:%s:%u:%u:%u:%s:%u",
      SVCORE_DIRECT_ABI_VERSION, jit_cache_binary_id(),
      triple, cpu, features,
      (unsigned)SVCORE_CODE_MODEL, (unsigned)SVCORE_RELOC_MODE,
      preserve_fp, pipe_key, (unsigned)spec_byte);

   const size_t plen = strlen(prefix);
   const size_t tot = plen + 32u + 1u;
   uint8_t *buf LOCAL = xmalloc(tot);
   memcpy(buf, prefix, plen);
   buf[plen] = (uint8_t)sh->kind;
   memcpy(buf + plen + 1u, sh->digest, 32u);
   jit_cache_sha256(buf, tot, key_out->bytes);
}

static uint64_t svcore_hint_hash(const core_bc_shape_t *sh, bool is_4s, bool wdirty)
{
   uint64_t h = UINT64_C(0xcbf29ce484222325);
   const uint8_t tag[4] = { 'S', 'C', sh->kind, (uint8_t)((is_4s ? 1u : 0u) | (wdirty ? 2u : 0u)) };
   for (int i = 0; i < 4; i++)
      h = (h ^ tag[i]) * UINT64_C(0x100000001b3);
   for (int i = 0; i < 16; i++)
      h = (h ^ sh->digest[i]) * UINT64_C(0x100000001b3);
   return h ?: 1u;
}

bool svcore_llvm_was_hot(jit_cache_t *cache, const core_bc_shape_t *sh,
                         bool is_4s, bool wdirty)
{
   if (cache == NULL || sh == NULL) return false;
   return jit_cache_was_hot_hash(cache, svcore_hint_hash(sh, is_4s, wdirty));
}

void svcore_llvm_mark_hot(jit_cache_t *cache, const core_bc_shape_t *sh,
                          bool is_4s, bool wdirty)
{
   if (cache == NULL || sh == NULL) return;
   jit_cache_mark_hot_hash(cache, svcore_hint_hash(sh, is_4s, wdirty));
}

////////////////////////////////////////////////////////////////////////////////
// Attribute & Metadata Helpers

static void add_enum_attr(LLVMContextRef ctx, LLVMValueRef fn, int idx,
                          const char *name, uint64_t val)
{
   const unsigned kind = LLVMGetEnumAttributeKindForName(name, strlen(name));
   if (kind == 0)
      return;
   LLVMAttributeRef attr = LLVMCreateEnumAttribute(ctx, kind, val);
   LLVMAddAttributeAtIndex(fn, idx, attr);
}

static void add_ptr_attrs(LLVMContextRef ctx, LLVMValueRef fn, int p_idx,
                          unsigned align, bool nonnull, bool readonly,
                          bool writeonly)
{
   add_enum_attr(ctx, fn, p_idx, "noalias", 0);
#ifdef LLVM_HAS_CAPTURES
   add_enum_attr(ctx, fn, p_idx, "captures", 0);
#else
   add_enum_attr(ctx, fn, p_idx, "nocapture", 0);
#endif
   add_enum_attr(ctx, fn, p_idx, "align", align);   // NEVER align 64!
   if (nonnull)   add_enum_attr(ctx, fn, p_idx, "nonnull", 0);
   if (readonly)  add_enum_attr(ctx, fn, p_idx, "readonly", 0);
   if (writeonly) add_enum_attr(ctx, fn, p_idx, "writeonly", 0);
}

static inline void mark_invariant_load(lv_ctx_t *c, LLVMValueRef ld)
{
   LLVMSetMetadata(ld, c->md_inv_kind, LLVMMetadataAsValue(c->ctx, c->md_inv_node));
}

static inline void build_cond_br_prof(lv_ctx_t *c, LLVMValueRef cond,
                                      LLVMBasicBlockRef t_bb,
                                      LLVMBasicBlockRef f_bb,
                                      LLVMMetadataRef prof_md)
{
   LLVMValueRef br = LLVMBuildCondBr(c->b, cond, t_bb, f_bb);
   if (prof_md != NULL)
      LLVMSetMetadata(br, c->md_prof_kind, LLVMMetadataAsValue(c->ctx, prof_md));
}

static LLVMMetadataRef make_branch_weights(LLVMContextRef ctx, uint32_t w_t, uint32_t w_f)
{
   LLVMTypeRef i32 = LLVMInt32TypeInContext(ctx);
   LLVMMetadataRef elems[3] = {
      LLVMValueAsMetadata(LLVMConstInt(i32, 0, false)), // replaced below
      LLVMValueAsMetadata(LLVMConstInt(i32, w_t, false)),
      LLVMValueAsMetadata(LLVMConstInt(i32, w_f, false)),
   };
   elems[0] = LLVMMDStringInContext2(ctx, "branch_weights", 14);
   return LLVMMDNodeInContext2(ctx, elems, 3);
}

////////////////////////////////////////////////////////////////////////////////
// Scalar 64-bit / i1 LLVM IR Helpers (with poison UB guards!)

static inline LLVMValueRef c_u64(lv_ctx_t *c, uint64_t v)
{
   if (v == 0) return c->c0;
   if (v == 1) return c->c1;
   if (v == UINT64_MAX) return c->call1;
   return LLVMConstInt(c->t_i64, v, false);
}

static inline bool is_c_zero(lv_ctx_t *c, LLVMValueRef v)
{
   return v == c->c0 || (LLVMIsAConstantInt(v) && LLVMConstIntGetZExtValue(v) == 0);
}

static inline bool is_c_one(lv_ctx_t *c, LLVMValueRef v)
{
   return v == c->c1 || (LLVMIsAConstantInt(v) && LLVMConstIntGetZExtValue(v) == 1);
}

static inline bool is_c_all1(lv_ctx_t *c, LLVMValueRef v)
{
   return v == c->call1 || (LLVMIsAConstantInt(v) && LLVMConstIntGetZExtValue(v) == UINT64_MAX);
}

static inline bool is_c_false(lv_ctx_t *c, LLVMValueRef v)
{
   return v == NULL || v == c->c_false
      || (LLVMIsAConstantInt(v) && LLVMConstIntGetZExtValue(v) == 0);
}

static inline bool is_c_true(lv_ctx_t *c, LLVMValueRef v)
{
   return v == c->c_true
      || (LLVMIsAConstantInt(v) && LLVMConstIntGetZExtValue(v) != 0);
}

static inline LLVMValueRef b_and(lv_ctx_t *c, LLVMValueRef a, LLVMValueRef b)
{
   if (is_c_false(c, a) || is_c_false(c, b)) return c->c_false;
   if (is_c_true(c, a)) return b;
   if (is_c_true(c, b)) return a;
   if (a == b) return a;
   return LLVMBuildAnd(c->b, a, b, "");
}

static inline LLVMValueRef b_or(lv_ctx_t *c, LLVMValueRef a, LLVMValueRef b)
{
   if (is_c_true(c, a) || is_c_true(c, b)) return c->c_true;
   if (is_c_false(c, a)) return b;
   if (is_c_false(c, b)) return a;
   if (a == b) return a;
   return LLVMBuildOr(c->b, a, b, "");
}

static inline LLVMValueRef b_not(lv_ctx_t *c, LLVMValueRef a)
{
   if (is_c_true(c, a)) return c->c_false;
   if (is_c_false(c, a)) return c->c_true;
   return LLVMBuildNot(c->b, a, "");
}

static inline LLVMValueRef or_is_x(lv_ctx_t *c, LLVMValueRef a, LLVMValueRef b)
{
   if (a == NULL) return b;
   if (b == NULL) return a;
   return b_or(c, a, b);
}

static inline LLVMValueRef u_and(lv_ctx_t *c, LLVMValueRef a, LLVMValueRef b)
{
   if (is_c_zero(c, a) || is_c_zero(c, b)) return c->c0;
   if (is_c_all1(c, a)) return b;
   if (is_c_all1(c, b)) return a;
   if (a == b) return a;
   return LLVMBuildAnd(c->b, a, b, "");
}

static inline LLVMValueRef u_or(lv_ctx_t *c, LLVMValueRef a, LLVMValueRef b)
{
   if (is_c_zero(c, a)) return b;
   if (is_c_zero(c, b)) return a;
   if (is_c_all1(c, a) || is_c_all1(c, b)) return c->call1;
   if (a == b) return a;
   return LLVMBuildOr(c->b, a, b, "");
}

static inline LLVMValueRef u_xor(lv_ctx_t *c, LLVMValueRef a, LLVMValueRef b)
{
   if (is_c_zero(c, a)) return b;
   if (is_c_zero(c, b)) return a;
   if (a == b) return c->c0;
   return LLVMBuildXor(c->b, a, b, "");
}

static inline LLVMValueRef u_not(lv_ctx_t *c, LLVMValueRef x)
{
   if (is_c_zero(c, x)) return c->call1;
   if (is_c_all1(c, x)) return c->c0;
   return LLVMBuildNot(c->b, x, "");
}

// NO nuw/nsw on HDL arithmetic ops!
static inline LLVMValueRef u_add(lv_ctx_t *c, LLVMValueRef a, LLVMValueRef b)
{
   if (is_c_zero(c, a)) return b;
   if (is_c_zero(c, b)) return a;
   return LLVMBuildAdd(c->b, a, b, "");
}

static inline LLVMValueRef u_sub(lv_ctx_t *c, LLVMValueRef a, LLVMValueRef b)
{
   if (is_c_zero(c, b)) return a;
   return LLVMBuildSub(c->b, a, b, "");
}

static inline LLVMValueRef u_mul(lv_ctx_t *c, LLVMValueRef a, LLVMValueRef b)
{
   if (is_c_zero(c, a) || is_c_zero(c, b)) return c->c0;
   if (is_c_one(c, a)) return b;
   if (is_c_one(c, b)) return a;
   return LLVMBuildMul(c->b, a, b, "");
}

// Pitfall #7: ALWAYS guard shift-by->=64 poison UB!
static inline LLVMValueRef u_shl(lv_ctx_t *c, LLVMValueRef x, LLVMValueRef sh)
{
   if (is_c_zero(c, x) || is_c_zero(c, sh)) return x;
   if (LLVMIsAConstantInt(sh)) {
      const uint64_t sv = LLVMConstIntGetZExtValue(sh);
      if (sv >= 64u) return c->c0;
      return LLVMBuildShl(c->b, x, sh, "");
   }
   LLVMValueRef ge64 = LLVMBuildICmp(c->b, LLVMIntUGE, sh, c_u64(c, 64u), "");
   LLVMValueRef safe = LLVMBuildAnd(c->b, sh, c_u64(c, 63u), "");
   return LLVMBuildSelect(c->b, ge64, c->c0, LLVMBuildShl(c->b, x, safe, ""), "");
}

static inline LLVMValueRef u_lshr(lv_ctx_t *c, LLVMValueRef x, LLVMValueRef sh)
{
   if (is_c_zero(c, x) || is_c_zero(c, sh)) return x;
   if (LLVMIsAConstantInt(sh)) {
      const uint64_t sv = LLVMConstIntGetZExtValue(sh);
      if (sv >= 64u) return c->c0;
      return LLVMBuildLShr(c->b, x, sh, "");
   }
   LLVMValueRef ge64 = LLVMBuildICmp(c->b, LLVMIntUGE, sh, c_u64(c, 64u), "");
   LLVMValueRef safe = LLVMBuildAnd(c->b, sh, c_u64(c, 63u), "");
   return LLVMBuildSelect(c->b, ge64, c->c0, LLVMBuildLShr(c->b, x, safe, ""), "");
}

static inline LLVMValueRef u_ashr(lv_ctx_t *c, LLVMValueRef x, LLVMValueRef sh)
{
   if (is_c_zero(c, sh)) return x;
   if (LLVMIsAConstantInt(sh)) {
      const uint64_t sv = LLVMConstIntGetZExtValue(sh);
      if (sv >= 64u) return LLVMBuildAShr(c->b, x, c_u64(c, 63u), "");
      return LLVMBuildAShr(c->b, x, sh, "");
   }
   LLVMValueRef ge64 = LLVMBuildICmp(c->b, LLVMIntUGE, sh, c_u64(c, 64u), "");
   LLVMValueRef safe = LLVMBuildAnd(c->b, sh, c_u64(c, 63u), "");
   LLVMValueRef sat = LLVMBuildAShr(c->b, x, c_u64(c, 63u), "");
   return LLVMBuildSelect(c->b, ge64, sat, LLVMBuildAShr(c->b, x, safe, ""), "");
}

// Fast masked shift when sh is already guaranteed < 64
static inline LLVMValueRef u_shl_lt64(lv_ctx_t *c, LLVMValueRef x, LLVMValueRef sh)
{
   if (is_c_zero(c, x) || is_c_zero(c, sh)) return x;
   return LLVMBuildShl(c->b, x, sh, "");
}

static inline LLVMValueRef u_lshr_lt64(lv_ctx_t *c, LLVMValueRef x, LLVMValueRef sh)
{
   if (is_c_zero(c, x) || is_c_zero(c, sh)) return x;
   return LLVMBuildLShr(c->b, x, sh, "");
}

static inline LLVMValueRef u_mask(lv_ctx_t *c, LLVMValueRef x, uint64_t m)
{
   if (m == UINT64_MAX) return x;
   if (m == 0) return c->c0;
   return u_and(c, x, c_u64(c, m));
}

static inline LLVMValueRef u_nz(lv_ctx_t *c, LLVMValueRef x)
{
   if (is_c_zero(c, x)) return c->c_false;
   if (is_c_one(c, x) || is_c_all1(c, x)) return c->c_true;
   return LLVMBuildICmp(c->b, LLVMIntNE, x, c->c0, "");
}

static inline LLVMValueRef u_eq(lv_ctx_t *c, LLVMValueRef a, LLVMValueRef b)
{
   if (a == b) return c->c_true;
   return LLVMBuildICmp(c->b, LLVMIntEQ, a, b, "");
}

static inline LLVMValueRef u_ult(lv_ctx_t *c, LLVMValueRef a, LLVMValueRef b)
{
   if (a == b) return c->c_false;
   return LLVMBuildICmp(c->b, LLVMIntULT, a, b, "");
}

static inline LLVMValueRef u_sel(lv_ctx_t *c, LLVMValueRef cond,
                                 LLVMValueRef t, LLVMValueRef f)
{
   if (is_c_true(c, cond)) return t;
   if (is_c_false(c, cond)) return f;
   if (t == f) return t;
   return LLVMBuildSelect(c->b, cond, t, f, "");
}

static inline LLVMValueRef bool_to_u64(lv_ctx_t *c, LLVMValueRef b)
{
   if (is_c_true(c, b)) return c->c1;
   if (is_c_false(c, b)) return c->c0;
   return LLVMBuildZExt(c->b, b, c->t_i64, "");
}

static inline LLVMValueRef u_sext_from(lv_ctx_t *c, LLVMValueRef x, uint32_t w)
{
   if (w == 0 || w >= 64u) return x;
   LLVMValueRef sv = c_u64(c, 64u - w);
   return LLVMBuildAShr(c->b, LLVMBuildShl(c->b, x, sv, ""), sv, "");
}

////////////////////////////////////////////////////////////////////////////////
// Memory / smap / wdirty / bail helpers

static LLVMValueRef load_slot_off(lv_ctx_t *c, uint32_t r)
{
   if (!c->use_smap)
      return c_u64(c, r);
   if (c->smap_cache != NULL && c->smap_cache[r] != NULL)
      return c->smap_cache[r];
   LLVMValueRef idx = c_u64(c, r);
   LLVMValueRef ptr = LLVMBuildInBoundsGEP2(c->b, c->t_i32, c->p_smap, &idx, 1, "");
   LLVMValueRef ld = LLVMBuildLoad2(c->b, c->t_i32, ptr, "");
   mark_invariant_load(c, ld);
   LLVMValueRef off = LLVMBuildZExt(c->b, ld, c->t_i64, "");
   if (c->branch_depth == 0 && c->smap_cache != NULL)
      c->smap_cache[r] = off;
   return off;
}

static inline LLVMValueRef ptr_u64_at(lv_ctx_t *c, LLVMValueRef base, LLVMValueRef off)
{
   return LLVMBuildInBoundsGEP2(c->b, c->t_i64, base, &off, 1, "");
}

static inline LLVMValueRef load_u64_at(lv_ctx_t *c, LLVMValueRef base, LLVMValueRef off,
                                       bool inv)
{
   LLVMValueRef ptr = ptr_u64_at(c, base, off);
   LLVMValueRef ld = LLVMBuildLoad2(c->b, c->t_i64, ptr, "");
   if (inv) mark_invariant_load(c, ld);
   return ld;
}

static inline void store_u64_at(lv_ctx_t *c, LLVMValueRef base, LLVMValueRef off,
                                LLVMValueRef val)
{
   LLVMBuildStore(c->b, val, ptr_u64_at(c, base, off));
}

static inline LLVMValueRef load_mem_ptr(lv_ctx_t *c, LLVMValueRef arr, LLVMValueRef idx)
{
   LLVMValueRef ptr = LLVMBuildInBoundsGEP2(c->b, c->t_ptr, arr, &idx, 1, "");
   LLVMValueRef ld = LLVMBuildLoad2(c->b, c->t_ptr, ptr, "");
   mark_invariant_load(c, ld);
   return ld;
}

static void emit_bail_if(lv_ctx_t *c, LLVMValueRef cond)
{
   assert(!c->is_4s);
   if (is_c_false(c, cond))
      return;
   if (c->bail_bb == NULL)
      c->bail_bb = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "bail");
   LLVMBasicBlockRef cont_bb = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "cont");
   build_cond_br_prof(c, cond, c->bail_bb, cont_bb, c->md_cold_taken);
   LLVMPositionBuilderAtEnd(c->b, cont_bb);
}

static LLVMValueRef emit_rot_amount(lv_ctx_t *c, const lv_val_t *rv,
                                    bool b_sgn, uint32_t width, bool is_left);

static void emit_trap_bail_if(lv_ctx_t *c, LLVMValueRef cond, uint8_t reason)
{
   if (is_c_false(c, cond))
      return;
   const uint32_t ridx = reason & 7u;
   if (c->trap_bail_bb[ridx] == NULL)
      c->trap_bail_bb[ridx] = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "tbail");
   LLVMBasicBlockRef cont_bb = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "tcont");
   build_cond_br_prof(c, cond, c->trap_bail_bb[ridx], cont_bb, c->md_cold_taken);
   LLVMPositionBuilderAtEnd(c->b, cont_bb);
}

static void emit_wdirty_mark(lv_ctx_t *c, LLVMValueRef slot_off, LLVMValueRef diff)
{
   if (!c->wdirty || is_c_zero(c, diff))
      return;
   LLVMBasicBlockRef chg_bb   = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "wd_chg");
   LLVMBasicBlockRef mark_bb  = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "wd_mark");
   LLVMBasicBlockRef after_bb = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "wd_done");
   build_cond_br_prof(c, u_nz(c, diff), chg_bb, after_bb, c->md_cold_taken);

   c->branch_depth++;
   LLVMPositionBuilderAtEnd(c->b, chg_bb);
   LLVMValueRef bm_idx = LLVMBuildLShr(c->b, slot_off, c_u64(c, 6u), "");
   LLVMValueRef bm_bit = LLVMBuildShl(c->b, c->c1,
                                      LLVMBuildAnd(c->b, slot_off, c_u64(c, 63u), ""), "");
   LLVMValueRef bm_ptr = LLVMBuildInBoundsGEP2(c->b, c->t_i64, c->p_wdirty_bmap, &bm_idx, 1, "");
   LLVMValueRef bm_val = LLVMBuildLoad2(c->b, c->t_i64, bm_ptr, "");
   LLVMValueRef is_new = b_not(c, u_nz(c, u_and(c, bm_val, bm_bit)));
   build_cond_br_prof(c, is_new, mark_bb, after_bb, c->md_cold_taken);

   LLVMPositionBuilderAtEnd(c->b, mark_bb);
   LLVMBuildStore(c->b, u_or(c, bm_val, bm_bit), bm_ptr);
   LLVMValueRef cnt = LLVMBuildLoad2(c->b, c->t_i32, c->p_wdirty_list, "");
   LLVMValueRef ncnt = LLVMBuildNUWAdd(c->b, cnt, c->c_i32_1, "");
   LLVMValueRef ncnt64 = LLVMBuildZExt(c->b, ncnt, c->t_i64, "");
   LLVMValueRef dst_p = LLVMBuildInBoundsGEP2(c->b, c->t_i32, c->p_wdirty_list, &ncnt64, 1, "");
   LLVMBuildStore(c->b, LLVMBuildTrunc(c->b, slot_off, c->t_i32, ""), dst_p);
   LLVMBuildStore(c->b, ncnt, c->p_wdirty_list);
   LLVMBuildBr(c->b, after_bb);

   c->branch_depth--;
   LLVMPositionBuilderAtEnd(c->b, after_bb);
}

////////////////////////////////////////////////////////////////////////////////
// Constant Table Global Emitter (alignment <= 8 for Mach-O/PE/ELF safety!)

typedef struct {
   bool         is_const;
   LLVMValueRef const_val;
   LLVMValueRef global;
   LLVMTypeRef  elem_ty;
} lv_tbl_t;

static lv_tbl_t emit_const_table(lv_ctx_t *c, const uint64_t *vals, uint32_t count)
{
   assert(count > 0);
   const uint64_t first = vals[0];
   bool all_same = true;
   uint64_t max_val = first;
   for (uint32_t i = 1; i < count; i++) {
      if (vals[i] != first) all_same = false;
      if (vals[i] > max_val) max_val = vals[i];
   }
   if (all_same)
      return (lv_tbl_t){ .is_const = true, .const_val = c_u64(c, first) };

   LLVMTypeRef et;
   unsigned align;
   if (max_val <= UINT8_MAX)       { et = c->t_i8;  align = 1; }
   else if (max_val <= UINT16_MAX) { et = c->t_i16; align = 2; }
   else if (max_val <= UINT32_MAX) { et = c->t_i32; align = 4; }
   else                            { et = c->t_i64; align = 8; }

   LLVMValueRef *elems = xmalloc_array(count, sizeof(LLVMValueRef));
   for (uint32_t i = 0; i < count; i++)
      elems[i] = LLVMConstInt(et, vals[i], false);
   LLVMTypeRef aty = LLVMArrayType(et, count);
   LLVMValueRef init = LLVMConstArray(et, elems, count);
   free(elems);

   char name[32];
   snprintf(name, sizeof(name), ".ct%u", c->tbl_seq++);
   LLVMValueRef g = LLVMAddGlobal(c->mod, aty, name);
   LLVMSetInitializer(g, init);
   LLVMSetGlobalConstant(g, true);
   LLVMSetLinkage(g, LLVMPrivateLinkage);
   LLVMSetUnnamedAddress(g, LLVMGlobalUnnamedAddr);
   LLVMSetAlignment(g, align);
   return (lv_tbl_t){ .is_const = false, .global = g, .elem_ty = et };
}

static LLVMValueRef tbl_load(lv_ctx_t *c, lv_tbl_t t, LLVMValueRef idx64)
{
   if (t.is_const) return t.const_val;
   LLVMValueRef p = LLVMBuildInBoundsGEP2(c->b, t.elem_ty, t.global, &idx64, 1, "");
   LLVMValueRef v = LLVMBuildLoad2(c->b, t.elem_ty, p, "");
   return t.elem_ty == c->t_i64 ? v : LLVMBuildZExt(c->b, v, c->t_i64, "");
}

////////////////////////////////////////////////////////////////////////////////
// Multi-word helpers

static LLVMValueRef eval_or_a(lv_ctx_t *c, const lv_val_t *v)
{
   LLVMValueRef acc = v->a[0];
   for (uint32_t i = 1; i < v->nw; i++) acc = u_or(c, acc, v->a[i]);
   return acc;
}

static LLVMValueRef eval_or_b(lv_ctx_t *c, const lv_val_t *v)
{
   if (!c->is_4s) return c->c0;
   LLVMValueRef acc = v->b[0];
   for (uint32_t i = 1; i < v->nw; i++) acc = u_or(c, acc, v->b[i]);
   return acc;
}

static LLVMValueRef eval_def1(lv_ctx_t *c, const lv_val_t *v)
{
   if (!c->is_4s) return u_nz(c, eval_or_a(c, v));
   LLVMValueRef acc = u_and(c, v->a[0], u_not(c, v->b[0]));
   for (uint32_t i = 1; i < v->nw; i++)
      acc = u_or(c, acc, u_and(c, v->a[i], u_not(c, v->b[i])));
   return u_nz(c, acc);
}

static LLVMValueRef eval_def0(lv_ctx_t *c, const lv_val_t *v)
{
   if (!c->is_4s) return b_not(c, u_nz(c, eval_or_a(c, v)));
   LLVMValueRef acc = u_or(c, v->a[0], v->b[0]);
   for (uint32_t i = 1; i < v->nw; i++)
      acc = u_or(c, acc, u_or(c, v->a[i], v->b[i]));
   return b_not(c, u_nz(c, acc));
}

static void emit_shift_plane(lv_ctx_t *c, LLVMValueRef *const src,
                             uint32_t width, uint32_t nw,
                             LLVMValueRef sh_lo, LLVMValueRef sh_hi_nz,
                             int dir, LLVMValueRef fill_word,
                             LLVMValueRef *dst)
{
   if (nw == 1) {
      LLVMValueRef w0;
      if (dir == 0)
         w0 = u_mask(c, u_shl(c, src[0], sh_lo), core_bc_word_mask(width, 0));
      else if (dir == 1)
         w0 = u_lshr(c, src[0], sh_lo);
      else
         w0 = u_mask(c, u_ashr(c, u_sext_from(c, src[0], width), sh_lo),
                     core_bc_word_mask(width, 0));
      if (!is_c_false(c, sh_hi_nz)) {
         LLVMValueRef sat = (dir == 2)
            ? u_mask(c, fill_word, core_bc_word_mask(width, 0)) : c->c0;
         w0 = u_sel(c, sh_hi_nz, sat, w0);
      }
      dst[0] = w0;
      return;
   }

   LLVMValueRef *s_ext = xmalloc_array(nw, sizeof(LLVMValueRef));
   for (uint32_t i = 0; i < nw; i++) s_ext[i] = src[i];
   if (dir == 2 && (width & 63u) != 0) {
      const uint64_t hm = ~core_bc_mask64(width & 63u);
      s_ext[nw - 1u] = u_or(c, src[nw - 1u], u_and(c, fill_word, c_u64(c, hm)));
   }
   LLVMValueRef bsh = LLVMBuildAnd(c->b, sh_lo, c_u64(c, 63u), "");
   LLVMValueRef wsh = LLVMBuildLShr(c->b, sh_lo, c_u64(c, 6u), "");
   LLVMValueRef bsh_nz = u_nz(c, bsh);
   LLVMValueRef inv = LLVMBuildAnd(c->b, LLVMBuildSub(c->b, c_u64(c, 64u), bsh, ""),
                                   c_u64(c, 63u), "");
   LLVMValueRef pad = (dir == 2) ? fill_word : c->c0;

   for (uint32_t i = 0; i < nw; i++) {
      LLVMValueRef wm = pad, wa = pad;
      if (dir == 0) {
         for (uint32_t k = 0; k <= i; k++) {
            LLVMValueRef hit = u_eq(c, wsh, c_u64(c, k));
            wm = u_sel(c, hit, s_ext[i - k], wm);
            wa = u_sel(c, hit, i > k ? s_ext[i - k - 1u] : c->c0, wa);
         }
         LLVMValueRef lo_p = u_shl_lt64(c, wm, bsh);
         LLVMValueRef hi_p = u_sel(c, bsh_nz, u_lshr_lt64(c, wa, inv), c->c0);
         LLVMValueRef comb = u_or(c, lo_p, hi_p);
         if (!is_c_false(c, sh_hi_nz)) comb = u_sel(c, sh_hi_nz, c->c0, comb);
         dst[i] = u_mask(c, comb, core_bc_word_mask(width, i));
      }
      else {
         for (uint32_t k = 0; i + k < nw; k++) {
            LLVMValueRef hit = u_eq(c, wsh, c_u64(c, k));
            wm = u_sel(c, hit, s_ext[i + k], wm);
            wa = u_sel(c, hit, (i + k + 1u < nw) ? s_ext[i + k + 1u] : pad, wa);
         }
         LLVMValueRef lo_p = u_lshr_lt64(c, wm, bsh);
         LLVMValueRef hi_p = u_sel(c, bsh_nz, u_shl_lt64(c, wa, inv), c->c0);
         LLVMValueRef comb = u_or(c, lo_p, hi_p);
         if (!is_c_false(c, sh_hi_nz)) comb = u_sel(c, sh_hi_nz, pad, comb);
         dst[i] = u_mask(c, comb, core_bc_word_mask(width, i));
      }
   }
   free(s_ext);
}

static void emit_const_shift_plane(lv_ctx_t *c, LLVMValueRef *const src,
                                   uint32_t width, uint32_t nw,
                                   uint32_t sh, bool sh_hi_nz, int dir,
                                   LLVMValueRef fill_word, LLVMValueRef *dst)
{
   if (sh_hi_nz || sh >= width) {
      LLVMValueRef pad = (dir == 2) ? fill_word : c->c0;
      for (uint32_t i = 0; i < nw; i++)
         dst[i] = u_mask(c, pad, core_bc_word_mask(width, i));
      return;
   }
   const uint32_t wsh = sh / 64u, bsh = sh & 63u;
   if (dir == 0) {
      for (uint32_t i = 0; i < nw; i++) {
         if (i < wsh) { dst[i] = c->c0; continue; }
         const uint32_t si = i - wsh;
         LLVMValueRef v = bsh == 0 ? src[si] : u_shl_lt64(c, src[si], c_u64(c, bsh));
         if (bsh != 0 && si > 0)
            v = u_or(c, v, u_lshr_lt64(c, src[si - 1u], c_u64(c, 64u - bsh)));
         dst[i] = u_mask(c, v, core_bc_word_mask(width, i));
      }
   }
   else {
      LLVMValueRef top = src[nw - 1u];
      if (dir == 2 && (width & 63u) != 0)
         top = u_or(c, top, u_and(c, fill_word, c_u64(c, ~core_bc_mask64(width & 63u))));
      LLVMValueRef pad = (dir == 2) ? fill_word : c->c0;
      for (uint32_t i = 0; i < nw; i++) {
         const uint32_t si = i + wsh;
         if (si >= nw) { dst[i] = u_mask(c, pad, core_bc_word_mask(width, i)); continue; }
         LLVMValueRef cur = (si == nw - 1u) ? top : src[si];
         LLVMValueRef v = bsh == 0 ? cur : u_lshr_lt64(c, cur, c_u64(c, bsh));
         if (bsh != 0) {
            LLVMValueRef nxt = (si + 1u < nw) ? ((si + 1u == nw - 1u) ? top : src[si + 1u]) : pad;
            v = u_or(c, v, u_shl_lt64(c, nxt, c_u64(c, 64u - bsh)));
         }
         dst[i] = u_mask(c, v, core_bc_word_mask(width, i));
      }
   }
}

static void emit_add_words(lv_ctx_t *c, LLVMValueRef *const la, LLVMValueRef *const ra,
                           uint32_t width, uint32_t nw, LLVMValueRef *out)
{
   if (nw == 1) {
      out[0] = u_mask(c, u_add(c, la[0], ra[0]), core_bc_word_mask(width, 0));
      return;
   }
   LLVMValueRef carry = c->c0;
   for (uint32_t i = 0; i < nw; i++) {
      LLVMValueRef s1 = u_add(c, la[i], ra[i]);
      LLVMValueRef c1 = u_ult(c, s1, la[i]);
      LLVMValueRef s2 = u_add(c, s1, carry);
      LLVMValueRef c2 = u_ult(c, s2, s1);
      carry = bool_to_u64(c, b_or(c, c1, c2));
      out[i] = u_mask(c, s2, core_bc_word_mask(width, i));
   }
}

static void emit_sub_words(lv_ctx_t *c, LLVMValueRef *const la, LLVMValueRef *const ra,
                           uint32_t width, uint32_t nw, LLVMValueRef *out)
{
   if (nw == 1) {
      out[0] = u_mask(c, u_sub(c, la[0], ra[0]), core_bc_word_mask(width, 0));
      return;
   }
   LLVMValueRef borrow = c->c0;
   for (uint32_t i = 0; i < nw; i++) {
      LLVMValueRef b1 = u_ult(c, la[i], ra[i]);
      LLVMValueRef d1 = u_sub(c, la[i], ra[i]);
      LLVMValueRef b2 = u_ult(c, d1, borrow);
      LLVMValueRef d2 = u_sub(c, d1, borrow);
      borrow = bool_to_u64(c, b_or(c, b1, b2));
      out[i] = u_mask(c, d2, core_bc_word_mask(width, i));
   }
}

static void emit_mul_words(lv_ctx_t *c, LLVMValueRef *const la, LLVMValueRef *const ra,
                           uint32_t width, uint32_t nw, LLVMValueRef *out)
{
   if (nw == 1) {
      out[0] = u_mask(c, u_mul(c, la[0], ra[0]), core_bc_word_mask(width, 0));
      return;
   }
   const uint32_t nl = nw * 2u;
   LLVMValueRef *al = xmalloc_array(nl, sizeof(LLVMValueRef));
   LLVMValueRef *bl = xmalloc_array(nl, sizeof(LLVMValueRef));
   LLVMValueRef *acc = xmalloc_array(nl, sizeof(LLVMValueRef));
   LLVMValueRef m32 = c_u64(c, UINT32_MAX);
   LLVMValueRef sh32 = c_u64(c, 32u);
   for (uint32_t i = 0; i < nw; i++) {
      al[2u * i]      = u_and(c, la[i], m32);
      al[2u * i + 1u] = u_lshr_lt64(c, la[i], sh32);
      bl[2u * i]      = u_and(c, ra[i], m32);
      bl[2u * i + 1u] = u_lshr_lt64(c, ra[i], sh32);
      acc[2u * i]     = c->c0;
      acc[2u * i + 1u] = c->c0;
   }
   for (uint32_t i = 0; i < nl; i++) {
      LLVMValueRef carry = c->c0;
      for (uint32_t j = 0; i + j < nl; j++) {
         LLVMValueRef sum = u_add(c, u_add(c, acc[i + j], u_mul(c, al[i], bl[j])), carry);
         acc[i + j] = u_and(c, sum, m32);
         carry = u_lshr_lt64(c, sum, sh32);
      }
   }
   for (uint32_t i = 0; i < nw; i++) {
      LLVMValueRef w = u_or(c, acc[2u * i], u_shl_lt64(c, acc[2u * i + 1u], sh32));
      out[i] = u_mask(c, w, core_bc_word_mask(width, i));
   }
   free(al); free(bl); free(acc);
}

static LLVMValueRef emit_cmp_words(lv_ctx_t *c, core_bc_op_t op,
                                   LLVMValueRef *const la, LLVMValueRef *const ra,
                                   uint32_t width, uint32_t nw, bool is_signed)
{
   if (nw == 1) {
      LLVMIntPredicate pred;
      if (is_signed) {
         switch (op) {
         case CBC_LT: pred = LLVMIntSLT; break;
         case CBC_LE: pred = LLVMIntSLE; break;
         case CBC_GT: pred = LLVMIntSGT; break;
         case CBC_GE: pred = LLVMIntSGE; break;
         default: should_not_reach_here();
         }
         return LLVMBuildICmp(c->b, pred, u_sext_from(c, la[0], width),
                              u_sext_from(c, ra[0], width), "");
      }
      switch (op) {
      case CBC_LT: pred = LLVMIntULT; break;
      case CBC_LE: pred = LLVMIntULE; break;
      case CBC_GT: pred = LLVMIntUGT; break;
      case CBC_GE: pred = LLVMIntUGE; break;
      default: should_not_reach_here();
      }
      return LLVMBuildICmp(c->b, pred, la[0], ra[0], "");
   }
   const bool swap = (op == CBC_GT || op == CBC_LE);
   const bool inv  = (op == CBC_LE || op == CBC_GE);
   LLVMValueRef *const xa = swap ? ra : la;
   LLVMValueRef *const ya = swap ? la : ra;
   const uint64_t sb = UINT64_C(1) << ((width - 1u) & 63u);
   LLVMValueRef less = c->c_false;
   for (uint32_t i = 0; i < nw; i++) {
      LLVMValueRef xv = xa[i], yv = ya[i];
      if (is_signed && i == nw - 1u) {
         xv = u_xor(c, xv, c_u64(c, sb));
         yv = u_xor(c, yv, c_u64(c, sb));
      }
      less = b_or(c, u_ult(c, xv, yv), b_and(c, u_eq(c, xv, yv), less));
   }
   return inv ? b_not(c, less) : less;
}

static LLVMValueRef emit_pat_match_loop_2s(lv_ctx_t *c, LLVMValueRef sel_a,
                                           const uint64_t *masks,
                                           const uint64_t *vals, uint32_t narms)
{
   lv_tbl_t tm = emit_const_table(c, masks, narms);
   lv_tbl_t tv = emit_const_table(c, vals, narms);

   LLVMBasicBlockRef pre_bb  = LLVMGetInsertBlock(c->b);
   LLVMBasicBlockRef loop_bb = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "pm2_l");
   LLVMBasicBlockRef next_bb = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "pm2_n");
   LLVMBasicBlockRef done_bb = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "pm2_d");
   LLVMBuildBr(c->b, loop_bb);

   LLVMPositionBuilderAtEnd(c->b, loop_bb);
   LLVMValueRef k = LLVMBuildPhi(c->b, c->t_i64, "k");
   LLVMValueRef m = tbl_load(c, tm, k);
   LLVMValueRef v = tbl_load(c, tv, k);
   LLVMValueRef hit = u_eq(c, u_and(c, sel_a, m), v);
   LLVMBuildCondBr(c->b, hit, done_bb, next_bb);

   LLVMPositionBuilderAtEnd(c->b, next_bb);
   LLVMValueRef nk = LLVMBuildNUWAdd(c->b, k, c->c1, "");
   LLVMValueRef cont = u_ult(c, nk, c_u64(c, narms));
   LLVMBuildCondBr(c->b, cont, loop_bb, done_bb);

   LLVMValueRef iv[2] = { c->c0, nk };
   LLVMBasicBlockRef ib[2] = { pre_bb, next_bb };
   LLVMAddIncoming(k, iv, ib, 2);

   LLVMPositionBuilderAtEnd(c->b, done_bb);
   LLVMValueRef res = LLVMBuildPhi(c->b, c->t_i64, "pm2_r");
   LLVMValueRef rv[2] = { k, c_u64(c, narms) };
   LLVMBasicBlockRef rb[2] = { loop_bb, next_bb };
   LLVMAddIncoming(res, rv, rb, 2);
   return res;
}

static LLVMValueRef emit_pat_match_loop_4s(lv_ctx_t *c, LLVMValueRef sel_a,
                                           LLVMValueRef sel_b, uint32_t sel_w,
                                           uint8_t ck, const uint64_t *pa_t,
                                           const uint64_t *pb_t, uint32_t narms)
{
   lv_tbl_t tpa = emit_const_table(c, pa_t, narms);
   lv_tbl_t tpb = emit_const_table(c, pb_t, narms);
   const uint64_t wm = core_bc_word_mask(sel_w, 0);

   LLVMBasicBlockRef pre_bb  = LLVMGetInsertBlock(c->b);
   LLVMBasicBlockRef loop_bb = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "pm4_l");
   LLVMBasicBlockRef next_bb = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "pm4_n");
   LLVMBasicBlockRef done_bb = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "pm4_d");
   LLVMBuildBr(c->b, loop_bb);

   LLVMPositionBuilderAtEnd(c->b, loop_bb);
   LLVMValueRef k = LLVMBuildPhi(c->b, c->t_i64, "k");
   LLVMValueRef pa = tbl_load(c, tpa, k);
   LLVMValueRef pb = tbl_load(c, tpb, k);
   LLVMValueRef diff;
   if (ck == CORE_CK_NORMAL) {
      diff = u_or(c, u_xor(c, sel_a, pa), u_xor(c, sel_b, pb));
   }
   else if (ck == CORE_CK_Z) {
      LLVMValueRef zs = u_and(c, u_not(c, sel_a), sel_b);
      LLVMValueRef zp = u_and(c, u_not(c, pa), pb);
      LLVMValueRef cmp = u_mask(c, u_not(c, u_or(c, zs, zp)), wm);
      diff = u_and(c, u_or(c, u_xor(c, sel_a, pa), u_xor(c, sel_b, pb)), cmp);
   }
   else {
      LLVMValueRef cmp = u_mask(c, u_not(c, u_or(c, sel_b, pb)), wm);
      diff = u_and(c, u_xor(c, sel_a, pa), cmp);
   }
   LLVMBuildCondBr(c->b, b_not(c, u_nz(c, diff)), done_bb, next_bb);

   LLVMPositionBuilderAtEnd(c->b, next_bb);
   LLVMValueRef nk = LLVMBuildNUWAdd(c->b, k, c->c1, "");
   LLVMBuildCondBr(c->b, u_ult(c, nk, c_u64(c, narms)), loop_bb, done_bb);

   LLVMValueRef iv[2] = { c->c0, nk };
   LLVMBasicBlockRef ib[2] = { pre_bb, next_bb };
   LLVMAddIncoming(k, iv, ib, 2);

   LLVMPositionBuilderAtEnd(c->b, done_bb);
   LLVMValueRef res = LLVMBuildPhi(c->b, c->t_i64, "pm4_r");
   LLVMValueRef rv[2] = { k, c_u64(c, narms) };
   LLVMBasicBlockRef rb[2] = { loop_bb, next_bb };
   LLVMAddIncoming(res, rv, rb, 2);
   return res;
}

////////////////////////////////////////////////////////////////////////////////
// Single Instruction Emission

static LLVMValueRef emit_rot_amount(lv_ctx_t *c, const lv_val_t *rv,
                                    bool b_sgn, uint32_t width, bool is_left)
{
   const uint32_t bnw = rv->nw;
   const uint32_t bw = rv->width;
   LLVMValueRef neg_b = c->c_false;
   LLVMValueRef *mag = xmalloc_array(bnw, sizeof(LLVMValueRef));
   if (b_sgn) {
      const uint32_t mb = (bw - 1u) & 63u;
      neg_b = u_nz(c, u_and(c, u_lshr_lt64(c, rv->a[bnw - 1u], c_u64(c, mb)), c->c1));
      LLVMValueRef *zeros = xmalloc_array(bnw, sizeof(LLVMValueRef));
      LLVMValueRef *nb = xmalloc_array(bnw, sizeof(LLVMValueRef));
      for (uint32_t i = 0; i < bnw; i++) zeros[i] = c->c0;
      emit_sub_words(c, zeros, rv->a, bw, bnw, nb);
      for (uint32_t i = 0; i < bnw; i++) mag[i] = u_sel(c, neg_b, nb[i], rv->a[i]);
      free(zeros);
      free(nb);
   }
   else {
      for (uint32_t i = 0; i < bnw; i++) mag[i] = rv->a[i];
   }

   LLVMValueRef m;
   if ((width & (width - 1u)) == 0) {
      m = u_and(c, mag[0], c_u64(c, (uint64_t)(width - 1u)));
   }
   else if (bnw == 1u) {
      m = LLVMBuildURem(c->b, mag[0], c_u64(c, (uint64_t)width), "");
   }
   else {
      LLVMBasicBlockRef pre_bb  = LLVMGetInsertBlock(c->b);
      LLVMBasicBlockRef loop_bb = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "rot_l");
      LLVMBasicBlockRef done_bb = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "rot_d");
      LLVMBuildBr(c->b, loop_bb);
      c->branch_depth++;
      LLVMPositionBuilderAtEnd(c->b, loop_bb);
      LLVMValueRef bi  = LLVMBuildPhi(c->b, c->t_i64, "rbi");
      LLVMValueRef rem = LLVMBuildPhi(c->b, c->t_i64, "rrem");
      LLVMValueRef bwd = LLVMBuildLShr(c->b, bi, c_u64(c, 6u), "");
      LLVMValueRef bbt = LLVMBuildAnd(c->b, bi, c_u64(c, 63u), "");
      LLVMValueRef mw  = c->c0;
      for (uint32_t i = 0; i < bnw; i++)
         mw = u_sel(c, u_eq(c, bwd, c_u64(c, i)), mag[i], mw);
      LLVMValueRef nbit = u_and(c, u_lshr_lt64(c, mw, bbt), c->c1);
      LLVMValueRef r1 = u_or(c, u_shl_lt64(c, rem, c->c1), nbit);
      LLVMValueRef wv = c_u64(c, (uint64_t)width);
      LLVMValueRef ge = LLVMBuildICmp(c->b, LLVMIntUGE, r1, wv, "");
      LLVMValueRef rn = u_sel(c, ge, u_sub(c, r1, wv), r1);
      LLVMValueRef cont = u_nz(c, bi);
      LLVMValueRef nbi = u_sub(c, bi, c->c1);
      LLVMBuildCondBr(c->b, cont, loop_bb, done_bb);
      LLVMValueRef bi_v[2] = { c_u64(c, bw - 1u), nbi };
      LLVMValueRef rm_v[2] = { c->c0, rn };
      LLVMBasicBlockRef pb[2] = { pre_bb, loop_bb };
      LLVMAddIncoming(bi, bi_v, pb, 2);
      LLVMAddIncoming(rem, rm_v, pb, 2);
      c->branch_depth--;
      LLVMPositionBuilderAtEnd(c->b, done_bb);
      m = rn;
   }
   free(mag);
   LLVMValueRef eff_left = is_left ? b_not(c, neg_b) : neg_b;
   LLVMValueRef m_z = b_not(c, u_nz(c, m));
   return u_sel(c, m_z, c->c0,
                u_sel(c, eff_left, m, u_sub(c, c_u64(c, (uint64_t)width), m)));
}

static void emit_bc_ins(lv_ctx_t *c, const core_bc_ins_t *in, bool is_scc)
{
   lv_val_t *dst = in->dst != CORE_BC_NO_REG ? &c->regs[in->dst] : NULL;
   const uint32_t width = dst ? dst->width : in->width;
   const uint32_t nw = dst ? dst->nw : core_bc_nwords(width);

   switch ((core_bc_op_t)in->op) {
   case CBC_CONST:
      {
         const uint64_t *ca = c->u64p + in->a;
         const bool c2s = (in->flags & CBC_F_CONST_2S) != 0;
         const uint64_t *cb = c2s ? NULL : (c->u64p + in->b);
         bool any_b = false;
         for (uint32_t w = 0; w < nw; w++) {
            dst->a[w] = c_u64(c, ca[w]);
            const uint64_t bv = c2s ? 0 : cb[w];
            if (c->is_4s) dst->b[w] = c_u64(c, bv);
            if (bv != 0) any_b = true;
         }
         dst->is_2s = !any_b;
         dst->is_x = (!c->is_4s && any_b) ? c->c_true : NULL;
      }
      break;

   case CBC_LOAD_STATE:
      {
         const bool is2s = (in->flags & CBC_F_IS_2S) != 0;
         dst->is_2s = is2s;
         dst->is_x = NULL;
         if (is_scc && (in->flags & CBC_F_SCC_FB)) {
            const uint32_t k = in->c;
            uint32_t off = 0;
            for (uint32_t i = 0; i < k; i++) off += core_bc_nwords(c->scc_outs[i].width);
            for (uint32_t w = 0; w < nw; w++) {
               dst->a[w] = c->scc_phi_a[off + w];
               if (c->is_4s) dst->b[w] = is2s ? c->c0 : c->scc_phi_b[off + w];
            }
         }
         else {
            LLVMValueRef base_off = load_slot_off(c, in->a);
            LLVMValueRef any_b = c->c0;
            for (uint32_t w = 0; w < nw; w++) {
               LLVMValueRef woff = w == 0 ? base_off : LLVMBuildNUWAdd(c->b, base_off, c_u64(c, w), "");
               dst->a[w] = load_u64_at(c, c->p_state_a, woff, false);
               if (c->is_4s)
                  dst->b[w] = is2s ? c->c0 : load_u64_at(c, c->p_state_b, woff, false);
               else if (!is2s && (in->flags & CBC_F_GUARDED)) {
                  assert(c->p_state_b != NULL);
                  any_b = u_or(c, any_b, load_u64_at(c, c->p_state_b, woff, false));
               }
            }
            if (!c->is_4s && !is2s && (in->flags & CBC_F_GUARDED))
               dst->is_x = u_nz(c, any_b);
         }
      }
      break;

   case CBC_BAIL_ANY_X:
      if (!c->is_4s) {
         const uint32_t *list = c->u32p + in->a;
         LLVMValueRef any_x = NULL;
         for (uint32_t k = 0; k < in->b; k++)
            any_x = or_is_x(c, any_x, c->regs[list[k]].is_x);
         emit_bail_if(c, any_x);
      }
      break;

   case CBC_BAIL_IF:
      {
         const lv_val_t *cv = &c->regs[in->a];
         const bool on_x = (in->flags & CBC_F_GUARD_ON_X) != 0;
         const bool is_warn = (in->subkind == CBC_GUARD_IEEE_WARN);
         if (!c->is_4s) {
            LLVMValueRef is1 = u_nz(c, u_and(c, cv->a[0], c->c1));
            if (is_warn) {
               if (c->is_vhdl) {
                  emit_bail_if(c, cv->is_x);
                  c->any_ieee_warn = u_or(c, c->any_ieee_warn, bool_to_u64(c, is1));
               }
               else {
                  emit_bail_if(c, or_is_x(c, cv->is_x, is1));
               }
            }
            else if (on_x) {
               emit_trap_bail_if(c, or_is_x(c, cv->is_x, is1), in->subkind);
            }
            else {
               emit_bail_if(c, cv->is_x);
               emit_trap_bail_if(c, is1, in->subkind);
            }
         }
         else {
            LLVMValueRef fire = on_x
               ? u_nz(c, u_and(c, u_or(c, cv->a[0], cv->b[0]), c->c1))
               : u_nz(c, u_and(c, u_and(c, cv->a[0], u_not(c, cv->b[0])), c->c1));
            if (is_warn)
               c->any_ieee_warn = u_or(c, c->any_ieee_warn, bool_to_u64(c, fire));
            else
               emit_trap_bail_if(c, fire, in->subkind);
         }
      }
      break;

   case CBC_STORE_STATE:
      {
         const lv_val_t *sv = &c->regs[in->b];
         const bool defer = (in->flags & CBC_F_STORE_DEFER) != 0;
         if (!c->is_4s && !defer)
            emit_bail_if(c, sv->is_x);
         LLVMValueRef base_off = load_slot_off(c, in->a);
         const bool c2s = c->is_4s && (in->flags & CBC_F_COERCE_2S) != 0;
         const bool pub = c->wdirty && ((c->sh->flags & CBC_SHAPE_WDIRTY_ALL)
                                        || (in->flags & CBC_F_WDIRTY_PUB));
         const uint8_t grp = in->subkind;
         const uint32_t n_chg_groups = c->sh->n_chg_groups;

         for (uint32_t w = 0; w < nw; w++) {
            const uint64_t wm = core_bc_word_mask(width, w);
            LLVMValueRef na = u_mask(c, c2s ? u_and(c, sv->a[w], u_not(c, sv->b[w])) : sv->a[w], wm);
            LLVMValueRef nb = c->is_4s ? (c2s ? c->c0 : u_mask(c, sv->b[w], wm)) : c->c0;
            LLVMValueRef woff = w == 0 ? base_off : LLVMBuildNUWAdd(c->b, base_off, c_u64(c, w), "");
            LLVMValueRef wdiff = NULL;
            const bool need_diff = pub || (c->track_changed && grp != CORE_BC_CHG_SINK);

            if (!c->is_4s) {
               if (need_diff) {
                  LLVMValueRef old_a = load_u64_at(c, c->p_state_a, woff, false);
                  wdiff = u_xor(c, old_a, na);
                  if (c->track_changed) {
                     if (grp < n_chg_groups) c->chg_grp[grp] = u_or(c, c->chg_grp[grp], wdiff);
                     else if (grp == CORE_BC_CHG_SCALAR) c->any_chg = u_or(c, c->any_chg, wdiff);
                  }
               }
               store_u64_at(c, c->p_state_a, woff, na);
            }
            else {
               if (c->track_changed) {
                  LLVMValueRef old_b = load_u64_at(c, c->p_state_b, woff, false);
                  LLVMValueRef xb = u_xor(c, old_b, nb);
                  c->any_b_chg = u_or(c, c->any_b_chg, u_and(c, xb, nb));
                  if (need_diff) {
                     LLVMValueRef old_a = load_u64_at(c, c->p_state_a, woff, false);
                     wdiff = u_or(c, u_xor(c, old_a, na), xb);
                     if (grp < n_chg_groups) c->chg_grp[grp] = u_or(c, c->chg_grp[grp], wdiff);
                     else if (grp == CORE_BC_CHG_SCALAR) c->any_chg = u_or(c, c->any_chg, wdiff);
                  }
               }
               else if (pub) {
                  LLVMValueRef old_a = load_u64_at(c, c->p_state_a, woff, false);
                  LLVMValueRef old_b = load_u64_at(c, c->p_state_b, woff, false);
                  wdiff = u_or(c, u_xor(c, old_a, na), u_xor(c, old_b, nb));
               }
               store_u64_at(c, c->p_state_a, woff, na);
               store_u64_at(c, c->p_state_b, woff, nb);
               c->any_out_b = u_or(c, c->any_out_b, nb);
               if (c->is_vhdl)
                  c->any_out_u = u_or(c, c->any_out_u, u_and(c, u_not(c, na), nb));
            }
            if (pub && wdiff != NULL)
               emit_wdirty_mark(c, woff, wdiff);
         }
      }
      break;

   case CBC_LATCH_UPD:
      {
         LLVMValueRef base_off = load_slot_off(c, in->a);
         const lv_val_t *en = &c->regs[in->b];
         const lv_val_t *dv = &c->regs[in->c];
         LLVMValueRef en_t = eval_def1(c, en);
         if (!c->is_4s) {
            LLVMValueRef dx = dv->is_x ? b_and(c, en_t, dv->is_x) : NULL;
            emit_bail_if(c, or_is_x(c, en->is_x, dx));
         }
         const bool c2s = c->is_4s && (in->flags & CBC_F_COERCE_2S) != 0;
         const bool pub = c->wdirty && ((c->sh->flags & CBC_SHAPE_WDIRTY_ALL)
                                        || (in->flags & CBC_F_WDIRTY_PUB));
         for (uint32_t w = 0; w < nw; w++) {
            LLVMValueRef woff = w == 0 ? base_off : LLVMBuildNUWAdd(c->b, base_off, c_u64(c, w), "");
            LLVMValueRef old_a = load_u64_at(c, c->p_state_a, woff, false);
            LLVMValueRef da = c2s ? u_and(c, dv->a[w], u_not(c, dv->b[w])) : dv->a[w];
            LLVMValueRef na = u_sel(c, en_t, da, old_a);
            LLVMValueRef wd = u_xor(c, old_a, na);
            c->any_chg = u_or(c, c->any_chg, wd);
            store_u64_at(c, c->p_state_a, woff, na);
            if (c->is_4s) {
               LLVMValueRef old_b = load_u64_at(c, c->p_state_b, woff, false);
               LLVMValueRef db = c2s ? c->c0 : dv->b[w];
               LLVMValueRef nb = u_sel(c, en_t, db, old_b);
               LLVMValueRef xb = u_xor(c, old_b, nb);
               c->any_b_chg = u_or(c, c->any_b_chg, u_and(c, xb, nb));
               c->any_chg = u_or(c, c->any_chg, xb);
               wd = u_or(c, wd, xb);
               store_u64_at(c, c->p_state_b, woff, nb);
               c->any_out_b = u_or(c, c->any_out_b, nb);
               if (c->is_vhdl)
                  c->any_out_u = u_or(c, c->any_out_u, u_and(c, u_not(c, na), nb));
            }
            if (pub) emit_wdirty_mark(c, woff, wd);
         }
      }
      break;

   case CBC_FF_EN_RST:
      {
         const uint32_t *a = c->u32p + in->a;
         const lv_val_t *dv = &c->regs[a[0]];
         const bool has_en  = (in->flags & 1u) != 0;
         const bool has_rst = (in->flags & 2u) != 0;
         LLVMValueRef cur_x = dv->is_x;
         if (has_en) {
            const lv_val_t *en = &c->regs[a[1]];
            const lv_val_t *qv = &c->regs[a[2]];
            LLVMValueRef en_t = eval_def1(c, en);
            if (!c->is_4s) {
               LLVMValueRef dx = dv->is_x ? b_and(c, en_t, dv->is_x) : NULL;
               cur_x = or_is_x(c, en->is_x, dx);
            }
            for (uint32_t w = 0; w < nw; w++) {
               dst->a[w] = u_sel(c, en_t, dv->a[w], qv->a[w]);
               if (c->is_4s) dst->b[w] = u_sel(c, en_t, dv->b[w], qv->b[w]);
            }
         }
         else {
            for (uint32_t w = 0; w < nw; w++) {
               dst->a[w] = dv->a[w];
               if (c->is_4s) dst->b[w] = dv->b[w];
            }
         }
         if (has_rst) {
            const lv_val_t *ra = &c->regs[a[3]];
            const lv_val_t *rv = &c->regs[a[4]];
            LLVMValueRef rst_t = eval_def1(c, ra);
            if (!c->is_4s && (rv->is_x != NULL || cur_x != NULL)) {
               LLVMValueRef rx = rv->is_x ? rv->is_x : c->c_false;
               LLVMValueRef cx = cur_x ? cur_x : c->c_false;
               cur_x = LLVMBuildSelect(c->b, rst_t, rx, cx, "");
            }
            for (uint32_t w = 0; w < nw; w++) {
               dst->a[w] = u_sel(c, rst_t, rv->a[w], dst->a[w]);
               if (c->is_4s) dst->b[w] = u_sel(c, rst_t, rv->b[w], dst->b[w]);
            }
         }
         dst->is_x = cur_x;
      }
      break;

   case CBC_RST_ACTIVE:
      {
         const lv_val_t *rv = &c->regs[in->a];
         const uint32_t rw = in->b / 64u, rb = in->b & 63u;
         LLVMValueRef ba = u_and(c, u_lshr_lt64(c, rv->a[rw], c_u64(c, rb)), c->c1);
         const bool pos = (in->subkind == CORE_BC_EDGE_POS);
         if (!c->is_4s) {
            LLVMValueRef is1 = u_nz(c, ba);
            dst->a[0] = bool_to_u64(c, pos ? is1 : b_not(c, is1));
         }
         else {
            LLVMValueRef bb = u_and(c, u_lshr_lt64(c, rv->b[rw], c_u64(c, rb)), c->c1);
            LLVMValueRef act = pos ? u_nz(c, u_and(c, ba, u_not(c, bb)))
               : b_not(c, u_nz(c, u_or(c, ba, bb)));
            dst->a[0] = bool_to_u64(c, act);
            dst->b[0] = c->c0;
         }
         dst->is_2s = true;
         dst->is_x = NULL;
      }
      break;

   case CBC_STORE_NEXT:
      {
         const lv_val_t *sv = &c->regs[in->b];
         if (!c->is_4s) emit_bail_if(c, sv->is_x);
         LLVMValueRef noff = load_slot_off(c, in->a);
         const bool c2s = c->is_4s && (in->flags & CBC_F_COERCE_2S) != 0;
         const lv_val_t *old_q = (!c->is_4s && in->c != CORE_BC_NO_REG)
            ? &c->regs[in->c] : NULL;
         for (uint32_t w = 0; w < nw; w++) {
            LLVMValueRef woff = w == 0 ? noff : LLVMBuildNUWAdd(c->b, noff, c_u64(c, w), "");
            LLVMValueRef na = c2s ? u_and(c, sv->a[w], u_not(c, sv->b[w])) : sv->a[w];
            store_u64_at(c, c->p_next_a, woff, na);
            if (old_q != NULL && c->track_changed)
               c->any_chg = u_or(c, c->any_chg, u_xor(c, na, old_q->a[w]));
            else if (c->is_4s) {
               LLVMValueRef nb = c2s ? c->c0 : sv->b[w];
               store_u64_at(c, c->p_next_b, woff, nb);
               c->any_out_b = u_or(c, c->any_out_b, nb);
               if (c->is_vhdl)
                  c->any_out_u = u_or(c, c->any_out_u, u_and(c, u_not(c, na), nb));
            }
         }
      }
      break;

   case CBC_MEM_RD:
      {
         const uint32_t *mp = c->u32p + in->c;
         const uint32_t mem_depth = mp[0];
         const uint32_t guard_reg = mp[1];
         const lv_val_t *av = &c->regs[in->b];
         const bool oob_zero = c->two_state_reg || (in->flags & CBC_F_OOB_ZERO) != 0;
         const bool inv = (in->flags & CBC_F_MEM_INV) != 0;
         const bool pow2_ok = (in->flags & CBC_F_POW2_INBOUNDS) != 0;
         const bool guarded = !c->is_4s && !oob_zero && inv
            && (in->flags & CBC_F_GUARDED_MEM_RD) != 0 && guard_reg != CORE_BC_NO_REG;

         LLVMValueRef midx = load_slot_off(c, in->a);
         LLVMValueRef ma_ptr = load_mem_ptr(c, c->p_mem_a, midx);

         // Pitfall #6: Omit mem_b and mem_clean loads when !is_4s && (oob_zero || !inv)!
         LLVMValueRef in_b_raw = c->c_true;
         if (!pow2_ok) {
            LLVMValueRef hi = c->c0;
            for (uint32_t i = 1; i < av->nw; i++) hi = u_or(c, hi, av->a[i]);
            in_b_raw = b_and(c, b_not(c, u_nz(c, hi)), u_ult(c, av->a[0], c_u64(c, mem_depth)));
         }
         LLVMValueRef addr_has_b = (c->is_4s && !av->is_2s) ? u_nz(c, eval_or_b(c, av)) : c->c_false;
         LLVMValueRef in_b = b_and(c, in_b_raw, b_not(c, addr_has_b));
         if (c->is_4s && c->is_vhdl && !pow2_ok) {
            LLVMValueRef trap = b_and(c, b_not(c, addr_has_b), b_not(c, in_b_raw));
            c->any_vhdl_trap = u_or(c, c->any_vhdl_trap, bool_to_u64(c, trap));
         }

         if (guarded) {
            const lv_val_t *gv = &c->regs[guard_reg];
            emit_bail_if(c, gv->is_x);
            LLVMValueRef g_act = u_nz(c, gv->a[0]);
            if (in->flags & CBC_F_GUARD_INV) g_act = b_not(c, g_act);

            LLVMBasicBlockRef act_bb  = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "mg_act");
            LLVMBasicBlockRef chkb_bb = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "mg_b");
            LLVMBasicBlockRef lda_bb  = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "mg_a");
            LLVMBasicBlockRef done_bb = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "mg_d");
            LLVMBasicBlockRef pre_bb  = LLVMGetInsertBlock(c->b);
            LLVMBuildCondBr(c->b, g_act, act_bb, done_bb);

            c->branch_depth++;
            LLVMPositionBuilderAtEnd(c->b, act_bb);
            emit_bail_if(c, pow2_ok ? av->is_x : or_is_x(c, av->is_x, b_not(c, in_b)));
            LLVMValueRef idx_off = nw > 1u ? LLVMBuildNUWMul(c->b, av->a[0], c_u64(c, nw), "") : av->a[0];
            LLVMValueRef mc_ptr = load_mem_ptr(c, c->p_mem_clean, midx);
            LLVMValueRef blk = LLVMBuildLShr(c->b, av->a[0], c_u64(c, 6u), "");
            LLVMValueRef mc_off = LLVMBuildLShr(c->b, blk, c_u64(c, 6u), "");
            LLVMValueRef mc_w = load_u64_at(c, mc_ptr, mc_off, true);
            LLVMValueRef is_clean = u_nz(c, u_and(c, mc_w,
                                                  LLVMBuildShl(c->b, c->c1,
                                                               LLVMBuildAnd(c->b, blk, c_u64(c, 63u), ""), "")));
            build_cond_br_prof(c, is_clean, lda_bb, chkb_bb, c->md_hot_taken);

            // Cold b_chk_b: sink mb_ptr load here!
            LLVMPositionBuilderAtEnd(c->b, chkb_bb);
            LLVMValueRef mb_ptr = load_mem_ptr(c, c->p_mem_b, midx);
            LLVMValueRef any_mb = c->c0;
            for (uint32_t w = 0; w < nw; w++) {
               const uint64_t wm = core_bc_word_mask(width, w);
               LLVMValueRef woff = w == 0 ? idx_off : LLVMBuildNUWAdd(c->b, idx_off, c_u64(c, w), "");
               LLVMValueRef mb = load_u64_at(c, mb_ptr, woff, true);
               mb = u_mask(c, u_xor(c, mb, c_u64(c, wm)), wm);
               any_mb = u_or(c, any_mb, mb);
            }
            emit_bail_if(c, u_nz(c, any_mb));
            LLVMBuildBr(c->b, lda_bb);

            LLVMPositionBuilderAtEnd(c->b, lda_bb);
            LLVMValueRef *loaded = xmalloc_array(nw, sizeof(LLVMValueRef));
            for (uint32_t w = 0; w < nw; w++) {
               const uint64_t wm = core_bc_word_mask(width, w);
               LLVMValueRef woff = w == 0 ? idx_off : LLVMBuildNUWAdd(c->b, idx_off, c_u64(c, w), "");
               LLVMValueRef raw_a = load_u64_at(c, ma_ptr, woff, true);
               loaded[w] = u_mask(c, u_xor(c, raw_a, c_u64(c, wm)), wm);
            }
            LLVMBuildBr(c->b, done_bb);
            c->branch_depth--;

            LLVMPositionBuilderAtEnd(c->b, done_bb);
            for (uint32_t w = 0; w < nw; w++) {
               LLVMValueRef phi = LLVMBuildPhi(c->b, c->t_i64, "");
               LLVMValueRef pv[2] = { c->c0, loaded[w] };
               LLVMBasicBlockRef pb[2] = { pre_bb, lda_bb };
               LLVMAddIncoming(phi, pv, pb, 2);
               dst->a[w] = phi;
            }
            free(loaded);
            dst->is_x = NULL;
            break;
         }

         if (!c->is_4s) {
            if (oob_zero || pow2_ok)
               emit_bail_if(c, av->is_x);
            else
               emit_bail_if(c, or_is_x(c, av->is_x, b_not(c, in_b)));
         }
         LLVMValueRef safe_idx = (c->is_4s || (oob_zero && !pow2_ok))
            ? u_sel(c, in_b, av->a[0], c->c0) : av->a[0];
         LLVMValueRef idx_off = nw > 1u ? LLVMBuildNUWMul(c->b, safe_idx, c_u64(c, nw), "") : safe_idx;

         if (!c->is_4s) {
            if (!oob_zero && inv) {
               LLVMValueRef mc_ptr = load_mem_ptr(c, c->p_mem_clean, midx);
               LLVMValueRef blk = LLVMBuildLShr(c->b, safe_idx, c_u64(c, 6u), "");
               LLVMValueRef mc_off = LLVMBuildLShr(c->b, blk, c_u64(c, 6u), "");
               LLVMValueRef mc_w = load_u64_at(c, mc_ptr, mc_off, true);
               LLVMValueRef is_clean = u_nz(c, u_and(c, mc_w,
                                                     LLVMBuildShl(c->b, c->c1,
                                                                  LLVMBuildAnd(c->b, blk, c_u64(c, 63u), ""), "")));
               LLVMBasicBlockRef chkb_bb = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "mr_b");
               LLVMBasicBlockRef lda_bb  = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "mr_a");
               build_cond_br_prof(c, is_clean, lda_bb, chkb_bb, c->md_hot_taken);
               c->branch_depth++;

               LLVMPositionBuilderAtEnd(c->b, chkb_bb);
               LLVMValueRef mb_ptr = load_mem_ptr(c, c->p_mem_b, midx);
               LLVMValueRef any_mb = c->c0;
               for (uint32_t w = 0; w < nw; w++) {
                  const uint64_t wm = core_bc_word_mask(width, w);
                  LLVMValueRef woff = w == 0 ? idx_off : LLVMBuildNUWAdd(c->b, idx_off, c_u64(c, w), "");
                  LLVMValueRef mb = load_u64_at(c, mb_ptr, woff, true);
                  mb = u_mask(c, u_xor(c, mb, c_u64(c, wm)), wm);
                  any_mb = u_or(c, any_mb, mb);
               }
               emit_bail_if(c, u_nz(c, any_mb));
               LLVMBuildBr(c->b, lda_bb);
               c->branch_depth--;
               LLVMPositionBuilderAtEnd(c->b, lda_bb);
            }
            for (uint32_t w = 0; w < nw; w++) {
               const uint64_t wm = core_bc_word_mask(width, w);
               LLVMValueRef woff = w == 0 ? idx_off : LLVMBuildNUWAdd(c->b, idx_off, c_u64(c, w), "");
               LLVMValueRef raw_a = load_u64_at(c, ma_ptr, woff, true);
               LLVMValueRef la = u_mask(c, inv ? u_xor(c, raw_a, c_u64(c, wm)) : raw_a, wm);
               dst->a[w] = (oob_zero && !pow2_ok) ? u_sel(c, in_b, la, c->c0) : la;
            }
            dst->is_x = NULL;
         }
         else {
            LLVMValueRef mb_ptr = load_mem_ptr(c, c->p_mem_b, midx);
            for (uint32_t w = 0; w < nw; w++) {
               const uint64_t wm = core_bc_word_mask(width, w);
               LLVMValueRef woff = w == 0 ? idx_off : LLVMBuildNUWAdd(c->b, idx_off, c_u64(c, w), "");
               LLVMValueRef raw_a = load_u64_at(c, ma_ptr, woff, true);
               LLVMValueRef raw_b = load_u64_at(c, mb_ptr, woff, true);
               LLVMValueRef la = u_mask(c, inv ? u_xor(c, raw_a, c_u64(c, wm)) : raw_a, wm);
               LLVMValueRef lb = u_mask(c, inv ? u_xor(c, raw_b, c_u64(c, wm)) : raw_b, wm);
               LLVMValueRef ov = oob_zero ? c->c0 : c_u64(c, wm);
               dst->a[w] = u_sel(c, in_b, la, ov);
               dst->b[w] = u_sel(c, in_b, lb, ov);
            }
            dst->is_2s = !inv && oob_zero;
         }
      }
      break;

   case CBC_MEM_WR:
      {
         const uint32_t *mp = c->u32p + in->a;
         LLVMValueRef noff      = load_slot_off(c, mp[0]);
         const uint32_t en_reg  = mp[1];
         const lv_val_t *av     = &c->regs[mp[2]];
         const lv_val_t *dv     = &c->regs[mp[3]];
         const uint32_t depth   = mp[4];
         const uint32_t cbit    = mp[5];
         const bool pow2_ok     = (in->flags & CBC_F_POW2_INBOUNDS) != 0;
         const bool c2s         = c->is_4s && (in->flags & CBC_F_COERCE_2S) != 0;

         LLVMValueRef en_t = c->c_true, en_x = NULL;
         if (en_reg != CORE_BC_NO_REG) {
            en_t = eval_def1(c, &c->regs[en_reg]);
            en_x = c->regs[en_reg].is_x;
         }
         LLVMValueRef addr_ok_raw = c->c_true;
         if (!pow2_ok) {
            LLVMValueRef hi = c->c0;
            for (uint32_t k = 1; k < av->nw; k++) hi = u_or(c, hi, av->a[k]);
            addr_ok_raw = b_and(c, b_not(c, u_nz(c, hi)), u_ult(c, av->a[0], c_u64(c, depth)));
         }
         LLVMValueRef addr_has_b = (c->is_4s && !av->is_2s) ? u_nz(c, eval_or_b(c, av)) : c->c_false;
         LLVMValueRef addr_ok = b_and(c, addr_ok_raw, b_not(c, addr_has_b));
         if (c->is_4s && c->is_vhdl && !pow2_ok) {
            LLVMValueRef trap = b_and(c, en_t, b_and(c, b_not(c, addr_has_b), b_not(c, addr_ok_raw)));
            c->any_vhdl_trap = u_or(c, c->any_vhdl_trap, bool_to_u64(c, trap));
         }

         LLVMValueRef valid = b_and(c, en_t, addr_ok);
         if (!c->is_4s) {
            LLVMValueRef ax = av->is_x ? b_and(c, en_t, av->is_x) : NULL;
            LLVMValueRef dx = dv->is_x ? b_and(c, valid, dv->is_x) : NULL;
            emit_bail_if(c, or_is_x(c, en_x, or_is_x(c, ax, dx)));
         }
         LLVMValueRef vu64 = bool_to_u64(c, valid);
         c->mw_en_mask = u_or(c, c->mw_en_mask, u_shl_lt64(c, vu64, c_u64(c, cbit)));
         store_u64_at(c, c->p_next_a, noff, vu64);
         store_u64_at(c, c->p_next_a, LLVMBuildNUWAdd(c->b, noff, c->c1, ""), av->a[0]);
         for (uint32_t w = 0; w < nw; w++) {
            const uint64_t wm = core_bc_word_mask(width, w);
            LLVMValueRef woff = LLVMBuildNUWAdd(c->b, noff, c_u64(c, 2u + w), "");
            LLVMValueRef da = u_mask(c, c2s ? u_and(c, dv->a[w], u_not(c, dv->b[w])) : dv->a[w], wm);
            store_u64_at(c, c->p_next_a, woff, da);
            if (c->is_4s)
               store_u64_at(c, c->p_next_b, woff, c2s ? c->c0 : u_mask(c, dv->b[w], wm));
         }
      }
      break;

   case CBC_COERCE_2S:
      {
         const lv_val_t *av = &c->regs[in->a];
         if (!c->is_4s) {
            if (!(in->flags & CBC_F_4S_ONLY)) emit_bail_if(c, av->is_x);
            for (uint32_t w = 0; w < nw; w++)
               dst->a[w] = u_mask(c, av->a[w], core_bc_word_mask(width, w));
            dst->is_x = (in->flags & CBC_F_4S_ONLY) ? av->is_x : NULL;
         }
         else {
            if ((in->flags & CBC_F_IEEE_WARN) && !av->is_2s)
               c->any_ieee_warn = u_or(c, c->any_ieee_warn, bool_to_u64(c, u_nz(c, eval_or_b(c, av))));
            for (uint32_t w = 0; w < nw; w++) {
               dst->a[w] = u_mask(c, u_and(c, av->a[w], u_not(c, av->b[w])),
                                  core_bc_word_mask(width, w));
               dst->b[w] = c->c0;
            }
         }
         dst->is_2s = true;
      }
      break;

   case CBC_TRI0:
   case CBC_TRI1:
      {
         const lv_val_t *av = &c->regs[in->a];
         const bool is_t1 = (in->op == CBC_TRI1);
         dst->is_x = av->is_x;
         for (uint32_t w = 0; w < nw; w++) {
            const uint64_t wm = core_bc_word_mask(width, w);
            if (!c->is_4s) dst->a[w] = u_mask(c, av->a[w], wm);
            else {
               dst->a[w] = u_mask(c, is_t1 ? u_or(c, av->a[w], av->b[w]) : av->a[w], wm);
               dst->b[w] = u_mask(c, u_and(c, av->a[w], av->b[w]), wm);
            }
         }
      }
      break;

   case CBC_NOT:
      {
         const lv_val_t *av = &c->regs[in->a];
         dst->is_x = av->is_x;
         for (uint32_t w = 0; w < nw; w++) {
            const uint64_t wm = core_bc_word_mask(width, w);
            if (!c->is_4s) dst->a[w] = u_mask(c, u_not(c, av->a[w]), wm);
            else {
               LLVMValueRef ab = u_mask(c, av->b[w], wm);
               dst->b[w] = ab;
               const bool vhdl_op = c->is_vhdl && (in->flags & CBC_F_SV_4S) == 0;
               dst->a[w] = u_mask(c, vhdl_op ? LLVMBuildXor(c->b, av->a[w], u_not(c, ab), "")
                                             : u_or(c, u_not(c, av->a[w]), ab), wm);
            }
         }
      }
      break;

   case CBC_LNOT:
   case CBC_RED_NOR:
      {
         const lv_val_t *av = &c->regs[in->a];
         dst->is_x = av->is_x;
         LLVMValueRef d1 = eval_def1(c, av), nd1 = b_not(c, d1);
         if (!c->is_4s) dst->a[0] = bool_to_u64(c, nd1);
         else {
            LLVMValueRef u = u_nz(c, eval_or_b(c, av));
            LLVMValueRef rb = b_and(c, nd1, u);
            dst->b[0] = bool_to_u64(c, rb);
            if (c->is_vhdl && (in->flags & CBC_F_SV_4S) == 0) {
               LLVMValueRef au = c->c0;
               for (uint32_t w = 0; w < av->nw; w++)
                  au = u_or(c, au, u_mask(c, u_and(c, u_not(c, av->a[w]), av->b[w]),
                                          core_bc_word_mask(av->width, w)));
               LLVMValueRef v_a = b_not(c, u_nz(c, au));
               dst->a[0] = bool_to_u64(c, LLVMBuildSelect(c->b, rb, v_a, nd1, ""));
            }
            else {
               dst->a[0] = bool_to_u64(c, nd1);
            }
         }
      }
      break;

   case CBC_RED_OR:
      {
         const lv_val_t *av = &c->regs[in->a];
         dst->is_x = av->is_x;
         LLVMValueRef d1 = eval_def1(c, av);
         if (!c->is_4s) dst->a[0] = bool_to_u64(c, d1);
         else {
            LLVMValueRef u = u_nz(c, eval_or_b(c, av));
            LLVMValueRef rb = b_and(c, b_not(c, d1), u);
            dst->b[0] = bool_to_u64(c, rb);
            if (c->is_vhdl && (in->flags & CBC_F_SV_4S) == 0) {
               LLVMValueRef au = c->c0;
               for (uint32_t w = 0; w < av->nw; w++)
                  au = u_or(c, au, u_mask(c, u_and(c, u_not(c, av->a[w]), av->b[w]),
                                          core_bc_word_mask(av->width, w)));
               LLVMValueRef v_a = b_not(c, u_nz(c, au));
               dst->a[0] = bool_to_u64(c, LLVMBuildSelect(c->b, rb, v_a, d1, ""));
            }
            else {
               dst->a[0] = bool_to_u64(c, b_or(c, d1, u));
            }
         }
      }
      break;

   case CBC_RED_AND:
   case CBC_RED_NAND:
      {
         const lv_val_t *av = &c->regs[in->a];
         dst->is_x = av->is_x;
         LLVMValueRef d0 = c->c0;
         for (uint32_t w = 0; w < av->nw; w++) {
            const uint64_t wm = core_bc_word_mask(av->width, w);
            LLVMValueRef z = c->is_4s ? u_and(c, u_not(c, av->a[w]), u_not(c, av->b[w])) : u_not(c, av->a[w]);
            d0 = u_or(c, d0, u_mask(c, z, wm));
         }
         LLVMValueRef any_d0 = u_nz(c, d0), no_d0 = b_not(c, any_d0);
         if (!c->is_4s) dst->a[0] = bool_to_u64(c, in->op == CBC_RED_AND ? no_d0 : any_d0);
         else {
            LLVMValueRef u = u_nz(c, eval_or_b(c, av));
            LLVMValueRef rb = b_and(c, no_d0, u);
            dst->b[0] = bool_to_u64(c, rb);
            if (c->is_vhdl && (in->flags & CBC_F_SV_4S) == 0) {
               LLVMValueRef au = c->c0;
               for (uint32_t w = 0; w < av->nw; w++)
                  au = u_or(c, au, u_mask(c, u_and(c, u_not(c, av->a[w]), av->b[w]),
                                          core_bc_word_mask(av->width, w)));
               LLVMValueRef v_a = b_not(c, u_nz(c, au));
               LLVMValueRef def_a = in->op == CBC_RED_AND ? no_d0 : any_d0;
               dst->a[0] = bool_to_u64(c, LLVMBuildSelect(c->b, rb, v_a, def_a, ""));
            }
            else {
               dst->a[0] = bool_to_u64(c, in->op == CBC_RED_AND ? no_d0 : b_or(c, any_d0, u));
            }
         }
      }
      break;

   case CBC_RED_XOR:
   case CBC_RED_XNOR:
      {
         const lv_val_t *av = &c->regs[in->a];
         dst->is_x = av->is_x;
         LLVMValueRef p = av->a[0];
         for (uint32_t w = 1; w < av->nw; w++) p = u_xor(c, p, av->a[w]);
         for (uint32_t sh = 32u; sh > 0; sh >>= 1)
            if (sh < av->width || av->nw > 1u)
               p = u_xor(c, p, u_lshr_lt64(c, p, c_u64(c, sh)));
         p = u_and(c, p, c->c1);
         if (in->op == CBC_RED_XNOR) p = u_xor(c, p, c->c1);
         if (!c->is_4s) dst->a[0] = p;
         else {
            LLVMValueRef u = u_nz(c, eval_or_b(c, av));
            dst->b[0] = bool_to_u64(c, u);
            if (c->is_vhdl && (in->flags & CBC_F_SV_4S) == 0) {
               LLVMValueRef au = c->c0;
               for (uint32_t w = 0; w < av->nw; w++)
                  au = u_or(c, au, u_mask(c, u_and(c, u_not(c, av->a[w]), av->b[w]),
                                          core_bc_word_mask(av->width, w)));
               LLVMValueRef v_a = bool_to_u64(c, b_not(c, u_nz(c, au)));
               dst->a[0] = u_sel(c, u, v_a, p);
            }
            else {
               dst->a[0] = u_sel(c, u, c->c1, p);
            }
         }
      }
      break;

   case CBC_NEG:
      {
         const lv_val_t *av = &c->regs[in->a];
         LLVMValueRef *z = xmalloc_array(nw, sizeof(LLVMValueRef));
         for (uint32_t w = 0; w < nw; w++) z[w] = c->c0;
         emit_sub_words(c, z, av->a, width, nw, dst->a);
         free(z);
         if (!c->is_4s) dst->is_x = av->is_x;
         else {
            LLVMValueRef u = u_nz(c, eval_or_b(c, av));
            if (in->flags & CBC_F_IEEE_WARN)
               c->any_ieee_warn = u_or(c, c->any_ieee_warn, bool_to_u64(c, u));
            for (uint32_t w = 0; w < nw; w++) {
               LLVMValueRef wm = c_u64(c, core_bc_word_mask(width, w));
               dst->a[w] = u_sel(c, u, wm, dst->a[w]);
               dst->b[w] = u_sel(c, u, wm, c->c0);
            }
         }
      }
      break;

   case CBC_ABS:
      {
         const lv_val_t *av = &c->regs[in->a];
         dst->is_2s = av->is_2s || (in->flags & CBC_F_IS_2S);
         const uint32_t mb = (width - 1u) & 63u;
         LLVMValueRef neg = u_nz(c, u_and(c, u_lshr_lt64(c, av->a[nw - 1u], c_u64(c, mb)), c->c1));
         LLVMValueRef *z = xmalloc_array(nw, sizeof(LLVMValueRef));
         LLVMValueRef *na = xmalloc_array(nw, sizeof(LLVMValueRef));
         for (uint32_t w = 0; w < nw; w++) z[w] = c->c0;
         emit_sub_words(c, z, av->a, width, nw, na);
         for (uint32_t w = 0; w < nw; w++)
            dst->a[w] = u_sel(c, neg, na[w], u_mask(c, av->a[w], core_bc_word_mask(width, w)));
         free(z);
         free(na);
         if (!c->is_4s) dst->is_x = av->is_x;
         else {
            LLVMValueRef u = u_nz(c, eval_or_b(c, av));
            if (in->flags & CBC_F_IEEE_WARN)
               c->any_ieee_warn = u_or(c, c->any_ieee_warn, bool_to_u64(c, u));
            for (uint32_t w = 0; w < nw; w++) {
               LLVMValueRef wm = c_u64(c, core_bc_word_mask(width, w));
               dst->a[w] = u_sel(c, u, wm, dst->a[w]);
               dst->b[w] = u_sel(c, u, wm, c->c0);
            }
         }
      }
      break;

   case CBC_ZEXT:
      {
         const lv_val_t *av = &c->regs[in->a];
         dst->is_x = av->is_x;
         const uint32_t cp = MIN(av->nw, nw);
         for (uint32_t w = 0; w < cp; w++) {
            const uint64_t wm = core_bc_word_mask(width, w);
            dst->a[w] = u_mask(c, av->a[w], wm);
            if (c->is_4s) dst->b[w] = u_mask(c, av->b[w], wm);
         }
         for (uint32_t w = cp; w < nw; w++) {
            dst->a[w] = c->c0;
            if (c->is_4s) dst->b[w] = c->c0;
         }
      }
      break;

   case CBC_SEXT:
      {
         const lv_val_t *av = &c->regs[in->a];
         dst->is_x = av->is_x;
         const uint32_t sw = av->width, mw = (sw - 1u) / 64u, mb = (sw - 1u) & 63u;
         LLVMValueRef fa = u_sub(c, c->c0, u_and(c, u_lshr_lt64(c, av->a[mw], c_u64(c, mb)), c->c1));
         LLVMValueRef fb = c->is_4s
            ? u_sub(c, c->c0, u_and(c, u_lshr_lt64(c, av->b[mw], c_u64(c, mb)), c->c1)) : c->c0;
         for (uint32_t w = 0; w < nw; w++) {
            const uint64_t wm = core_bc_word_mask(width, w);
            if (w < mw) {
               dst->a[w] = u_mask(c, av->a[w], wm);
               if (c->is_4s) dst->b[w] = u_mask(c, av->b[w], wm);
            }
            else if (w == mw) {
               const uint32_t rem = sw & 63u;
               const uint64_t hm = rem != 0 ? ~core_bc_mask64(rem) : 0;
               dst->a[w] = u_mask(c, u_or(c, av->a[w], u_mask(c, fa, hm)), wm);
               if (c->is_4s) dst->b[w] = u_mask(c, u_or(c, av->b[w], u_mask(c, fb, hm)), wm);
            }
            else {
               dst->a[w] = u_mask(c, fa, wm);
               if (c->is_4s) dst->b[w] = u_mask(c, fb, wm);
            }
         }
      }
      break;

   case CBC_AND:
      {
         const lv_val_t *lv = &c->regs[in->a], *rv = &c->regs[in->b];
         dst->is_2s = (lv->is_2s && rv->is_2s) || (in->flags & CBC_F_IS_2S);
         if (!c->is_4s) {
            if (lv->is_x && !rv->is_x) dst->is_x = b_and(c, lv->is_x, u_nz(c, eval_or_a(c, rv)));
            else if (!lv->is_x && rv->is_x) dst->is_x = b_and(c, rv->is_x, u_nz(c, eval_or_a(c, lv)));
            else dst->is_x = or_is_x(c, lv->is_x, rv->is_x);
         }
         for (uint32_t w = 0; w < nw; w++) {
            if (!c->is_4s || (lv->is_2s && rv->is_2s)) {
               dst->a[w] = u_and(c, lv->a[w], rv->a[w]);
               if (c->is_4s) dst->b[w] = c->c0;
            }
            else {
               LLVMValueRef rb = u_or(c, u_and(c, lv->b[w], u_or(c, rv->a[w], rv->b[w])),
                                      u_and(c, rv->b[w], u_or(c, lv->a[w], lv->b[w])));
               dst->b[w] = rb;
               dst->a[w] = (c->is_vhdl && (in->flags & CBC_F_SV_4S) == 0)
                  ? u_and(c, lv->a[w], rv->a[w])
                  : u_or(c, u_and(c, lv->a[w], rv->a[w]), rb);
            }
         }
      }
      break;

   case CBC_OR:
      {
         const lv_val_t *lv = &c->regs[in->a], *rv = &c->regs[in->b];
         dst->is_2s = (lv->is_2s && rv->is_2s) || (in->flags & CBC_F_IS_2S);
         if (!c->is_4s) {
            if (lv->is_x && !rv->is_x) {
               LLVMValueRef nr = c->c0;
               for (uint32_t w = 0; w < nw; w++) nr = u_or(c, nr, u_mask(c, u_not(c, rv->a[w]), core_bc_word_mask(width, w)));
               dst->is_x = b_and(c, lv->is_x, u_nz(c, nr));
            }
            else if (!lv->is_x && rv->is_x) {
               LLVMValueRef nl = c->c0;
               for (uint32_t w = 0; w < nw; w++) nl = u_or(c, nl, u_mask(c, u_not(c, lv->a[w]), core_bc_word_mask(width, w)));
               dst->is_x = b_and(c, rv->is_x, u_nz(c, nl));
            }
            else dst->is_x = or_is_x(c, lv->is_x, rv->is_x);
         }
         for (uint32_t w = 0; w < nw; w++) {
            if (!c->is_4s || (lv->is_2s && rv->is_2s)) {
               dst->a[w] = u_or(c, lv->a[w], rv->a[w]);
               if (c->is_4s) dst->b[w] = c->c0;
            }
            else {
               LLVMValueRef d1l = u_and(c, lv->a[w], u_not(c, lv->b[w]));
               LLVMValueRef d1r = u_and(c, rv->a[w], u_not(c, rv->b[w]));
               LLVMValueRef rb = u_or(c, u_and(c, lv->b[w], u_not(c, d1r)),
                                      u_and(c, rv->b[w], u_not(c, d1l)));
               dst->b[w] = rb;
               if (c->is_vhdl && (in->flags & CBC_F_SV_4S) == 0) {
                  LLVMValueRef has_u = u_or(c, u_and(c, u_not(c, lv->a[w]), lv->b[w]),
                                            u_and(c, u_not(c, rv->a[w]), rv->b[w]));
                  dst->a[w] = u_or(c, u_or(c, d1l, d1r), u_and(c, rb, u_not(c, has_u)));
               }
               else {
                  dst->a[w] = u_or(c, u_or(c, d1l, d1r), rb);
               }
            }
         }
      }
      break;

   case CBC_XOR:
   case CBC_XNOR:
      {
         const lv_val_t *lv = &c->regs[in->a], *rv = &c->regs[in->b];
         dst->is_2s = (lv->is_2s && rv->is_2s) || (in->flags & CBC_F_IS_2S);
         dst->is_x = or_is_x(c, lv->is_x, rv->is_x);
         for (uint32_t w = 0; w < nw; w++) {
            const uint64_t wm = core_bc_word_mask(width, w);
            LLVMValueRef x = u_xor(c, lv->a[w], rv->a[w]);
            if (in->op == CBC_XNOR) x = u_not(c, x);
            if (!c->is_4s || (lv->is_2s && rv->is_2s)) {
               dst->a[w] = u_mask(c, x, wm);
               if (c->is_4s) dst->b[w] = c->c0;
            }
            else {
               LLVMValueRef rb = u_mask(c, u_or(c, lv->b[w], rv->b[w]), wm);
               dst->b[w] = rb;
               if (c->is_vhdl && (in->flags & CBC_F_SV_4S) == 0) {
                  LLVMValueRef has_u = u_or(c, u_and(c, u_not(c, lv->a[w]), lv->b[w]),
                                            u_and(c, u_not(c, rv->a[w]), rv->b[w]));
                  dst->a[w] = u_mask(c, u_or(c, u_and(c, x, u_not(c, rb)),
                                             u_and(c, rb, u_not(c, has_u))), wm);
               }
               else {
                  dst->a[w] = u_mask(c, u_or(c, x, rb), wm);
               }
            }
         }
      }
      break;

   case CBC_ADD:
   case CBC_SUB:
   case CBC_MUL:
      {
         const lv_val_t *lv = &c->regs[in->a], *rv = &c->regs[in->b];
         if (in->op == CBC_ADD) emit_add_words(c, lv->a, rv->a, width, nw, dst->a);
         else if (in->op == CBC_SUB) emit_sub_words(c, lv->a, rv->a, width, nw, dst->a);
         else emit_mul_words(c, lv->a, rv->a, width, nw, dst->a);
         if (!c->is_4s) dst->is_x = or_is_x(c, lv->is_x, rv->is_x);
         else {
            LLVMValueRef u = u_nz(c, u_or(c, eval_or_b(c, lv), eval_or_b(c, rv)));
            if ((in->flags & CBC_F_IEEE_WARN) && (!lv->is_2s || !rv->is_2s))
               c->any_ieee_warn = u_or(c, c->any_ieee_warn, bool_to_u64(c, u));
            for (uint32_t w = 0; w < nw; w++) {
               LLVMValueRef wm = c_u64(c, core_bc_word_mask(width, w));
               dst->a[w] = u_sel(c, u, wm, dst->a[w]);
               dst->b[w] = u_sel(c, u, wm, c->c0);
            }
         }
      }
      break;

   case CBC_DIV:
   case CBC_MOD:
   case CBC_VMOD:
      {
         // Pitfall #8: sanitize divisor/dividend before udiv/sdiv/urem/srem,
         // and NEVER emit i128 div/rem (no __udivti3 symbol in code->symbols!).
         const lv_val_t *lv = &c->regs[in->a], *rv = &c->regs[in->b];
         const bool is_div = (in->op == CBC_DIV);
         const bool is_vmod = (in->op == CBC_VMOD);
         const bool is_sgn = (in->flags & CBC_F_SIGNED) != 0;
         LLVMValueRef div_zero = b_not(c, u_nz(c, eval_or_a(c, rv)));

         if (nw == 1) {
            if (!c->is_4s) {
               if (!c->two_state_reg) {
                  LLVMValueRef bail = or_is_x(c, or_is_x(c, lv->is_x, rv->is_x), div_zero);
                  if (!is_vmod && is_sgn && width == 64u) {
                     LLVMValueRef ovf = b_and(c, u_eq(c, lv->a[0], c_u64(c, (uint64_t)INT64_MIN)),
                                              u_eq(c, rv->a[0], c->call1));
                     bail = or_is_x(c, bail, ovf);
                  }
                  emit_bail_if(c, bail);
               }
               else {
                  emit_bail_if(c, or_is_x(c, lv->is_x, rv->is_x));
               }
            }
            LLVMValueRef any_u = c->is_4s ? u_nz(c, u_or(c, lv->b[0], rv->b[0])) : c->c_false;
            if (c->is_4s && (in->flags & CBC_F_IEEE_WARN) && (!lv->is_2s || !rv->is_2s))
               c->any_ieee_warn = u_or(c, c->any_ieee_warn, bool_to_u64(c, any_u));
            if (c->is_4s && c->is_vhdl && (in->flags & CBC_F_SV_4S) == 0)
               c->any_vhdl_trap = u_or(c, c->any_vhdl_trap,
                                       bool_to_u64(c, b_and(c, b_not(c, any_u), div_zero)));
            LLVMValueRef bad = b_or(c, any_u, div_zero);
            LLVMValueRef safe_r = u_sel(c, bad, c->c1, rv->a[0]);
            LLVMValueRef safe_l = u_sel(c, bad, c->c0, lv->a[0]);
            LLVMValueRef q;
            if (is_sgn) {
               LLVMValueRef ovf = c->c_false;
               if (width == 64u) {
                  ovf = b_and(c, u_eq(c, safe_l, c_u64(c, (uint64_t)INT64_MIN)),
                              u_eq(c, safe_r, c->call1));
                  safe_r = u_sel(c, ovf, c->c1, safe_r);
               }
               LLVMValueRef sl = u_sext_from(c, safe_l, width);
               LLVMValueRef sr = u_sext_from(c, safe_r, width);
               q = is_div ? LLVMBuildSDiv(c->b, sl, sr, "") : LLVMBuildSRem(c->b, sl, sr, "");
               if (is_vmod) {
                  LLVMValueRef rem_nz = u_nz(c, q);
                  LLVMValueRef sl_neg = LLVMBuildICmp(c->b, LLVMIntSLT, sl, c->c0, "");
                  LLVMValueRef sr_neg = LLVMBuildICmp(c->b, LLVMIntSLT, sr, c->c0, "");
                  LLVMValueRef adj = b_and(c, rem_nz, LLVMBuildXor(c->b, sl_neg, sr_neg, ""));
                  q = u_sel(c, adj, u_add(c, q, sr), q);
               }
               q = u_mask(c, q, core_bc_word_mask(width, 0));
               if (width == 64u)
                  q = u_sel(c, ovf, is_div ? c_u64(c, (uint64_t)INT64_MIN) : c->c0, q);
            }
            else {
               q = is_div ? LLVMBuildUDiv(c->b, safe_l, safe_r, "")
                          : LLVMBuildURem(c->b, safe_l, safe_r, "");
               q = u_mask(c, q, core_bc_word_mask(width, 0));
            }
            LLVMValueRef bv = c->two_state_reg ? c->c0 : c_u64(c, core_bc_word_mask(width, 0));
            dst->a[0] = u_sel(c, bad, bv, q);
            if (c->is_4s) dst->b[0] = u_sel(c, bad, bv, c->c0);
            break;
         }

         // Multi-word restoring binary long-division loop (zero libcalls!)
         if (!c->is_4s) {
            if (c->two_state_reg)
               emit_bail_if(c, or_is_x(c, lv->is_x, rv->is_x));
            else
               emit_bail_if(c, or_is_x(c, or_is_x(c, lv->is_x, rv->is_x), div_zero));
         }
         LLVMValueRef any_u = c->is_4s ? u_nz(c, u_or(c, eval_or_b(c, lv), eval_or_b(c, rv))) : c->c_false;
         if (c->is_4s && (in->flags & CBC_F_IEEE_WARN) && (!lv->is_2s || !rv->is_2s))
            c->any_ieee_warn = u_or(c, c->any_ieee_warn, bool_to_u64(c, any_u));
         if (c->is_4s && c->is_vhdl && (in->flags & CBC_F_SV_4S) == 0)
            c->any_vhdl_trap = u_or(c, c->any_vhdl_trap,
                                    bool_to_u64(c, b_and(c, b_not(c, any_u), div_zero)));
         LLVMValueRef bad = b_or(c, any_u, div_zero);

         LLVMValueRef *zeros = xmalloc_array(nw, sizeof(LLVMValueRef));
         LLVMValueRef *num_a = xmalloc_array(nw, sizeof(LLVMValueRef));
         LLVMValueRef *den_a = xmalloc_array(nw, sizeof(LLVMValueRef));
         for (uint32_t i = 0; i < nw; i++) zeros[i] = c->c0;
         LLVMValueRef neg_l = c->c_false, neg_r = c->c_false;
         if (is_sgn) {
            const uint32_t mb = (width - 1u) & 63u;
            neg_l = u_nz(c, u_and(c, u_lshr_lt64(c, lv->a[nw - 1u], c_u64(c, mb)), c->c1));
            neg_r = u_nz(c, u_and(c, u_lshr_lt64(c, rv->a[nw - 1u], c_u64(c, mb)), c->c1));
            LLVMValueRef *nl = xmalloc_array(nw, sizeof(LLVMValueRef));
            LLVMValueRef *nr = xmalloc_array(nw, sizeof(LLVMValueRef));
            emit_sub_words(c, zeros, lv->a, width, nw, nl);
            emit_sub_words(c, zeros, rv->a, width, nw, nr);
            for (uint32_t i = 0; i < nw; i++) {
               num_a[i] = u_sel(c, neg_l, nl[i], lv->a[i]);
               den_a[i] = u_sel(c, neg_r, nr[i], rv->a[i]);
            }
            free(nl); free(nr);
         }
         else {
            for (uint32_t i = 0; i < nw; i++) { num_a[i] = lv->a[i]; den_a[i] = rv->a[i]; }
         }

         LLVMBasicBlockRef pre_bb  = LLVMGetInsertBlock(c->b);
         LLVMBasicBlockRef loop_bb = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "div_l");
         LLVMBasicBlockRef done_bb = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "div_d");
         LLVMBuildCondBr(c->b, bad, done_bb, loop_bb);

         c->branch_depth++;
         LLVMPositionBuilderAtEnd(c->b, loop_bb);
         LLVMValueRef bi = LLVMBuildPhi(c->b, c->t_i64, "bi");
         LLVMValueRef *qp = xmalloc_array(nw, sizeof(LLVMValueRef));
         LLVMValueRef *rp = xmalloc_array(nw, sizeof(LLVMValueRef));
         for (uint32_t i = 0; i < nw; i++) {
            qp[i] = LLVMBuildPhi(c->b, c->t_i64, "q");
            rp[i] = LLVMBuildPhi(c->b, c->t_i64, "r");
         }
         LLVMValueRef bw = LLVMBuildLShr(c->b, bi, c_u64(c, 6u), "");
         LLVMValueRef bb = LLVMBuildAnd(c->b, bi, c_u64(c, 63u), "");
         LLVMValueRef nword = c->c0;
         for (uint32_t i = 0; i < nw; i++)
            nword = u_sel(c, u_eq(c, bw, c_u64(c, i)), num_a[i], nword);
         LLVMValueRef nbit = u_and(c, u_lshr_lt64(c, nword, bb), c->c1);

         LLVMValueRef *rcur = xmalloc_array(nw, sizeof(LLVMValueRef));
         LLVMValueRef carry = nbit;
         for (uint32_t i = 0; i < nw; i++) {
            LLVMValueRef nxt = u_lshr_lt64(c, rp[i], c_u64(c, 63u));
            rcur[i] = u_mask(c, u_or(c, u_shl_lt64(c, rp[i], c->c1), carry), core_bc_word_mask(width, i));
            carry = nxt;
         }
         LLVMValueRef ge = emit_cmp_words(c, CBC_GE, rcur, den_a, width, nw, false);
         LLVMValueRef *rsub = xmalloc_array(nw, sizeof(LLVMValueRef));
         emit_sub_words(c, rcur, den_a, width, nw, rsub);
         LLVMValueRef qbit = u_shl_lt64(c, c->c1, bb);

         LLVMValueRef *qn = xmalloc_array(nw, sizeof(LLVMValueRef));
         LLVMValueRef *rn = xmalloc_array(nw, sizeof(LLVMValueRef));
         for (uint32_t i = 0; i < nw; i++) {
            rn[i] = u_sel(c, ge, rsub[i], rcur[i]);
            qn[i] = u_sel(c, b_and(c, ge, u_eq(c, bw, c_u64(c, i))), u_or(c, qp[i], qbit), qp[i]);
         }
         LLVMValueRef cont = u_nz(c, bi);
         LLVMValueRef nbi = LLVMBuildSub(c->b, bi, c->c1, "");
         LLVMBuildCondBr(c->b, cont, loop_bb, done_bb);

         LLVMValueRef bi_v[2] = { c_u64(c, width - 1u), nbi };
         LLVMBasicBlockRef bi_b[2] = { pre_bb, loop_bb };
         LLVMAddIncoming(bi, bi_v, bi_b, 2);
         for (uint32_t i = 0; i < nw; i++) {
            LLVMValueRef qv[2] = { c->c0, qn[i] };
            LLVMValueRef rv_a[2] = { c->c0, rn[i] };
            LLVMAddIncoming(qp[i], qv, bi_b, 2);
            LLVMAddIncoming(rp[i], rv_a, bi_b, 2);
         }
         c->branch_depth--;

         LLVMPositionBuilderAtEnd(c->b, done_bb);
         LLVMValueRef *raw = xmalloc_array(nw, sizeof(LLVMValueRef));
         for (uint32_t i = 0; i < nw; i++) {
            LLVMValueRef phi = LLVMBuildPhi(c->b, c->t_i64, "");
            LLVMValueRef pv[2] = { c->c0, is_div ? qn[i] : rn[i] };
            LLVMBasicBlockRef pb[2] = { pre_bb, loop_bb };
            LLVMAddIncoming(phi, pv, pb, 2);
            raw[i] = phi;
         }
         if (is_sgn) {
            LLVMValueRef neg_res = is_div ? LLVMBuildXor(c->b, neg_l, neg_r, "") : neg_l;
            LLVMValueRef *neg = xmalloc_array(nw, sizeof(LLVMValueRef));
            emit_sub_words(c, zeros, raw, width, nw, neg);
            for (uint32_t i = 0; i < nw; i++) raw[i] = u_sel(c, neg_res, neg[i], raw[i]);
            free(neg);
            if (is_vmod) {
               LLVMValueRef ror = c->c0;
               for (uint32_t i = 0; i < nw; i++) ror = u_or(c, ror, raw[i]);
               LLVMValueRef adj = b_and(c, u_nz(c, ror), LLVMBuildXor(c->b, neg_l, neg_r, ""));
               LLVMValueRef *radd = xmalloc_array(nw, sizeof(LLVMValueRef));
               emit_add_words(c, raw, rv->a, width, nw, radd);
               for (uint32_t i = 0; i < nw; i++) raw[i] = u_sel(c, adj, radd[i], raw[i]);
               free(radd);
            }
         }
         for (uint32_t i = 0; i < nw; i++) {
            LLVMValueRef bv = c->two_state_reg ? c->c0 : c_u64(c, core_bc_word_mask(width, i));
            dst->a[i] = u_sel(c, bad, bv, raw[i]);
            if (c->is_4s) dst->b[i] = u_sel(c, bad, bv, c->c0);
         }
         free(zeros); free(num_a); free(den_a); free(qp); free(rp);
         free(rcur); free(rsub); free(qn); free(rn); free(raw);
      }
      break;

   case CBC_ROL:
   case CBC_ROR:
      {
         const lv_val_t *lv = &c->regs[in->a], *rv = &c->regs[in->b];
         const bool is_left = (in->op == CBC_ROL);
         const bool b_sgn = (in->flags & CBC_F_SIGNED) != 0;
         if (!c->is_4s) dst->is_x = or_is_x(c, lv->is_x, rv->is_x);
         if (width <= 1u) {
            for (uint32_t w = 0; w < nw; w++) {
               const uint64_t wm = core_bc_word_mask(width, w);
               dst->a[w] = u_mask(c, lv->a[w], wm);
               if (c->is_4s) dst->b[w] = u_mask(c, lv->b[w], wm);
            }
         }
         else {
            LLVMValueRef k = emit_rot_amount(c, rv, b_sgn, width, is_left);
            LLVMValueRef k_nz = u_nz(c, k);
            LLVMValueRef wk = u_sub(c, c_u64(c, (uint64_t)width), k);
            LLVMValueRef *lo = xmalloc_array(nw, sizeof(LLVMValueRef));
            LLVMValueRef *hi = xmalloc_array(nw, sizeof(LLVMValueRef));
            emit_shift_plane(c, lv->a, width, nw, k, c->c_false, 0, c->c0, lo);
            emit_shift_plane(c, lv->a, width, nw, wk, c->c_false, 1, c->c0, hi);
            for (uint32_t w = 0; w < nw; w++) {
               const uint64_t wm = core_bc_word_mask(width, w);
               dst->a[w] = u_sel(c, k_nz, u_mask(c, u_or(c, lo[w], hi[w]), wm),
                                 u_mask(c, lv->a[w], wm));
            }
            if (c->is_4s) {
               emit_shift_plane(c, lv->b, width, nw, k, c->c_false, 0, c->c0, lo);
               emit_shift_plane(c, lv->b, width, nw, wk, c->c_false, 1, c->c0, hi);
               for (uint32_t w = 0; w < nw; w++) {
                  const uint64_t wm = core_bc_word_mask(width, w);
                  dst->b[w] = u_sel(c, k_nz, u_mask(c, u_or(c, lo[w], hi[w]), wm),
                                    u_mask(c, lv->b[w], wm));
               }
            }
            free(lo);
            free(hi);
         }
         if (c->is_4s) {
            LLVMValueRef ru = u_nz(c, eval_or_b(c, rv));
            for (uint32_t w = 0; w < nw; w++) {
               LLVMValueRef wm = c_u64(c, core_bc_word_mask(width, w));
               dst->a[w] = u_sel(c, ru, wm, dst->a[w]);
               dst->b[w] = u_sel(c, ru, wm, dst->b[w]);
            }
         }
      }
      break;

   case CBC_SHIFT_C:
      {
         const lv_val_t *lv = &c->regs[in->a];
         const int dir = in->subkind;
         const uint32_t mb = (width - 1u) & 63u;
         LLVMValueRef fa = (dir == 2)
            ? u_sub(c, c->c0, u_and(c, u_lshr_lt64(c, lv->a[nw - 1u], c_u64(c, mb)), c->c1)) : c->c0;
         emit_const_shift_plane(c, lv->a, width, nw, in->b, in->c != 0, dir, fa, dst->a);
         if (!c->is_4s) dst->is_x = lv->is_x;
         else {
            LLVMValueRef fb = (dir == 2)
               ? u_sub(c, c->c0, u_and(c, u_lshr_lt64(c, lv->b[nw - 1u], c_u64(c, mb)), c->c1)) : c->c0;
            emit_const_shift_plane(c, lv->b, width, nw, in->b, in->c != 0, dir, fb, dst->b);
         }
      }
      break;

   case CBC_SHL:
   case CBC_SHR:
   case CBC_ASHR:
      {
         const lv_val_t *lv = &c->regs[in->a], *rv = &c->regs[in->b];
         const int dir = in->op == CBC_SHL ? 0 : (in->op == CBC_SHR ? 1 : 2);
         LLVMValueRef hi = c->c0;
         for (uint32_t i = 1; i < rv->nw; i++) hi = u_or(c, hi, rv->a[i]);
         LLVMValueRef sh_hi = u_nz(c, hi);
         const uint32_t mb = (width - 1u) & 63u;
         LLVMValueRef fa = (dir == 2)
            ? u_sub(c, c->c0, u_and(c, u_lshr_lt64(c, lv->a[nw - 1u], c_u64(c, mb)), c->c1)) : c->c0;
         emit_shift_plane(c, lv->a, width, nw, rv->a[0], sh_hi, dir, fa, dst->a);
         if (!c->is_4s) dst->is_x = or_is_x(c, lv->is_x, rv->is_x);
         else {
            LLVMValueRef fb = (dir == 2)
               ? u_sub(c, c->c0, u_and(c, u_lshr_lt64(c, lv->b[nw - 1u], c_u64(c, mb)), c->c1)) : c->c0;
            emit_shift_plane(c, lv->b, width, nw, rv->a[0], sh_hi, dir, fb, dst->b);
            LLVMValueRef ru = u_nz(c, eval_or_b(c, rv));
            for (uint32_t w = 0; w < nw; w++) {
               LLVMValueRef wm = c_u64(c, core_bc_word_mask(width, w));
               dst->a[w] = u_sel(c, ru, wm, dst->a[w]);
               dst->b[w] = u_sel(c, ru, wm, dst->b[w]);
            }
         }
      }
      break;

   case CBC_EQ:
   case CBC_NEQ:
      {
         const lv_val_t *lv = &c->regs[in->a], *rv = &c->regs[in->b];
         if (!c->is_4s) {
            LLVMValueRef d = c->c0;
            for (uint32_t w = 0; w < lv->nw; w++) d = u_or(c, d, u_xor(c, lv->a[w], rv->a[w]));
            LLVMValueRef neq = u_nz(c, d);
            dst->a[0] = bool_to_u64(c, in->op == CBC_EQ ? b_not(c, neq) : neq);
            dst->is_x = or_is_x(c, lv->is_x, rv->is_x);
         }
         else {
            LLVMValueRef unk = c->c0, kd = c->c0;
            for (uint32_t w = 0; w < lv->nw; w++) {
               LLVMValueRef uw = u_or(c, lv->b[w], rv->b[w]);
               unk = u_or(c, unk, uw);
               kd = u_or(c, kd, u_and(c, u_xor(c, lv->a[w], rv->a[w]), u_not(c, uw)));
            }
            LLVMValueRef hd = u_nz(c, kd), hu = u_nz(c, unk), nd = b_not(c, hd);
            if ((in->flags & CBC_F_IEEE_WARN) && (!lv->is_2s || !rv->is_2s))
               c->any_ieee_warn = u_or(c, c->any_ieee_warn, bool_to_u64(c, hu));
            dst->a[0] = bool_to_u64(c, in->op == CBC_EQ ? nd : b_or(c, hd, hu));
            dst->b[0] = bool_to_u64(c, b_and(c, nd, hu));
         }
      }
      break;

   case CBC_CEQ:
   case CBC_CNEQ:
      {
         const lv_val_t *lv = &c->regs[in->a], *rv = &c->regs[in->b];
         if (!c->is_4s) {
            const bool l_cx = (in->extra & 1u) != 0, r_cx = (in->extra & 2u) != 0;
            if ((l_cx && (in->flags & CBC_F_RHS_2S)) || (r_cx && (in->flags & CBC_F_LHS_2S))) {
               dst->a[0] = (in->op == CBC_CEQ) ? c->c0 : c->c1;
               dst->is_x = NULL;
               dst->is_2s = true;
               break;
            }
            if (l_cx != r_cx) {
               dst->a[0] = (in->op == CBC_CEQ) ? c->c0 : c->c1;
               dst->is_x = l_cx ? rv->is_x : lv->is_x;
               dst->is_2s = true;
               break;
            }
            LLVMValueRef d = c->c0;
            for (uint32_t w = 0; w < lv->nw; w++) d = u_or(c, d, u_xor(c, lv->a[w], rv->a[w]));
            LLVMValueRef neq = u_nz(c, d);
            dst->a[0] = bool_to_u64(c, in->op == CBC_CEQ ? b_not(c, neq) : neq);
            dst->is_x = or_is_x(c, lv->is_x, rv->is_x);
         }
         else {
            LLVMValueRef d = c->c0;
            for (uint32_t w = 0; w < lv->nw; w++) {
               d = u_or(c, d, u_xor(c, lv->a[w], rv->a[w]));
               d = u_or(c, d, u_xor(c, lv->b[w], rv->b[w]));
            }
            LLVMValueRef neq = u_nz(c, d);
            dst->a[0] = bool_to_u64(c, in->op == CBC_CEQ ? b_not(c, neq) : neq);
            dst->b[0] = c->c0;
         }
         dst->is_2s = true;
      }
      break;

   case CBC_LT:
   case CBC_LE:
   case CBC_GT:
   case CBC_GE:
      {
         const lv_val_t *lv = &c->regs[in->a], *rv = &c->regs[in->b];
         LLVMValueRef cmp = emit_cmp_words(c, (core_bc_op_t)in->op, lv->a, rv->a,
                                           lv->width, lv->nw, (in->flags & CBC_F_SIGNED) != 0);
         if (!c->is_4s) {
            dst->a[0] = bool_to_u64(c, cmp);
            dst->is_x = or_is_x(c, lv->is_x, rv->is_x);
         }
         else {
            LLVMValueRef u = u_nz(c, u_or(c, eval_or_b(c, lv), eval_or_b(c, rv)));
            if ((in->flags & CBC_F_IEEE_WARN) && (!lv->is_2s || !rv->is_2s))
               c->any_ieee_warn = u_or(c, c->any_ieee_warn, bool_to_u64(c, u));
            dst->a[0] = bool_to_u64(c, b_or(c, u, cmp));
            dst->b[0] = bool_to_u64(c, u);
         }
      }
      break;

   case CBC_LAND:
   case CBC_LOR:
      {
         const lv_val_t *lv = &c->regs[in->a], *rv = &c->regs[in->b];
         if (!c->is_4s) {
            LLVMValueRef lt = u_nz(c, eval_or_a(c, lv)), rt = u_nz(c, eval_or_a(c, rv));
            dst->a[0] = bool_to_u64(c, in->op == CBC_LAND ? b_and(c, lt, rt) : b_or(c, lt, rt));
            dst->is_x = or_is_x(c, lv->is_x, rv->is_x);
         }
         else {
            LLVMValueRef d1l = eval_def1(c, lv), d1r = eval_def1(c, rv);
            LLVMValueRef d0l = eval_def0(c, lv), d0r = eval_def0(c, rv);
            LLVMValueRef is_t = in->op == CBC_LAND ? b_and(c, d1l, d1r) : b_or(c, d1l, d1r);
            LLVMValueRef is_f = in->op == CBC_LAND ? b_or(c, d0l, d0r) : b_and(c, d0l, d0r);
            dst->a[0] = bool_to_u64(c, b_not(c, is_f));
            dst->b[0] = bool_to_u64(c, b_not(c, b_or(c, is_t, is_f)));
         }
      }
      break;

   case CBC_MUX_IF:
      {
         const lv_val_t *cv = &c->regs[in->a], *tv = &c->regs[in->b], *fv = &c->regs[in->c];
         LLVMValueRef cond = eval_def1(c, cv);
         dst->is_2s = (tv->is_2s && fv->is_2s) || (in->flags & CBC_F_IS_2S);
         for (uint32_t w = 0; w < nw; w++) {
            dst->a[w] = u_sel(c, cond, tv->a[w], fv->a[w]);
            if (c->is_4s) dst->b[w] = dst->is_2s ? c->c0 : u_sel(c, cond, tv->b[w], fv->b[w]);
         }
         if (!c->is_4s) {
            LLVMValueRef ax = NULL;
            if (tv->is_x || fv->is_x)
               ax = LLVMBuildSelect(c->b, cond, tv->is_x ? tv->is_x : c->c_false,
                                    fv->is_x ? fv->is_x : c->c_false, "");
            dst->is_x = or_is_x(c, cv->is_x, ax);
         }
      }
      break;

   case CBC_TERNARY:
      {
         const lv_val_t *cv = &c->regs[in->a], *tv = &c->regs[in->b], *fv = &c->regs[in->c];
         if (!c->is_4s) {
            LLVMValueRef cond = u_nz(c, eval_or_a(c, cv));
            for (uint32_t w = 0; w < nw; w++) dst->a[w] = u_sel(c, cond, tv->a[w], fv->a[w]);
            LLVMValueRef ax = NULL;
            if (tv->is_x || fv->is_x)
               ax = LLVMBuildSelect(c->b, cond, tv->is_x ? tv->is_x : c->c_false,
                                    fv->is_x ? fv->is_x : c->c_false, "");
            dst->is_x = or_is_x(c, cv->is_x, ax);
         }
         else if (cv->is_2s) {
            LLVMValueRef cond = u_nz(c, eval_or_a(c, cv));
            dst->is_2s = (tv->is_2s && fv->is_2s) || (in->flags & CBC_F_IS_2S);
            for (uint32_t w = 0; w < nw; w++) {
               dst->a[w] = u_sel(c, cond, tv->a[w], fv->a[w]);
               dst->b[w] = dst->is_2s ? c->c0 : u_sel(c, cond, tv->b[w], fv->b[w]);
            }
         }
         else {
            LLVMValueRef is_t = eval_def1(c, cv), is_f = eval_def0(c, cv);
            for (uint32_t w = 0; w < nw; w++) {
               LLVMValueRef mb = u_or(c, u_or(c, tv->b[w], fv->b[w]), u_xor(c, tv->a[w], fv->a[w]));
               LLVMValueRef ma = u_or(c, tv->a[w], mb);
               dst->a[w] = u_sel(c, is_t, tv->a[w], u_sel(c, is_f, fv->a[w], ma));
               dst->b[w] = u_sel(c, is_t, tv->b[w], u_sel(c, is_f, fv->b[w], mb));
            }
         }
      }
      break;

   case CBC_CASE_MATCH:
      {
         const lv_val_t *sv = &c->regs[in->a];
         const uint8_t ck = in->subkind;
         if (!c->is_4s && (in->flags & CBC_F_PAT_CONST)) {
            const uint64_t *pa = c->u64p + in->b, *pb = pa + sv->nw;
            LLVMValueRef diff = c->c0;
            bool imp = false;
            for (uint32_t w = 0; w < sv->nw; w++) {
               uint64_t cm = core_bc_word_mask(sv->width, w);
               if (ck == CORE_CK_NORMAL) { if (pb[w] != 0) { imp = true; break; } }
               else if (ck == CORE_CK_Z) {
                  if ((pa[w] & pb[w]) != 0) { imp = true; break; }
                  cm &= ~(~pa[w] & pb[w]);
               }
               else cm &= ~pb[w];
               if (cm != 0)
                  diff = u_or(c, diff, u_and(c, u_xor(c, sv->a[w], c_u64(c, pa[w] & cm)), c_u64(c, cm)));
            }
            dst->a[0] = imp ? c->c0 : bool_to_u64(c, b_not(c, u_nz(c, diff)));
            dst->is_x = sv->is_x;
         }
         else if (!c->is_4s) {
            const lv_val_t *pv = &c->regs[in->b];
            LLVMValueRef diff = c->c0;
            for (uint32_t w = 0; w < sv->nw; w++) diff = u_or(c, diff, u_xor(c, sv->a[w], pv->a[w]));
            dst->a[0] = bool_to_u64(c, b_not(c, u_nz(c, diff)));
            dst->is_x = or_is_x(c, sv->is_x, pv->is_x);
         }
         else {
            LLVMValueRef diff = c->c0;
            for (uint32_t w = 0; w < sv->nw; w++) {
               LLVMValueRef pa, pb;
               if (in->flags & CBC_F_PAT_CONST) {
                  pa = c_u64(c, c->u64p[in->b + w]);
                  pb = c_u64(c, c->u64p[in->b + sv->nw + w]);
               }
               else {
                  pa = c->regs[in->b].a[w];
                  pb = c->regs[in->b].b[w];
               }
               const uint64_t wm = core_bc_word_mask(sv->width, w);
               if (ck == CORE_CK_NORMAL) {
                  diff = u_or(c, diff, u_xor(c, sv->a[w], pa));
                  diff = u_or(c, diff, u_xor(c, sv->b[w], pb));
               }
               else if (ck == CORE_CK_Z) {
                  LLVMValueRef zs = u_and(c, u_not(c, sv->a[w]), sv->b[w]);
                  LLVMValueRef zp = u_and(c, u_not(c, pa), pb);
                  LLVMValueRef cmp = u_mask(c, u_not(c, u_or(c, zs, zp)), wm);
                  diff = u_or(c, diff, u_and(c, u_or(c, u_xor(c, sv->a[w], pa), u_xor(c, sv->b[w], pb)), cmp));
               }
               else {
                  LLVMValueRef cmp = u_mask(c, u_not(c, u_or(c, sv->b[w], pb)), wm);
                  diff = u_or(c, diff, u_and(c, u_xor(c, sv->a[w], pa), cmp));
               }
            }
            dst->a[0] = bool_to_u64(c, b_not(c, u_nz(c, diff)));
            dst->b[0] = c->c0;
         }
         dst->is_2s = true;
      }
      break;

   case CBC_CASE_SEL:
      {
         const uint32_t *args = c->u32p + in->a;
         const uint32_t narms = in->b;
         const lv_val_t *dv = &c->regs[args[0]];
         for (uint32_t w = 0; w < nw; w++) {
            dst->a[w] = dv->a[w];
            if (c->is_4s) dst->b[w] = dv->b[w];
         }
         dst->is_x = dv->is_x;
         for (int a = (int)narms - 1; a >= 0; a--) {
            const lv_val_t *pr = &c->regs[args[1u + 2u * a]];
            const lv_val_t *va = &c->regs[args[2u + 2u * a]];
            LLVMValueRef pt = eval_def1(c, pr);
            for (uint32_t w = 0; w < nw; w++) {
               dst->a[w] = u_sel(c, pt, va->a[w], dst->a[w]);
               if (c->is_4s) dst->b[w] = u_sel(c, pt, va->b[w], dst->b[w]);
            }
            if (!c->is_4s) {
               LLVMValueRef ax = dst->is_x;
               if (va->is_x || dst->is_x)
                  ax = LLVMBuildSelect(c->b, pt, va->is_x ? va->is_x : c->c_false,
                                       dst->is_x ? dst->is_x : c->c_false, "");
               dst->is_x = or_is_x(c, pr->is_x, ax);
            }
         }
      }
      break;

   case CBC_CASE_ARM_PREDS:
      {
         const uint32_t *args = c->u32p + in->a;
         LLVMValueRef idx = c_u64(c, in->b);
         LLVMValueRef ix = NULL;
         for (int a = (int)in->b - 1; a >= 0; a--) {
            const lv_val_t *pr = &c->regs[args[a]];
            idx = u_sel(c, eval_def1(c, pr), c_u64(c, (uint64_t)a), idx);
            if (!c->is_4s) ix = or_is_x(c, ix, pr->is_x);
         }
         dst->a[0] = idx;
         if (c->is_4s) dst->b[0] = c->c0;
         dst->is_x = ix;
         dst->is_2s = true;
      }
      break;

   case CBC_CASE_ARM_PAT:
      {
         const lv_val_t *sv = &c->regs[in->a];
         const uint32_t *meta = c->u32p + in->c;
         const uint32_t sel_w = meta[0], narms = meta[1], rom_sz = meta[2];
         const uint8_t ck = in->extra;
         const bool any_pb = (in->flags & CBC_F_ANY_PAT_B) != 0;
         const uint64_t *masks = c->u64p + in->b;
         const uint64_t *vals  = masks + narms;
         const uint64_t *pa    = vals + narms;
         const uint64_t *pb    = pa + narms;
         const uint64_t *rom   = pb + narms;
         const uint64_t wm = core_bc_word_mask(sel_w, 0);

         if (in->subkind == CORE_BC_ARM_PAT_ROM && sel_w <= 10u) {
            lv_tbl_t tr = emit_const_table(c, rom, rom_sz);
            LLVMValueRef sel_off = u_mask(c, sv->a[0], wm);
            if (!c->is_4s || sv->is_2s) {
               dst->a[0] = tbl_load(c, tr, sel_off);
               dst->is_x = sv->is_x;
            }
            else if (ck == CORE_CK_NORMAL && !any_pb) {
               dst->a[0] = u_sel(c, b_not(c, u_nz(c, sv->b[0])),
                                 tbl_load(c, tr, sel_off), c_u64(c, narms));
            }
            else {
               // Pitfall #5: Cold branch profile on 4s slow loop!
               LLVMBasicBlockRef fast_bb = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "ca_f");
               LLVMBasicBlockRef slow_bb = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "ca_s");
               LLVMBasicBlockRef join_bb = LLVMAppendBasicBlockInContext(c->ctx, c->fn, "ca_j");
               build_cond_br_prof(c, u_nz(c, sv->b[0]), slow_bb, fast_bb, c->md_cold_taken);
               c->branch_depth++;
               LLVMPositionBuilderAtEnd(c->b, fast_bb);
               LLVMValueRef fv = tbl_load(c, tr, sel_off);
               LLVMBuildBr(c->b, join_bb);
               LLVMPositionBuilderAtEnd(c->b, slow_bb);
               LLVMValueRef slow_r = emit_pat_match_loop_4s(c, sv->a[0], sv->b[0], sel_w, ck, pa, pb, narms);
               LLVMBasicBlockRef slow_end = LLVMGetInsertBlock(c->b);
               LLVMBuildBr(c->b, join_bb);
               c->branch_depth--;
               LLVMPositionBuilderAtEnd(c->b, join_bb);
               LLVMValueRef phi = LLVMBuildPhi(c->b, c->t_i64, "");
               LLVMValueRef pv[2] = { fv, slow_r };
               LLVMBasicBlockRef pb_a[2] = { fast_bb, slow_end };
               LLVMAddIncoming(phi, pv, pb_a, 2);
               dst->a[0] = phi;
            }
         }
         else {
            if (!c->is_4s || sv->is_2s) {
               dst->a[0] = emit_pat_match_loop_2s(c, sv->a[0], masks, vals, narms);
               dst->is_x = sv->is_x;
            }
            else {
               dst->a[0] = emit_pat_match_loop_4s(c, sv->a[0], sv->b[0], sel_w, ck, pa, pb, narms);
            }
         }
         if (c->is_4s) dst->b[0] = c->c0;
         dst->is_2s = true;
      }
      break;

   case CBC_CONST_LUT:
      {
         const lv_val_t *iv = &c->regs[in->a];
         const uint32_t *meta = c->u32p + in->b;
         const uint32_t nent = meta[0];
         const uint64_t *ta_b = c->u64p + meta[1];
         const bool l2s = (in->flags & CBC_F_IS_2S) != 0;
         const uint64_t *tb_b = l2s ? NULL : (c->u64p + meta[2]);
         LLVMValueRef any_b = c->c0;
         for (uint32_t w = 0; w < nw; w++) {
            lv_tbl_t ta = emit_const_table(c, ta_b + (size_t)w * nent, nent);
            dst->a[w] = tbl_load(c, ta, iv->a[0]);
            if (l2s) {
               if (c->is_4s) dst->b[w] = c->c0;
            }
            else {
               lv_tbl_t tb = emit_const_table(c, tb_b + (size_t)w * nent, nent);
               LLVMValueRef bv = tbl_load(c, tb, iv->a[0]);
               if (c->is_4s) dst->b[w] = bv;
               else any_b = u_or(c, any_b, bv);
            }
         }
         dst->is_2s = l2s;
         if (!c->is_4s) dst->is_x = or_is_x(c, iv->is_x, is_c_zero(c, any_b) ? NULL : u_nz(c, any_b));
      }
      break;

   case CBC_EXTRACT:
      {
         const lv_val_t *sv = &c->regs[in->a];
         const uint32_t lo = in->b;
         const bool oob = (lo + width > sv->width);
         dst->is_x = (!c->is_4s && !c->two_state_reg && oob) ? c->c_true : sv->is_x;
         for (uint32_t w = 0; w < nw; w++) {
            const uint32_t sb = lo + w * 64u, sw = sb / 64u, bo = sb & 63u;
            const uint64_t wm = core_bc_word_mask(width, w);
            LLVMValueRef va = c->c0, vb = c->c0;
            if (sw < sv->nw) {
               va = bo == 0 ? sv->a[sw] : u_lshr_lt64(c, sv->a[sw], c_u64(c, bo));
               if (c->is_4s) vb = bo == 0 ? sv->b[sw] : u_lshr_lt64(c, sv->b[sw], c_u64(c, bo));
               if (bo != 0 && sw + 1u < sv->nw) {
                  va = u_or(c, va, u_shl_lt64(c, sv->a[sw + 1u], c_u64(c, 64u - bo)));
                  if (c->is_4s) vb = u_or(c, vb, u_shl_lt64(c, sv->b[sw + 1u], c_u64(c, 64u - bo)));
               }
            }
            if (c->is_4s && !c->two_state_reg && sb + 64u > sv->width) {
               uint64_t om = sb < sv->width ? (wm & ~core_bc_mask64(sv->width - sb)) : wm;
               if (om != 0) {
                  va = u_or(c, va, c_u64(c, om));
                  vb = u_or(c, vb, c_u64(c, om));
               }
            }
            dst->a[w] = u_mask(c, va, wm);
            if (c->is_4s) dst->b[w] = u_mask(c, vb, wm);
         }
      }
      break;

   case CBC_DYN_EXTRACT:
      {
         const lv_val_t *sv = &c->regs[in->a], *iv = &c->regs[in->b];
         const bool oob_zero = c->two_state_reg || (in->flags & CBC_F_OOB_ZERO) != 0;
         const bool nonneg   = (in->flags & CBC_F_IDX_NONNEG) != 0;
         const bool full_ok_s = (in->flags & CBC_F_IDX_FULL_OK) != 0;

         LLVMValueRef s_idx = nonneg ? iv->a[0]
            : (iv->width < 64u ? u_sext_from(c, iv->a[0], iv->width) : iv->a[0]);
         LLVMValueRef is_neg = nonneg ? c->c_false
            : u_nz(c, u_and(c, s_idx, c_u64(c, UINT64_C(1) << 63)));
         LLVMValueRef hi_ok = c->c_true;
         if (!nonneg && iv->nw > 1u) {
            LLVMValueRef hd = c->c0;
            for (uint32_t i = 1; i < iv->nw; i++) {
               LLVMValueRef exp = u_sel(c, is_neg, c_u64(c, core_bc_word_mask(iv->width, i)), c->c0);
               hd = u_or(c, hd, u_xor(c, iv->a[i], exp));
            }
            hi_ok = b_not(c, u_nz(c, hd));
         }
         LLVMValueRef neg_idx = u_sub(c, c->c0, s_idx);
         LLVMValueRef pos_ok = full_ok_s ? c->c_true
            : b_and(c, b_and(c, hi_ok, b_not(c, is_neg)), u_ult(c, s_idx, c_u64(c, sv->width)));
         LLVMValueRef neg_ok = nonneg ? c->c_false
            : b_and(c, b_and(c, hi_ok, is_neg), u_ult(c, neg_idx, c_u64(c, width)));

         if (!c->is_4s) {
            if (!oob_zero) {
               LLVMValueRef full_ok = full_ok_s ? c->c_true
                  : b_and(c, b_and(c, hi_ok, b_not(c, is_neg)),
                          sv->width >= width ? u_ult(c, s_idx, c_u64(c, sv->width - width + 1u)) : c->c_false);
               emit_bail_if(c, or_is_x(c, or_is_x(c, sv->is_x, iv->is_x), b_not(c, full_ok)));
               LLVMValueRef *sh = xmalloc_array(sv->nw, sizeof(LLVMValueRef));
               emit_shift_plane(c, sv->a, sv->width, sv->nw, s_idx, c->c_false, 1, c->c0, sh);
               for (uint32_t w = 0; w < nw; w++)
                  dst->a[w] = u_mask(c, w < sv->nw ? sh[w] : c->c0, core_bc_word_mask(width, w));
               free(sh);
               break;
            }
            emit_bail_if(c, or_is_x(c, sv->is_x, iv->is_x));
            LLVMValueRef *psh = xmalloc_array(sv->nw, sizeof(LLVMValueRef));
            emit_shift_plane(c, sv->a, sv->width, sv->nw, s_idx, c->c_false, 1, c->c0, psh);
            if (nonneg) {
               for (uint32_t w = 0; w < nw; w++) {
                  LLVMValueRef pv = u_mask(c, w < sv->nw ? psh[w] : c->c0, core_bc_word_mask(width, w));
                  dst->a[w] = full_ok_s ? pv : u_sel(c, pos_ok, pv, c->c0);
               }
            }
            else {
               LLVMValueRef *nsrc = xmalloc_array(nw, sizeof(LLVMValueRef));
               LLVMValueRef *nsh  = xmalloc_array(nw, sizeof(LLVMValueRef));
               for (uint32_t w = 0; w < nw; w++) nsrc[w] = w < sv->nw ? sv->a[w] : c->c0;
               emit_shift_plane(c, nsrc, width, nw, neg_idx, c->c_false, 0, c->c0, nsh);
               for (uint32_t w = 0; w < nw; w++) {
                  const uint64_t wm = core_bc_word_mask(width, w);
                  LLVMValueRef pv = u_mask(c, w < sv->nw ? psh[w] : c->c0, wm);
                  dst->a[w] = u_sel(c, pos_ok, pv, u_sel(c, neg_ok, u_mask(c, nsh[w], wm), c->c0));
               }
               free(nsrc); free(nsh);
            }
            free(psh);
            break;
         }

         LLVMValueRef idx_def = iv->is_2s ? c->c_true : b_not(c, u_nz(c, eval_or_b(c, iv)));
         if (c->is_vhdl && !oob_zero && !full_ok_s) {
            LLVMValueRef full_ok = b_and(c, b_and(c, hi_ok, b_not(c, is_neg)),
               sv->width >= width ? u_ult(c, s_idx, c_u64(c, sv->width - width + 1u)) : c->c_false);
            c->any_vhdl_trap = u_or(c, c->any_vhdl_trap,
                                    bool_to_u64(c, b_and(c, idx_def, b_not(c, full_ok))));
         }
         LLVMValueRef pos_v = b_and(c, pos_ok, idx_def);
         LLVMValueRef neg_v = nonneg ? c->c_false : b_and(c, neg_ok, idx_def);

         LLVMValueRef *psa = xmalloc_array(sv->nw, sizeof(LLVMValueRef));
         LLVMValueRef *psb = xmalloc_array(sv->nw, sizeof(LLVMValueRef));
         emit_shift_plane(c, sv->a, sv->width, sv->nw, s_idx, c->c_false, 1, c->c0, psa);
         emit_shift_plane(c, sv->b, sv->width, sv->nw, s_idx, c->c_false, 1, c->c0, psb);

         LLVMValueRef *nsa = NULL, *nsb = NULL, *nsrc_a = NULL, *nsrc_b = NULL;
         if (!nonneg) {
            nsrc_a = xmalloc_array(nw, sizeof(LLVMValueRef));
            nsrc_b = xmalloc_array(nw, sizeof(LLVMValueRef));
            nsa = xmalloc_array(nw, sizeof(LLVMValueRef));
            nsb = xmalloc_array(nw, sizeof(LLVMValueRef));
            for (uint32_t w = 0; w < nw; w++) {
               nsrc_a[w] = w < sv->nw ? sv->a[w] : c->c0;
               nsrc_b[w] = w < sv->nw ? sv->b[w] : c->c0;
            }
            emit_shift_plane(c, nsrc_a, width, nw, neg_idx, c->c_false, 0, c->c0, nsa);
            emit_shift_plane(c, nsrc_b, width, nw, neg_idx, c->c_false, 0, c->c0, nsb);
         }
         LLVMValueRef rem_bits = u_sub(c, c_u64(c, sv->width), s_idx);
         LLVMValueRef hi_lim = nonneg ? c->c0 : u_add(c, neg_idx, c_u64(c, sv->width));
         for (uint32_t w = 0; w < nw; w++) {
            const uint64_t wm = core_bc_word_mask(width, w);
            LLVMValueRef wmv = c_u64(c, wm);
            LLVMValueRef pva = u_mask(c, w < sv->nw ? psa[w] : c->c0, wm);
            LLVMValueRef pvb = u_mask(c, w < sv->nw ? psb[w] : c->c0, wm);
            if (!oob_zero && !full_ok_s) {
               const uint32_t bb = w * 64u;
               LLVMValueRef p_in = u_ult(c, c_u64(c, bb + 63u), rem_bits);
               LLVMValueRef p_all = b_not(c, u_ult(c, c_u64(c, bb), rem_bits));
               LLVMValueRef p_part = u_mask(c, u_shl(c, c->call1, u_sub(c, rem_bits, c_u64(c, bb))), wm);
               LLVMValueRef p_oob = u_sel(c, p_in, c->c0, u_sel(c, p_all, wmv, p_part));
               pva = u_or(c, pva, p_oob); pvb = u_or(c, pvb, p_oob);
            }
            LLVMValueRef inv_v = oob_zero ? c->c0 : wmv;
            if (nonneg) {
               dst->a[w] = u_sel(c, pos_v, pva, inv_v);
               dst->b[w] = u_sel(c, pos_v, pvb, inv_v);
            }
            else {
               LLVMValueRef nva = u_mask(c, nsa[w], wm), nvb = u_mask(c, nsb[w], wm);
               if (!oob_zero) {
                  const uint32_t bb = w * 64u;
                  LLVMValueRef lo_n = b_not(c, u_ult(c, c_u64(c, bb), neg_idx));
                  LLVMValueRef lo_a = u_ult(c, c_u64(c, bb + 63u), neg_idx);
                  LLVMValueRef lo_p = u_mask(c, u_sub(c, u_shl(c, c->c1, u_sub(c, neg_idx, c_u64(c, bb))), c->c1), wm);
                  LLVMValueRef lo_o = u_sel(c, lo_n, c->c0, u_sel(c, lo_a, wmv, lo_p));
                  LLVMValueRef hi_i = u_ult(c, c_u64(c, bb + 63u), hi_lim);
                  LLVMValueRef hi_a = b_not(c, u_ult(c, c_u64(c, bb), hi_lim));
                  LLVMValueRef hi_p = u_mask(c, u_shl(c, c->call1, u_sub(c, hi_lim, c_u64(c, bb))), wm);
                  LLVMValueRef hi_o = u_sel(c, hi_i, c->c0, u_sel(c, hi_a, wmv, hi_p));
                  LLVMValueRef no = u_or(c, lo_o, hi_o);
                  nva = u_or(c, nva, no); nvb = u_or(c, nvb, no);
               }
               dst->a[w] = u_sel(c, pos_v, pva, u_sel(c, neg_v, nva, inv_v));
               dst->b[w] = u_sel(c, pos_v, pvb, u_sel(c, neg_v, nvb, inv_v));
            }
         }
         free(psa); free(psb); free(nsrc_a); free(nsrc_b); free(nsa); free(nsb);
      }
      break;

   case CBC_CONCAT:
      {
         const uint32_t *args = c->u32p + in->a;
         for (uint32_t w = 0; w < nw; w++) {
            dst->a[w] = c->c0;
            if (c->is_4s) dst->b[w] = c->c0;
         }
         LLVMValueRef ix = NULL;
         uint32_t bit_pos = 0;
         for (int k = (int)in->b - 1; k >= 0; k--) {
            const lv_val_t *ev = &c->regs[args[k]];
            ix = or_is_x(c, ix, ev->is_x);
            const uint32_t dw = bit_pos / 64u, db = bit_pos & 63u;
            for (uint32_t j = 0; j < ev->nw && dw + j < nw; j++) {
               LLVMValueRef pa = db == 0 ? ev->a[j] : u_shl_lt64(c, ev->a[j], c_u64(c, db));
               dst->a[dw + j] = u_or(c, dst->a[dw + j], pa);
               if (c->is_4s) {
                  LLVMValueRef pb = db == 0 ? ev->b[j] : u_shl_lt64(c, ev->b[j], c_u64(c, db));
                  dst->b[dw + j] = u_or(c, dst->b[dw + j], pb);
               }
               if (db != 0 && dw + j + 1u < nw && j * 64u + (64u - db) < ev->width) {
                  LLVMValueRef rsh = c_u64(c, 64u - db);
                  dst->a[dw + j + 1u] = u_or(c, dst->a[dw + j + 1u], u_lshr_lt64(c, ev->a[j], rsh));
                  if (c->is_4s)
                     dst->b[dw + j + 1u] = u_or(c, dst->b[dw + j + 1u], u_lshr_lt64(c, ev->b[j], rsh));
               }
            }
            bit_pos += ev->width;
         }
         dst->a[nw - 1u] = u_mask(c, dst->a[nw - 1u], core_bc_word_mask(width, nw - 1u));
         if (c->is_4s) dst->b[nw - 1u] = u_mask(c, dst->b[nw - 1u], core_bc_word_mask(width, nw - 1u));
         dst->is_x = ix;
      }
      break;

   case CBC_PART_INSERT:
      {
         const lv_val_t *bv = &c->regs[in->a], *vv = &c->regs[in->b];
         const uint32_t *meta = c->u32p + in->c;
         const uint32_t lo = meta[0], ins_w = meta[1];
         dst->is_x = or_is_x(c, bv->is_x, vv->is_x);
         for (uint32_t w = 0; w < nw; w++) {
            const uint32_t w_lo = w * 64u, w_hi = w_lo + 64u;
            if (lo + ins_w <= w_lo || lo >= w_hi) {
               dst->a[w] = bv->a[w];
               if (c->is_4s) dst->b[w] = bv->b[w];
               continue;
            }
            const uint32_t ov_lo = MAX(lo, w_lo), ov_hi = MIN(lo + ins_w, w_hi);
            const uint32_t ov_bits = ov_hi - ov_lo, dst_sh = ov_lo - w_lo;
            const uint64_t clr_m = ~(core_bc_mask64(ov_bits) << dst_sh);
            const uint32_t src_b = ov_lo - lo, sw = src_b / 64u, sb = src_b & 63u;
            LLVMValueRef ia = sb == 0 ? vv->a[sw] : u_lshr_lt64(c, vv->a[sw], c_u64(c, sb));
            LLVMValueRef ib = c->is_4s ? (sb == 0 ? vv->b[sw] : u_lshr_lt64(c, vv->b[sw], c_u64(c, sb))) : c->c0;
            if (sb != 0 && sw + 1u < vv->nw && (64u - sb) < ov_bits) {
               ia = u_or(c, ia, u_shl_lt64(c, vv->a[sw + 1u], c_u64(c, 64u - sb)));
               if (c->is_4s) ib = u_or(c, ib, u_shl_lt64(c, vv->b[sw + 1u], c_u64(c, 64u - sb)));
            }
            ia = u_mask(c, ia, core_bc_mask64(ov_bits));
            if (dst_sh != 0) ia = u_shl_lt64(c, ia, c_u64(c, dst_sh));
            dst->a[w] = u_mask(c, u_or(c, u_mask(c, bv->a[w], clr_m), ia), core_bc_word_mask(width, w));
            if (c->is_4s) {
               ib = u_mask(c, ib, core_bc_mask64(ov_bits));
               if (dst_sh != 0) ib = u_shl_lt64(c, ib, c_u64(c, dst_sh));
               dst->b[w] = u_mask(c, u_or(c, u_mask(c, bv->b[w], clr_m), ib), core_bc_word_mask(width, w));
            }
         }
      }
      break;

   case CBC_DYN_INSERT:
      {
         const lv_val_t *bv = &c->regs[in->a], *iv = &c->regs[in->b];
         const uint32_t *meta = c->u32p + in->c;
         const lv_val_t *vv = &c->regs[meta[0]];
         const uint32_t ins_w = meta[1];
         const bool nonneg = (in->flags & CBC_F_IDX_NONNEG) != 0;

         LLVMValueRef s_idx = nonneg ? iv->a[0]
            : (iv->width < 64u ? u_sext_from(c, iv->a[0], iv->width) : iv->a[0]);
         LLVMValueRef is_neg = nonneg ? c->c_false
            : u_nz(c, u_and(c, s_idx, c_u64(c, UINT64_C(1) << 63)));
         LLVMValueRef hi_ok = c->c_true;
         if (!nonneg && iv->nw > 1u) {
            LLVMValueRef hd = c->c0;
            for (uint32_t i = 1; i < iv->nw; i++) {
               LLVMValueRef exp = u_sel(c, is_neg, c_u64(c, core_bc_word_mask(iv->width, i)), c->c0);
               hd = u_or(c, hd, u_xor(c, iv->a[i], exp));
            }
            hi_ok = b_not(c, u_nz(c, hd));
         }
         LLVMValueRef neg_idx = u_sub(c, c->c0, s_idx);
         LLVMValueRef idx_def = (c->is_4s && !iv->is_2s) ? b_not(c, u_nz(c, eval_or_b(c, iv))) : c->c_true;
         LLVMValueRef pos_ok = b_and(c, idx_def, b_and(c, b_and(c, hi_ok, b_not(c, is_neg)),
                                                       u_ult(c, s_idx, c_u64(c, width))));
         LLVMValueRef neg_ok = nonneg ? c->c_false
            : b_and(c, idx_def, b_and(c, b_and(c, hi_ok, is_neg), u_ult(c, neg_idx, c_u64(c, ins_w))));
         if (c->is_4s && c->is_vhdl) {
            LLVMValueRef ok_any = nonneg ? pos_ok : b_or(c, pos_ok, neg_ok);
            c->any_vhdl_trap = u_or(c, c->any_vhdl_trap,
                                    bool_to_u64(c, b_and(c, idx_def, b_not(c, ok_any))));
         }

         const uint32_t sw = MAX(width, ins_w), snw = core_bc_nwords(sw);
         LLVMValueRef *ms = xmalloc_array(snw, sizeof(LLVMValueRef));
         LLVMValueRef *vas = xmalloc_array(snw, sizeof(LLVMValueRef));
         LLVMValueRef *vbs = c->is_4s ? xmalloc_array(snw, sizeof(LLVMValueRef)) : NULL;
         for (uint32_t i = 0; i < snw; i++) {
            const uint32_t lo_b = i * 64u;
            uint64_t im = lo_b < ins_w ? ((ins_w - lo_b >= 64u) ? UINT64_MAX : core_bc_mask64(ins_w - lo_b)) : 0;
            ms[i] = c_u64(c, im);
            vas[i] = i < vv->nw ? u_mask(c, vv->a[i], im) : c->c0;
            if (c->is_4s) vbs[i] = i < vv->nw ? u_mask(c, vv->b[i], im) : c->c0;
         }
         LLVMValueRef *pm = xmalloc_array(nw, sizeof(LLVMValueRef));
         LLVMValueRef *pva = xmalloc_array(nw, sizeof(LLVMValueRef));
         LLVMValueRef *pvb = c->is_4s ? xmalloc_array(nw, sizeof(LLVMValueRef)) : NULL;
         emit_shift_plane(c, ms, width, nw, s_idx, c->c_false, 0, c->c0, pm);
         emit_shift_plane(c, vas, width, nw, s_idx, c->c_false, 0, c->c0, pva);
         if (c->is_4s) emit_shift_plane(c, vbs, width, nw, s_idx, c->c_false, 0, c->c0, pvb);

         LLVMValueRef *nm = NULL, *nva = NULL, *nvb = NULL;
         if (!nonneg) {
            nm = xmalloc_array(snw, sizeof(LLVMValueRef));
            nva = xmalloc_array(snw, sizeof(LLVMValueRef));
            nvb = c->is_4s ? xmalloc_array(snw, sizeof(LLVMValueRef)) : NULL;
            emit_shift_plane(c, ms, sw, snw, neg_idx, c->c_false, 1, c->c0, nm);
            emit_shift_plane(c, vas, sw, snw, neg_idx, c->c_false, 1, c->c0, nva);
            if (c->is_4s) emit_shift_plane(c, vbs, sw, snw, neg_idx, c->c_false, 1, c->c0, nvb);
         }
         if (!c->is_4s) dst->is_x = or_is_x(c, or_is_x(c, bv->is_x, vv->is_x), iv->is_x);
         for (uint32_t i = 0; i < nw; i++) {
            const uint64_t wm = core_bc_word_mask(width, i);
            LLVMValueRef m = nonneg ? u_sel(c, pos_ok, u_mask(c, pm[i], wm), c->c0)
               : u_sel(c, pos_ok, u_mask(c, pm[i], wm), u_sel(c, neg_ok, u_mask(c, nm[i], wm), c->c0));
            LLVMValueRef keep = u_not(c, m);
            LLVMValueRef va = nonneg ? pva[i] : u_sel(c, pos_ok, pva[i], nva[i]);
            dst->a[i] = u_mask(c, u_or(c, u_and(c, bv->a[i], keep), u_and(c, va, m)), wm);
            if (c->is_4s) {
               LLVMValueRef vb = nonneg ? pvb[i] : u_sel(c, pos_ok, pvb[i], nvb[i]);
               dst->b[i] = u_mask(c, u_or(c, u_and(c, bv->b[i], keep), u_and(c, vb, m)), wm);
            }
         }
         free(ms); free(vas); free(vbs); free(pm); free(pva); free(pvb);
         free(nm); free(nva); free(nvb);
      }
      break;

   default:
      fatal_trace("core-emit-llvm: unexpected op %u", in->op);
   }
}

////////////////////////////////////////////////////////////////////////////////
// Full Unit Module Builder & Object Compiler

static const void *emit_mod_to_obj(jit_cache_t *cache, LLVMModuleRef mod,
                                     LLVMValueRef fn, bool hot, bool cold_o0,
                                     size_t *obj_sz_out,
                                     LLVMMemoryBufferRef *buf_out)
{
   jit_llvm_native_setup();
   const char *triple = NULL, *cpu = NULL, *features = NULL;
   svcore_get_target_info(cache, &triple, &cpu, &features);
   char *err = NULL;
   LLVMTargetRef target = NULL;
   if (LLVMGetTargetFromTriple(triple, &target, &err))
      fatal("core-emit-llvm: failed to get target for %s: %s", triple, err);

   LLVMCodeGenOptLevel cg_opt = LLVMCodeGenLevelDefault;
   const char *pipeline = svcore_opt_pipeline(hot, cold_o0, &cg_opt);
   if (svcore_want_optsize(hot) && !cold_o0) {
      const unsigned os_k = LLVMGetEnumAttributeKindForName("optsize", 7);
      if (os_k != 0)
         LLVMAddAttributeAtIndex(fn, LLVMAttributeFunctionIndex,
                                 LLVMCreateEnumAttribute(LLVMGetModuleContext(mod), os_k, 0));
   }
   LLVMTargetMachineRef tm = LLVMCreateTargetMachine(
      target, triple, cpu, features, cg_opt, SVCORE_RELOC_MODE, SVCORE_CODE_MODEL);

   LLVMTargetDataRef td = LLVMCreateTargetDataLayout(tm);
   LLVMSetModuleDataLayout(mod, td);
   LLVMDisposeTargetData(td);

#if LLVM_HAS_PASS_BUILDER
   if (pipeline != NULL) {
      LLVMPassBuilderOptionsRef opts = LLVMCreatePassBuilderOptions();
      LLVMPassBuilderOptionsSetDebugLogging(opts, false);
      LLVMPassBuilderOptionsSetLoopVectorization(opts, false);
      LLVMPassBuilderOptionsSetLoopInterleaving(opts, false);
      LLVMPassBuilderOptionsSetSLPVectorization(opts, false);
      LLVMPassBuilderOptionsSetLoopUnrolling(opts, false);
      LLVMPassBuilderOptionsSetCallGraphProfile(opts, false);
      LLVMErrorRef pe = LLVMRunPasses(mod, pipeline, tm, opts);
      if (pe != NULL) {
         char *msg = LLVMGetErrorMessage(pe);
         fatal("core-emit-llvm: pass pipeline '%s' failed: %s", pipeline, msg);
      }
      LLVMDisposePassBuilderOptions(opts);
   }
#endif

   LLVMMemoryBufferRef obj_buf = NULL;
   if (LLVMTargetMachineEmitToMemoryBuffer(tm, mod, LLVMObjectFile, &err, &obj_buf))
      fatal("core-emit-llvm: emit object failed: %s", err);

   const void *obj_data = LLVMGetBufferStart(obj_buf);
   *obj_sz_out = LLVMGetBufferSize(obj_buf);
   *buf_out = obj_buf;

   LLVMDisposeTargetMachine(tm);
   return obj_data;
}

static void *emit_unit_to_obj(jit_cache_t *cache,
                              const core_bc_view_t *view, uint32_t shape_idx,
                              bool is_4s, bool wdirty, bool hot, bool cold_o0,
                              size_t *obj_sz_out, LLVMMemoryBufferRef *buf_out)
{
   const core_bc_shape_t *sh = &view->shapes[shape_idx];
   const bool is_bank = (sh->kind == CBC_UNIT_FF || sh->kind == CBC_UNIT_MW);
   const bool use_smap = (sh->flags & CBC_SHAPE_SMAP) != 0;
   const bool is_scc = (sh->kind == CBC_UNIT_SCC);
   const bool is_mw = (sh->kind == CBC_UNIT_MW);
   const bool is_ff = (sh->kind == CBC_UNIT_FF);
   const bool is_comb = (sh->kind == CBC_UNIT_COMB);
   const bool step_gated = (sh->flags & CBC_SHAPE_STEP_GATED) != 0;
   const bool ff_always_chg = (sh->flags & CBC_SHAPE_FF_ALWAYS_CHG) != 0;

   lv_ctx_t c = {
      .ctx           = LLVMContextCreate(),
      .view          = view,
      .sh            = sh,
      .ins           = view->ins + sh->ins_off,
      .u32p          = view->u32_pool + sh->u32_off,
      .u64p          = view->u64_pool + sh->u64_off,
      .scc_outs      = view->scc_outs + sh->scc_out_off,
      .is_4s         = is_4s,
      .is_vhdl       = (sh->flags & CBC_SHAPE_VHDL) != 0,
      .wdirty        = wdirty && !is_bank,
      .use_smap      = use_smap,
      .two_state_reg = (sh->flags & CBC_SHAPE_TWO_STATE_REG) != 0,
      .n_smap        = sh->n_smap,
   };
   c.mod = LLVMModuleCreateWithNameInContext("svcore", c.ctx);
   c.b   = LLVMCreateBuilderInContext(c.ctx);

   c.t_i1  = LLVMInt1TypeInContext(c.ctx);
   c.t_i8  = LLVMInt8TypeInContext(c.ctx);
   c.t_i16 = LLVMInt16TypeInContext(c.ctx);
   c.t_i32 = LLVMInt32TypeInContext(c.ctx);
   c.t_i64 = LLVMInt64TypeInContext(c.ctx);
   c.t_ptr = LLVMPointerTypeInContext(c.ctx, 0);

   c.c0      = LLVMConstInt(c.t_i64, 0, false);
   c.c1      = LLVMConstInt(c.t_i64, 1, false);
   c.call1   = LLVMConstInt(c.t_i64, UINT64_MAX, false);
   c.c_false = LLVMConstInt(c.t_i1, 0, false);
   c.c_true  = LLVMConstInt(c.t_i1, 1, false);
   c.c_i32_0 = LLVMConstInt(c.t_i32, 0, false);
   c.c_i32_1 = LLVMConstInt(c.t_i32, 1, false);

   c.md_inv_kind   = LLVMGetMDKindIDInContext(c.ctx, "invariant.load", 14);
   c.md_inv_node   = LLVMMDNodeInContext2(c.ctx, NULL, 0);
   c.md_prof_kind  = LLVMGetMDKindIDInContext(c.ctx, "prof", 4);
   c.md_cold_taken = make_branch_weights(c.ctx, 1, 100000);
   c.md_hot_taken  = make_branch_weights(c.ctx, 100000, 1);

   c.any_out_b     = c.c0;
   c.any_out_u     = c.c0;
   c.any_ieee_warn = c.c0;
   c.any_vhdl_trap = c.c0;
   c.any_chg       = c.c0;
   c.any_b_chg  = c.c0;
   c.mw_en_mask = c.c0;
   for (uint32_t g = 0; g < CORE_BC_MAX_CHG_GROUPS; g++) c.chg_grp[g] = c.c0;

   c.track_changed =
      is_comb ? (sh->n_chg_groups > 0 || !step_gated || is_4s)
      : (sh->kind == CBC_UNIT_LATCH || is_scc) ? true
      : (is_ff && !is_4s && !ff_always_chg) ? true
      : false;

   // Build fixed positional C-ABI function signature (entry symbol "__nvc_entry")
   LLVMTypeRef ptys[8];
   unsigned nparams = 0;
   if (!is_bank && !is_4s && !c.wdirty) nparams = 5;
   else if (!is_bank && !is_4s && c.wdirty) nparams = 7;
   else if (!is_bank && is_4s && !c.wdirty) nparams = 5;
   else if (!is_bank && is_4s && c.wdirty) nparams = 7;
   else if (is_bank && !is_4s) nparams = 6;
   else nparams = 7;
   for (unsigned i = 0; i < nparams; i++) ptys[i] = c.t_ptr;

   LLVMTypeRef fnty = LLVMFunctionType(c.t_i64, ptys, nparams, false);
   c.fn = LLVMAddFunction(c.mod, "__nvc_entry", fnty);
   LLVMSetFunctionCallConv(c.fn, LLVMCCallConv);
   LLVMSetLinkage(c.fn, LLVMExternalLinkage);

   // Pitfall #1: Function attributes
   add_enum_attr(c.ctx, c.fn, LLVMAttributeFunctionIndex, "nounwind", 0);
   add_enum_attr(c.ctx, c.fn, LLVMAttributeFunctionIndex, "willreturn", 0);
   add_enum_attr(c.ctx, c.fn, LLVMAttributeFunctionIndex, "nofree", 0);
   add_enum_attr(c.ctx, c.fn, LLVMAttributeFunctionIndex, "nosync", 0);
#ifdef LLVM_UWTABLE_HAS_ARGUMENT
   add_enum_attr(c.ctx, c.fn, LLVMAttributeFunctionIndex, "uwtable", 2);
#else
   add_enum_attr(c.ctx, c.fn, LLVMAttributeFunctionIndex, "uwtable", 0);
#endif
#ifdef PRESERVE_FRAME_POINTER
   LLVMAddAttributeAtIndex(
      c.fn, LLVMAttributeFunctionIndex,
      LLVMCreateStringAttribute(c.ctx, "frame-pointer", 13, "all", 3));
#endif
   LLVMAddAttributeAtIndex(
      c.fn, LLVMAttributeFunctionIndex,
      LLVMCreateStringAttribute(c.ctx, "no-jump-tables", 14, "true", 4));

   // Param attributes: NEVER nonnull on mem_* or empty smap; align(4) on uint32_t*!
   const bool smap_nonnull = use_smap && sh->n_smap > 0;
   if (!is_bank && !is_4s) {
      c.p_state_a   = LLVMGetParam(c.fn, 0);
      c.p_mem_a     = LLVMGetParam(c.fn, 1);
      c.p_mem_b     = LLVMGetParam(c.fn, 2);
      c.p_mem_clean = LLVMGetParam(c.fn, 3);
      add_ptr_attrs(c.ctx, c.fn, 1, 8, true,  false, false);
      add_ptr_attrs(c.ctx, c.fn, 2, 8, false, true,  false);
      add_ptr_attrs(c.ctx, c.fn, 3, 8, false, true,  false);
      add_ptr_attrs(c.ctx, c.fn, 4, 8, false, true,  false);
      if (c.wdirty) {
         c.p_wdirty_bmap = LLVMGetParam(c.fn, 4);
         c.p_wdirty_list = LLVMGetParam(c.fn, 5);
         c.p_smap        = LLVMGetParam(c.fn, 6);
         add_ptr_attrs(c.ctx, c.fn, 5, 8, true, false, false);
         add_ptr_attrs(c.ctx, c.fn, 6, 4, true, false, false);
         add_ptr_attrs(c.ctx, c.fn, 7, 4, smap_nonnull, true, false);
      }
      else {
         c.p_smap = LLVMGetParam(c.fn, 4);
         add_ptr_attrs(c.ctx, c.fn, 5, 4, smap_nonnull, true, false);
      }
   }
   else if (!is_bank && is_4s) {
      c.p_state_a = LLVMGetParam(c.fn, 0);
      c.p_state_b = LLVMGetParam(c.fn, 1);
      c.p_mem_a   = LLVMGetParam(c.fn, 2);
      c.p_mem_b   = LLVMGetParam(c.fn, 3);
      add_ptr_attrs(c.ctx, c.fn, 1, 8, true,  false, false);
      add_ptr_attrs(c.ctx, c.fn, 2, 8, true,  false, false);
      add_ptr_attrs(c.ctx, c.fn, 3, 8, false, true,  false);
      add_ptr_attrs(c.ctx, c.fn, 4, 8, false, true,  false);
      if (c.wdirty) {
         c.p_wdirty_bmap = LLVMGetParam(c.fn, 4);
         c.p_wdirty_list = LLVMGetParam(c.fn, 5);
         c.p_smap        = LLVMGetParam(c.fn, 6);
         add_ptr_attrs(c.ctx, c.fn, 5, 8, true, false, false);
         add_ptr_attrs(c.ctx, c.fn, 6, 4, true, false, false);
         add_ptr_attrs(c.ctx, c.fn, 7, 4, smap_nonnull, true, false);
      }
      else {
         c.p_smap = LLVMGetParam(c.fn, 4);
         add_ptr_attrs(c.ctx, c.fn, 5, 4, smap_nonnull, true, false);
      }
   }
   else if (is_bank && !is_4s) {
      c.p_state_a   = LLVMGetParam(c.fn, 0);
      c.p_next_a    = LLVMGetParam(c.fn, 1);
      c.p_mem_a     = LLVMGetParam(c.fn, 2);
      c.p_mem_b     = LLVMGetParam(c.fn, 3);
      c.p_mem_clean = LLVMGetParam(c.fn, 4);
      c.p_smap      = LLVMGetParam(c.fn, 5);
      add_ptr_attrs(c.ctx, c.fn, 1, 8, true,  true,  false);
      add_ptr_attrs(c.ctx, c.fn, 2, 8, true,  false, true);
      add_ptr_attrs(c.ctx, c.fn, 3, 8, false, true,  false);
      add_ptr_attrs(c.ctx, c.fn, 4, 8, false, true,  false);
      add_ptr_attrs(c.ctx, c.fn, 5, 8, false, true,  false);
      add_ptr_attrs(c.ctx, c.fn, 6, 4, smap_nonnull, true, false);
   }
   else {
      c.p_state_a = LLVMGetParam(c.fn, 0);
      c.p_state_b = LLVMGetParam(c.fn, 1);
      c.p_next_a  = LLVMGetParam(c.fn, 2);
      c.p_next_b  = LLVMGetParam(c.fn, 3);
      c.p_mem_a   = LLVMGetParam(c.fn, 4);
      c.p_mem_b   = LLVMGetParam(c.fn, 5);
      c.p_smap    = LLVMGetParam(c.fn, 6);
      add_ptr_attrs(c.ctx, c.fn, 1, 8, true,  true,  false);
      add_ptr_attrs(c.ctx, c.fn, 2, 8, true,  true,  false);
      add_ptr_attrs(c.ctx, c.fn, 3, 8, true,  false, true);
      add_ptr_attrs(c.ctx, c.fn, 4, 8, true,  false, true);
      add_ptr_attrs(c.ctx, c.fn, 5, 8, false, true,  false);
      add_ptr_attrs(c.ctx, c.fn, 6, 8, false, true,  false);
      add_ptr_attrs(c.ctx, c.fn, 7, 4, smap_nonnull, true, false);
   }

   if (use_smap && sh->n_smap > 0)
      c.smap_cache = xcalloc_array(sh->n_smap, sizeof(LLVMValueRef));

   // Allocate pure SSA register tables in C heap (Pitfall #9: zero allocas!)
   uint32_t tot_words = 0;
   for (uint32_t i = 0; i < sh->n_ins; i++)
      if (c.ins[i].dst != CORE_BC_NO_REG)
         tot_words += core_bc_nwords(c.ins[i].width);
   c.regs = xcalloc_array(MAX(1u, sh->n_regs), sizeof(lv_val_t));
   c.wbuf = xcalloc_array(MAX(1u, (size_t)tot_words * (is_4s ? 2u : 1u)), sizeof(LLVMValueRef));
   LLVMValueRef *wp = c.wbuf;
   for (uint32_t i = 0; i < sh->n_ins; i++) {
      const uint32_t d = c.ins[i].dst;
      if (d == CORE_BC_NO_REG) continue;
      const uint32_t w = c.ins[i].width > 0 ? c.ins[i].width : 1u;
      const uint32_t nw = core_bc_nwords(w);
      c.regs[d].width = w;
      c.regs[d].nw = nw;
      c.regs[d].a = wp; wp += nw;
      c.regs[d].b = is_4s ? wp : NULL;
      if (is_4s) wp += nw;
   }

   LLVMBasicBlockRef entry_bb = LLVMAppendBasicBlockInContext(c.ctx, c.fn, "entry");
   LLVMPositionBuilderAtEnd(c.b, entry_bb);

   if (!is_scc) {
      for (uint32_t pc = 0; pc < sh->n_ins; pc++)
         emit_bc_ins(&c, &c.ins[pc], false);
   }
   else {
      // Part B Rank 4 win #3: SCC fixpoint loop (snapshot pre-call outputs,
      // SSA-only loop body & convergence check, single store + chg/wdirty in b_done).
      uint32_t scc_words = 0;
      for (uint32_t k = 0; k < sh->n_scc_outs; k++)
         scc_words += core_bc_nwords(c.scc_outs[k].width);
      c.scc_init_a = xcalloc_array(MAX(1u, scc_words), sizeof(LLVMValueRef));
      c.scc_init_b = is_4s ? xcalloc_array(MAX(1u, scc_words), sizeof(LLVMValueRef)) : NULL;
      c.scc_phi_a  = xcalloc_array(MAX(1u, scc_words), sizeof(LLVMValueRef));
      c.scc_phi_b  = is_4s ? xcalloc_array(MAX(1u, scc_words), sizeof(LLVMValueRef)) : NULL;

      LLVMValueRef *slot_offs = xcalloc_array(MAX(1u, sh->n_scc_outs), sizeof(LLVMValueRef));
      uint32_t off = 0;
      for (uint32_t k = 0; k < sh->n_scc_outs; k++) {
         const uint32_t nw = core_bc_nwords(c.scc_outs[k].width);
         slot_offs[k] = load_slot_off(&c, c.scc_outs[k].slot);
         for (uint32_t w = 0; w < nw; w++) {
            LLVMValueRef woff = w == 0 ? slot_offs[k] : LLVMBuildNUWAdd(c.b, slot_offs[k], c_u64(&c, w), "");
            c.scc_init_a[off + w] = load_u64_at(&c, c.p_state_a, woff, false);
            if (is_4s) c.scc_init_b[off + w] = load_u64_at(&c, c.p_state_b, woff, false);
         }
         off += nw;
      }

      LLVMBasicBlockRef loop_bb = LLVMAppendBasicBlockInContext(c.ctx, c.fn, "scc_l");
      LLVMBasicBlockRef done_bb = LLVMAppendBasicBlockInContext(c.ctx, c.fn, "scc_d");
      LLVMBuildBr(c.b, loop_bb);

      c.branch_depth++;
      LLVMPositionBuilderAtEnd(c.b, loop_bb);
      LLVMValueRef iter_phi = LLVMBuildPhi(c.b, c.t_i64, "scc_it");
      for (uint32_t i = 0; i < scc_words; i++) {
         c.scc_phi_a[i] = LLVMBuildPhi(c.b, c.t_i64, "");
         if (is_4s) c.scc_phi_b[i] = LLVMBuildPhi(c.b, c.t_i64, "");
      }

      for (uint32_t pc = 0; pc < sh->n_ins; pc++)
         emit_bc_ins(&c, &c.ins[pc], true);

      if (!is_4s) {
         LLVMValueRef any_x = NULL;
         for (uint32_t k = 0; k < sh->n_scc_outs; k++)
            if (c.scc_outs[k].reg != CORE_BC_NO_REG)
               any_x = or_is_x(&c, any_x, c.regs[c.scc_outs[k].reg].is_x);
         emit_bail_if(&c, any_x);
      }

      LLVMValueRef *next_a = xcalloc_array(MAX(1u, scc_words), sizeof(LLVMValueRef));
      LLVMValueRef *next_b = is_4s ? xcalloc_array(MAX(1u, scc_words), sizeof(LLVMValueRef)) : NULL;
      LLVMValueRef conv_diff = c.c0;
      off = 0;
      for (uint32_t k = 0; k < sh->n_scc_outs; k++) {
         const core_bc_scc_out_t *so = &c.scc_outs[k];
         const lv_val_t *sv = &c.regs[so->reg];
         const uint32_t nw = core_bc_nwords(so->width);
         const bool c2s = is_4s && (so->flags & CBC_SCC_OUT_COERCE_2S) != 0;
         for (uint32_t w = 0; w < nw; w++) {
            const uint64_t wm = core_bc_word_mask(so->width, w);
            LLVMValueRef na = u_mask(&c, c2s ? u_and(&c, sv->a[w], u_not(&c, sv->b[w])) : sv->a[w], wm);
            LLVMValueRef nb = is_4s ? (c2s ? c.c0 : u_mask(&c, sv->b[w], wm)) : c.c0;
            next_a[off + w] = na;
            if (is_4s) next_b[off + w] = nb;
            if (so->flags & CBC_SCC_OUT_CONV) {
               conv_diff = u_or(&c, conv_diff, u_xor(&c, c.scc_phi_a[off + w], na));
               if (is_4s) conv_diff = u_or(&c, conv_diff, u_xor(&c, c.scc_phi_b[off + w], nb));
            }
         }
         off += nw;
      }

      LLVMBasicBlockRef latch_bb = LLVMGetInsertBlock(c.b);
      LLVMValueRef nit = LLVMBuildNUWAdd(c.b, iter_phi, c.c1, "");
      LLVMValueRef keep = b_and(&c, u_nz(&c, conv_diff), u_ult(&c, nit, c_u64(&c, CORE_BC_SCC_MAX_ITERS)));
      LLVMBuildCondBr(c.b, keep, loop_bb, done_bb);

      LLVMValueRef it_v[2] = { c.c0, nit };
      LLVMBasicBlockRef it_b[2] = { entry_bb, latch_bb };
      LLVMAddIncoming(iter_phi, it_v, it_b, 2);
      for (uint32_t i = 0; i < scc_words; i++) {
         LLVMValueRef av_i[2] = { c.scc_init_a[i], next_a[i] };
         LLVMAddIncoming(c.scc_phi_a[i], av_i, it_b, 2);
         if (is_4s) {
            LLVMValueRef bv_i[2] = { c.scc_init_b[i], next_b[i] };
            LLVMAddIncoming(c.scc_phi_b[i], bv_i, it_b, 2);
         }
      }
      c.branch_depth--;

      LLVMPositionBuilderAtEnd(c.b, done_bb);
      off = 0;
      for (uint32_t k = 0; k < sh->n_scc_outs; k++) {
         const core_bc_scc_out_t *so = &c.scc_outs[k];
         const uint32_t nw = core_bc_nwords(so->width);
         const bool pub = c.wdirty && ((sh->flags & CBC_SHAPE_WDIRTY_ALL)
                                       || (so->flags & CBC_SCC_OUT_WDIRTY));
         for (uint32_t w = 0; w < nw; w++) {
            LLVMValueRef woff = w == 0 ? slot_offs[k] : LLVMBuildNUWAdd(c.b, slot_offs[k], c_u64(&c, w), "");
            LLVMValueRef na = next_a[off + w];
            LLVMValueRef wd = u_xor(&c, c.scc_init_a[off + w], na);
            c.any_chg = u_or(&c, c.any_chg, wd);
            store_u64_at(&c, c.p_state_a, woff, na);
            if (is_4s) {
               LLVMValueRef nb = next_b[off + w];
               LLVMValueRef xb = u_xor(&c, c.scc_init_b[off + w], nb);
               c.any_b_chg = u_or(&c, c.any_b_chg, u_and(&c, xb, nb));
               c.any_chg = u_or(&c, c.any_chg, xb);
               wd = u_or(&c, wd, xb);
               store_u64_at(&c, c.p_state_b, woff, nb);
               c.any_out_b = u_or(&c, c.any_out_b, nb);
               if (c.is_vhdl)
                  c.any_out_u = u_or(&c, c.any_out_u, u_and(&c, u_not(&c, na), nb));
            }
            if (pub) emit_wdirty_mark(&c, woff, wd);
         }
         off += nw;
      }
      free(slot_offs); free(next_a); free(next_b);
      free(c.scc_init_a); free(c.scc_init_b); free(c.scc_phi_a); free(c.scc_phi_b);
   }

   // Return value
   LLVMValueRef ret_extra = c.c0;
   if (c.is_vhdl) {
      if (is_4s)
         ret_extra = u_or(&c, ret_extra,
                          u_sel(&c, u_nz(&c, c.any_out_u), c_u64(&c, (uint64_t)CBC_RET_OUT_U), c.c0));
      ret_extra = u_or(&c, ret_extra,
                       u_sel(&c, u_nz(&c, c.any_ieee_warn), c_u64(&c, (uint64_t)CBC_RET_IEEE_WARN), c.c0));
      if (is_4s)
         ret_extra = u_or(&c, ret_extra,
                          u_sel(&c, u_nz(&c, c.any_vhdl_trap), c_u64(&c, (uint64_t)CBC_RET_VHDL_TRAP), c.c0));
   }
   if (is_mw) {
      LLVMBuildRet(c.b, u_or(&c, c.mw_en_mask, ret_extra));
   }
   else if (!is_4s) {
      if (is_ff && ff_always_chg) {
         LLVMBuildRet(c.b, u_or(&c, c_u64(&c, 2u), ret_extra));
      }
      else if (c.track_changed && sh->n_chg_groups > 0) {
         LLVMValueRef gm = c.c0;
         for (uint32_t g = 0; g < sh->n_chg_groups; g++)
            if (!is_c_zero(&c, c.chg_grp[g]))
               gm = u_or(&c, gm, u_sel(&c, u_nz(&c, c.chg_grp[g]), c_u64(&c, UINT64_C(1) << (3u + g)), c.c0));
         gm = u_or(&c, gm, u_sel(&c, u_nz(&c, gm), c_u64(&c, 2u), c.c0));
         LLVMBuildRet(c.b, u_or(&c, gm, ret_extra));
      }
      else if (c.track_changed) {
         LLVMBuildRet(c.b, u_or(&c, u_sel(&c, u_nz(&c, c.any_chg), c_u64(&c, 2u), c.c0), ret_extra));
      }
      else {
         LLVMBuildRet(c.b, ret_extra);
      }
   }
   else {
      if (c.track_changed && sh->n_chg_groups > 0) {
         LLVMValueRef gm = c.c0;
         for (uint32_t g = 0; g < sh->n_chg_groups; g++)
            if (!is_c_zero(&c, c.chg_grp[g]))
               gm = u_or(&c, gm, u_sel(&c, u_nz(&c, c.chg_grp[g]), c_u64(&c, UINT64_C(1) << (3u + g)), c.c0));
         gm = u_or(&c, gm, u_sel(&c, u_nz(&c, gm), c_u64(&c, 2u), c.c0));
         gm = u_or(&c, gm, u_sel(&c, u_nz(&c, c.any_out_b), c.c1, c.c0));
         gm = u_or(&c, gm, u_sel(&c, u_nz(&c, c.any_b_chg), c_u64(&c, 4u), c.c0));
         LLVMBuildRet(c.b, u_or(&c, gm, ret_extra));
      }
      else {
         LLVMValueRef r = u_sel(&c, u_nz(&c, c.any_out_b), c.c1, c.c0);
         if (c.track_changed) {
            r = u_add(&c, r, u_sel(&c, u_nz(&c, c.any_chg), c_u64(&c, 2u), c.c0));
            r = u_add(&c, r, u_sel(&c, u_nz(&c, c.any_b_chg), c_u64(&c, 4u), c.c0));
         }
         LLVMBuildRet(c.b, u_or(&c, r, ret_extra));
      }
   }

   // Pitfall #5: Move bail_bb and trap_bail_bb[] to the very end of the function!
   if (c.bail_bb != NULL) {
      LLVMPositionBuilderAtEnd(c.b, c.bail_bb);
      LLVMBuildRet(c.b, c.c1);
      LLVMBasicBlockRef last = LLVMGetLastBasicBlock(c.fn);
      if (last != c.bail_bb)
         LLVMMoveBasicBlockAfter(c.bail_bb, last);
   }
   for (uint32_t ridx = 0; ridx < 8u; ridx++) {
      if (c.trap_bail_bb[ridx] == NULL) continue;
      LLVMPositionBuilderAtEnd(c.b, c.trap_bail_bb[ridx]);
      LLVMBuildRet(c.b, c_u64(&c, (uint64_t)(-(int64_t)(1 + (int64_t)ridx))));
      LLVMBasicBlockRef last = LLVMGetLastBasicBlock(c.fn);
      if (last != c.trap_bail_bb[ridx])
         LLVMMoveBasicBlockAfter(c.trap_bail_bb[ridx], last);
   }

   free(c.smap_cache);
   free(c.regs);
   free(c.wbuf);

#ifdef DEBUG
   if (LLVMVerifyModule(c.mod, LLVMPrintMessageAction, NULL))
      fatal_trace("core-emit-llvm: LLVM verification failed (shape=%u is_4s=%d)", shape_idx, is_4s);
#endif

   const void *obj_data = emit_mod_to_obj(cache, c.mod, c.fn, hot, cold_o0,
                                          obj_sz_out, buf_out);
   LLVMDisposeBuilder(c.b);
   LLVMDisposeModule(c.mod);
   LLVMContextDispose(c.ctx);
   return (void *)obj_data;
}

static void *load_obj_into_code_cache_named(code_cache_t *code, ident_t name,
                                            const void *obj_data, size_t obj_sz)
{
   void *entry = NULL;
   for (unsigned tries = 0; tries < 4; tries++) {
      const size_t hint = MAX((size_t)4096, obj_sz * 2u * (tries + 1u));
      code_blob_t *blob = code_blob_new(code, name, hint);
      code_load_object(blob, obj_data, obj_sz);
      code_blob_finalise_raw(blob, &entry);
      if (entry != NULL)
         break;
   }
   if (entry == NULL)
      fatal_trace("core-emit-llvm: failed to load object (%zu bytes)", obj_sz);
   return entry;
}

static void *load_obj_into_code_cache(code_cache_t *code, const core_bc_shape_t *sh,
                                      bool is_4s, bool wdirty,
                                      const void *obj_data, size_t obj_sz)
{
   ident_t name = ident_sprintf("$svcore_k%u_%s%s", (unsigned)sh->kind,
                                is_4s ? "4s" : "2s", wdirty ? "_wd" : "");
   return load_obj_into_code_cache_named(code, name, obj_data, obj_sz);
}

void *svcore_llvm_try_load_cached_tier(code_cache_t *code, jit_cache_t *cache,
                                       const core_bc_shape_t *sh,
                                       bool is_4s, bool wdirty,
                                       bool *is_cold_out)
{
   if (is_cold_out != NULL) *is_cold_out = false;
   if (code == NULL || cache == NULL || !jit_cache_enabled(cache))
      return NULL;

   const bool hot = svcore_should_opt_hot(sh, false);
   jit_cache_key_t key;
   void *data = NULL;
   size_t size = 0;

   // First check hot/normal tier
   svcore_make_cache_key(cache, sh, is_4s, wdirty, hot, false, &key);
   if (jit_cache_lookup(cache, &key, &data, &size)) {
      void *entry = load_obj_into_code_cache(code, sh, is_4s, wdirty, data, size);
      free(data);
      if (opt_get_int(OPT_JIT_LOG))
         debugf("svcore_llvm kind=%u %s%s [%s] [cache hit]",
                sh->kind, is_4s ? "4s" : "2s", wdirty ? "_wd" : "",
                hot ? "opt" : "O0");
      return entry;
   }

   // Fall back to cold O0 tier if present
   svcore_make_cache_key(cache, sh, is_4s, wdirty, false, true, &key);
   if (jit_cache_lookup(cache, &key, &data, &size)) {
      void *entry = load_obj_into_code_cache(code, sh, is_4s, wdirty, data, size);
      free(data);
      if (is_cold_out != NULL) *is_cold_out = true;
      if (opt_get_int(OPT_JIT_LOG))
         debugf("svcore_llvm kind=%u %s%s [cache hit] [cold]",
                sh->kind, is_4s ? "4s" : "2s", wdirty ? "_wd" : "");
      return entry;
   }
   return NULL;
}

void *svcore_llvm_try_load_cached(code_cache_t *code, jit_cache_t *cache,
                                  const core_bc_shape_t *sh,
                                  bool is_4s, bool wdirty)
{
   bool is_cold = false;
   return svcore_llvm_try_load_cached_tier(code, cache, sh, is_4s, wdirty, &is_cold);
}

void *svcore_llvm_compile_unit_tier(code_cache_t *code, jit_cache_t *cache,
                                    const core_bc_view_t *view,
                                    uint32_t shape_idx, bool is_4s,
                                    bool wdirty, bool cold_o0,
                                    bool force_hot, bool *was_hit_out)
{
   if (was_hit_out != NULL) *was_hit_out = false;
   if (code == NULL) return NULL;
   const core_bc_shape_t *sh = &view->shapes[shape_idx];
   const bool hot = cold_o0 ? false : svcore_should_opt_hot(sh, force_hot);
   const bool cache_on = cache != NULL && jit_cache_enabled(cache);

   jit_cache_key_t key;
   bool claimed = false;
   if (cache_on) {
      svcore_make_cache_key(cache, sh, is_4s, wdirty, hot, cold_o0, &key);
      void *data = NULL;
      size_t size = 0;
      if (jit_cache_lookup_or_claim(cache, &key, NULL, &data, &size, &claimed)) {
         void *entry = load_obj_into_code_cache(code, sh, is_4s, wdirty, data, size);
         free(data);
         if (was_hit_out != NULL) *was_hit_out = true;
         if (opt_get_int(OPT_JIT_LOG))
            debugf("svcore_llvm kind=%u %s%s [%s] [cache hit]",
                   sh->kind, is_4s ? "4s" : "2s", wdirty ? "_wd" : "",
                   cold_o0 ? "cold" : (hot ? "opt" : "O0"));
         return entry;
      }
   }

   const uint64_t t0 = opt_get_int(OPT_JIT_LOG) ? get_timestamp_us() : 0;
   size_t obj_sz = 0;
   LLVMMemoryBufferRef obj_buf = NULL;
   const void *obj_data = emit_unit_to_obj(cache, view, shape_idx, is_4s, wdirty,
                                           hot, cold_o0, &obj_sz, &obj_buf);
   if (cache_on && obj_sz > 0)
      jit_cache_store(cache, &key, obj_data, obj_sz, NULL);
   if (claimed)
      jit_cache_release_claim(cache, &key);

   void *entry = load_obj_into_code_cache(code, sh, is_4s, wdirty, obj_data, obj_sz);
   LLVMDisposeMemoryBuffer(obj_buf);
   if (opt_get_int(OPT_JIT_LOG))
      debugf("svcore_llvm kind=%u %s%s at %p [%zu bytes in %"PRIu64" us] [%s] [cache miss]",
             sh->kind, is_4s ? "4s" : "2s", wdirty ? "_wd" : "", entry,
             obj_sz, get_timestamp_us() - t0,
             cold_o0 ? "O0 cold" : (hot ? "opt" : "O0"));
   return entry;
}

void *svcore_llvm_compile_unit(code_cache_t *code, jit_cache_t *cache,
                               const core_bc_view_t *view, uint32_t shape_idx,
                               bool is_4s, bool wdirty, bool force_hot,
                               bool *was_hit_out)
{
   return svcore_llvm_compile_unit_tier(code, cache, view, shape_idx, is_4s,
                                        wdirty, false, force_hot, was_hit_out);
}

////////////////////////////////////////////////////////////////////////////////
// Direct Inlined Tier-2 Superblock Megakernel (core_bc -> single __nvc_entry)

static void t2_or_const_word(lv_ctx_t *c, LLVMValueRef ptr, uint32_t widx,
                             uint64_t mask)
{
   LLVMValueRef off = c_u64(c, widx);
   LLVMValueRef cur = load_u64_at(c, ptr, off, false);
   LLVMValueRef nxt = u_or(c, cur, c_u64(c, mask));
   store_u64_at(c, ptr, off, nxt);
}

static void t2_make_cache_key(jit_cache_t *cache, const core_bc_t2_desc_t *desc,
                              jit_cache_key_t *key, const char **pipe_key_out)
{
   const uint32_t preserve_fp =
#ifdef PRESERVE_FRAME_POINTER
      1u;
#else
      0u;
#endif
   LLVMCodeGenOptLevel cg_opt = LLVMCodeGenLevelDefault;
   const char *pipe = svcore_opt_pipeline(true, false, &cg_opt);
   const char *pipe_key = svcore_want_optsize(true) ? "default<O2>+optsize" : (pipe ? pipe : "O2");
   jit_cache_svcore_sb_key(cache, SVCORE_DIRECT_ABI_VERSION,
                           (uint32_t)SVCORE_CODE_MODEL,
                           (uint32_t)SVCORE_RELOC_MODE,
                           (uint8_t)preserve_fp, pipe_key,
                           desc->digest, key);
   if (pipe_key_out != NULL) *pipe_key_out = pipe_key;
}

void *svcore_llvm_try_load_cached_tier2_sb(code_cache_t *code,
                                           jit_cache_t *cache,
                                           const core_bc_t2_desc_t *desc,
                                           const char *region_name)
{
   if (code == NULL || cache == NULL || !jit_cache_enabled(cache)
       || desc == NULL || desc->n_steps == 0)
      return NULL;

   jit_cache_key_t key;
   t2_make_cache_key(cache, desc, &key, NULL);
   void *data = NULL;
   size_t size = 0;
   if (jit_cache_lookup(cache, &key, &data, &size)) {
      ident_t sb_name = (region_name != NULL && region_name[0] != '\0')
         ? ident_sprintf("%s.$svcore_t2sb_%u_%u", region_name,
                         desc->steps[0].si,
                         desc->steps[desc->n_steps - 1u].si + 1u)
         : ident_sprintf("$svcore_t2sb_%u_%u",
                         desc->steps[0].si,
                         desc->steps[desc->n_steps - 1u].si + 1u);
      void *entry = load_obj_into_code_cache_named(code, sb_name, data, size);
      free(data);
      if (opt_get_int(OPT_JIT_LOG))
         debugf("svcore_llvm t2sb n=%u [cache hit]", desc->n_steps);
      return entry;
   }
   return NULL;
}

void *svcore_llvm_compile_tier2_sb(code_cache_t *code, jit_cache_t *cache,
                                   const core_bc_view_t *view,
                                   const core_bc_t2_desc_t *desc,
                                   const char *region_name,
                                   bool *was_hit_out)
{
   if (was_hit_out != NULL) *was_hit_out = false;
   if (code == NULL || desc == NULL || desc->n_steps == 0)
      return NULL;

   const bool cache_on = cache != NULL && jit_cache_enabled(cache);
   LLVMCodeGenOptLevel cg_opt = LLVMCodeGenLevelDefault;
   const char *pipe = svcore_opt_pipeline(true, false, &cg_opt);
   const char *pipe_key = svcore_want_optsize(true) ? "default<O2>+optsize" : (pipe ? pipe : "O2");

   jit_cache_key_t key;
   bool claimed = false;
   ident_t sb_name = (region_name != NULL && region_name[0] != '\0')
      ? ident_sprintf("%s.$svcore_t2sb_%u_%u", region_name,
                      desc->steps[0].si,
                      desc->steps[desc->n_steps - 1u].si + 1u)
      : ident_sprintf("$svcore_t2sb_%u_%u",
                      desc->steps[0].si,
                      desc->steps[desc->n_steps - 1u].si + 1u);
   if (cache_on) {
      t2_make_cache_key(cache, desc, &key, &pipe_key);
      void *data = NULL;
      size_t size = 0;
      if (jit_cache_lookup_or_claim(cache, &key, NULL, &data, &size, &claimed)) {
         void *entry = load_obj_into_code_cache_named(code, sb_name, data, size);
         free(data);
         if (was_hit_out != NULL) *was_hit_out = true;
         if (opt_get_int(OPT_JIT_LOG))
            debugf("svcore_llvm t2sb n=%u [cache hit]", desc->n_steps);
         return entry;
      }
   }

   const uint64_t t0 = opt_get_int(OPT_JIT_LOG) ? get_timestamp_us() : 0;

   lv_ctx_t c = {
      .ctx    = LLVMContextCreate(),
      .view   = view,
      .is_4s  = false,
      .wdirty = false,
   };
   c.mod = LLVMModuleCreateWithNameInContext("svcore_t2sb", c.ctx);
   c.b   = LLVMCreateBuilderInContext(c.ctx);

   c.t_i1  = LLVMInt1TypeInContext(c.ctx);
   c.t_i8  = LLVMInt8TypeInContext(c.ctx);
   c.t_i16 = LLVMInt16TypeInContext(c.ctx);
   c.t_i32 = LLVMInt32TypeInContext(c.ctx);
   c.t_i64 = LLVMInt64TypeInContext(c.ctx);
   c.t_ptr = LLVMPointerTypeInContext(c.ctx, 0);

   c.c0      = LLVMConstInt(c.t_i64, 0, false);
   c.c1      = LLVMConstInt(c.t_i64, 1, false);
   c.call1   = LLVMConstInt(c.t_i64, UINT64_MAX, false);
   c.c_false = LLVMConstInt(c.t_i1, 0, false);
   c.c_true  = LLVMConstInt(c.t_i1, 1, false);
   c.c_i32_0 = LLVMConstInt(c.t_i32, 0, false);
   c.c_i32_1 = LLVMConstInt(c.t_i32, 1, false);

   c.md_inv_kind   = LLVMGetMDKindIDInContext(c.ctx, "invariant.load", 14);
   c.md_inv_node   = LLVMMDNodeInContext2(c.ctx, NULL, 0);
   c.md_prof_kind  = LLVMGetMDKindIDInContext(c.ctx, "prof", 4);
   c.md_cold_taken = make_branch_weights(c.ctx, 1, 100000);
   c.md_hot_taken  = make_branch_weights(c.ctx, 100000, 1);

   LLVMTypeRef ptys[9];
   for (unsigned i = 0; i < 9; i++) ptys[i] = c.t_ptr;
   LLVMTypeRef fnty = LLVMFunctionType(c.t_i64, ptys, 9, false);
   c.fn = LLVMAddFunction(c.mod, "__nvc_entry", fnty);
   LLVMSetFunctionCallConv(c.fn, LLVMCCallConv);
   LLVMSetLinkage(c.fn, LLVMExternalLinkage);

   add_enum_attr(c.ctx, c.fn, LLVMAttributeFunctionIndex, "nounwind", 0);
   add_enum_attr(c.ctx, c.fn, LLVMAttributeFunctionIndex, "willreturn", 0);
   add_enum_attr(c.ctx, c.fn, LLVMAttributeFunctionIndex, "nofree", 0);
   add_enum_attr(c.ctx, c.fn, LLVMAttributeFunctionIndex, "nosync", 0);
#ifdef LLVM_UWTABLE_HAS_ARGUMENT
   add_enum_attr(c.ctx, c.fn, LLVMAttributeFunctionIndex, "uwtable", 2);
#else
   add_enum_attr(c.ctx, c.fn, LLVMAttributeFunctionIndex, "uwtable", 0);
#endif
#ifdef PRESERVE_FRAME_POINTER
   LLVMAddAttributeAtIndex(
      c.fn, LLVMAttributeFunctionIndex,
      LLVMCreateStringAttribute(c.ctx, "frame-pointer", 13, "all", 3));
#endif
   LLVMAddAttributeAtIndex(
      c.fn, LLVMAttributeFunctionIndex,
      LLVMCreateStringAttribute(c.ctx, "no-jump-tables", 14, "true", 4));

   c.p_state_a   = LLVMGetParam(c.fn, 0);
   c.p_mem_a     = LLVMGetParam(c.fn, 1);
   c.p_mem_b     = LLVMGetParam(c.fn, 2);
   c.p_mem_clean = LLVMGetParam(c.fn, 3);
   LLVMValueRef p_todo  = LLVMGetParam(c.fn, 4);
   LLVMValueRef p_fd    = LLVMGetParam(c.fn, 5);
   LLVMValueRef p_ran   = LLVMGetParam(c.fn, 6);
   LLVMValueRef p_mwd   = LLVMGetParam(c.fn, 7);
   LLVMValueRef p_smaps = LLVMGetParam(c.fn, 8);

   add_ptr_attrs(c.ctx, c.fn, 1, 8, true,  false, false);
   add_ptr_attrs(c.ctx, c.fn, 2, 8, false, true,  false);
   add_ptr_attrs(c.ctx, c.fn, 3, 8, false, true,  false);
   add_ptr_attrs(c.ctx, c.fn, 4, 8, false, true,  false);
   add_ptr_attrs(c.ctx, c.fn, 5, 8, true,  false, false);
   add_ptr_attrs(c.ctx, c.fn, 6, 8, true,  false, false);
   add_ptr_attrs(c.ctx, c.fn, 7, 8, true,  false, false);
   add_ptr_attrs(c.ctx, c.fn, 8, 8, true,  false, false);
   add_ptr_attrs(c.ctx, c.fn, 9, 8, true,  true,  false);

   LLVMBasicBlockRef entry_bb = LLVMAppendBasicBlockInContext(c.ctx, c.fn, "entry");
   LLVMPositionBuilderAtEnd(c.b, entry_bb);
   LLVMValueRef v_flags = LLVMBuildAlloca(c.b, c.t_i64, "t2_fl");
   LLVMBuildStore(c.b, c.c0, v_flags);

   LLVMBasicBlockRef *bail_bbs = xcalloc_array(desc->n_steps, sizeof(LLVMBasicBlockRef));
   c.branch_depth = 1; // Do not cache smap across per-step conditional blocks

   for (uint32_t k = 0; k < desc->n_steps; k++) {
      const core_bc_t2_step_t *ts = &desc->steps[k];
      const core_bc_shape_t *sh = &view->shapes[ts->shape_idx];
      const uint32_t si = ts->si;
      const uint32_t w = si >> 6;
      const uint64_t bmask = UINT64_C(1) << (si & 63u);

      LLVMBasicBlockRef run_bb  = LLVMAppendBasicBlockInContext(c.ctx, c.fn, "t2_r");
      LLVMBasicBlockRef next_bb = LLVMAppendBasicBlockInContext(c.ctx, c.fn, "t2_n");

      LLVMValueRef tw = load_u64_at(&c, p_todo, c_u64(&c, w), false);
      LLVMValueRef is_set = u_nz(&c, u_and(&c, tw, c_u64(&c, bmask)));
      LLVMBuildCondBr(c.b, is_set, run_bb, next_bb);

      LLVMPositionBuilderAtEnd(c.b, run_bb);
      store_u64_at(&c, p_todo, c_u64(&c, w), u_and(&c, tw, c_u64(&c, ~bmask)));

      c.sh            = sh;
      c.ins           = view->ins + sh->ins_off;
      c.u32p          = view->u32_pool + sh->u32_off;
      c.u64p          = view->u64_pool + sh->u64_off;
      c.scc_outs      = view->scc_outs + sh->scc_out_off;
      c.use_smap      = (sh->flags & CBC_SHAPE_SMAP) != 0;
      c.two_state_reg = (sh->flags & CBC_SHAPE_TWO_STATE_REG) != 0;
      c.is_vhdl       = (sh->flags & CBC_SHAPE_VHDL) != 0;
      c.n_smap        = sh->n_smap;
      c.smap_cache    = NULL;
      c.bail_bb       = NULL;
      c.any_chg       = c.c0;
      c.any_out_b     = c.c0;
      c.any_out_u     = c.c0;
      c.any_ieee_warn = c.c0;
      c.any_vhdl_trap = c.c0;
      c.any_b_chg     = c.c0;
      c.mw_en_mask    = c.c0;
      for (uint32_t g = 0; g < CORE_BC_MAX_CHG_GROUPS; g++) c.chg_grp[g] = c.c0;
      c.track_changed = (sh->n_chg_groups > 0 || !ts->step_gated || ts->chg_count > 0);

      if (c.use_smap) {
         LLVMValueRef kidx = c_u64(&c, k);
         LLVMValueRef sp = LLVMBuildInBoundsGEP2(c.b, c.t_ptr, p_smaps, &kidx, 1, "");
         LLVMValueRef ld = LLVMBuildLoad2(c.b, c.t_ptr, sp, "");
         mark_invariant_load(&c, ld);
         c.p_smap = ld;
      }
      else {
         c.p_smap = NULL;
      }

      uint32_t tot_words = 0;
      for (uint32_t i = 0; i < sh->n_ins; i++)
         if (c.ins[i].dst != CORE_BC_NO_REG)
            tot_words += core_bc_nwords(c.ins[i].width);
      c.regs = xcalloc_array(MAX(1u, sh->n_regs), sizeof(lv_val_t));
      c.wbuf = xcalloc_array(MAX(1u, tot_words), sizeof(LLVMValueRef));
      LLVMValueRef *wp = c.wbuf;
      for (uint32_t i = 0; i < sh->n_ins; i++) {
         const uint32_t d = c.ins[i].dst;
         if (d == CORE_BC_NO_REG) continue;
         const uint32_t bw = c.ins[i].width > 0 ? c.ins[i].width : 1u;
         const uint32_t nw = core_bc_nwords(bw);
         c.regs[d].width = bw;
         c.regs[d].nw = nw;
         c.regs[d].a = wp; wp += nw;
      }

      for (uint32_t pc = 0; pc < sh->n_ins; pc++)
         emit_bc_ins(&c, &c.ins[pc], false);

      bail_bbs[k] = c.bail_bb;

      LLVMValueRef fl_ok = LLVMBuildLoad2(c.b, c.t_i64, v_flags, "");
      LLVMValueRef fl_add = c_u64(&c, UINT64_C(1) << 16);
      if (c.is_vhdl) {
         LLVMValueRef iw = u_sel(&c, u_nz(&c, c.any_ieee_warn),
                                 c_u64(&c, (uint64_t)CBC_RET_IEEE_WARN), c.c0);
         fl_ok = u_or(&c, fl_ok, iw);
      }
      LLVMBuildStore(c.b, u_add(&c, fl_ok, fl_add), v_flags);

      if (ts->chg_count > 0) {
         const bool multi_grp = (ts->step_gated && sh->n_chg_groups > 0);
         bool step_any_back = false;
         LLVMValueRef any_c = c.c_false;
         for (uint32_t g = 0; g < ts->chg_count; g++) {
            LLVMValueRef ghit;
            if (multi_grp)
               ghit = (g < sh->n_chg_groups) ? u_nz(&c, c.chg_grp[g]) : c.c_false;
            else
               ghit = u_nz(&c, c.any_chg);
            any_c = b_or(&c, any_c, ghit);
            if (is_c_false(&c, ghit))
               continue;
            LLVMBasicBlockRef gdo_bb  = LLVMAppendBasicBlockInContext(c.ctx, c.fn, "t2_g");
            LLVMBasicBlockRef gnxt_bb = LLVMAppendBasicBlockInContext(c.ctx, c.fn, "t2_gn");
            LLVMBuildCondBr(c.b, ghit, gdo_bb, gnxt_bb);
            LLVMPositionBuilderAtEnd(c.b, gdo_bb);

            uint64_t add_fl = 2u;
            if (ts->chg_flags[g] & 1u) {
               add_fl |= 4u;
               t2_or_const_word(&c, p_ran, w, bmask);
            }
            if (ts->chg_flags[g] & 2u) add_fl |= 8u;
            if (ts->chg_flags[g] & 4u) add_fl |= 16u;
            if (ts->chg_back[g]) {
               add_fl |= 32u;
               step_any_back = true;
            }
            LLVMValueRef fl = LLVMBuildLoad2(c.b, c.t_i64, v_flags, "");
            LLVMBuildStore(c.b, u_or(&c, fl, c_u64(&c, add_fl)), v_flags);

            for (uint32_t fk = 0; fk < ts->ff_n_w[g]; fk++) {
               const uint64_t m = desc->ff_pool[ts->ff_pool_off[g] + fk];
               if (m != 0)
                  t2_or_const_word(&c, p_fd, ts->ff_lo_w[g] + fk, m);
            }
            if (ts->mw_mask[g] != 0)
               t2_or_const_word(&c, p_mwd, 0u, ts->mw_mask[g]);
            for (uint32_t sk = 0; sk < ts->succ_n_w[g]; sk++) {
               const uint64_t m = desc->succ_pool[ts->succ_pool_off[g] + sk];
               if (m != 0)
                  t2_or_const_word(&c, p_todo, ts->succ_lo_w[g] + sk, m);
            }
            LLVMBuildBr(c.b, gnxt_bb);
            LLVMPositionBuilderAtEnd(c.b, gnxt_bb);
         }
         if (step_any_back) {
            LLVMBasicBlockRef back_ret = LLVMAppendBasicBlockInContext(c.ctx, c.fn, "t2_bk");
            LLVMValueRef fl = LLVMBuildLoad2(c.b, c.t_i64, v_flags, "");
            LLVMValueRef bhit = u_nz(&c, u_and(&c, fl, c_u64(&c, 32u)));
            build_cond_br_prof(&c, bhit, back_ret, next_bb, c.md_cold_taken);
            LLVMPositionBuilderAtEnd(c.b, back_ret);
            LLVMBuildRet(c.b, fl);
         }
         else {
            LLVMBuildBr(c.b, next_bb);
         }
      }
      else {
         LLVMBuildBr(c.b, next_bb);
      }

      free(c.regs);
      free(c.wbuf);
      c.regs = NULL;
      c.wbuf = NULL;
      LLVMPositionBuilderAtEnd(c.b, next_bb);
   }

   LLVMBuildRet(c.b, LLVMBuildLoad2(c.b, c.t_i64, v_flags, ""));

   // Emit cold transactional bail blocks at the end of the function
   for (uint32_t k = 0; k < desc->n_steps; k++) {
      if (bail_bbs[k] == NULL) continue;
      const uint32_t si = desc->steps[k].si;
      const uint32_t w = si >> 6;
      const uint64_t bmask = UINT64_C(1) << (si & 63u);
      LLVMPositionBuilderAtEnd(c.b, bail_bbs[k]);
      t2_or_const_word(&c, p_todo, w, bmask);
      LLVMValueRef fl = LLVMBuildLoad2(c.b, c.t_i64, v_flags, "");
      LLVMBuildRet(c.b, u_or(&c, fl, c_u64(&c, UINT64_C(1) | ((uint64_t)si << 8))));
      LLVMBasicBlockRef last = LLVMGetLastBasicBlock(c.fn);
      if (last != bail_bbs[k])
         LLVMMoveBasicBlockAfter(bail_bbs[k], last);
   }
   free(bail_bbs);
   for (uint32_t ridx = 0; ridx < 8u; ridx++) {
      if (c.trap_bail_bb[ridx] == NULL) continue;
      LLVMPositionBuilderAtEnd(c.b, c.trap_bail_bb[ridx]);
      LLVMBuildRet(c.b, c_u64(&c, (uint64_t)(-(int64_t)(1 + (int64_t)ridx))));
      LLVMBasicBlockRef last = LLVMGetLastBasicBlock(c.fn);
      if (last != c.trap_bail_bb[ridx])
         LLVMMoveBasicBlockAfter(c.trap_bail_bb[ridx], last);
   }

#ifdef DEBUG
   if (LLVMVerifyModule(c.mod, LLVMPrintMessageAction, NULL))
      fatal_trace("core-emit-llvm: tier2 sb LLVM verification failed");
#endif

   size_t obj_sz = 0;
   LLVMMemoryBufferRef obj_buf = NULL;
   const void *obj_data = emit_mod_to_obj(cache, c.mod, c.fn, true, false,
                                          &obj_sz, &obj_buf);
   if (cache_on && obj_sz > 0)
      jit_cache_store(cache, &key, obj_data, obj_sz, NULL);
   if (claimed)
      jit_cache_release_claim(cache, &key);

   void *entry = load_obj_into_code_cache_named(code, sb_name, obj_data, obj_sz);
   LLVMDisposeMemoryBuffer(obj_buf);
   LLVMDisposeBuilder(c.b);
   LLVMDisposeModule(c.mod);
   LLVMContextDispose(c.ctx);
   if (opt_get_int(OPT_JIT_LOG))
      debugf("svcore_llvm t2sb n=%u at %p [%zu bytes in %"PRIu64" us] [opt] [cache miss]",
             desc->n_steps, entry, obj_sz, get_timestamp_us() - t0);
   return entry;
}

////////////////////////////////////////////////////////////////////////////////
// Parallel Precompile Directly from core_bc_buf_t (zero .elab.mir!)

typedef struct {
   jit_cache_t         *cache;
   core_bc_view_t       view;
   const uint32_t      *shape_indices;
   const uint8_t       *is_4s_flags;
   unsigned             count;
   unsigned             next_idx;
   nvc_lock_t           lock;
   unsigned             hits;
   unsigned             compiled;
} bc_pc_shared_t;

static void *bc_pc_worker(void *arg)
{
   bc_pc_shared_t *st = arg;
   for (;;) {
      nvc_lock(&st->lock);
      if (st->next_idx >= st->count) {
         nvc_unlock(&st->lock);
         break;
      }
      const unsigned i = st->next_idx++;
      nvc_unlock(&st->lock);

      const uint32_t si = st->shape_indices[i];
      const bool is_4s = st->is_4s_flags[i] != 0;
      const core_bc_shape_t *sh = &st->view.shapes[si];
      const bool wdirty = (sh->flags & CBC_SHAPE_HAS_WDIRTY) != 0
         && sh->kind != CBC_UNIT_FF && sh->kind != CBC_UNIT_MW;
      const bool hot = svcore_should_opt_hot(sh, false);

      jit_cache_key_t key;
      svcore_make_cache_key(st->cache, sh, is_4s, wdirty, hot, false, &key);
      if (jit_cache_exists(st->cache, &key)) {
         relaxed_add(&st->hits, 1);
         continue;
      }
      size_t obj_sz = 0;
      LLVMMemoryBufferRef obj_buf = NULL;
      const void *obj_data = emit_unit_to_obj(st->cache, &st->view, si, is_4s, wdirty,
                                              hot, false, &obj_sz, &obj_buf);
      if (obj_sz > 0)
         jit_cache_store(st->cache, &key, obj_data, obj_sz, NULL);
      LLVMDisposeMemoryBuffer(obj_buf);
      relaxed_add(&st->compiled, 1);
   }
   return NULL;
}

unsigned svcore_llvm_precompile_buf(jit_cache_t *cache,
                                    const core_bc_buf_t *buf,
                                    const uint32_t *shape_indices,
                                    const uint8_t *is_4s_flags,
                                    unsigned count, unsigned nworkers,
                                    bool hot_only, unsigned *hits_out)
{
   if (hits_out != NULL) *hits_out = 0;
   if (cache == NULL || !jit_cache_enabled(cache) || buf == NULL || count == 0)
      return 0;

   core_bc_view_t view = core_bc_buf_view(buf);
   uint32_t *todo_si = xmalloc_array(count, sizeof(uint32_t));
   uint8_t  *todo_4s = xmalloc_array(count, sizeof(uint8_t));
   unsigned todo_n = 0, pre_hits = 0;

   for (unsigned i = 0; i < count; i++) {
      const uint32_t si = shape_indices[i];
      const bool is_4s = is_4s_flags[i] != 0;
      const core_bc_shape_t *sh = &view.shapes[si];
      const bool wdirty = (sh->flags & CBC_SHAPE_HAS_WDIRTY) != 0
         && sh->kind != CBC_UNIT_FF && sh->kind != CBC_UNIT_MW;
      if (hot_only && !svcore_llvm_was_hot(cache, sh, is_4s, wdirty))
         continue;
      const bool hot = svcore_should_opt_hot(sh, false);
      jit_cache_key_t key;
      svcore_make_cache_key(cache, sh, is_4s, wdirty, hot, false, &key);
      if (jit_cache_exists(cache, &key)) {
         pre_hits++;
         continue;
      }
      todo_si[todo_n] = si;
      todo_4s[todo_n] = is_4s ? 1u : 0u;
      todo_n++;
   }

   if (todo_n == 0) {
      free(todo_si);
      free(todo_4s);
      if (hits_out != NULL) *hits_out = pre_hits;
      return 0;
   }

   bc_pc_shared_t st = {
      .cache         = cache,
      .view          = view,
      .shape_indices = todo_si,
      .is_4s_flags   = todo_4s,
      .count         = todo_n,
   };

   const unsigned nw = MIN(nworkers > 0 ? nworkers : 1u, todo_n);
   if (nw <= 1u) {
      bc_pc_worker(&st);
   }
   else {
      nvc_thread_t **th = xmalloc_array(nw, sizeof(nvc_thread_t *));
      for (unsigned i = 0; i < nw; i++)
         th[i] = thread_create(bc_pc_worker, &st, "svcore-llvm-%u", i);
      for (unsigned i = 0; i < nw; i++)
         thread_join(th[i]);
      free(th);
   }

   free(todo_si);
   free(todo_4s);
   if (hits_out != NULL) *hits_out = pre_hits + st.hits;
   return todo_n;
}

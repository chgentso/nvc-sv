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

#include "util.h"
#include "access.h"
#include "array.h"
#include "common.h"
#include "diag.h"
#include "fbuf.h"
#include "hash.h"
#include "ident.h"
#include "jit/jit-cache.h"
#include "lib.h"
#include "mir/mir-leaf.h"
#include "mir/mir-node.h"
#include "mir/mir-persist.h"
#include "mir/mir-priv.h"
#include "mir/mir-structs.h"
#include "mir/mir-unit.h"
#include "object.h"
#include "option.h"
#include "sha256.h"
#include "svsim/svsim.h"
#include "svsim/svsim-auto.h"
#include "svsim/svsim-lower.h"
#include "svsim/svsim-plan.h"
#include "thread.h"
#include "tree.h"
#include "vhdl/vhdl-core-lower.h"
#include "vhdl/vhdl-lower.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-phase.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>
#include <zstd.h>

#ifndef O_BINARY
#define O_BINARY 0
#endif

#define MIR_PERSIST_MAGIC "NVCM"
#define MIR_PERSIST_ZSTD_LEVEL -1

struct _mir_elab_meta {
   mir_persist_fp_t        fp;
   uint8_t                 fp_digest[32];
   svsim_plan_kernel_rec_t *recs;
   unsigned                nrecs;
};

struct _mir_persist {
   int                     fd;
   nvc_lock_t              mtx;
   ident_t                *idents;
   uint32_t                nidents;
   file_ref_t             *file_remap;
   uint32_t                nfiles;
   object_t              **objects;
   uint32_t                nobjects;
   mir_type_t             *type_remap;
   uint32_t                ntypes;
   mir_lazy_stub_t        *stubs;
   uint32_t                nstubs;
   hash_t                 *stub_map;
   ZSTD_DCtx              *dctx;
   void                   *comp_buf;
   size_t                  comp_cap;
   void                   *raw_buf;
   size_t                  raw_cap;
   unsigned                total_units;
   unsigned                eager_units;
   unsigned                lazy_materialized;
   svsim_plan_kernel_rec_t *plan_recs;
   unsigned                nplan_recs;
   bool                    variant;
};

typedef struct {
   char             magic[4];
   uint32_t         abi;
   uint32_t         svsim_abi;
   uint32_t         elab_checksum;
   uint64_t         file_size;
   mir_persist_fp_t fp;
   uint8_t          fp_digest[32];
   uint64_t         toc_off;
   uint32_t         toc_comp_len;
   uint32_t         toc_raw_len;
   uint32_t         toc_adler32;
   uint64_t         eager_off;
   uint32_t         eager_comp_len;
   uint32_t         eager_raw_len;
   uint32_t         eager_adler32;
   uint32_t         nunits;
   uint32_t         nlazy;
   uint32_t         hdr_adler32;
} mir_persist_hdr_t;

typedef enum {
   PERSIST_UNIT_GENERATED = 1,
   PERSIST_UNIT_FREED     = 2,
   PERSIST_UNIT_LAZY      = 3,
} persist_unit_state_t;

typedef enum {
   PERSIST_KEY_OBJ   = 1,
   PERSIST_KEY_IDENT = 2,
} persist_key_kind_t;

////////////////////////////////////////////////////////////////////////////////
// Fingerprint & elaboration metadata

bool mir_persist_enabled(void)
{
   const char *env = getenv("NVC_ELAB_MIR");
   return env == NULL || *env == '\0' || *env != '0';
}

static bool env_truthy(const char *name, bool defval)
{
   const char *env = getenv(name);
   if (env == NULL || *env == '\0')
      return defval;
   return *env != '0';
}

static int env_int(const char *name, int defval)
{
   const char *env = getenv(name);
   if (env == NULL || *env == '\0')
      return defval;
   return atoi(env);
}

static void sha256_env(sha256_t *ctx, const char *name)
{
   const char *val = getenv(name);
   sha256_u8(ctx, val != NULL ? 1 : 0);
   if (val != NULL)
      sha256_str(ctx, val);
}

void mir_persist_fp_collect(mir_persist_fp_t *fp, uint8_t digest[32],
                            tree_t top, cover_data_t *cover, bool elab_default)
{
   memset(fp, '\0', sizeof(*fp));

   fp->svsim_abi       = SVSIM_ABI_VERSION;
   fp->rtl_islands     = (uint32_t)opt_get_int(OPT_RTL_ISLANDS);
   // SV engine selection only applies under --rtl-islands=hier; canonicalise
   // otherwise so elab matches run_cmd(), which sets OPT_SV_ENGINE to ISLANDS.
   fp->sv_engine       = fp->rtl_islands == RTL_ISLANDS_HIER
      ? (uint32_t)opt_get_int(OPT_SV_ENGINE)
      : (uint32_t)SV_ENGINE_ISLANDS;
   fp->vhdl_engine     = fp->rtl_islands == RTL_ISLANDS_HIER
      ? (uint32_t)opt_get_int(OPT_VHDL_ENGINE)
      : (uint32_t)VHDL_ENGINE_ISLANDS;
   fp->two_state       = (uint32_t)opt_get_int(OPT_TWO_STATE);
   // Lowering for svcore, svsim, and VHDL islands is thread-count agnostic so
   // .elab.mir is reusable across --threads=1..N.
   fp->sim_threads_gt1 = 0u;
   fp->design_precision = top != NULL ? tree_ival(top) : vlog_design_precision();
   fp->svsim_merge     = env_truthy("NVC_SVSIM_MERGE", true) ? 1 : 0;
   fp->svsim_census    = MAX(0, env_int("NVC_SVSIM_CENSUS", 0));

   uint32_t flags = 0;
   if (opt_get_int(OPT_ISLAND_SPEC))
      flags |= MIR_FP_ISLAND_SPEC;
   if (opt_get_int(OPT_DEBUG_STMTS))
      flags |= MIR_FP_DEBUG_STMTS;
   if (opt_get_int(OPT_ISLAND_FAST))
      flags |= MIR_FP_ISLAND_FAST;
   if (opt_get_int(OPT_NO_COLLAPSE))
      flags |= MIR_FP_NO_COLLAPSE;
   if (opt_get_int(OPT_DUMP_ISLANDS))
      flags |= MIR_FP_DUMP_ISLANDS;
   if (fp->rtl_islands == RTL_ISLANDS_HIER
       && fp->sv_engine == SV_ENGINE_AUTO && svsim_auto_any())
      flags |= MIR_FP_SV_AUTO_KEPT;
   if (cover != NULL)
      flags |= MIR_FP_HAS_COVER;
   if (env_truthy("NVC_SVSIM_2S", false))
      flags |= MIR_FP_SVSIM_2S;
   if (env_truthy("NVC_SVSIM_STRICT", false))
      flags |= MIR_FP_SVSIM_STRICT;
   if (opt_get_int(OPT_TWO_STATE_TIME0) && fp->two_state != TWO_STATE_OFF)
      flags |= MIR_FP_2STATE_TIME0;
   if (!mir_leaf_desc_enabled())
      flags |= MIR_FP_NO_LEAF_DESC;

   if (!elab_default) {
      if (access_is_full(NULL))
         flags |= MIR_FP_ACCESS_FULL;
      const bool has_wave = access_has_wave_specs();
      const bool implied_full = access_has_implied_full();
      const bool sv_wave_relower = (fp->sv_engine == SV_ENGINE_CORE
                                    || fp->sv_engine == SV_ENGINE_AUTO);
      const bool vhdl_wave_relower =
         (fp->vhdl_engine == VHDL_ENGINE_CORE
          || (fp->vhdl_engine == VHDL_ENGINE_AUTO
              && (has_wave || implied_full)
              && top != NULL && vhdl_core_has_eligible_subtree(top)));
      if (access_has_non_cover_specs()
          || ((sv_wave_relower || vhdl_wave_relower)
              && (has_wave || implied_full))
          || (fp->sv_engine == SV_ENGINE_FAST && implied_full))
         flags |= MIR_FP_ACCESS_SPECS;
      if (opt_get_str(OPT_LOWER_VERBOSE) != NULL)
         flags |= MIR_FP_LOWER_VERBOSE;
      if (MAX(0, env_int("NVC_SVSIM_STATS", 0)) > 0)
         flags |= MIR_FP_SVSIM_STATS;
   }

   fp->opt_flags = flags;

   const char *bid = jit_cache_binary_id();
   sha256_t bctx;
   sha256_init(&bctx);
   sha256_str(&bctx, bid ?: "");
   sha256_final(&bctx, fp->build_id_sha256);

   sha256_t ectx;
   sha256_init(&ectx);
   sha256_env(&ectx, "NVC_SVSIM_EXCLUDE");
   sha256_env(&ectx, "NVC_SV_AUTO_MIN_PROCS");
   sha256_env(&ectx, "NVC_SV_AUTO_MID_PROCS");
   sha256_env(&ectx, "NVC_SV_AUTO_MANY_FF");
   sha256_env(&ectx, "NVC_SV_AUTO_MIN_FF");
   sha256_env(&ectx, "NVC_SV_AUTO_MIN_GROUPS");
   sha256_env(&ectx, "NVC_SV_AUTO_MAX_KERNEL");
   sha256_env(&ectx, "NVC_SV_AUTO_MAX_CUT");
   sha256_env(&ectx, "NVC_SV_AUTO_MIN_WIDE");
   sha256_env(&ectx, "NVC_SV_AUTO_WIDE_PER_PROC");
   sha256_env(&ectx, "NVC_SV_AUTO_MID_WIDE");
   sha256_env(&ectx, "NVC_SV_AUTO_MID_WIDE_PROCS");
   sha256_env(&ectx, "NVC_SV_AUTO_NL_CELLS");
   sha256_env(&ectx, "NVC_SV_AUTO_NL_PCT");
   sha256_env(&ectx, "NVC_SV_AUTO_NL_PROC_PCT");
   sha256_env(&ectx, "NVC_SV_AUTO_CELL_STMTS");
   sha256_env(&ectx, "NVC_SV_AUTO_CELL_BITS");
   sha256_env(&ectx, "NVC_SV_AUTO_MED_CELLS");
   sha256_env(&ectx, "NVC_SV_AUTO_MED_PCT");
   sha256_env(&ectx, "NVC_SV_AUTO_MED_CELL_STMTS");
   sha256_env(&ectx, "NVC_SV_AUTO_MED_CELL_BITS");
   sha256_env(&ectx, "NVC_NO_CONST_VARS");
   sha256_env(&ectx, "NVC_SV_CORE_NOOPT");
   sha256_env(&ectx, "NVC_SV_CORE_SHARE");
   sha256_env(&ectx, "NVC_SV_CORE_EXCLUDE");
   sha256_env(&ectx, "NVC_SV_CORE_STRICT");
   sha256_env(&ectx, "NVC_SV_CORE_MAX_UNROLL");
   sha256_env(&ectx, "NVC_SV_CORE_AUTO_MIN_FFS");
   sha256_env(&ectx, "NVC_SV_CORE_AUTO_MIN_VERTS");
   sha256_env(&ectx, "NVC_SV_CORE_AUTO_MAX_MAT_PCT");
   sha256_env(&ectx, "NVC_SV_CORE_AUTO_MAX_IO_PER_FF");
   sha256_env(&ectx, "NVC_SV_CORE_AUTO_MAX_CUT_PCT");
   sha256_env(&ectx, "NVC_SVCORE_WAVE_DIRTY");
   sha256_env(&ectx, "NVC_VHDL_DIRTY_CUTOUT");
   sha256_env(&ectx, "NVC_VHDL_CORE_FILTER");
   sha256_env(&ectx, "NVC_SPARSE_THRESHOLD");
   sha256_u64(&ectx, (uint64_t)opt_get_size(OPT_SPARSE_THRESHOLD));
   if (!elab_default) {
      const char *lv = opt_get_str(OPT_LOWER_VERBOSE);
      sha256_u8(&ectx, lv != NULL ? 1 : 0);
      if (lv != NULL)
         sha256_str(&ectx, lv);
   }
   else
      sha256_u8(&ectx, 0);
   sha256_final(&ectx, fp->env_strings_sha256);

   if (digest != NULL) {
      sha256_t dctx;
      sha256_init(&dctx);
      static const char tag[] = "NVC_ELAB_MIR_FP_V1";
      sha256_update(&dctx, tag, sizeof(tag) - 1);
      sha256_u32(&dctx, fp->svsim_abi);
      sha256_u32(&dctx, fp->rtl_islands);
      sha256_u32(&dctx, fp->sv_engine);
      sha256_u32(&dctx, fp->vhdl_engine);
      sha256_u32(&dctx, fp->two_state);
      sha256_u32(&dctx, fp->sim_threads_gt1);
      sha256_u32(&dctx, fp->opt_flags);
      sha256_u64(&dctx, (uint64_t)fp->design_precision);
      sha256_u32(&dctx, (uint32_t)fp->svsim_merge);
      sha256_u32(&dctx, (uint32_t)fp->svsim_census);
      sha256_u32(&dctx, (uint32_t)fp->svsim_trace);
      sha256_update(&dctx, fp->build_id_sha256, 32);
      sha256_update(&dctx, fp->env_strings_sha256, 32);
      sha256_final(&dctx, digest);
   }
}

static void free_kernel_recs(svsim_plan_kernel_rec_t *recs, unsigned nrecs)
{
   for (unsigned i = 0; i < nrecs; i++) {
      free(recs[i].modelled);
      free(recs[i].kernel);
   }
   free(recs);
}

static svsim_plan_kernel_rec_t *clone_kernel_recs(
   const svsim_plan_kernel_rec_t *recs, unsigned nrecs)
{
   if (nrecs == 0 || recs == NULL)
      return NULL;

   svsim_plan_kernel_rec_t *copy =
      xcalloc_array(nrecs, sizeof(svsim_plan_kernel_rec_t));
   for (unsigned i = 0; i < nrecs; i++) {
      copy[i].body = recs[i].body;
      copy[i].nmodelled = recs[i].nmodelled;
      if (recs[i].nmodelled > 0) {
         copy[i].modelled = xmalloc_array(recs[i].nmodelled, sizeof(vlog_node_t));
         memcpy(copy[i].modelled, recs[i].modelled,
                recs[i].nmodelled * sizeof(vlog_node_t));
      }
      copy[i].nkernel = recs[i].nkernel;
      if (recs[i].nkernel > 0) {
         copy[i].kernel = xmalloc_array(recs[i].nkernel, sizeof(vlog_node_t));
         memcpy(copy[i].kernel, recs[i].kernel,
                recs[i].nkernel * sizeof(vlog_node_t));
      }
   }
   return copy;
}

void mir_elab_meta_free(mir_elab_meta_t *m)
{
   if (m == NULL)
      return;
   free_kernel_recs(m->recs, m->nrecs);
   free(m);
}

void mir_persist_attach_elab_meta(mir_context_t *mc,
                                  const svsim_plan_kernel_rec_t *recs,
                                  unsigned nrecs, const mir_persist_fp_t *fp,
                                  const uint8_t fp_digest[32])
{
   mir_elab_meta_free(mc->elab_meta);

   mir_elab_meta_t *m = xcalloc(sizeof(mir_elab_meta_t));
   m->fp = *fp;
   memcpy(m->fp_digest, fp_digest, 32);
   m->nrecs = nrecs;
   m->recs = clone_kernel_recs(recs, nrecs);
   mc->elab_meta = m;
}

bool mir_persist_has_elab_meta(mir_context_t *mc)
{
   return mc != NULL && mc->elab_meta != NULL;
}

bool mir_persist_fp_matches_context(mir_context_t *mc, tree_t top,
                                    cover_data_t *cover)
{
   if (mc == NULL || mc->elab_meta == NULL)
      return false;

   mir_persist_fp_t active;
   uint8_t digest[32];
   mir_persist_fp_collect(&active, digest, top, cover, false);

   // Ignore stats/lower-verbose flags for in-memory single-command -e -r reuse
   // because lowering already ran during the -e step of this same process.
   mir_persist_fp_t saved = mc->elab_meta->fp;
   saved.opt_flags &= ~(MIR_FP_SVSIM_STATS | MIR_FP_LOWER_VERBOSE);
   active.opt_flags &= ~(MIR_FP_SVSIM_STATS | MIR_FP_LOWER_VERBOSE);
   if (memcmp(&saved, &active, offsetof(mir_persist_fp_t, build_id_sha256)) != 0)
      return false;
   return memcmp(saved.build_id_sha256, active.build_id_sha256, 32) == 0;
}

void mir_replay_svsim_plan(mir_context_t *mc, svsim_plan_t *plan)
{
   if (mc == NULL || plan == NULL)
      return;

   if (mc->persist != NULL && mc->persist->nplan_recs > 0)
      svsim_plan_replay_kernels(plan, mc->persist->plan_recs,
                                mc->persist->nplan_recs);
   else if (mc->elab_meta != NULL && mc->elab_meta->nrecs > 0)
      svsim_plan_replay_kernels(plan, mc->elab_meta->recs,
                                mc->elab_meta->nrecs);
}

////////////////////////////////////////////////////////////////////////////////
// Byte buffer helpers

typedef struct {
   uint8_t *data;
   size_t   len;
   size_t   cap;
} pb_wr_t;

static void pb_wr_reserve(pb_wr_t *w, size_t extra)
{
   if (w->len + extra <= w->cap)
      return;

   size_t ncap = MAX(256u, w->cap * 2);
   while (ncap < w->len + extra)
      ncap *= 2;
   w->data = xrealloc(w->data, ncap);
   w->cap = ncap;
}

static inline void pb_wr_bytes(pb_wr_t *w, const void *src, size_t n)
{
   if (n == 0)
      return;
   if (unlikely(w->len + n > w->cap))
      pb_wr_reserve(w, n);
   memcpy(w->data + w->len, src, n);
   w->len += n;
}

static inline void pb_wr_u8(pb_wr_t *w, uint8_t v)
{
   if (unlikely(w->len >= w->cap))
      pb_wr_reserve(w, 1);
   w->data[w->len++] = v;
}

static inline void pb_wr_u16(pb_wr_t *w, uint16_t v)
{
   if (unlikely(w->len + 2 > w->cap))
      pb_wr_reserve(w, 2);
   memcpy(w->data + w->len, &v, 2);
   w->len += 2;
}

static inline void pb_wr_u32(pb_wr_t *w, uint32_t v)
{
   if (unlikely(w->len + 4 > w->cap))
      pb_wr_reserve(w, 4);
   memcpy(w->data + w->len, &v, 4);
   w->len += 4;
}

static inline void pb_wr_u64(pb_wr_t *w, uint64_t v)
{
   if (unlikely(w->len + 8 > w->cap))
      pb_wr_reserve(w, 8);
   memcpy(w->data + w->len, &v, 8);
   w->len += 8;
}

static inline void pb_wr_uint(pb_wr_t *w, uint64_t v)
{
   if (unlikely(w->len + 10 > w->cap))
      pb_wr_reserve(w, 10);
   uint8_t *p = w->data + w->len;
   if (likely(v < 128u)) {
      p[0] = (uint8_t)v;
      w->len += 1;
   }
   else if (likely(v < 16384u)) {
      p[0] = (uint8_t)(v | 0x80u);
      p[1] = (uint8_t)(v >> 7);
      w->len += 2;
   }
   else {
      unsigned n = 0;
      do {
         uint8_t b = (uint8_t)(v & 0x7fu);
         v >>= 7;
         if (v != 0)
            b |= 0x80u;
         p[n++] = b;
      } while (v != 0);
      w->len += n;
   }
}

static inline void pb_wr_int(pb_wr_t *w, int64_t v)
{
   if (unlikely(w->len + 10 > w->cap))
      pb_wr_reserve(w, 10);
   uint8_t *p = w->data + w->len;
   if (likely(v >= -64 && v < 64)) {
      p[0] = (uint8_t)(v & 0x7f);
      w->len += 1;
      return;
   }
   unsigned n = 0;
   bool more = true;
   while (more) {
      uint8_t b = (uint8_t)(v & 0x7f);
      v >>= 7;
      if ((v == 0 && !(b & 0x40)) || (v == -1 && (b & 0x40)))
         more = false;
      else
         b |= 0x80u;
      p[n++] = b;
   }
   w->len += n;
}

typedef struct {
   const uint8_t *data;
   size_t         len;
   size_t         pos;
   bool           err;
} pb_rd_t;

static inline void pb_rd_bytes(pb_rd_t *r, void *dst, size_t n)
{
   if (r->err || n > r->len - r->pos) {
      r->err = true;
      return;
   }
   if (n > 0) {
      memcpy(dst, r->data + r->pos, n);
      r->pos += n;
   }
}

static inline uint8_t pb_rd_u8(pb_rd_t *r)
{
   if (likely(!r->err && r->pos < r->len))
      return r->data[r->pos++];
   r->err = true;
   return 0;
}

static inline uint16_t pb_rd_u16(pb_rd_t *r)
{
   if (likely(!r->err && r->len - r->pos >= 2)) {
      uint16_t v;
      memcpy(&v, r->data + r->pos, 2);
      r->pos += 2;
      return v;
   }
   r->err = true;
   return 0;
}

static inline uint32_t pb_rd_u32(pb_rd_t *r)
{
   if (likely(!r->err && r->len - r->pos >= 4)) {
      uint32_t v;
      memcpy(&v, r->data + r->pos, 4);
      r->pos += 4;
      return v;
   }
   r->err = true;
   return 0;
}

static inline uint64_t pb_rd_u64(pb_rd_t *r)
{
   if (likely(!r->err && r->len - r->pos >= 8)) {
      uint64_t v;
      memcpy(&v, r->data + r->pos, 8);
      r->pos += 8;
      return v;
   }
   r->err = true;
   return 0;
}

static uint64_t pb_rd_uint_slow(pb_rd_t *r, uint64_t v, unsigned shift)
{
   for (;;) {
      if (r->err || r->pos >= r->len || shift >= 64) {
         r->err = true;
         return 0;
      }
      const uint8_t b = r->data[r->pos++];
      v |= (uint64_t)(b & 0x7fu) << shift;
      if (!(b & 0x80u))
         return v;
      shift += 7;
   }
}

static inline uint64_t pb_rd_uint(pb_rd_t *r)
{
   if (likely(!r->err && r->pos < r->len)) {
      const uint8_t b0 = r->data[r->pos++];
      if (likely(!(b0 & 0x80u)))
         return b0;
      if (likely(r->pos < r->len)) {
         const uint8_t b1 = r->data[r->pos++];
         const uint64_t v = (uint64_t)(b0 & 0x7fu)
            | ((uint64_t)(b1 & 0x7fu) << 7);
         if (likely(!(b1 & 0x80u)))
            return v;
         return pb_rd_uint_slow(r, v, 14);
      }
   }
   return pb_rd_uint_slow(r, 0, 0);
}

static int64_t pb_rd_int_slow(pb_rd_t *r)
{
   uint64_t v = 0;
   unsigned shift = 0;
   uint8_t b = 0;
   for (;;) {
      if (r->err || r->pos >= r->len || shift >= 64) {
         r->err = true;
         return 0;
      }
      b = r->data[r->pos++];
      v |= (uint64_t)(b & 0x7fu) << shift;
      shift += 7;
      if (!(b & 0x80u))
         break;
   }
   if (shift < 64 && (b & 0x40u))
      v |= (~UINT64_C(0)) << shift;
   return (int64_t)v;
}

static inline int64_t pb_rd_int(pb_rd_t *r)
{
   if (likely(!r->err && r->pos < r->len)) {
      const uint8_t b0 = r->data[r->pos];
      if (likely(!(b0 & 0x80u))) {
         r->pos++;
         return (int64_t)((int8_t)(b0 << 1)) >> 1;
      }
   }
   return pb_rd_int_slow(r);
}

static bool persist_pread_all(int fd, void *buf, size_t len, uint64_t off)
{
   uint8_t *dst = buf;
   size_t done = 0;
   while (done < len) {
#ifdef __MINGW32__
      if (_lseeki64(fd, (int64_t)(off + done), SEEK_SET) < 0)
         return false;
      const int n = _read(fd, dst + done, (unsigned)(len - done));
#else
      const ssize_t n = pread(fd, dst + done, len - done, (off_t)(off + done));
#endif
      if (n < 0) {
         if (errno == EINTR)
            continue;
         return false;
      }
      if (n == 0)
         return false;
      done += (size_t)n;
   }
   return true;
}

static bool persist_pwrite_all(int fd, const void *buf, size_t len,
                               uint64_t off)
{
   const uint8_t *src = buf;
   size_t done = 0;
   while (done < len) {
#ifdef __MINGW32__
      if (_lseeki64(fd, (int64_t)(off + done), SEEK_SET) < 0)
         return false;
      const int n = _write(fd, src + done, (unsigned)(len - done));
#else
      const ssize_t n = pwrite(fd, src + done, len - done,
                               (off_t)(off + done));
#endif
      if (n < 0) {
         if (errno == EINTR)
            continue;
         return false;
      }
      if (n == 0)
         return false;
      done += (size_t)n;
   }
   return true;
}

static bool persist_fwrite_all(FILE *fp, const void *buf, size_t len)
{
   if (len == 0)
      return true;
   return fwrite(buf, 1, len, fp) == len;
}

static bool zstd_compress_buf(ZSTD_CCtx *cctx, const void *raw, size_t raw_len,
                              void **out_buf, size_t *out_len)
{
   const size_t bound = ZSTD_compressBound(raw_len);
   void *comp = xmalloc(MAX(bound, 1u));
   const size_t rc = ZSTD_compressCCtx(
      cctx, comp, MAX(bound, 1u), raw_len > 0 ? raw : "", raw_len,
      MIR_PERSIST_ZSTD_LEVEL);
   if (ZSTD_isError(rc)) {
      free(comp);
      return false;
   }
   *out_buf = comp;
   *out_len = rc;
   return true;
}

static bool zstd_decompress_buf(const void *comp, size_t comp_len,
                                size_t raw_len, void **out_buf)
{
   void *raw = xmalloc(MAX(raw_len, 1u));
   const size_t rc = ZSTD_decompress(raw, raw_len, comp, comp_len);
   if (ZSTD_isError(rc) || rc != raw_len) {
      free(raw);
      return false;
   }
   *out_buf = raw;
   return true;
}

////////////////////////////////////////////////////////////////////////////////
// Writer symbol, file, object, and type tables

typedef struct {
   ident_t   module;
   ptrdiff_t offset;
} persist_obj_rec_t;

typedef struct {
   uint32_t str_idx;
} persist_file_rec_t;

typedef struct {
   uint16_t class;
   uint16_t repr;
   uint64_t a;
   uint64_t b;
   uint32_t str_idx;
   uint32_t first_field;
   uint32_t count;
} persist_type_rec_t;

typedef struct {
   hash_t                  *str_map;
   A(ident_t)               strs;
   hash_t                  *obj_map;
   A(persist_obj_rec_t)     objs;
   uint32_t                *file_to_idx;
   uint32_t                 file_to_idx_cap;
   A(persist_file_rec_t)    files;
   uint32_t                *type_to_dense;
   uint32_t                 type_to_dense_cap;
   uint8_t                 *type_visited;
   A(persist_type_rec_t)    types;
   A(uint32_t)              rec_fields;
   mir_context_t           *mc;
   mir_unit_t              *tmp_mu;
   bool                     abort_non_persist;
} write_tabs_t;

static uint32_t wr_str(write_tabs_t *t, ident_t id)
{
   if (id == NULL)
      return 0;

   void *existing = hash_get(t->str_map, id);
   if (existing != NULL)
      return (uint32_t)(uintptr_t)existing;

   const uint32_t idx = t->strs.count;
   APUSH(t->strs, id);
   hash_put(t->str_map, id, (void *)(uintptr_t)idx);
   return idx;
}

static uint32_t wr_str_ro(const write_tabs_t *t, ident_t id)
{
   if (id == NULL)
      return 0;
   void *p = hash_get(t->str_map, id);
   assert(p != NULL);
   return (uint32_t)(uintptr_t)p;
}

static uint32_t wr_obj(write_tabs_t *t, object_t *obj)
{
   if (obj == NULL)
      return 0;

   void *existing = hash_get(t->obj_map, obj);
   if (existing != NULL)
      return (uint32_t)(uintptr_t)existing;

   if (!object_has_persistent_locus(obj)) {
      t->abort_non_persist = true;
      return 0;
   }

   ident_t mod = NULL;
   ptrdiff_t off = 0;
   object_locus(obj, &mod, &off);
   if (mod == NULL) {
      t->abort_non_persist = true;
      return 0;
   }

   (void)wr_str(t, mod);

   const uint32_t idx = t->objs.count;
   persist_obj_rec_t rec = { .module = mod, .offset = off };
   APUSH(t->objs, rec);
   hash_put(t->obj_map, obj, (void *)(uintptr_t)idx);
   return idx;
}

static uint32_t wr_obj_ro(const write_tabs_t *t, object_t *obj)
{
   if (obj == NULL)
      return 0;
   void *p = hash_get(t->obj_map, obj);
   assert(p != NULL);
   return (uint32_t)(uintptr_t)p;
}

static uint32_t wr_file(write_tabs_t *t, const loc_t *loc)
{
   if (loc == NULL || loc->file_ref == FILE_INVALID)
      return 0;

   const uint32_t fref = loc->file_ref;
   if (fref >= t->file_to_idx_cap) {
      const uint32_t old_cap = t->file_to_idx_cap;
      const uint32_t ncap = MAX(64u, MAX(fref + 1u, old_cap * 2u));
      t->file_to_idx = xrealloc_array(t->file_to_idx, ncap, sizeof(uint32_t));
      memset(t->file_to_idx + old_cap, '\0',
             (ncap - old_cap) * sizeof(uint32_t));
      t->file_to_idx_cap = ncap;
   }
   if (t->file_to_idx[fref] != 0)
      return t->file_to_idx[fref];

   const char *fname = loc_file_str(loc);
   if (fname == NULL)
      return 0;

   const uint32_t sidx = wr_str(t, ident_new(fname));
   const uint32_t idx = t->files.count;
   persist_file_rec_t rec = { .str_idx = sidx };
   APUSH(t->files, rec);
   t->file_to_idx[fref] = idx;
   return idx;
}

static uint32_t wr_file_ro(const write_tabs_t *t, const loc_t *loc)
{
   if (loc == NULL || loc->file_ref == FILE_INVALID)
      return 0;
   assert(loc->file_ref < t->file_to_idx_cap);
   return t->file_to_idx[loc->file_ref];
}

static uint32_t wr_type(write_tabs_t *t, mir_type_t type)
{
   if (mir_is_null(type))
      return 0;

   assert(type.tag == MIR_TAG_TYPE);
   const uint32_t id = type.id;
   assert(id < t->type_to_dense_cap);

   if (t->type_visited[id])
      return t->type_to_dense[id];

   t->type_visited[id] = 1;
   const type_data_t *td = mir_type_data(t->tmp_mu, type);

   persist_type_rec_t rec = {
      .class = (uint16_t)td->class,
      .repr  = (uint16_t)td->repr,
   };

   switch (td->class) {
   case _MIR_INVALID_TYPE:
   case MIR_TYPE_OFFSET:
   case MIR_TYPE_LOCUS:
   case MIR_TYPE_OPAQUE:
   case MIR_TYPE_TRIGGER:
      break;
   case MIR_TYPE_INT:
      rec.a = (uint64_t)td->u.intg.low;
      rec.b = (uint64_t)td->u.intg.high;
      break;
   case MIR_TYPE_REAL:
      rec.a = FLOAT_BITS(td->u.real.low);
      rec.b = FLOAT_BITS(td->u.real.high);
      break;
   case MIR_TYPE_POINTER:
      rec.a = wr_type(t, td->u.pointer);
      break;
   case MIR_TYPE_CARRAY:
      rec.a = td->u.carray.size;
      rec.b = wr_type(t, td->u.carray.elem);
      break;
   case MIR_TYPE_UARRAY:
      rec.a = td->u.uarray.dims;
      rec.b = wr_type(t, td->u.uarray.elem);
      break;
   case MIR_TYPE_SIGNAL:
      rec.a = wr_type(t, td->u.signal.base);
      break;
   case MIR_TYPE_ACCESS:
      rec.a = wr_type(t, td->u.access.to);
      break;
   case MIR_TYPE_CLOSURE:
      rec.a = wr_type(t, td->u.closure.rtype);
      break;
   case MIR_TYPE_RESOLUTION:
   case MIR_TYPE_FILE:
      rec.a = wr_type(t, td->u.base);
      break;
   case MIR_TYPE_CONTEXT:
      rec.str_idx = wr_str(t, td->u.context);
      break;
   case MIR_TYPE_VEC2:
   case MIR_TYPE_VEC4:
      rec.a = td->u.vec.size;
      rec.b = td->u.vec.issigned ? 1u : 0u;
      break;
   case MIR_TYPE_RECORD:
      {
         rec.str_idx = wr_str(t, td->u.record.name);
         rec.count = td->u.record.count;
         uint32_t *fids LOCAL = rec.count > 0
            ? xmalloc_array(rec.count, sizeof(uint32_t)) : NULL;
         for (unsigned i = 0; i < rec.count; i++)
            fids[i] = wr_type(t, td->u.record.fields[i]);
         rec.first_field = t->rec_fields.count;
         for (unsigned i = 0; i < rec.count; i++)
            APUSH(t->rec_fields, fids[i]);
      }
      break;
   }

   const uint32_t didx = t->types.count;
   APUSH(t->types, rec);
   t->type_to_dense[id] = didx;
   return didx;
}

static inline uint32_t wr_type_ro(const write_tabs_t *t, mir_type_t type)
{
   if (mir_is_null(type))
      return 0;
   assert(type.tag == MIR_TAG_TYPE && type.id < t->type_to_dense_cap);
   return t->type_to_dense[type.id];
}

////////////////////////////////////////////////////////////////////////////////
// Unit inventory & serialization

typedef struct {
   ident_t              name;
   void                *tagged;
   persist_unit_state_t state;
   bool                 lazy_candidate;
   bool                 hash_valid;
   bool                 has_loci;
   uint8_t              digest[32];
   uint64_t             out_off;
   void                *comp_buf;
   size_t               comp_len;
   size_t               raw_len;
   uint64_t             tmp_off;
   uint32_t             adler32;
   uint32_t             shape_obj_idx;
   uint8_t              unit_kind;
   uint8_t              unit_flags;
} wr_unit_t;

typedef struct {
   ident_t         name;
   ident_t         parent;
   object_t       *object;
   mir_unit_kind_t kind;
   int             cb_id;
} wr_defer_t;

typedef struct {
   write_tabs_t *tabs;
   A(wr_unit_t)  units;
   A(wr_defer_t) defers;
   hash_t       *name_to_unit;
} wr_collect_t;

static wr_collect_t *active_wr_collect = NULL;

static int persist_cb_id(mir_lower_fn_t fn)
{
   if (fn == NULL)
      return 0;

   const int vid = vlog_lower_persist_cb_id(fn);
   if (vid != 0)
      return vid;

   if (fn == vhdl_lower_deferred)
      return VLOG_PERSIST_CB_VHDL_FIRST;
   if (fn == vhdl_lower_predef)
      return VLOG_PERSIST_CB_VHDL_FIRST + 1;
   if (fn == vhdl_lower_image_helper)
      return VLOG_PERSIST_CB_VHDL_FIRST + 2;

   return 0;
}

static mir_lower_fn_t persist_cb_fn(int id)
{
   if (id == VLOG_PERSIST_CB_VHDL_FIRST)
      return vhdl_lower_deferred;
   if (id == VLOG_PERSIST_CB_VHDL_FIRST + 1)
      return vhdl_lower_predef;
   if (id == VLOG_PERSIST_CB_VHDL_FIRST + 2)
      return vhdl_lower_image_helper;

   return vlog_lower_persist_cb_fn(id);
}

static void collect_unit_cb(const void *key, void *value)
{
   wr_collect_t *c = active_wr_collect;
   ident_t name = (ident_t)key;

   switch (pointer_tag(value)) {
   case UNIT_GENERATED:
      {
         mir_unit_t *mu = untag_pointer(value, mir_unit_t);
         if (mu->kind == MIR_UNIT_THUNK)
            return;

         wr_unit_t u = {
            .name      = name,
            .tagged    = value,
            .state     = PERSIST_UNIT_GENERATED,
            .unit_kind = (uint8_t)mu->kind,
         };
         const unsigned idx = c->units.count;
         APUSH(c->units, u);
         hash_put(c->name_to_unit, name, (void *)(uintptr_t)(idx + 1u));
      }
      break;
   case UNIT_FREED:
      {
         mir_shape_t *sh = untag_pointer(value, mir_shape_t);
         wr_unit_t u = {
            .name      = name,
            .tagged    = value,
            .state     = PERSIST_UNIT_FREED,
            .unit_kind = (uint8_t)sh->kind,
         };
         const unsigned idx = c->units.count;
         APUSH(c->units, u);
         hash_put(c->name_to_unit, name, (void *)(uintptr_t)(idx + 1u));
      }
      break;
   case UNIT_DEFERRED:
      {
         deferred_unit_t *du = untag_pointer(value, deferred_unit_t);
         wr_defer_t d = {
            .name   = du->name,
            .parent = du->parent,
            .object = du->object,
            .kind   = du->kind,
            .cb_id  = persist_cb_id(du->fn),
         };
         APUSH(c->defers, d);
      }
      break;
   case UNIT_LAZY_PERSIST:
      fatal_trace("cannot re-persist MIR context with unloaded lazy stubs");
   }
}

static int cmp_wr_unit_by_name(const void *a, const void *b)
{
   const wr_unit_t *ua = a, *ub = b;
   if (ua->name == ub->name)
      return 0;
   if (ua->name == NULL)
      return -1;
   if (ub->name == NULL)
      return 1;
   return strcmp(istr(ua->name), istr(ub->name));
}

static int cmp_wr_defer_by_name(const void *a, const void *b)
{
   const wr_defer_t *da = a, *db = b;
   if (da->name == db->name)
      return 0;
   if (da->name == NULL)
      return -1;
   if (db->name == NULL)
      return 1;
   return strcmp(istr(da->name), istr(db->name));
}

static void wr_scan_objmap(write_tabs_t *t, hash_t *objmap)
{
   if (objmap == NULL)
      return;

   const void *key;
   void *value;
   for (hash_iter_t it = HASH_BEGIN; hash_iter(objmap, &it, &key, &value); ) {
      if (key == NULL) {
         t->abort_non_persist = true;
         return;
      }

      if (key == well_known(W_COUNTERS))
         (void)wr_str(t, (ident_t)key);
      else {
         object_t *obj = object_from_raw_ptr(key);
         if (obj != NULL)
            (void)wr_obj(t, obj);
         else
            (void)wr_str(t, (ident_t)key);
      }

      mir_value_t mv = { .bits = (uintptr_t)value };
      if (mv.tag == MIR_TAG_TYPE)
         (void)wr_type(t, (mir_type_t){ .bits = mv.bits });
   }
}

static void wr_scan_shape(write_tabs_t *t, const mir_shape_t *sh)
{
   (void)wr_str(t, sh->name);
   if (sh->parent != NULL)
      (void)wr_str(t, sh->parent->name);
   (void)wr_type(t, sh->type);
   for (unsigned i = 0; i < sh->num_slots; i++) {
      (void)wr_str(t, sh->slots[i].name);
      (void)wr_type(t, sh->slots[i].type);
      (void)wr_type(t, sh->slots[i].pointer);
   }
   wr_scan_objmap(t, sh->objmap);
}

static void wr_scan_unit(write_tabs_t *t, const mir_unit_t *mu)
{
   (void)wr_str(t, mu->name);
   if (mu->parent != NULL)
      (void)wr_str(t, mu->parent->name);
   if (mu->deferred_parent != NULL)
      (void)wr_str(t, mu->deferred_parent);
   if (mu->object != NULL)
      (void)wr_obj(t, mu->object);
   (void)wr_type(t, mu->result);

   for (unsigned i = 0; i < mu->params.count; i++) {
      (void)wr_str(t, mu->params.items[i].name);
      (void)wr_type(t, mu->params.items[i].type);
   }
   for (unsigned i = 0; i < mu->vars.count; i++) {
      (void)wr_str(t, mu->vars.items[i].name);
      (void)wr_type(t, mu->vars.items[i].type);
      (void)wr_type(t, mu->vars.items[i].pointer);
   }
   for (unsigned i = 0; i < mu->linkage.count; i++)
      (void)wr_str(t, mu->linkage.items[i]);
   for (unsigned i = 0; i < mu->extvars.count; i++)
      (void)wr_str(t, mu->extvars.items[i]);

   for (unsigned b = 0; b < mu->blocks.count; b++)
      (void)wr_file(t, &(mu->blocks.items[b].last_loc));

   for (unsigned i = 0; i < mu->num_nodes; i++) {
      const node_data_t *nd = &(mu->nodes[i]);
      if (nd->op == _MIR_DELETED_OP)
         continue;

      (void)wr_type(t, nd->type);
      (void)wr_file(t, &(nd->loc));

      if (nd->nargs > 0) {
         const mir_value_t *args = (nd->nargs <= MIR_INLINE_ARGS)
            ? nd->args : (mu->argspill + nd->spilloff);
         for (unsigned a = 0; a < nd->nargs; a++) {
            if (args[a].tag == MIR_TAG_TYPE)
               (void)wr_type(t, (mir_type_t){ .bits = args[a].bits });
         }
      }
      else if (nd->op == MIR_OP_DEBUG_LOCUS && nd->locus != NULL)
         (void)wr_obj(t, nd->locus);
   }

   wr_scan_objmap(t, mu->objmap);
   if (mu->shape != NULL)
      wr_scan_shape(t, mu->shape);
}

static void wr_scan_vlog_state(write_tabs_t *t, const vlog_persist_state_t *vs)
{
   for (unsigned i = 0; i < vs->nclasses; i++) {
      (void)wr_str(t, vs->classes[i].name);
      (void)wr_obj(t, vlog_to_object(vs->classes[i].node));
   }
   for (unsigned i = 0; i < vs->nscopes; i++)
      (void)wr_str(t, vs->scopes[i]);
   for (unsigned i = 0; i < vs->nspec_scopes; i++) {
      (void)wr_str(t, vs->spec_scopes[i].name);
      (void)wr_obj(t, vlog_to_object(vs->spec_scopes[i].node));
   }
   for (unsigned i = 0; i < vs->niface_bodies; i++) {
      (void)wr_str(t, vs->iface_bodies[i].name);
      (void)wr_obj(t, vlog_to_object(vs->iface_bodies[i].node));
   }

   const vlog_node_t *lists[6] = {
      vs->multi_driver_nets,
      vs->assigned_nets,
      vs->forced_decls,
      vs->scanned_driver_bodies,
      vs->checked_input_mods,
      vs->driven_input_ports,
   };
   const unsigned counts[6] = {
      vs->nmulti_driver_nets,
      vs->nassigned_nets,
      vs->nforced_decls,
      vs->nscanned_driver_bodies,
      vs->nchecked_input_mods,
      vs->ndriven_input_ports,
   };
   for (int k = 0; k < 6; k++) {
      for (unsigned i = 0; i < counts[k]; i++)
         (void)wr_obj(t, vlog_to_object(lists[k][i]));
   }
   for (unsigned i = 0; i < vs->nengine_procs; i++) {
      (void)wr_str(t, vs->engine_procs[i].root);
      (void)wr_str(t, vs->engine_procs[i].stmt);
   }
   for (unsigned i = 0; i < vs->ngen_parents; i++) {
      (void)wr_str(t, vs->gen_parents[i].qual);
      (void)wr_str(t, vs->gen_parents[i].parent);
   }
}

#define LOC_CACHE_SIZE 256

typedef struct {
   uint32_t file_ref;
   uint32_t first_line;
   uint32_t first_column;
   uint8_t  line_delta;
   uint8_t  column_delta;
   bool     is_protected;
   bool     valid;
   uint8_t  len;
   uint8_t  bytes[32];
} loc_cache_entry_t;

static void wr_emit_loc(const write_tabs_t *t, pb_wr_t *w, const loc_t *loc,
                        loc_cache_entry_t *cache)
{
   if (loc->file_ref == FILE_INVALID) {
      pb_wr_uint(w, 0);
      return;
   }
   const bool prot = loc_is_protected(loc);
   const loc_t outer = prot ? loc_outer_loc(loc) : *loc;
   const uint32_t hash = (loc->file_ref * 2654435761u)
      ^ (outer.first_line * 40503u) ^ (outer.first_column * 17u)
      ^ (loc->line_delta << 8) ^ loc->column_delta ^ (prot ? 0x5a5a0000u : 0);
   loc_cache_entry_t *e = &(cache[hash & (LOC_CACHE_SIZE - 1u)]);
   if (likely(e->valid && e->file_ref == loc->file_ref
              && e->first_line == outer.first_line
              && e->first_column == outer.first_column
              && e->line_delta == loc->line_delta
              && e->column_delta == loc->column_delta
              && e->is_protected == prot)) {
      pb_wr_bytes(w, e->bytes, e->len);
      return;
   }
   const size_t start = w->len;
   const uint32_t fidx = wr_file_ro(t, loc);
   pb_wr_uint(w, fidx);
   if (fidx != 0) {
      if (prot) {
         pb_wr_uint(w, outer.first_line);
         pb_wr_uint(w, 0);
         pb_wr_u8(w, 0);
         pb_wr_u8(w, 0);
      }
      else {
         pb_wr_uint(w, loc->first_line);
         pb_wr_uint(w, loc->first_column);
         pb_wr_u8(w, (uint8_t)loc->line_delta);
         pb_wr_u8(w, (uint8_t)loc->column_delta);
      }
   }
   const size_t n = w->len - start;
   if (n <= sizeof(e->bytes)) {
      e->file_ref = loc->file_ref;
      e->first_line = outer.first_line;
      e->first_column = outer.first_column;
      e->line_delta = loc->line_delta;
      e->column_delta = loc->column_delta;
      e->is_protected = prot;
      e->valid = true;
      e->len = (uint8_t)n;
      memcpy(e->bytes, w->data + start, n);
   }
}

static void wr_emit_value(const write_tabs_t *t, pb_wr_t *w, mir_value_t v)
{
   pb_wr_u8(w, (uint8_t)v.tag);
   if (v.tag == MIR_TAG_TYPE)
      pb_wr_uint(w, wr_type_ro(t, (mir_type_t){ .bits = v.bits }));
   else if (v.tag != MIR_TAG_NULL)
      pb_wr_uint(w, v.id);
}

static void wr_emit_objmap(const write_tabs_t *t, pb_wr_t *w, hash_t *objmap)
{
   const unsigned n = hash_members(objmap);
   pb_wr_uint(w, n);

   unsigned emitted = 0;
   const void *key;
   void *value;
   for (hash_iter_t it = HASH_BEGIN; hash_iter(objmap, &it, &key, &value); ) {
      if (key == well_known(W_COUNTERS)) {
         pb_wr_u8(w, PERSIST_KEY_IDENT);
         pb_wr_uint(w, wr_str_ro(t, (ident_t)key));
      }
      else {
         object_t *obj = object_from_raw_ptr(key);
         if (obj != NULL) {
            pb_wr_u8(w, PERSIST_KEY_OBJ);
            pb_wr_uint(w, wr_obj_ro(t, obj));
         }
         else {
            pb_wr_u8(w, PERSIST_KEY_IDENT);
            pb_wr_uint(w, wr_str_ro(t, (ident_t)key));
         }
      }
      mir_value_t mv = { .bits = (uintptr_t)value };
      wr_emit_value(t, w, mv);
      emitted++;
   }
   assert(emitted == n);
   (void)emitted;
}

static void wr_emit_shape(const write_tabs_t *t, pb_wr_t *w,
                          const mir_shape_t *sh)
{
   pb_wr_uint(w, wr_str_ro(t, sh->name));
   pb_wr_uint(w, sh->parent != NULL ? wr_str_ro(t, sh->parent->name) : 0);
   pb_wr_uint(w, wr_type_ro(t, sh->type));
   pb_wr_u8(w, (uint8_t)sh->kind);
   pb_wr_uint(w, sh->num_slots);

   for (unsigned i = 0; i < sh->num_slots; i++) {
      pb_wr_uint(w, wr_str_ro(t, sh->slots[i].name));
      pb_wr_uint(w, wr_type_ro(t, sh->slots[i].type));
      pb_wr_uint(w, wr_type_ro(t, sh->slots[i].pointer));
   }

   pb_wr_u8(w, sh->objmap != NULL ? 1 : 0);
   if (sh->objmap != NULL)
      wr_emit_objmap(t, w, sh->objmap);
}

static void wr_emit_unit_payload(const write_tabs_t *t, pb_wr_t *w,
                                 const mir_unit_t *mu)
{
   loc_cache_entry_t loc_cache[LOC_CACHE_SIZE];
   memset(loc_cache, 0, sizeof(loc_cache));
   pb_wr_u8(w, (uint8_t)mu->kind);
   uint8_t uflags = 0;
   if (mu->vregs != NULL)
      uflags |= MIR_PERSIST_HAS_VREGS;
   if (mu->shape != NULL)
      uflags |= MIR_PERSIST_HAS_SHAPE;
#ifdef DEBUG
   if (mu->comments != NULL)
      uflags |= MIR_PERSIST_HAS_COMMENTS;
#endif
   pb_wr_u8(w, uflags);

   pb_wr_uint(w, wr_str_ro(t, mu->name));
   pb_wr_uint(w, mu->parent != NULL ? wr_str_ro(t, mu->parent->name) : 0);
   pb_wr_uint(w, wr_str_ro(t, mu->deferred_parent));
   pb_wr_uint(w, wr_obj_ro(t, mu->object));
   pb_wr_uint(w, wr_type_ro(t, mu->result));

   pb_wr_uint(w, mu->params.count);
   for (unsigned i = 0; i < mu->params.count; i++) {
      const param_data_t *pd = &(mu->params.items[i]);
      pb_wr_uint(w, wr_str_ro(t, pd->name));
      pb_wr_uint(w, wr_type_ro(t, pd->type));
      pb_wr_uint(w, pd->stamp.bits);
   }

   pb_wr_uint(w, mu->vars.count);
   for (unsigned i = 0; i < mu->vars.count; i++) {
      const var_data_t *vd = &(mu->vars.items[i]);
      pb_wr_uint(w, wr_str_ro(t, vd->name));
      pb_wr_uint(w, wr_type_ro(t, vd->type));
      pb_wr_uint(w, vd->stamp.bits);
      pb_wr_uint(w, wr_type_ro(t, vd->pointer));
      pb_wr_uint(w, (uint32_t)vd->flags);
   }

   pb_wr_uint(w, mu->stamps.count);
   for (unsigned i = 0; i < mu->stamps.count; i++) {
      const stamp_data_t *sd = &(mu->stamps.items[i]);
      pb_wr_u8(w, (uint8_t)sd->kind);
      pb_wr_u32(w, sd->hash);
      switch (sd->kind) {
      case _MIR_INVALID_STAMP:
         break;
      case MIR_STAMP_INT:
         pb_wr_int(w, sd->u.intg.low);
         pb_wr_int(w, sd->u.intg.high);
         break;
      case MIR_STAMP_REAL:
         pb_wr_u64(w, FLOAT_BITS(sd->u.real.low));
         pb_wr_u64(w, FLOAT_BITS(sd->u.real.high));
         break;
      case MIR_STAMP_POINTER:
         pb_wr_u8(w, (uint8_t)sd->u.pointer.memory);
         pb_wr_uint(w, sd->u.pointer.elem.bits);
         break;
      }
   }

   pb_wr_uint(w, mu->linkage.count);
   for (unsigned i = 0; i < mu->linkage.count; i++)
      pb_wr_uint(w, wr_str_ro(t, mu->linkage.items[i]));

   pb_wr_uint(w, mu->extvars.count);
   for (unsigned i = 0; i < mu->extvars.count; i++)
      pb_wr_uint(w, wr_str_ro(t, mu->extvars.items[i]));

   pb_wr_uint(w, mu->blocks.count);
   for (unsigned b = 0; b < mu->blocks.count; b++) {
      const block_data_t *bd = &(mu->blocks.items[b]);
      pb_wr_uint(w, bd->num_nodes);
      pb_wr_int(w, bd->gap_pos);
      wr_emit_loc(t, w, &(bd->last_loc), loc_cache);
      for (unsigned i = 0; i < bd->num_nodes; i++)
         pb_wr_uint(w, bd->nodes[i]);
   }

   pb_wr_uint(w, mu->num_nodes);
   for (unsigned i = 0; i < mu->num_nodes; i++) {
      const node_data_t *nd = &(mu->nodes[i]);
      pb_wr_uint(w, (uint32_t)nd->op);
      if (nd->op == _MIR_DELETED_OP)
         continue;

      pb_wr_uint(w, wr_type_ro(t, nd->type));
      pb_wr_uint(w, nd->stamp.bits);
      pb_wr_uint(w, nd->nargs);
      wr_emit_loc(t, w, &(nd->loc), loc_cache);

      if (nd->nargs > 0) {
         const mir_value_t *args = (nd->nargs <= MIR_INLINE_ARGS)
            ? nd->args : (mu->argspill + nd->spilloff);
         for (unsigned a = 0; a < nd->nargs; a++)
            wr_emit_value(t, w, args[a]);
      }
      else {
         switch (nd->op) {
         case MIR_OP_CONST:
            pb_wr_int(w, nd->iconst);
            break;
         case MIR_OP_CONST_REAL:
            pb_wr_u64(w, FLOAT_BITS(nd->dconst));
            break;
         case MIR_OP_CONST_VEC:
            pb_wr_u64(w, nd->bits[0]);
            pb_wr_u64(w, nd->bits[1]);
            break;
         case MIR_OP_CONST_BYTES:
            pb_wr_uint(w, nd->bits[1]);
            if (nd->bits[1] > 0)
               pb_wr_bytes(w, (const void *)(uintptr_t)nd->bits[0],
                           (size_t)nd->bits[1]);
            break;
         case MIR_OP_DEBUG_LOCUS:
            pb_wr_uint(w, wr_obj_ro(t, nd->locus));
            break;
         default:
            break;
         }
      }
   }

   if (uflags & MIR_PERSIST_HAS_VREGS) {
      pb_wr_uint(w, mu->num_vregs);
      for (unsigned i = 0; i < mu->num_nodes; i++) {
         pb_wr_u16(w, mu->vregs[i].first);
         pb_wr_u16(w, mu->vregs[i].width);
      }
   }

#ifdef DEBUG
   if (uflags & MIR_PERSIST_HAS_COMMENTS) {
      const size_t clen = tb_len(mu->comments);
      pb_wr_uint(w, clen);
      pb_wr_bytes(w, tb_get(mu->comments), clen);
   }
#endif

   pb_wr_u8(w, mu->objmap != NULL ? 1 : 0);
   if (mu->objmap != NULL)
      wr_emit_objmap(t, w, mu->objmap);

   if (uflags & MIR_PERSIST_HAS_SHAPE)
      wr_emit_shape(t, w, mu->shape);
}

////////////////////////////////////////////////////////////////////////////////
// Parallel lazy hashing & per-unit compression

typedef struct {
   const write_tabs_t *tabs;
   wr_unit_t          *units;
   unsigned           *lazy_indices;
   unsigned            nlazy;
   unsigned            next_idx;
   bool                failed;
   bool                release;
   int                 lazy_fd;
   uint64_t            lazy_off;
   nvc_lock_t          lazy_mtx;
} lazy_prep_state_t;

static void *lazy_prep_worker(void *arg)
{
   lazy_prep_state_t *st = arg;
   ZSTD_CCtx *cctx = ZSTD_createCCtx();
   if (cctx == NULL) {
      atomic_store(&st->failed, true);
      return NULL;
   }
   pb_wr_t raw = {};

   for (;;) {
      const unsigned wi = atomic_fetch_add(&st->next_idx, 1);
      if (wi >= st->nlazy)
         break;

      wr_unit_t *u = &(st->units[st->lazy_indices[wi]]);
      mir_unit_t *mu = untag_pointer(u->tagged, mir_unit_t);

      bool has_loci = false;
      bool valid;
      if (mu->cache_hash_valid) {
         memcpy(u->digest, mu->cache_hash, 32);
         has_loci = mu->cache_hash_has_loci;
         valid = true;
      }
      else
         valid = mir_unit_cache_hash(mu, u->digest, &has_loci);
      u->hash_valid = valid;
      u->has_loci = has_loci;

      if (!valid || has_loci) {
         u->state = PERSIST_UNIT_GENERATED;
         continue;
      }

      raw.len = 0;
      wr_emit_unit_payload(st->tabs, &raw, mu);
      u->raw_len = raw.len;
      u->adler32 = fbuf_adler32(raw.data, raw.len);

      void *comp = NULL;
      size_t comp_len = 0;
      if (!zstd_compress_buf(cctx, raw.data, raw.len, &comp, &comp_len)) {
         atomic_store(&st->failed, true);
         break;
      }

#ifndef __MINGW32__
      const uint64_t off = atomic_fetch_add(&st->lazy_off, comp_len);
      const bool wrote = persist_pwrite_all(st->lazy_fd, comp, comp_len, off);
#else
      nvc_lock(&st->lazy_mtx);
      const uint64_t off = st->lazy_off;
      const bool wrote = persist_pwrite_all(st->lazy_fd, comp, comp_len, off);
      if (wrote)
         st->lazy_off += comp_len;
      nvc_unlock(&st->lazy_mtx);
#endif
      free(comp);
      if (!wrote) {
         atomic_store(&st->failed, true);
         break;
      }

      u->comp_len = (uint32_t)comp_len;
      u->tmp_off = off;
      u->state = PERSIST_UNIT_LAZY;
      u->unit_flags = MIR_PERSIST_HASH_VALID
         | (mu->vregs != NULL ? MIR_PERSIST_HAS_VREGS : 0);
      u->shape_obj_idx = wr_obj_ro(st->tabs, mu->object);

      if (st->release)
         mir_unit_free_arrays(mu);
   }

   free(raw.data);
   if (cctx != NULL)
      ZSTD_freeCCtx(cctx);
   return NULL;
}

typedef struct {
   const wr_collect_t *col;
   uint8_t            *visited;   // 0=unvisited, 1=visiting, 2=done
   unsigned           *order;
   unsigned            nout;
} topo_state_t;

static void topo_visit(topo_state_t *ts, unsigned idx)
{
   if (ts->visited[idx] != 0)
      return;
   ts->visited[idx] = 1;

   const wr_unit_t *u = &(ts->col->units.items[idx]);
   ident_t parent_name = NULL;
   if (u->state == PERSIST_UNIT_GENERATED) {
      const mir_unit_t *mu = untag_pointer(u->tagged, mir_unit_t);
      if (mu->parent != NULL)
         parent_name = mu->parent->name;
      else if (mu->deferred_parent != NULL)
         parent_name = mu->deferred_parent;
   }
   else if (u->state == PERSIST_UNIT_FREED) {
      const mir_shape_t *sh = untag_pointer(u->tagged, mir_shape_t);
      if (sh->parent != NULL)
         parent_name = sh->parent->name;
   }

   if (parent_name != NULL) {
      void *p = hash_get(ts->col->name_to_unit, parent_name);
      if (p != NULL) {
         const unsigned pidx = (unsigned)(uintptr_t)p - 1u;
         if (pidx < ts->col->units.count)
            topo_visit(ts, pidx);
      }
   }

   ts->visited[idx] = 2;
   ts->order[ts->nout++] = idx;
}

static bool mir_persist_write_file_ex(const char *path, tree_t top,
                                      mir_context_t *mc,
                                      const mir_persist_fp_t *fp,
                                      const uint8_t fp_digest[32],
                                      bool release)
{
   if (path == NULL || mc == NULL || fp == NULL || fp_digest == NULL)
      return false;

   if (error_count() > 0)
      return false;

   const uint32_t elab_csum =
      top != NULL ? arena_checksum(object_arena(tree_to_object(top))) : 0;

   mir_unit_t *tmp_mu = mir_unit_new(mc, NULL, NULL, MIR_UNIT_FUNCTION, NULL);
   type_tab_t *ttab = load_acquire(&mc->typetab);

   write_tabs_t tabs = {
      .str_map           = hash_new(256),
      .strs              = AINIT,
      .obj_map           = hash_new(256),
      .objs              = AINIT,
      .file_to_idx       = xcalloc_array(64, sizeof(uint32_t)),
      .file_to_idx_cap   = 64,
      .files             = AINIT,
      .type_to_dense_cap = MAX(ttab->next_id, 1u),
      .type_to_dense     = xcalloc_array(MAX(ttab->next_id, 1u), sizeof(uint32_t)),
      .type_visited      = xcalloc_array(MAX(ttab->next_id, 1u), sizeof(uint8_t)),
      .types             = AINIT,
      .rec_fields        = AINIT,
      .mc                = mc,
      .tmp_mu            = tmp_mu,
   };

   // Index 0 is reserved for NULL/invalid entries across all shared tables
   APUSH(tabs.strs, NULL);
   APUSH(tabs.objs, ((persist_obj_rec_t){}));
   APUSH(tabs.files, ((persist_file_rec_t){}));
   APUSH(tabs.types, ((persist_type_rec_t){}));

   wr_collect_t col = {
      .tabs         = &tabs,
      .units        = AINIT,
      .defers       = AINIT,
      .name_to_unit = hash_new(256),
   };

   active_wr_collect = &col;
   chash_iter(mc->map, collect_unit_cb);
   active_wr_collect = NULL;

   if (col.units.count > 1)
      qsort(col.units.items, col.units.count, sizeof(wr_unit_t),
            cmp_wr_unit_by_name);
   for (unsigned i = 0; i < col.units.count; i++)
      hash_put(col.name_to_unit, col.units.items[i].name,
               (void *)(uintptr_t)(i + 1u));

   if (col.defers.count > 1)
      qsort(col.defers.items, col.defers.count, sizeof(wr_defer_t),
            cmp_wr_defer_by_name);

   bool ok = true;
   vlog_persist_state_t vstate = {};
   unsigned *lazy_indices = NULL;
   unsigned *eager_order = NULL;
   uint8_t *topo_vis = NULL;
   void *eager_comp = NULL;
   void *toc_comp = NULL;
   ZSTD_CCtx *cctx = NULL;
   char *tmp_path = NULL;
   char *lazy_tmp_path = NULL;
   int lazy_fd = -1;
   pb_wr_t eager_buf = {};
   pb_wr_t toc_buf = {};

   // Validate deferred callbacks and pre-scan all referenced symbols/types/objs
   for (unsigned i = 0; i < col.defers.count; i++) {
      const wr_defer_t *d = &(col.defers.items[i]);
      if (d->cb_id == 0) {
         ok = false;
         goto cleanup;
      }
      (void)wr_str(&tabs, d->name);
      (void)wr_str(&tabs, d->parent);
      if (d->object != NULL)
         (void)wr_obj(&tabs, d->object);
   }

   for (unsigned i = 0; i < col.units.count; i++) {
      wr_unit_t *u = &(col.units.items[i]);
      (void)wr_str(&tabs, u->name);
      if (u->state == PERSIST_UNIT_GENERATED) {
         mir_unit_t *mu = untag_pointer(u->tagged, mir_unit_t);
         mir_unit_shrink(mu);
         wr_scan_unit(&tabs, mu);
         if (mu->kind == MIR_UNIT_FUNCTION && mu->shape == NULL
             && mu->objmap == NULL && mu->deferred_parent == NULL)
            u->lazy_candidate = true;
      }
      else {
         const mir_shape_t *sh = untag_pointer(u->tagged, mir_shape_t);
         wr_scan_shape(&tabs, sh);
      }
   }

   // Pre-scan svsim_plan kernel records attached to mc->elab_meta
   const svsim_plan_kernel_rec_t *recs =
      mc->elab_meta != NULL ? mc->elab_meta->recs : NULL;
   const unsigned nrecs = mc->elab_meta != NULL ? mc->elab_meta->nrecs : 0;
   for (unsigned i = 0; i < nrecs; i++) {
      (void)wr_obj(&tabs, vlog_to_object(recs[i].body));
      for (unsigned j = 0; j < recs[i].nmodelled; j++)
         (void)wr_obj(&tabs, vlog_to_object(recs[i].modelled[j]));
      for (unsigned j = 0; j < recs[i].nkernel; j++)
         (void)wr_obj(&tabs, vlog_to_object(recs[i].kernel[j]));
   }

   // Pre-scan vlog lowering side tables
   vlog_lower_export_persist_state(mc, &vstate);
   wr_scan_vlog_state(&tabs, &vstate);

   // Pre-scan leaf-cell descriptor table (idents only, no object relocations)
   const mir_leaf_table_t *lt = mc->leaf_table;
   if (lt != NULL) {
      for (uint32_t i = 0; i < lt->nres_fns; i++) {
         (void)wr_str(&tabs, lt->res_fns[i].pkg_name);
         (void)wr_str(&tabs, lt->res_fns[i].var_name);
      }
      for (uint32_t i = 0; i < lt->ndescs; i++) {
         (void)wr_str(&tabs, lt->descs[i].qual);
         (void)wr_str(&tabs, lt->descs[i].body_name);
      }
   }

   if (tabs.abort_non_persist) {
      ok = false;
      goto cleanup;
   }

   // Parallel MIR hash + ZSTD compression of lazy function candidates
   lazy_indices = col.units.count > 0
      ? xmalloc_array(col.units.count, sizeof(unsigned)) : NULL;
   unsigned nlazy_cand = 0;
   for (unsigned i = 0; i < col.units.count; i++) {
      if (col.units.items[i].lazy_candidate)
         lazy_indices[nlazy_cand++] = i;
   }

   if (nlazy_cand > 0) {
      lazy_tmp_path = xasprintf("%s.lazy.%d", path, (int)getpid());
      lazy_fd = open(lazy_tmp_path, O_RDWR | O_CREAT | O_TRUNC | O_BINARY,
                     0600);
      if (lazy_fd < 0) {
         ok = false;
         goto cleanup;
      }
      lazy_prep_state_t lps = {
         .tabs         = &tabs,
         .units        = col.units.items,
         .lazy_indices = lazy_indices,
         .nlazy        = nlazy_cand,
         .release      = release,
         .lazy_fd      = lazy_fd,
      };
      const int max_threads = MAX(1, opt_get_int(OPT_LOWER_THREADS));
      const unsigned nw = (nlazy_cand >= 8 && max_threads > 1)
         ? MIN((unsigned)max_threads, nlazy_cand) : 1u;

      nvc_thread_t **workers = xcalloc_array(nw, sizeof(nvc_thread_t *));
      for (unsigned t = 1; t < nw; t++)
         workers[t] = thread_create(lazy_prep_worker, &lps, "mir-persist-%u", t);
      lazy_prep_worker(&lps);
      for (unsigned t = 1; t < nw; t++)
         thread_join(workers[t]);
      free(workers);

      if (atomic_load(&lps.failed)) {
         ok = false;
         goto cleanup;
      }
   }

   // Build topological emission order for eager units (parents before children)
   eager_order = col.units.count > 0
      ? xmalloc_array(col.units.count, sizeof(unsigned)) : NULL;
   topo_vis = col.units.count > 0
      ? xcalloc_array(col.units.count, sizeof(uint8_t)) : NULL;
   topo_state_t ts = {
      .col     = &col,
      .visited = topo_vis,
      .order   = eager_order,
   };
   for (unsigned i = 0; i < col.units.count; i++) {
      if (col.units.items[i].state != PERSIST_UNIT_LAZY)
         topo_visit(&ts, i);
   }

   for (unsigned k = 0; k < ts.nout; k++) {
      const wr_unit_t *u = &(col.units.items[eager_order[k]]);
      if (u->state == PERSIST_UNIT_LAZY)
         continue;
      pb_wr_u8(&eager_buf, (uint8_t)u->state);
      if (u->state == PERSIST_UNIT_GENERATED)
         wr_emit_unit_payload(&tabs, &eager_buf,
                              untag_pointer(u->tagged, mir_unit_t));
      else
         wr_emit_shape(&tabs, &eager_buf,
                       untag_pointer(u->tagged, mir_shape_t));
   }

   cctx = ZSTD_createCCtx();
   if (cctx == NULL) {
      ok = false;
      goto cleanup;
   }

   size_t eager_comp_len = 0;
   const uint32_t eager_adler = fbuf_adler32(eager_buf.data, eager_buf.len);
   if (!zstd_compress_buf(cctx, eager_buf.data, eager_buf.len,
                          &eager_comp, &eager_comp_len)) {
      ok = false;
      goto cleanup;
   }
   const uint32_t eager_raw_len = (uint32_t)eager_buf.len;
   free(eager_buf.data);
   eager_buf.data = NULL;

   // Serialize TOC: strings, files, objects, types, defers, svsim_plan, vlog,
   // and lazy directory entries
   pb_wr_uint(&toc_buf, tabs.strs.count);
   for (unsigned i = 1; i < tabs.strs.count; i++) {
      const char *s = istr(tabs.strs.items[i]);
      const size_t slen = strlen(s);
      pb_wr_uint(&toc_buf, slen);
      pb_wr_bytes(&toc_buf, s, slen);
   }

   pb_wr_uint(&toc_buf, tabs.files.count);
   for (unsigned i = 1; i < tabs.files.count; i++)
      pb_wr_uint(&toc_buf, tabs.files.items[i].str_idx);

   pb_wr_uint(&toc_buf, tabs.objs.count);
   for (unsigned i = 1; i < tabs.objs.count; i++) {
      pb_wr_uint(&toc_buf, wr_str_ro(&tabs, tabs.objs.items[i].module));
      pb_wr_int( &toc_buf, (int64_t)tabs.objs.items[i].offset);
   }

   pb_wr_uint(&toc_buf, tabs.types.count);
   pb_wr_uint(&toc_buf, tabs.rec_fields.count);
   for (unsigned i = 0; i < tabs.rec_fields.count; i++)
      pb_wr_uint(&toc_buf, tabs.rec_fields.items[i]);
   for (unsigned i = 1; i < tabs.types.count; i++) {
      const persist_type_rec_t *tr = &(tabs.types.items[i]);
      pb_wr_u8(&toc_buf, (uint8_t)tr->class);
      switch ((mir_class_t)tr->class) {
      case _MIR_INVALID_TYPE:
      case MIR_TYPE_OFFSET:
      case MIR_TYPE_LOCUS:
      case MIR_TYPE_OPAQUE:
      case MIR_TYPE_TRIGGER:
         break;
      case MIR_TYPE_INT:
         pb_wr_int(&toc_buf, (int64_t)tr->a);
         pb_wr_int(&toc_buf, (int64_t)tr->b);
         break;
      case MIR_TYPE_REAL:
         pb_wr_u64(&toc_buf, tr->a);
         pb_wr_u64(&toc_buf, tr->b);
         break;
      case MIR_TYPE_POINTER:
      case MIR_TYPE_SIGNAL:
      case MIR_TYPE_ACCESS:
      case MIR_TYPE_CLOSURE:
      case MIR_TYPE_RESOLUTION:
      case MIR_TYPE_FILE:
         pb_wr_uint(&toc_buf, tr->a);
         break;
      case MIR_TYPE_CARRAY:
      case MIR_TYPE_UARRAY:
         pb_wr_uint(&toc_buf, tr->a);
         pb_wr_uint(&toc_buf, tr->b);
         break;
      case MIR_TYPE_CONTEXT:
         pb_wr_uint(&toc_buf, tr->str_idx);
         break;
      case MIR_TYPE_VEC2:
      case MIR_TYPE_VEC4:
         pb_wr_uint(&toc_buf, tr->a);
         pb_wr_u8(&toc_buf, (uint8_t)tr->b);
         break;
      case MIR_TYPE_RECORD:
         pb_wr_uint(&toc_buf, tr->str_idx);
         pb_wr_uint(&toc_buf, tr->first_field);
         pb_wr_uint(&toc_buf, tr->count);
         break;
      }
   }

   // Deferred descriptors
   pb_wr_uint(&toc_buf, col.defers.count);
   for (unsigned i = 0; i < col.defers.count; i++) {
      const wr_defer_t *d = &(col.defers.items[i]);
      pb_wr_uint(&toc_buf, wr_str_ro(&tabs, d->name));
      pb_wr_uint(&toc_buf, wr_str_ro(&tabs, d->parent));
      pb_wr_u8(&toc_buf, (uint8_t)d->kind);
      pb_wr_u8(&toc_buf, (uint8_t)d->cb_id);
      pb_wr_uint(&toc_buf, wr_obj_ro(&tabs, d->object));
   }

   // svsim_plan kernel replay records
   pb_wr_uint(&toc_buf, nrecs);
   for (unsigned i = 0; i < nrecs; i++) {
      pb_wr_uint(&toc_buf, wr_obj_ro(&tabs, vlog_to_object(recs[i].body)));
      pb_wr_uint(&toc_buf, recs[i].nmodelled);
      for (unsigned j = 0; j < recs[i].nmodelled; j++)
         pb_wr_uint(&toc_buf,
                    wr_obj_ro(&tabs, vlog_to_object(recs[i].modelled[j])));
      pb_wr_uint(&toc_buf, recs[i].nkernel);
      for (unsigned j = 0; j < recs[i].nkernel; j++)
         pb_wr_uint(&toc_buf,
                    wr_obj_ro(&tabs, vlog_to_object(recs[i].kernel[j])));
   }

   // vlog_lower persist state
   pb_wr_uint(&toc_buf, vstate.nclasses);
   for (unsigned i = 0; i < vstate.nclasses; i++) {
      pb_wr_uint(&toc_buf, wr_str_ro(&tabs, vstate.classes[i].name));
      pb_wr_uint(&toc_buf,
                 wr_obj_ro(&tabs, vlog_to_object(vstate.classes[i].node)));
   }
   pb_wr_uint(&toc_buf, vstate.nscopes);
   for (unsigned i = 0; i < vstate.nscopes; i++)
      pb_wr_uint(&toc_buf, wr_str_ro(&tabs, vstate.scopes[i]));
   pb_wr_uint(&toc_buf, vstate.nspec_scopes);
   for (unsigned i = 0; i < vstate.nspec_scopes; i++) {
      pb_wr_uint(&toc_buf, wr_str_ro(&tabs, vstate.spec_scopes[i].name));
      pb_wr_uint(&toc_buf,
                 wr_obj_ro(&tabs, vlog_to_object(vstate.spec_scopes[i].node)));
   }
   pb_wr_uint(&toc_buf, vstate.niface_bodies);
   for (unsigned i = 0; i < vstate.niface_bodies; i++) {
      pb_wr_uint(&toc_buf, wr_str_ro(&tabs, vstate.iface_bodies[i].name));
      pb_wr_uint(&toc_buf,
                 wr_obj_ro(&tabs, vlog_to_object(vstate.iface_bodies[i].node)));
   }
   const vlog_node_t *vlists[6] = {
      vstate.multi_driver_nets,
      vstate.assigned_nets,
      vstate.forced_decls,
      vstate.scanned_driver_bodies,
      vstate.checked_input_mods,
      vstate.driven_input_ports,
   };
   const unsigned vcounts[6] = {
      vstate.nmulti_driver_nets,
      vstate.nassigned_nets,
      vstate.nforced_decls,
      vstate.nscanned_driver_bodies,
      vstate.nchecked_input_mods,
      vstate.ndriven_input_ports,
   };
   for (int k = 0; k < 6; k++) {
      pb_wr_uint(&toc_buf, vcounts[k]);
      for (unsigned i = 0; i < vcounts[k]; i++)
         pb_wr_uint(&toc_buf, wr_obj_ro(&tabs, vlog_to_object(vlists[k][i])));
   }
   pb_wr_uint(&toc_buf, vstate.nengine_procs);
   for (unsigned i = 0; i < vstate.nengine_procs; i++) {
      pb_wr_uint(&toc_buf, wr_str_ro(&tabs, vstate.engine_procs[i].root));
      pb_wr_uint(&toc_buf, wr_str_ro(&tabs, vstate.engine_procs[i].stmt));
      pb_wr_uint(&toc_buf, vstate.engine_procs[i].proc_id);
   }
   pb_wr_uint(&toc_buf, vstate.ngen_parents);
   for (unsigned i = 0; i < vstate.ngen_parents; i++) {
      pb_wr_uint(&toc_buf, wr_str_ro(&tabs, vstate.gen_parents[i].qual));
      pb_wr_uint(&toc_buf, wr_str_ro(&tabs, vstate.gen_parents[i].parent));
   }

   // Leaf-cell descriptor table (5 flat arrays)
   const uint32_t leaf_nres   = lt != NULL ? lt->nres_fns : 0u;
   const uint32_t leaf_nparts = lt != NULL ? lt->nparts   : 0u;
   const uint32_t leaf_nlinks = lt != NULL ? lt->nlinks   : 0u;
   const uint32_t leaf_nports = lt != NULL ? lt->nports   : 0u;
   const uint32_t leaf_ndescs = lt != NULL ? lt->ndescs   : 0u;

   pb_wr_uint(&toc_buf, leaf_nres);
   for (uint32_t i = 0; i < leaf_nres; i++) {
      pb_wr_uint(&toc_buf, wr_str_ro(&tabs, lt->res_fns[i].pkg_name));
      pb_wr_uint(&toc_buf, wr_str_ro(&tabs, lt->res_fns[i].var_name));
   }

   pb_wr_uint(&toc_buf, leaf_nparts);
   for (uint32_t i = 0; i < leaf_nparts; i++) {
      const leaf_part_t *lp = &lt->parts[i];
      pb_wr_u8(&toc_buf, lp->hops);
      pb_wr_u16(&toc_buf, lp->slot);
      pb_wr_int(&toc_buf, lp->bit_offset);
   }

   pb_wr_uint(&toc_buf, leaf_nlinks);
   for (uint32_t i = 0; i < leaf_nlinks; i++) {
      const leaf_link_t *ll = &lt->links[i];
      pb_wr_u64(&toc_buf, ll->starts);
      pb_wr_u64(&toc_buf, ll->const_mask);
      pb_wr_u64(&toc_buf, ll->const_a);
      pb_wr_u64(&toc_buf, ll->const_b);
      pb_wr_uint(&toc_buf, ll->part_base);
      pb_wr_u16(&toc_buf, ll->nparts);
      pb_wr_u16(&toc_buf, ll->width);
   }

   pb_wr_uint(&toc_buf, leaf_nports);
   for (uint32_t i = 0; i < leaf_nports; i++) {
      const leaf_port_t *lp = &lt->ports[i];
      pb_wr_u8(&toc_buf, lp->kind);
      pb_wr_u8(&toc_buf, lp->hops);
      pb_wr_u8(&toc_buf, lp->res_idx);
      pb_wr_u8(&toc_buf, lp->link_dir);
      pb_wr_u8(&toc_buf, lp->init_val);
      pb_wr_u8(&toc_buf, lp->elem_size);
      pb_wr_u16(&toc_buf, lp->slot);
      pb_wr_u16(&toc_buf, lp->wrap_decl_idx);
      pb_wr_u32(&toc_buf, lp->sig_flags);
      pb_wr_int(&toc_buf, lp->bit_offset);
      pb_wr_uint(&toc_buf, lp->link_idx);
   }

   const uint32_t leaf_nsrcs   = lt != NULL ? lt->nstage_srcs     : 0u;
   const uint32_t leaf_nblobs  = lt != NULL ? lt->shape_blobs_len : 0u;
   const uint32_t leaf_nshapes = lt != NULL ? lt->nstage_shapes   : 0u;
   const uint32_t leaf_nu32    = lt != NULL ? lt->cvals.u32_cnt   : 0u;
   const uint32_t leaf_ni64    = lt != NULL ? lt->cvals.i64_cnt   : 0u;
   const uint32_t leaf_ntchk   = lt != NULL ? lt->ntcheck_slots   : 0u;
   const uint32_t leaf_nstages = lt != NULL ? lt->nstages         : 0u;

   pb_wr_uint(&toc_buf, leaf_nsrcs);
   for (uint32_t i = 0; i < leaf_nsrcs; i++) {
      const leaf_stage_src_t *ls = &lt->stage_srcs[i];
      pb_wr_u16(&toc_buf, ls->port_idx);
      pb_wr_uint(&toc_buf, ls->off);
      pb_wr_uint(&toc_buf, ls->cnt);
   }

   pb_wr_uint(&toc_buf, leaf_nblobs);
   if (leaf_nblobs > 0)
      pb_wr_bytes(&toc_buf, lt->shape_blobs, leaf_nblobs);

   pb_wr_uint(&toc_buf, leaf_nshapes);
   for (uint32_t i = 0; i < leaf_nshapes; i++) {
      const leaf_stage_shape_t *sh = &lt->stage_shapes[i];
      pb_wr_uint(&toc_buf, sh->blob_off);
      pb_wr_uint(&toc_buf, sh->blob_size);
      pb_wr_uint(&toc_buf, sh->src_base);
      pb_wr_u16(&toc_buf, sh->nsrcs);
   }

   pb_wr_uint(&toc_buf, leaf_nu32);
   if (leaf_nu32 > 0)
      pb_wr_bytes(&toc_buf, lt->cvals.u32, leaf_nu32 * sizeof(uint32_t));

   pb_wr_uint(&toc_buf, leaf_ni64);
   if (leaf_ni64 > 0)
      pb_wr_bytes(&toc_buf, lt->cvals.i64, leaf_ni64 * sizeof(int64_t));

   pb_wr_uint(&toc_buf, leaf_ntchk);
   if (leaf_ntchk > 0)
      pb_wr_bytes(&toc_buf, lt->tcheck_slots, leaf_ntchk * sizeof(int64_t));

   pb_wr_uint(&toc_buf, leaf_nstages);
   for (uint32_t i = 0; i < leaf_nstages; i++) {
      const leaf_stage_t *ls = &lt->stages[i];
      pb_wr_u8(&toc_buf, ls->kind);
      pb_wr_u8(&toc_buf, ls->dst_hops);
      pb_wr_u16(&toc_buf, ls->port_idx);
      pb_wr_u16(&toc_buf, ls->shape_idx);
      pb_wr_u16(&toc_buf, ls->dst_slot);
      pb_wr_int(&toc_buf, ls->dst_bit_offset);
      pb_wr_uint(&toc_buf, ls->val_off);
   }

   pb_wr_uint(&toc_buf, leaf_ndescs);
   for (uint32_t i = 0; i < leaf_ndescs; i++) {
      const leaf_desc_t *ld = &lt->descs[i];
      pb_wr_uint(&toc_buf, wr_str_ro(&tabs, ld->qual));
      pb_wr_uint(&toc_buf, wr_str_ro(&tabs, ld->body_name));
      pb_wr_uint(&toc_buf, ld->port_base);
      pb_wr_u16(&toc_buf, ld->nports);
      pb_wr_u16(&toc_buf, ld->flags);
      pb_wr_u32(&toc_buf, ld->param_vec2_mask);
      pb_wr_uint(&toc_buf, ld->stage_base);
      pb_wr_u16(&toc_buf, ld->nstages);
      pb_wr_uint(&toc_buf, ld->tcheck_off);
   }

   // Lazy stubs directory
   const uint64_t toc_off = sizeof(mir_persist_hdr_t);
   unsigned nlazy = 0;
   for (unsigned i = 0; i < col.units.count; i++) {
      if (col.units.items[i].state == PERSIST_UNIT_LAZY)
         nlazy++;
   }

   size_t toc_comp_len = 0;
   const uint32_t toc_adler = fbuf_adler32(toc_buf.data, toc_buf.len);
   uint64_t lazy_cursor = 0;

   pb_wr_uint(&toc_buf, nlazy);
   const size_t dir_mark = toc_buf.len;
   (void)dir_mark;

   // Compute final TOC length cleanly with exact offsets by knowing toc_comp_len
   // AFTER writing lazy offsets; or even cleaner: emit lazy blobs AFTER eager,
   // compute lazy offsets relative to eager_end ONLY AFTER toc_comp is done?
   // Wait: store RELATIVE offset from lazy_base inside TOC, and store
   // eager_off = toc_off + toc_comp_len, so lazy_base = eager_off + eager_comp_len!
   // Then relative offsets inside TOC don't depend on toc_comp_len!
   for (unsigned i = 0; i < col.units.count; i++) {
      wr_unit_t *u = &(col.units.items[i]);
      if (u->state != PERSIST_UNIT_LAZY)
         continue;
      u->out_off = lazy_cursor;
      lazy_cursor += u->comp_len;

      pb_wr_uint(&toc_buf, wr_str_ro(&tabs, u->name));
      pb_wr_uint(&toc_buf, u->shape_obj_idx);
      pb_wr_uint(&toc_buf, u->out_off);
      pb_wr_uint(&toc_buf, u->comp_len);
      pb_wr_uint(&toc_buf, u->raw_len);
      pb_wr_u32( &toc_buf, u->adler32);
      pb_wr_u8(  &toc_buf, u->unit_flags);
      pb_wr_bytes(&toc_buf, u->digest, 32);
   }

   const uint32_t toc_adler_final = fbuf_adler32(toc_buf.data, toc_buf.len);
   (void)toc_adler;
   if (!zstd_compress_buf(cctx, toc_buf.data, toc_buf.len,
                          &toc_comp, &toc_comp_len)) {
      ok = false;
      goto cleanup;
   }
   const uint32_t toc_raw_len = (uint32_t)toc_buf.len;
   free(toc_buf.data);
   toc_buf.data = NULL;

   const uint64_t eager_off = toc_off + toc_comp_len;
   const uint64_t lazy_base = eager_off + eager_comp_len;
   const uint64_t file_size = lazy_base + lazy_cursor;

   mir_persist_hdr_t hdr = {
      .abi            = NVC_MIR_PERSIST_ABI,
      .svsim_abi      = SVSIM_ABI_VERSION,
      .elab_checksum  = elab_csum,
      .file_size      = file_size,
      .fp             = *fp,
      .toc_off        = toc_off,
      .toc_comp_len   = (uint32_t)toc_comp_len,
      .toc_raw_len    = toc_raw_len,
      .toc_adler32    = toc_adler_final,
      .eager_off      = eager_off,
      .eager_comp_len = (uint32_t)eager_comp_len,
      .eager_raw_len  = eager_raw_len,
      .eager_adler32  = eager_adler,
      .nunits         = col.units.count,
      .nlazy          = nlazy,
   };
   memcpy(hdr.magic, MIR_PERSIST_MAGIC, 4);
   memcpy(hdr.fp_digest, fp_digest, 32);
   hdr.hdr_adler32 = fbuf_adler32(&hdr, offsetof(mir_persist_hdr_t, hdr_adler32));

   tmp_path = xasprintf("%s.tmp.%d", path, (int)getpid());
   FILE *fp_out = fopen(tmp_path, "wb");
   if (fp_out == NULL) {
      ok = false;
      goto cleanup;
   }

   bool io_ok = persist_fwrite_all(fp_out, &hdr, sizeof(hdr))
      && persist_fwrite_all(fp_out, toc_comp, toc_comp_len)
      && persist_fwrite_all(fp_out, eager_comp, eager_comp_len);

   if (io_ok) {
      uint8_t *copybuf = xmalloc(65536);
      for (unsigned i = 0; io_ok && i < col.units.count; i++) {
         const wr_unit_t *u = &(col.units.items[i]);
         if (u->state != PERSIST_UNIT_LAZY)
            continue;
         uint64_t soff = u->tmp_off;
         size_t rem = u->comp_len;
         while (io_ok && rem > 0) {
            const size_t chunk = MIN(rem, (size_t)65536);
            if (!persist_pread_all(lazy_fd, copybuf, chunk, soff)) {
               io_ok = false;
               break;
            }
            if (!persist_fwrite_all(fp_out, copybuf, chunk)) {
               io_ok = false;
               break;
            }
            soff += chunk;
            rem -= chunk;
         }
      }
      free(copybuf);
   }

   if (io_ok && fflush(fp_out) != 0)
      io_ok = false;

   fclose(fp_out);

   if (io_ok && rename(tmp_path, path) == 0)
      ok = true;
   else {
      remove(tmp_path);
      ok = false;
   }

 cleanup:
   if (release)
      mir_context_drop_units(mc);
   if (lazy_fd >= 0)
      close(lazy_fd);
   if (lazy_tmp_path != NULL) {
      remove(lazy_tmp_path);
      free(lazy_tmp_path);
   }
   if (cctx != NULL)
      ZSTD_freeCCtx(cctx);
   free(tmp_path);
   free(toc_comp);
   free(eager_comp);
   free(toc_buf.data);
   free(eager_buf.data);
   free(topo_vis);
   free(eager_order);
   free(lazy_indices);
   vlog_lower_free_persist_state(&vstate);

   for (unsigned i = 0; i < col.units.count; i++)
      free(col.units.items[i].comp_buf);
   ACLEAR(col.units);
   ACLEAR(col.defers);
   hash_free(col.name_to_unit);

   hash_free(tabs.str_map);
   ACLEAR(tabs.strs);
   hash_free(tabs.obj_map);
   ACLEAR(tabs.objs);
   free(tabs.file_to_idx);
   ACLEAR(tabs.files);
   free(tabs.type_to_dense);
   free(tabs.type_visited);
   ACLEAR(tabs.types);
   ACLEAR(tabs.rec_fields);

   mir_unit_free(tmp_mu);
   return ok;
}

bool mir_persist_write_file(const char *path, tree_t top, mir_context_t *mc,
                            const mir_persist_fp_t *fp,
                            const uint8_t fp_digest[32])
{
   return mir_persist_write_file_ex(path, top, mc, fp, fp_digest, false);
}

void mir_persist_unlink(lib_t work, tree_t top)
{
   if (work == NULL || top == NULL)
      return;

   LOCAL_TEXT_BUF path = tb_new();
   if (lib_mir_path(work, tree_ident(top), path)) {
      remove(tb_get(path));
      lib_remove_mir_variants(tb_get(path), 0);
   }
}

////////////////////////////////////////////////////////////////////////////////
// Run variants

// How many variants are kept for a design: the oldest are removed
#define MIR_VARIANT_KEEP 4

static bool variants_enabled(void)
{
   return mir_persist_enabled() && env_truthy("NVC_ELAB_MIR_VARIANTS", true);
}

static void variant_digest(const uint8_t fp_digest[32], uint8_t out[32])
{
   // The fingerprint only says whether there are access specifications:
   // what they make visible decides which nets the lowering keeps
   sha256_t ctx;
   sha256_init(&ctx);
   static const char tag[] = "NVC_ELAB_MIR_VARIANT_V1";
   sha256_update(&ctx, tag, sizeof(tag) - 1);
   sha256_update(&ctx, fp_digest, 32);
   access_digest(&ctx);
   sha256_final(&ctx, out);
}

static bool variant_path(lib_t work, tree_t top, const uint8_t vdigest[32],
                         text_buf_t *tb)
{
   if (!lib_mir_path(work, tree_ident(top), tb))
      return false;

   tb_cat(tb, MIR_VARIANT_SUFFIX);
   for (int i = 0; i < 8; i++)
      tb_printf(tb, "%02x", vdigest[i]);
   return true;
}

static const char *fp_flag_name(uint32_t bit)
{
   switch (bit) {
   case MIR_FP_ISLAND_SPEC:   return "speculative two-state islands";
   case MIR_FP_DEBUG_STMTS:   return "--debug-stmts";
   case MIR_FP_ISLAND_FAST:   return "the fast island dispatch";
   case MIR_FP_NO_COLLAPSE:   return "--no-collapse";
   case MIR_FP_DUMP_ISLANDS:  return "the island dump";
   case MIR_FP_SV_AUTO_KEPT:  return "the engines chosen by --sv-engine=auto";
   case MIR_FP_HAS_COVER:     return "coverage";
   case MIR_FP_ACCESS_FULL:   return "access to every signal (--access=full, "
         "--load, --debug-stmts)";
   case MIR_FP_ACCESS_SPECS:  return "the signals made visible (--wave, "
         "--access, --load)";
   case MIR_FP_SVSIM_2S:      return "NVC_SVSIM_2S";
   case MIR_FP_SVSIM_STATS:   return "NVC_SVSIM_STATS";
   case MIR_FP_SVSIM_STRICT:  return "NVC_SVSIM_STRICT";
   case MIR_FP_LOWER_VERBOSE: return "--lower-verbose";
   case MIR_FP_2STATE_TIME0:  return "--2state-time0";
   case MIR_FP_NO_LEAF_DESC:  return "the leaf cell descriptors";
   default:                   return "an option";
   }
}

static const char *two_state_name(uint32_t v)
{
   switch (v) {
   case TWO_STATE_OFF:     return "off";
   case TWO_STATE_ISLANDS: return "islands";
   case TWO_STATE_ALL:     return "all";
   default:                return "?";
   }
}

static void fp_explain(const mir_persist_fp_t *saved,
                       const mir_persist_fp_t *active, text_buf_t *why)
{
   if (why == NULL)
      return;

   if (memcmp(saved->build_id_sha256, active->build_id_sha256, 32) != 0)
      tb_cat(why, "it was made by another build of the simulator");
   else if (saved->two_state != active->two_state)
      tb_printf(why, "the two-state mode differs (elaborated with "
                "--2state=%s, run with --2state=%s)",
                two_state_name(saved->two_state),
                two_state_name(active->two_state));
   else if (saved->sv_engine != active->sv_engine
            || saved->rtl_islands != active->rtl_islands)
      tb_cat(why, "the SystemVerilog engine differs");
   else if (saved->vhdl_engine != active->vhdl_engine)
      tb_cat(why, "the VHDL engine differs");
   else if (saved->opt_flags != active->opt_flags) {
      const uint32_t diff = saved->opt_flags ^ active->opt_flags;
      tb_printf(why, "%s differ%s from the elaboration",
                fp_flag_name(diff & -diff),
                (diff & -diff) == MIR_FP_ACCESS_SPECS ? "" : "s");
   }
   else if (saved->sim_threads_gt1 != active->sim_threads_gt1)
      tb_cat(why, "the number of simulation threads differs");
   else if (memcmp(saved->env_strings_sha256, active->env_strings_sha256,
                   32) != 0)
      tb_cat(why, "an engine tuning variable (NVC_SV_...) differs");
   else
      tb_cat(why, "an option the lowering depends on differs");
}

// 1: usable with this fingerprint, 0: there but not usable, -1: no file
static int persist_probe_file(const char *path, tree_t top,
                              const mir_persist_fp_t *fp,
                              const uint8_t digest[32], text_buf_t *why)
{
   const int fd = open(path, O_RDONLY | O_BINARY);
   if (fd < 0)
      return -1;

   file_info_t info;
   mir_persist_hdr_t hdr;
   const bool rd = get_handle_info(fd, &info)
      && info.size >= sizeof(mir_persist_hdr_t)
      && persist_pread_all(fd, &hdr, sizeof(hdr), 0);
   close(fd);

   if (!rd || memcmp(hdr.magic, MIR_PERSIST_MAGIC, 4) != 0
       || hdr.abi != NVC_MIR_PERSIST_ABI
       || hdr.svsim_abi != SVSIM_ABI_VERSION
       || hdr.file_size != (uint64_t)info.size
       || fbuf_adler32(&hdr, offsetof(mir_persist_hdr_t, hdr_adler32))
       != hdr.hdr_adler32) {
      if (why != NULL)
         tb_cat(why, "it was written by another version of the simulator "
                "or is damaged");
      return 0;
   }

   const uint32_t csum = arena_checksum(object_arena(tree_to_object(top)));
   if (csum == 0 || hdr.elab_checksum != csum) {
      if (why != NULL)
         tb_cat(why, "it does not belong to this elaborated design");
      return 0;
   }

   if (memcmp(&hdr.fp, fp, sizeof(hdr.fp)) != 0
       || memcmp(hdr.fp_digest, digest, 32) != 0) {
      fp_explain(&hdr.fp, fp, why);
      return 0;
   }

   return 1;
}

mir_probe_t mir_persist_probe(lib_t work, tree_t top, cover_data_t *cover,
                              text_buf_t *why)
{
   if (!mir_persist_enabled() || work == NULL || top == NULL
       || error_count() > 0)
      return MIR_PROBE_NONE;

   LOCAL_TEXT_BUF path = tb_new();
   if (!lib_mir_path(work, tree_ident(top), path))
      return MIR_PROBE_NONE;

   mir_persist_fp_t fp;
   uint8_t digest[32];
   mir_persist_fp_collect(&fp, digest, top, cover, false);

   // Only a design whose elaboration kept its lowering has variants
   switch (persist_probe_file(tb_get(path), top, &fp, digest, why)) {
   case -1: return MIR_PROBE_NONE;
   case 1:  return MIR_PROBE_USABLE;
   }

   // These never use a persisted lowering (mir_persist_try_load)
   if (!variants_enabled() || MAX(0, env_int("NVC_SVSIM_STATS", 0)) > 0
       || opt_get_str(OPT_LOWER_VERBOSE) != NULL)
      return MIR_PROBE_DISABLED;

   uint8_t vdigest[32];
   variant_digest(digest, vdigest);

   LOCAL_TEXT_BUF vpath = tb_new();
   if (!variant_path(work, top, vdigest, vpath))
      return MIR_PROBE_DISABLED;

   if (persist_probe_file(tb_get(vpath), top, &fp, vdigest, NULL) == 1)
      return MIR_PROBE_USABLE;

   return MIR_PROBE_MISMATCH;
}

bool mir_persist_write_variant(lib_t work, tree_t top, mir_context_t *mc)
{
   if (!variants_enabled() || error_count() > 0 || work == NULL
       || top == NULL || mc == NULL || mc->elab_meta == NULL)
      return false;

   uint8_t vdigest[32];
   variant_digest(mc->elab_meta->fp_digest, vdigest);

   LOCAL_TEXT_BUF path = tb_new();
   LOCAL_TEXT_BUF base = tb_new();
   if (!variant_path(work, top, vdigest, path)
       || !lib_mir_path(work, tree_ident(top), base))
      return false;

   // Make room first so that no more than the limit ever exist
   lib_remove_mir_variants(tb_get(base), MIR_VARIANT_KEEP - 1);

   if (!mir_persist_write_file(tb_get(path), top, mc, &mc->elab_meta->fp,
                               vdigest)) {
      remove(tb_get(path));
      return false;
   }

   return true;
}

static bool mir_persist_write_common(lib_t work, tree_t top,
                                     mir_context_t *mc, bool release)
{
   if (!mir_persist_enabled() || error_count() > 0
       || work == NULL || top == NULL || mc == NULL || mc->elab_meta == NULL) {
      if (!mir_persist_enabled())
         mir_persist_unlink(work, top);
      return false;
   }

   LOCAL_TEXT_BUF path = tb_new();
   if (!lib_mir_path(work, tree_ident(top), path))
      return false;

   if (!mir_persist_write_file_ex(tb_get(path), top, mc, &mc->elab_meta->fp,
                                  mc->elab_meta->fp_digest, release)) {
      remove(tb_get(path));
      return false;
   }

   return true;
}

bool mir_persist_write(lib_t work, tree_t top, mir_context_t *mc)
{
   return mir_persist_write_common(work, top, mc, false);
}

bool mir_persist_write_release(lib_t work, tree_t top, mir_context_t *mc)
{
   return mir_persist_write_common(work, top, mc, true);
}

////////////////////////////////////////////////////////////////////////////////
// Reader & lazy materialization

static inline loc_t rd_loc(const mir_persist_t *p, pb_rd_t *r)
{
   if (likely(r->pos < r->len && r->data[r->pos] == 0)) {
      r->pos++;
      return LOC_INVALID;
   }
   const uint32_t fidx = (uint32_t)pb_rd_uint(r);
   if (fidx == 0)
      return LOC_INVALID;
   if (fidx >= p->nfiles) {
      r->err = true;
      return LOC_INVALID;
   }

   const uint32_t first_line = (uint32_t)pb_rd_uint(r);
   const uint32_t first_col  = (uint32_t)pb_rd_uint(r);
   const uint8_t ldelta      = pb_rd_u8(r);
   const uint8_t cdelta      = pb_rd_u8(r);
   if (r->err)
      return LOC_INVALID;

   return (loc_t){
      .first_line   = first_line,
      .first_column = first_col,
      .line_delta   = ldelta,
      .column_delta = cdelta,
      .file_ref     = p->file_remap[fidx],
   };
}

static inline ident_t rd_str(const mir_persist_t *p, pb_rd_t *r)
{
   const uint32_t idx = (uint32_t)pb_rd_uint(r);
   if (idx >= p->nidents) {
      r->err = true;
      return NULL;
   }
   return p->idents[idx];
}

static inline object_t *rd_obj(const mir_persist_t *p, pb_rd_t *r)
{
   const uint32_t idx = (uint32_t)pb_rd_uint(r);
   if (idx >= p->nobjects) {
      r->err = true;
      return NULL;
   }
   return p->objects[idx];
}

static inline mir_type_t rd_type(const mir_persist_t *p, pb_rd_t *r)
{
   const uint32_t idx = (uint32_t)pb_rd_uint(r);
   if (idx >= p->ntypes) {
      r->err = true;
      return MIR_NULL_TYPE;
   }
   return p->type_remap[idx];
}

static inline mir_value_t rd_value(const mir_persist_t *p, pb_rd_t *r)
{
   if (likely(r->pos < r->len)) {
      const uint8_t tag = r->data[r->pos++];
      if (tag == MIR_TAG_NULL)
         return MIR_NULL_VALUE;
      if (unlikely(tag == MIR_TAG_TYPE))
         return (mir_value_t){ .bits = rd_type(p, r).bits };
      const uint32_t id = (uint32_t)pb_rd_uint(r);
      return (mir_value_t){ .tag = tag, .id = id };
   }
   r->err = true;
   return MIR_NULL_VALUE;
}

static hash_t *rd_objmap(const mir_persist_t *p, pb_rd_t *r)
{
   const unsigned n = (unsigned)pb_rd_uint(r);
   if (r->err)
      return NULL;

   hash_t *h = hash_new(MAX(16u, n * 2u));
   for (unsigned i = 0; i < n && !r->err; i++) {
      const uint8_t kkind = pb_rd_u8(r);
      const void *key = NULL;
      if (kkind == PERSIST_KEY_OBJ)
         key = rd_obj(p, r);
      else if (kkind == PERSIST_KEY_IDENT)
         key = rd_str(p, r);
      else
         r->err = true;

      const mir_value_t mv = rd_value(p, r);
      if (!r->err && key == NULL)
         r->err = true;
      else if (!r->err && !mir_is_null(mv))
         hash_put(h, key, (void *)(uintptr_t)mv.bits);
   }

   if (r->err) {
      hash_free(h);
      return NULL;
   }
   return h;
}

static mir_shape_t *rd_find_shape(mir_context_t *mc, hash_t *pending,
                                  ident_t name)
{
   if (name == NULL)
      return NULL;

   if (pending != NULL) {
      void *ptr = hash_get(pending, name);
      if (ptr != NULL) {
         if (pointer_tag(ptr) == UNIT_GENERATED)
            return mir_unit_ensure_shape(untag_pointer(ptr, mir_unit_t));
         if (pointer_tag(ptr) == UNIT_FREED)
            return untag_pointer(ptr, mir_shape_t);
      }
   }

   return mir_get_shape(mc, name);
}

static mir_shape_t *rd_shape(mir_context_t *mc, const mir_persist_t *p,
                             pb_rd_t *r, hash_t *pending)
{
   ident_t name = rd_str(p, r);
   ident_t parent_name = rd_str(p, r);
   const mir_type_t stype = rd_type(p, r);
   const mir_unit_kind_t kind = (mir_unit_kind_t)pb_rd_u8(r);
   const unsigned num_slots = (unsigned)pb_rd_uint(r);
   if (r->err)
      return NULL;

   mir_shape_t *parent = rd_find_shape(mc, pending, parent_name);

   mir_shape_t *sh = mir_global_malloc(mc, sizeof(mir_shape_t), num_slots,
                                       sizeof(shape_slot_t));
   sh->name      = name;
   sh->kind      = kind;
   sh->type      = stype;
   sh->parent    = parent;
   sh->num_slots = num_slots;
   sh->objmap    = NULL;

   for (unsigned i = 0; i < num_slots && !r->err; i++) {
      sh->slots[i].name    = rd_str(p, r);
      sh->slots[i].type    = rd_type(p, r);
      sh->slots[i].pointer = rd_type(p, r);
   }

   const uint8_t has_objmap = pb_rd_u8(r);
   if (!r->err && has_objmap)
      sh->objmap = rd_objmap(p, r);

   return sh;
}

static mir_unit_t *rd_unit_payload(mir_context_t *mc, const mir_persist_t *p,
                                   pb_rd_t *r, mir_shape_t *pre_parent,
                                   bool have_pre_parent, hash_t *pending)
{
   const mir_unit_kind_t kind = (mir_unit_kind_t)pb_rd_u8(r);
   const uint8_t uflags = pb_rd_u8(r);
   ident_t name = rd_str(p, r);
   ident_t parent_name = rd_str(p, r);
   ident_t deferred_parent = rd_str(p, r);
   object_t *object = rd_obj(p, r);
   const mir_type_t result = rd_type(p, r);
   if (r->err)
      return NULL;

   mir_shape_t *parent = have_pre_parent ? pre_parent
      : rd_find_shape(mc, pending, parent_name);

   mir_unit_t *mu = xcalloc(sizeof(mir_unit_t));
   mu->context         = mc;
   mu->name            = name;
   mu->object          = object;
   mu->kind            = kind;
   mu->parent          = parent;
   mu->deferred_parent = deferred_parent;
   mu->result          = result;
   mu->cursor.block    = MIR_NULL_BLOCK;
   mu->cursor.pos      = MIR_APPEND;
   mu->cursor.loc      = LOC_INVALID;

   const unsigned nparams = (unsigned)pb_rd_uint(r);
   if (!r->err && nparams > 0) {
      ARESIZE(mu->params, nparams);
      memset(mu->params.items, '\0', nparams * sizeof(param_data_t));
      for (unsigned i = 0; i < nparams && !r->err; i++) {
         mu->params.items[i].name  = rd_str(p, r);
         mu->params.items[i].type  = rd_type(p, r);
         mu->params.items[i].stamp.bits = (uint32_t)pb_rd_uint(r);
      }
   }

   const unsigned nvars = (unsigned)pb_rd_uint(r);
   if (!r->err && nvars > 0) {
      ARESIZE(mu->vars, nvars);
      memset(mu->vars.items, '\0', nvars * sizeof(var_data_t));
      for (unsigned i = 0; i < nvars && !r->err; i++) {
         mu->vars.items[i].name       = rd_str(p, r);
         mu->vars.items[i].type       = rd_type(p, r);
         mu->vars.items[i].stamp.bits = (uint32_t)pb_rd_uint(r);
         mu->vars.items[i].pointer    = rd_type(p, r);
         mu->vars.items[i].flags      = (mir_var_flags_t)pb_rd_uint(r);
      }
   }

   const unsigned nstamps = (unsigned)pb_rd_uint(r);
   if (!r->err && nstamps > 0) {
      ARESIZE(mu->stamps, nstamps);
      memset(mu->stamps.items, '\0', nstamps * sizeof(stamp_data_t));
      for (unsigned i = 0; i < nstamps && !r->err; i++) {
         stamp_data_t *sd = &(mu->stamps.items[i]);
         sd->kind = (mir_stamp_kind_t)pb_rd_u8(r);
         sd->hash = pb_rd_u32(r);
         switch (sd->kind) {
         case _MIR_INVALID_STAMP:
            break;
         case MIR_STAMP_INT:
            sd->u.intg.low  = pb_rd_int(r);
            sd->u.intg.high = pb_rd_int(r);
            break;
         case MIR_STAMP_REAL:
            {
               const uint64_t lo = pb_rd_u64(r);
               const uint64_t hi = pb_rd_u64(r);
               memcpy(&sd->u.real.low, &lo, sizeof(double));
               memcpy(&sd->u.real.high, &hi, sizeof(double));
            }
            break;
         case MIR_STAMP_POINTER:
            sd->u.pointer.memory    = (mir_mem_t)pb_rd_u8(r);
            sd->u.pointer.elem.bits = (uint32_t)pb_rd_uint(r);
            break;
         default:
            r->err = true;
            break;
         }
      }
   }

   const unsigned nlink = (unsigned)pb_rd_uint(r);
   if (!r->err && nlink > 0) {
      ARESIZE(mu->linkage, nlink);
      memset(mu->linkage.items, '\0', nlink * sizeof(ident_t));
      for (unsigned i = 0; i < nlink && !r->err; i++)
         mu->linkage.items[i] = rd_str(p, r);
   }

   const unsigned nextvars = (unsigned)pb_rd_uint(r);
   if (!r->err && nextvars > 0) {
      ARESIZE(mu->extvars, nextvars);
      memset(mu->extvars.items, '\0', nextvars * sizeof(ident_t));
      for (unsigned i = 0; i < nextvars && !r->err; i++)
         mu->extvars.items[i] = rd_str(p, r);
   }

   const unsigned nblocks = (unsigned)pb_rd_uint(r);
   if (!r->err && nblocks > 0) {
      ARESIZE(mu->blocks, nblocks);
      memset(mu->blocks.items, '\0', nblocks * sizeof(block_data_t));
      for (unsigned b = 0; b < nblocks && !r->err; b++) {
         block_data_t *bd = &(mu->blocks.items[b]);
         bd->num_nodes = (unsigned)pb_rd_uint(r);
         bd->max_nodes = bd->num_nodes;
         bd->gap_pos   = (int)pb_rd_int(r);
         bd->last_loc  = rd_loc(p, r);
         if (!r->err && bd->num_nodes > 0) {
            bd->nodes = mir_node_array_alloc(bd->num_nodes,
                                             sizeof(node_id_t));
            for (unsigned i = 0; i < bd->num_nodes && !r->err; i++)
               bd->nodes[i] = (node_id_t)pb_rd_uint(r);
         }
      }
   }

   const unsigned nnodes = (unsigned)pb_rd_uint(r);
   if (!r->err && nnodes > 0) {
      mu->num_nodes = nnodes;
      mu->max_nodes = nnodes;
      mu->nodes = mir_node_array_alloc(nnodes, sizeof(node_data_t));

      for (unsigned i = 0; i < nnodes && !r->err; i++) {
         node_data_t *nd = &(mu->nodes[i]);
         nd->op = (mir_op_t)pb_rd_uint(r);
         if (unlikely(nd->op == _MIR_DELETED_OP)) {
            memset(nd, '\0', sizeof(*nd));
            continue;
         }

         nd->type  = rd_type(p, r);
         nd->stamp.bits = (uint32_t)pb_rd_uint(r);
         nd->nargs = (unsigned)pb_rd_uint(r);
         nd->loc   = rd_loc(p, r);

         if (r->err)
            break;

         if (nd->nargs > 0) {
            if (nd->nargs <= MIR_INLINE_ARGS) {
               for (unsigned a = 0; a < nd->nargs && !r->err; a++)
                  nd->args[a] = rd_value(p, r);
            }
            else {
               if (mu->num_argspill + nd->nargs > mu->max_argspill) {
                  mu->max_argspill = MAX(16u, MAX(mu->num_argspill + nd->nargs,
                                                  mu->max_argspill * 2u));
                  mu->argspill = xrealloc_array(mu->argspill, mu->max_argspill,
                                                sizeof(mir_value_t));
               }
               nd->spilloff = mu->num_argspill;
               mu->num_argspill += nd->nargs;
               for (unsigned a = 0; a < nd->nargs && !r->err; a++)
                  mu->argspill[nd->spilloff + a] = rd_value(p, r);
            }
         }
         else {
            switch (nd->op) {
            case MIR_OP_CONST:
               nd->iconst = pb_rd_int(r);
               break;
            case MIR_OP_CONST_REAL:
               {
                  const uint64_t bits = pb_rd_u64(r);
                  memcpy(&nd->dconst, &bits, sizeof(double));
               }
               break;
            case MIR_OP_CONST_VEC:
               nd->bits[0] = pb_rd_u64(r);
               nd->bits[1] = pb_rd_u64(r);
               break;
            case MIR_OP_CONST_BYTES:
               {
                  const uint64_t sz = pb_rd_uint(r);
                  if (r->err || sz > r->len - r->pos) {
                     r->err = true;
                     nd->bits[0] = 0;
                     nd->bits[1] = 0;
                  }
                  else {
                     if (mu->pool == NULL)
                        mu->pool = pool_new();
                     uint8_t *buf = pool_malloc(mu->pool, MAX(sz, 1u));
                     if (sz > 0)
                        pb_rd_bytes(r, buf, (size_t)sz);
                     nd->bits[0] = (uint64_t)(uintptr_t)buf;
                     nd->bits[1] = sz;
                  }
               }
               break;
            case MIR_OP_DEBUG_LOCUS:
               nd->locus = rd_obj(p, r);
               break;
            default:
               nd->bits[0] = 0;
               nd->bits[1] = 0;
               break;
            }
         }
      }
   }

   if (!r->err && (uflags & MIR_PERSIST_HAS_VREGS)) {
      mu->num_vregs = (unsigned)pb_rd_uint(r);
      if (!r->err && nnodes > 0) {
         mu->vregs = xmalloc_array(nnodes, sizeof(mir_vreg_t));
         pb_rd_bytes(r, mu->vregs, (size_t)nnodes * sizeof(mir_vreg_t));
      }
   }

#ifdef DEBUG
   if (!r->err && (uflags & MIR_PERSIST_HAS_COMMENTS)) {
      const size_t clen = (size_t)pb_rd_uint(r);
      if (!r->err) {
         if (clen > r->len - r->pos)
            r->err = true;
         else {
            mu->comments = tb_new();
            tb_catn(mu->comments, (const char *)(r->data + r->pos), clen);
            r->pos += clen;
         }
      }
   }
#endif

   const uint8_t has_objmap = pb_rd_u8(r);
   if (!r->err && has_objmap)
      mu->objmap = rd_objmap(p, r);

   if (!r->err && (uflags & MIR_PERSIST_HAS_SHAPE)) {
      mir_shape_t *sh = rd_shape(mc, p, r, pending);
      if (sh != NULL)
         mu->shape = sh;
   }

   if (r->err) {
      for (unsigned i = 0; i < mu->blocks.count; i++)
         mir_node_array_free(mu->blocks.items[i].nodes,
                             mu->blocks.items[i].max_nodes,
                             sizeof(node_id_t));
      ACLEAR(mu->blocks);
      ACLEAR(mu->params);
      ACLEAR(mu->vars);
      ACLEAR(mu->stamps);
      free(mu->stamp_hash);
      mu->stamp_hash = NULL;
      mu->stamp_hash_cap = 0;
      ACLEAR(mu->linkage);
      ACLEAR(mu->extvars);
      if (mu->shape != NULL)
         hash_free(mu->shape->objmap);
      hash_free(mu->objmap);
      free(mu->vregs);
      mir_node_array_free(mu->nodes, mu->max_nodes, sizeof(node_data_t));
      free(mu->argspill);
#ifdef DEBUG
      if (mu->comments != NULL)
         tb_free(mu->comments);
#endif
      free(mu);
      return NULL;
   }

   return mu;
}

mir_unit_t *mir_persist_materialize_stub(mir_context_t *mc,
                                         mir_lazy_stub_t *stub)
{
   assert(mc != NULL && mc->persist != NULL && stub != NULL);
   mir_persist_t *p = mc->persist;

   // Resolve parent shape outside p->mtx if we need to peek parent header,
   // wait: parent shape is always in mc->map before or resolved independently.
   SCOPED_LOCK(p->mtx);

   void *cur = chash_get(mc->map, stub->name);
   if (cur != NULL) {
      switch (pointer_tag(cur)) {
      case UNIT_GENERATED:
         return untag_pointer(cur, mir_unit_t);
      case UNIT_FREED:
         fatal_trace("unit %s has already been freed", istr(stub->name));
      case UNIT_LAZY_PERSIST:
         break;
      default:
         should_not_reach_here();
      }
   }

   const char *fail_msg = NULL;
   const size_t need_comp = MAX(stub->comp_len, 1u);
   if (need_comp > p->comp_cap) {
      p->comp_cap = MAX(need_comp, p->comp_cap * 2u);
      p->comp_buf = xrealloc(p->comp_buf, p->comp_cap);
   }
   const size_t need_raw = MAX(stub->raw_len, 1u);
   if (need_raw > p->raw_cap) {
      p->raw_cap = MAX(need_raw, p->raw_cap * 2u);
      p->raw_buf = xrealloc(p->raw_buf, p->raw_cap);
   }
   if (p->dctx == NULL)
      p->dctx = ZSTD_createDCtx();

   mir_unit_t *mu = NULL;

   if (!persist_pread_all(p->fd, p->comp_buf, stub->comp_len, stub->off))
      fail_msg = "failed to read lazy MIR payload";
   else {
      const size_t rc = ZSTD_decompressDCtx(p->dctx, p->raw_buf, stub->raw_len,
                                            p->comp_buf, stub->comp_len);
      if (ZSTD_isError(rc) || rc != stub->raw_len)
         fail_msg = "failed to decompress lazy MIR payload";
      else if (fbuf_adler32(p->raw_buf, stub->raw_len) != stub->adler32)
         fail_msg = "checksum mismatch in lazy MIR payload";
      else {
         pb_rd_t r = { .data = p->raw_buf, .len = stub->raw_len };
         mu = rd_unit_payload(mc, p, &r, NULL, false, NULL);
         if (mu == NULL)
            fail_msg = "corrupt lazy MIR payload";
      }
   }

   if (fail_msg != NULL) {
      if (mc->missing_fn != NULL) {
         debugf("%s for %s; falling back to runtime lowering",
                fail_msg, istr(stub->name));
         chash_put(mc->map, stub->name, NULL);
         return NULL;
      }
      fatal("%s for %s", fail_msg, istr(stub->name));
   }

   if (opt_get_verbose(OPT_LOWER_VERBOSE, istr(mu->name))) {
      mir_set_cursor(mu, MIR_NULL_BLOCK, MIR_APPEND);
      mir_dump(mu);
   }

   chash_put(mc->map, stub->name, tag_pointer(mu, UNIT_GENERATED));
   p->lazy_materialized++;
   return mu;
}

bool mir_persist_evict_unit(mir_context_t *mc, ident_t name)
{
   if (mc == NULL || mc->persist == NULL || name == NULL)
      return false;

   mir_persist_t *p = mc->persist;
   if (p->stub_map == NULL)
      return false;

   SCOPED_LOCK(p->mtx);

   mir_lazy_stub_t *stub = hash_get(p->stub_map, name);
   if (stub == NULL)
      return false;

   void *cur = chash_get(mc->map, name);
   if (cur == NULL || pointer_tag(cur) != UNIT_GENERATED)
      return false;

   mir_unit_t *mu = untag_pointer(cur, mir_unit_t);
   chash_put(mc->map, name, tag_pointer(stub, UNIT_LAZY_PERSIST));
   mir_unit_free_memory(mu);
   return true;
}

void mir_persist_free(mir_persist_t *p)
{
   if (p == NULL)
      return;

   if (p->fd >= 0)
      close(p->fd);
   if (p->dctx != NULL)
      ZSTD_freeDCtx(p->dctx);
   free(p->comp_buf);
   free(p->raw_buf);
   hash_free(p->stub_map);
   free(p->idents);
   free(p->file_remap);
   free(p->objects);
   free(p->type_remap);
   free(p->stubs);
   free_kernel_recs(p->plan_recs, p->nplan_recs);
   free(p);
}

static bool rebuild_types(mir_context_t *mc, mir_persist_t *p, pb_rd_t *r)
{
   const unsigned ntypes = (unsigned)pb_rd_uint(r);
   const unsigned nfields = (unsigned)pb_rd_uint(r);
   if (r->err || ntypes == 0)
      return false;

   uint32_t *fields LOCAL = nfields > 0
      ? xmalloc_array(nfields, sizeof(uint32_t)) : NULL;
   for (unsigned i = 0; i < nfields && !r->err; i++)
      fields[i] = (uint32_t)pb_rd_uint(r);
   if (r->err)
      return false;

   p->ntypes = ntypes;
   p->type_remap = xcalloc_array(ntypes, sizeof(mir_type_t));
   p->type_remap[0] = MIR_NULL_TYPE;

   mir_unit_t *tmp = mir_unit_new(mc, NULL, NULL, MIR_UNIT_FUNCTION, NULL);

   for (unsigned i = 1; i < ntypes && !r->err; i++) {
      const mir_class_t cls = (mir_class_t)pb_rd_u8(r);
      switch (cls) {
      case MIR_TYPE_OFFSET:
         p->type_remap[i] = mir_offset_type(tmp);
         break;
      case MIR_TYPE_LOCUS:
         p->type_remap[i] = mir_locus_type(tmp);
         break;
      case MIR_TYPE_OPAQUE:
         p->type_remap[i] = mir_opaque_type(tmp);
         break;
      case MIR_TYPE_TRIGGER:
         p->type_remap[i] = mir_trigger_type(tmp);
         break;
      case MIR_TYPE_INT:
         {
            const int64_t lo = pb_rd_int(r);
            const int64_t hi = pb_rd_int(r);
            if (!r->err)
               p->type_remap[i] = mir_int_type(tmp, lo, hi);
         }
         break;
      case MIR_TYPE_REAL:
         {
            const uint64_t lo_bits = pb_rd_u64(r);
            const uint64_t hi_bits = pb_rd_u64(r);
            if (!r->err) {
               double lo, hi;
               memcpy(&lo, &lo_bits, sizeof(double));
               memcpy(&hi, &hi_bits, sizeof(double));
               p->type_remap[i] = mir_real_type(tmp, lo, hi);
            }
         }
         break;
      case MIR_TYPE_POINTER:
      case MIR_TYPE_SIGNAL:
      case MIR_TYPE_ACCESS:
      case MIR_TYPE_CLOSURE:
      case MIR_TYPE_RESOLUTION:
      case MIR_TYPE_FILE:
         {
            const uint32_t base = (uint32_t)pb_rd_uint(r);
            if (r->err || base >= i) {
               r->err = true;
               break;
            }
            const mir_type_t bt = p->type_remap[base];
            switch (cls) {
            case MIR_TYPE_POINTER:    p->type_remap[i] = mir_pointer_type(tmp, bt); break;
            case MIR_TYPE_SIGNAL:     p->type_remap[i] = mir_signal_type(tmp, bt); break;
            case MIR_TYPE_ACCESS:     p->type_remap[i] = mir_access_type(tmp, bt); break;
            case MIR_TYPE_CLOSURE:    p->type_remap[i] = mir_closure_type(tmp, bt); break;
            case MIR_TYPE_RESOLUTION: p->type_remap[i] = mir_resolution_type(tmp, bt); break;
            case MIR_TYPE_FILE:       p->type_remap[i] = mir_file_type(tmp, bt); break;
            default: break;
            }
         }
         break;
      case MIR_TYPE_CARRAY:
      case MIR_TYPE_UARRAY:
         {
            const uint64_t n = pb_rd_uint(r);
            const uint32_t elem = (uint32_t)pb_rd_uint(r);
            if (r->err || elem >= i) {
               r->err = true;
               break;
            }
            const mir_type_t et = p->type_remap[elem];
            if (cls == MIR_TYPE_CARRAY)
               p->type_remap[i] = mir_carray_type(tmp, (int)n, et);
            else
               p->type_remap[i] = mir_uarray_type(tmp, (int)n, et);
         }
         break;
      case MIR_TYPE_CONTEXT:
         {
            ident_t cname = rd_str(p, r);
            if (!r->err)
               p->type_remap[i] = mir_context_type(tmp, cname);
         }
         break;
      case MIR_TYPE_VEC2:
      case MIR_TYPE_VEC4:
         {
            const uint64_t sz = pb_rd_uint(r);
            const bool issigned = pb_rd_u8(r) != 0;
            if (!r->err) {
               p->type_remap[i] = (cls == MIR_TYPE_VEC2)
                  ? mir_vec2_type(tmp, (int)sz, issigned)
                  : mir_vec4_type(tmp, (int)sz, issigned);
            }
         }
         break;
      case MIR_TYPE_RECORD:
         {
            ident_t rname = rd_str(p, r);
            const uint32_t first = (uint32_t)pb_rd_uint(r);
            const uint32_t cnt = (uint32_t)pb_rd_uint(r);
            if (r->err || (uint64_t)first + cnt > nfields) {
               r->err = true;
               break;
            }
            mir_type_t *rfields LOCAL = cnt > 0
               ? xmalloc_array(cnt, sizeof(mir_type_t)) : NULL;
            for (uint32_t j = 0; j < cnt; j++) {
               const uint32_t fi = fields[first + j];
               if (fi >= i) {
                  r->err = true;
                  break;
               }
               rfields[j] = p->type_remap[fi];
            }
            if (!r->err)
               p->type_remap[i] = mir_record_type(tmp, rname, rfields, cnt);
         }
         break;
      default:
         r->err = true;
         break;
      }
   }

   mir_unit_free(tmp);
   return !r->err;
}

bool mir_persist_load_file(const char *path, mir_context_t *mc, tree_t top,
                           const mir_persist_fp_t *expect_fp,
                           const uint8_t expect_digest[32],
                           bool check_fp, bool check_checksum)
{
   if (path == NULL || mc == NULL || mc->persist != NULL)
      return false;

   const int fd = open(path, O_RDONLY | O_BINARY);
   if (fd < 0)
      return false;

   file_info_t info;
   if (!get_handle_info(fd, &info)
       || info.size < sizeof(mir_persist_hdr_t)) {
      close(fd);
      return false;
   }

   mir_persist_hdr_t hdr;
   if (!persist_pread_all(fd, &hdr, sizeof(hdr), 0)) {
      close(fd);
      return false;
   }

   if (memcmp(hdr.magic, MIR_PERSIST_MAGIC, 4) != 0
       || hdr.abi != NVC_MIR_PERSIST_ABI
       || hdr.svsim_abi != SVSIM_ABI_VERSION
       || hdr.file_size != (uint64_t)info.size) {
      close(fd);
      return false;
   }

   if (fbuf_adler32(&hdr, offsetof(mir_persist_hdr_t, hdr_adler32))
       != hdr.hdr_adler32) {
      close(fd);
      return false;
   }

   if (check_checksum) {
      const uint32_t csum =
         top != NULL ? arena_checksum(object_arena(tree_to_object(top))) : 0;
      if (csum == 0 || hdr.elab_checksum != csum) {
         close(fd);
         return false;
      }
   }

   if (expect_fp != NULL
       && memcmp(hdr.fp.build_id_sha256, expect_fp->build_id_sha256, 32) != 0) {
      close(fd);
      return false;
   }

   if (check_fp && expect_fp != NULL && expect_digest != NULL) {
      if (memcmp(&hdr.fp, expect_fp, sizeof(hdr.fp)) != 0
          || memcmp(hdr.fp_digest, expect_digest, 32) != 0) {
         close(fd);
         return false;
      }
   }

   if (hdr.toc_off + hdr.toc_comp_len > hdr.file_size
       || hdr.eager_off + hdr.eager_comp_len > hdr.file_size
       || hdr.eager_off < hdr.toc_off + hdr.toc_comp_len) {
      close(fd);
      return false;
   }

   void *toc_comp = xmalloc(MAX(hdr.toc_comp_len, 1u));
   if (!persist_pread_all(fd, toc_comp, hdr.toc_comp_len, hdr.toc_off)) {
      free(toc_comp);
      close(fd);
      return false;
   }

   void *toc_raw = NULL;
   if (!zstd_decompress_buf(toc_comp, hdr.toc_comp_len, hdr.toc_raw_len,
                            &toc_raw)) {
      free(toc_comp);
      close(fd);
      return false;
   }
   free(toc_comp);

   if (fbuf_adler32(toc_raw, hdr.toc_raw_len) != hdr.toc_adler32) {
      free(toc_raw);
      close(fd);
      return false;
   }

   void *eager_comp = xmalloc(MAX(hdr.eager_comp_len, 1u));
   if (!persist_pread_all(fd, eager_comp, hdr.eager_comp_len, hdr.eager_off)) {
      free(eager_comp);
      free(toc_raw);
      close(fd);
      return false;
   }

   void *eager_raw = NULL;
   if (!zstd_decompress_buf(eager_comp, hdr.eager_comp_len, hdr.eager_raw_len,
                            &eager_raw)) {
      free(eager_comp);
      free(toc_raw);
      close(fd);
      return false;
   }
   free(eager_comp);

   if (fbuf_adler32(eager_raw, hdr.eager_raw_len) != hdr.eager_adler32) {
      free(eager_raw);
      free(toc_raw);
      close(fd);
      return false;
   }

   typedef struct {
      ident_t         name;
      ident_t         parent;
      mir_unit_kind_t kind;
      mir_lower_fn_t  fn;
      object_t       *object;
   } rd_defer_t;

   rd_defer_t *defers = NULL;
   mir_leaf_table_t *leaf_tab = NULL;
   mir_persist_t *p = xcalloc(sizeof(mir_persist_t));
   p->fd = fd;
   p->total_units = hdr.nunits;

   pb_rd_t tr = { .data = toc_raw, .len = hdr.toc_raw_len };

   // Strings
   p->nidents = (uint32_t)pb_rd_uint(&tr);
   if (tr.err || p->nidents == 0)
      goto fail;
   p->idents = xcalloc_array(p->nidents, sizeof(ident_t));
   for (uint32_t i = 1; i < p->nidents && !tr.err; i++) {
      const size_t slen = (size_t)pb_rd_uint(&tr);
      if (tr.err || slen > tr.len - tr.pos) {
         tr.err = true;
         break;
      }
      p->idents[i] = ident_new_n((const char *)(tr.data + tr.pos), slen);
      tr.pos += slen;
   }
   if (tr.err)
      goto fail;

   // Files
   p->nfiles = (uint32_t)pb_rd_uint(&tr);
   if (tr.err || p->nfiles == 0)
      goto fail;
   p->file_remap = xcalloc_array(p->nfiles, sizeof(file_ref_t));
   p->file_remap[0] = FILE_INVALID;
   for (uint32_t i = 1; i < p->nfiles && !tr.err; i++) {
      ident_t fn = rd_str(p, &tr);
      if (!tr.err)
         p->file_remap[i] = fn != NULL ? loc_file_ref(istr(fn), NULL)
                                       : FILE_INVALID;
   }
   if (tr.err)
      goto fail;

   // Objects
   p->nobjects = (uint32_t)pb_rd_uint(&tr);
   if (tr.err || p->nobjects == 0)
      goto fail;
   p->objects = xcalloc_array(p->nobjects, sizeof(object_t *));
   for (uint32_t i = 1; i < p->nobjects && !tr.err; i++) {
      ident_t mod = rd_str(p, &tr);
      const ptrdiff_t off = (ptrdiff_t)pb_rd_int(&tr);
      if (!tr.err && mod != NULL)
         p->objects[i] = object_from_locus(mod, off, lib_load_handler);
   }
   if (tr.err)
      goto fail;

   if (!rebuild_types(mc, p, &tr))
      goto fail;

   // Deferred descriptors (parsed cleanly before mutating mc->map)
   const unsigned ndefers = (unsigned)pb_rd_uint(&tr);
   defers = ndefers > 0 ? xcalloc_array(ndefers, sizeof(rd_defer_t)) : NULL;
   for (unsigned i = 0; i < ndefers && !tr.err; i++) {
      defers[i].name   = rd_str(p, &tr);
      defers[i].parent = rd_str(p, &tr);
      defers[i].kind   = (mir_unit_kind_t)pb_rd_u8(&tr);
      const int cb_id  = (int)pb_rd_u8(&tr);
      defers[i].object = rd_obj(p, &tr);
      defers[i].fn     = persist_cb_fn(cb_id);
      if (defers[i].fn == NULL)
         tr.err = true;
   }
   if (tr.err)
      goto fail;

   // svsim_plan kernel replay table
   const unsigned nrecs = (unsigned)pb_rd_uint(&tr);
   if (!tr.err && nrecs > 0) {
      p->nplan_recs = nrecs;
      p->plan_recs = xcalloc_array(nrecs, sizeof(svsim_plan_kernel_rec_t));
      for (unsigned i = 0; i < nrecs && !tr.err; i++) {
         p->plan_recs[i].body = vlog_from_object(rd_obj(p, &tr));
         if (p->plan_recs[i].body == NULL) {
            tr.err = true;
            break;
         }

         const unsigned nm = (unsigned)pb_rd_uint(&tr);
         p->plan_recs[i].nmodelled = nm;
         if (nm > 0)
            p->plan_recs[i].modelled = xmalloc_array(nm, sizeof(vlog_node_t));
         for (unsigned j = 0; j < nm && !tr.err; j++) {
            p->plan_recs[i].modelled[j] = vlog_from_object(rd_obj(p, &tr));
            if (p->plan_recs[i].modelled[j] == NULL)
               tr.err = true;
         }

         const unsigned nk = (unsigned)pb_rd_uint(&tr);
         p->plan_recs[i].nkernel = nk;
         if (nk > 0)
            p->plan_recs[i].kernel = xmalloc_array(nk, sizeof(vlog_node_t));
         for (unsigned j = 0; j < nk && !tr.err; j++) {
            p->plan_recs[i].kernel[j] = vlog_from_object(rd_obj(p, &tr));
            if (p->plan_recs[i].kernel[j] == NULL)
               tr.err = true;
         }
      }
   }
   if (tr.err)
      goto fail;

   // vlog_lower side tables
   vlog_persist_state_t vs = {};
   vs.nclasses = (unsigned)pb_rd_uint(&tr);
   if (!tr.err && vs.nclasses > 0) {
      vs.classes = xmalloc_array(vs.nclasses, sizeof(vlog_persist_named_t));
      for (unsigned i = 0; i < vs.nclasses && !tr.err; i++) {
         vs.classes[i].name = rd_str(p, &tr);
         vs.classes[i].node = vlog_from_object(rd_obj(p, &tr));
         if (vs.classes[i].node == NULL)
            tr.err = true;
      }
   }
   vs.nscopes = (unsigned)pb_rd_uint(&tr);
   if (!tr.err && vs.nscopes > 0) {
      vs.scopes = xmalloc_array(vs.nscopes, sizeof(ident_t));
      for (unsigned i = 0; i < vs.nscopes && !tr.err; i++)
         vs.scopes[i] = rd_str(p, &tr);
   }
   vs.nspec_scopes = (unsigned)pb_rd_uint(&tr);
   if (!tr.err && vs.nspec_scopes > 0) {
      vs.spec_scopes = xmalloc_array(vs.nspec_scopes, sizeof(vlog_persist_named_t));
      for (unsigned i = 0; i < vs.nspec_scopes && !tr.err; i++) {
         vs.spec_scopes[i].name = rd_str(p, &tr);
         vs.spec_scopes[i].node = vlog_from_object(rd_obj(p, &tr));
         if (vs.spec_scopes[i].node == NULL)
            tr.err = true;
      }
   }
   vs.niface_bodies = (unsigned)pb_rd_uint(&tr);
   if (!tr.err && vs.niface_bodies > 0) {
      vs.iface_bodies = xmalloc_array(vs.niface_bodies, sizeof(vlog_persist_named_t));
      for (unsigned i = 0; i < vs.niface_bodies && !tr.err; i++) {
         vs.iface_bodies[i].name = rd_str(p, &tr);
         vs.iface_bodies[i].node = vlog_from_object(rd_obj(p, &tr));
         if (vs.iface_bodies[i].node == NULL)
            tr.err = true;
      }
   }
   vlog_node_t **vdests[6] = {
      &vs.multi_driver_nets,
      &vs.assigned_nets,
      &vs.forced_decls,
      &vs.scanned_driver_bodies,
      &vs.checked_input_mods,
      &vs.driven_input_ports,
   };
   unsigned *vdcounts[6] = {
      &vs.nmulti_driver_nets,
      &vs.nassigned_nets,
      &vs.nforced_decls,
      &vs.nscanned_driver_bodies,
      &vs.nchecked_input_mods,
      &vs.ndriven_input_ports,
   };
   for (int k = 0; k < 6 && !tr.err; k++) {
      const unsigned cnt = (unsigned)pb_rd_uint(&tr);
      *vdcounts[k] = cnt;
      if (!tr.err && cnt > 0) {
         *vdests[k] = xmalloc_array(cnt, sizeof(vlog_node_t));
         for (unsigned i = 0; i < cnt && !tr.err; i++) {
            (*vdests[k])[i] = vlog_from_object(rd_obj(p, &tr));
            if ((*vdests[k])[i] == NULL)
               tr.err = true;
         }
      }
   }
   if (!tr.err) {
      vs.nengine_procs = (unsigned)pb_rd_uint(&tr);
      if (!tr.err && vs.nengine_procs > 0) {
         vs.engine_procs = xmalloc_array(vs.nengine_procs,
                                         sizeof(vlog_persist_engine_proc_t));
         for (unsigned i = 0; i < vs.nengine_procs && !tr.err; i++) {
            vs.engine_procs[i].root = rd_str(p, &tr);
            vs.engine_procs[i].stmt = rd_str(p, &tr);
            vs.engine_procs[i].proc_id = (uint32_t)pb_rd_uint(&tr);
         }
      }
   }
   if (!tr.err) {
      vs.ngen_parents = (unsigned)pb_rd_uint(&tr);
      if (!tr.err && vs.ngen_parents > 0) {
         vs.gen_parents = xmalloc_array(vs.ngen_parents,
                                        sizeof(vlog_persist_gen_parent_t));
         for (unsigned i = 0; i < vs.ngen_parents && !tr.err; i++) {
            vs.gen_parents[i].qual = rd_str(p, &tr);
            vs.gen_parents[i].parent = rd_str(p, &tr);
         }
      }
   }
   if (tr.err) {
      vlog_lower_free_persist_state(&vs);
      goto fail;
   }

   // Leaf-cell descriptor table (5 flat arrays)
   const uint32_t leaf_nres = (uint32_t)pb_rd_uint(&tr);
   if (!tr.err && leaf_nres > 0) {
      if (leaf_nres >= LEAF_RES_NONE)
         tr.err = true;
      else {
         leaf_tab = xcalloc(sizeof(mir_leaf_table_t));
         leaf_tab->nres_fns = leaf_nres;
         leaf_tab->max_res_fns = leaf_nres;
         leaf_tab->res_fns = xcalloc_array(leaf_nres, sizeof(leaf_res_fn_t));
         for (uint32_t i = 0; i < leaf_nres && !tr.err; i++) {
            leaf_tab->res_fns[i].pkg_name = rd_str(p, &tr);
            leaf_tab->res_fns[i].var_name = rd_str(p, &tr);
            if (!tr.err && (leaf_tab->res_fns[i].pkg_name == NULL
                            || leaf_tab->res_fns[i].var_name == NULL))
               tr.err = true;
         }
      }
   }

   const uint32_t leaf_nparts = !tr.err ? (uint32_t)pb_rd_uint(&tr) : 0u;
   if (!tr.err && leaf_nparts > 0) {
      if (leaf_tab == NULL)
         leaf_tab = xcalloc(sizeof(mir_leaf_table_t));
      leaf_tab->nparts = leaf_nparts;
      leaf_tab->max_parts = leaf_nparts;
      leaf_tab->parts = xcalloc_array(leaf_nparts, sizeof(leaf_part_t));
      for (uint32_t i = 0; i < leaf_nparts && !tr.err; i++) {
         leaf_tab->parts[i].hops       = pb_rd_u8(&tr);
         leaf_tab->parts[i].slot       = pb_rd_u16(&tr);
         leaf_tab->parts[i].bit_offset = (int32_t)pb_rd_int(&tr);
         if (!tr.err && leaf_tab->parts[i].hops < 1)
            tr.err = true;
      }
   }

   const uint32_t leaf_nlinks = !tr.err ? (uint32_t)pb_rd_uint(&tr) : 0u;
   if (!tr.err && leaf_nlinks > 0) {
      if (leaf_tab == NULL)
         leaf_tab = xcalloc(sizeof(mir_leaf_table_t));
      leaf_tab->nlinks = leaf_nlinks;
      leaf_tab->max_links = leaf_nlinks;
      leaf_tab->links = xcalloc_array(leaf_nlinks, sizeof(leaf_link_t));
      for (uint32_t i = 0; i < leaf_nlinks && !tr.err; i++) {
         leaf_link_t *ll = &leaf_tab->links[i];
         ll->starts     = pb_rd_u64(&tr);
         ll->const_mask = pb_rd_u64(&tr);
         ll->const_a    = pb_rd_u64(&tr);
         ll->const_b    = pb_rd_u64(&tr);
         ll->part_base  = (uint32_t)pb_rd_uint(&tr);
         ll->nparts     = pb_rd_u16(&tr);
         ll->width      = pb_rd_u16(&tr);
         if (!tr.err && (uint64_t)ll->part_base + ll->nparts > leaf_nparts)
            tr.err = true;
      }
   }

   const uint32_t leaf_nports = !tr.err ? (uint32_t)pb_rd_uint(&tr) : 0u;
   if (!tr.err && leaf_nports > 0) {
      if (leaf_tab == NULL)
         leaf_tab = xcalloc(sizeof(mir_leaf_table_t));
      leaf_tab->nports = leaf_nports;
      leaf_tab->max_ports = leaf_nports;
      leaf_tab->ports = xcalloc_array(leaf_nports, sizeof(leaf_port_t));
      for (uint32_t i = 0; i < leaf_nports && !tr.err; i++) {
         leaf_port_t *lp = &leaf_tab->ports[i];
         lp->kind          = pb_rd_u8(&tr);
         lp->hops          = pb_rd_u8(&tr);
         lp->res_idx       = pb_rd_u8(&tr);
         lp->link_dir      = pb_rd_u8(&tr);
         lp->init_val      = pb_rd_u8(&tr);
         lp->elem_size     = pb_rd_u8(&tr);
         lp->slot          = pb_rd_u16(&tr);
         lp->wrap_decl_idx = pb_rd_u16(&tr);
         lp->sig_flags     = pb_rd_u32(&tr);
         lp->bit_offset    = (int32_t)pb_rd_int(&tr);
         lp->link_idx      = (uint32_t)pb_rd_uint(&tr);
         if (!tr.err) {
            if (lp->kind > LEAF_PORT_LINK)
               tr.err = true;
            else if (lp->kind == LEAF_PORT_ALIAS && lp->hops < 1)
               tr.err = true;
            if (lp->res_idx != LEAF_RES_NONE && lp->res_idx >= leaf_nres)
               tr.err = true;
            if (lp->kind == LEAF_PORT_LINK && lp->link_idx >= leaf_nlinks)
               tr.err = true;
         }
      }
   }

   const uint32_t leaf_nsrcs = !tr.err ? (uint32_t)pb_rd_uint(&tr) : 0u;
   if (!tr.err && leaf_nsrcs > 0) {
      if (leaf_tab == NULL)
         leaf_tab = xcalloc(sizeof(mir_leaf_table_t));
      leaf_tab->nstage_srcs = leaf_nsrcs;
      leaf_tab->max_stage_srcs = leaf_nsrcs;
      leaf_tab->stage_srcs = xcalloc_array(leaf_nsrcs,
                                           sizeof(leaf_stage_src_t));
      for (uint32_t i = 0; i < leaf_nsrcs && !tr.err; i++) {
         leaf_tab->stage_srcs[i].port_idx = pb_rd_u16(&tr);
         leaf_tab->stage_srcs[i].off      = (uint32_t)pb_rd_uint(&tr);
         leaf_tab->stage_srcs[i].cnt      = (uint32_t)pb_rd_uint(&tr);
      }
   }

   const uint32_t leaf_nblobs = !tr.err ? (uint32_t)pb_rd_uint(&tr) : 0u;
   if (!tr.err && leaf_nblobs > 0) {
      if (leaf_tab == NULL)
         leaf_tab = xcalloc(sizeof(mir_leaf_table_t));
      leaf_tab->shape_blobs_len = leaf_nblobs;
      leaf_tab->max_shape_blobs = leaf_nblobs;
      leaf_tab->shape_blobs = xmalloc(leaf_nblobs);
      pb_rd_bytes(&tr, leaf_tab->shape_blobs, leaf_nblobs);
   }

   const uint32_t leaf_nshapes = !tr.err ? (uint32_t)pb_rd_uint(&tr) : 0u;
   if (!tr.err && leaf_nshapes > 0) {
      if (leaf_tab == NULL)
         leaf_tab = xcalloc(sizeof(mir_leaf_table_t));
      leaf_tab->nstage_shapes = leaf_nshapes;
      leaf_tab->max_stage_shapes = leaf_nshapes;
      leaf_tab->stage_shapes = xcalloc_array(leaf_nshapes,
                                             sizeof(leaf_stage_shape_t));
      for (uint32_t i = 0; i < leaf_nshapes && !tr.err; i++) {
         leaf_stage_shape_t *sh = &leaf_tab->stage_shapes[i];
         sh->blob_off  = (uint32_t)pb_rd_uint(&tr);
         sh->blob_size = (uint32_t)pb_rd_uint(&tr);
         sh->src_base  = (uint32_t)pb_rd_uint(&tr);
         sh->nsrcs     = pb_rd_u16(&tr);
         if (!tr.err && ((uint64_t)sh->blob_off + sh->blob_size > leaf_nblobs
                         || (sh->blob_off & 7u) != 0
                         || (uint64_t)sh->src_base + sh->nsrcs > leaf_nsrcs))
            tr.err = true;
      }
   }

   const uint32_t leaf_nu32 = !tr.err ? (uint32_t)pb_rd_uint(&tr) : 0u;
   if (!tr.err && leaf_nu32 > 0) {
      if (leaf_tab == NULL)
         leaf_tab = xcalloc(sizeof(mir_leaf_table_t));
      leaf_tab->cvals.u32_cnt = leaf_nu32;
      leaf_tab->cvals.u32_cap = leaf_nu32;
      leaf_tab->cvals.u32 = xmalloc_array(leaf_nu32, sizeof(uint32_t));
      pb_rd_bytes(&tr, leaf_tab->cvals.u32, leaf_nu32 * sizeof(uint32_t));
   }

   const uint32_t leaf_ni64 = !tr.err ? (uint32_t)pb_rd_uint(&tr) : 0u;
   if (!tr.err && leaf_ni64 > 0) {
      if (leaf_tab == NULL)
         leaf_tab = xcalloc(sizeof(mir_leaf_table_t));
      leaf_tab->cvals.i64_cnt = leaf_ni64;
      leaf_tab->cvals.i64_cap = leaf_ni64;
      leaf_tab->cvals.i64 = xmalloc_array(leaf_ni64, sizeof(int64_t));
      pb_rd_bytes(&tr, leaf_tab->cvals.i64, leaf_ni64 * sizeof(int64_t));
   }

   const uint32_t leaf_ntchk = !tr.err ? (uint32_t)pb_rd_uint(&tr) : 0u;
   if (!tr.err && leaf_ntchk > 0) {
      if (leaf_tab == NULL)
         leaf_tab = xcalloc(sizeof(mir_leaf_table_t));
      leaf_tab->ntcheck_slots = leaf_ntchk;
      leaf_tab->max_tcheck_slots = leaf_ntchk;
      leaf_tab->tcheck_slots = xmalloc_array(leaf_ntchk, sizeof(int64_t));
      pb_rd_bytes(&tr, leaf_tab->tcheck_slots, leaf_ntchk * sizeof(int64_t));
   }

   const uint32_t leaf_nstages = !tr.err ? (uint32_t)pb_rd_uint(&tr) : 0u;
   if (!tr.err && leaf_nstages > 0) {
      if (leaf_tab == NULL)
         leaf_tab = xcalloc(sizeof(mir_leaf_table_t));
      leaf_tab->nstages = leaf_nstages;
      leaf_tab->max_stages = leaf_nstages;
      leaf_tab->stages = xcalloc_array(leaf_nstages, sizeof(leaf_stage_t));
      for (uint32_t i = 0; i < leaf_nstages && !tr.err; i++) {
         leaf_stage_t *ls = &leaf_tab->stages[i];
         ls->kind           = pb_rd_u8(&tr);
         ls->dst_hops       = pb_rd_u8(&tr);
         ls->port_idx       = pb_rd_u16(&tr);
         ls->shape_idx      = pb_rd_u16(&tr);
         ls->dst_slot       = pb_rd_u16(&tr);
         ls->dst_bit_offset = (int32_t)pb_rd_int(&tr);
         ls->val_off        = (uint32_t)pb_rd_uint(&tr);
         if (!tr.err && (ls->dst_hops < 1
                         || ls->shape_idx >= leaf_nshapes
                         || ls->val_off >= leaf_nu32))
            tr.err = true;
      }
   }

   const uint32_t leaf_ndescs = !tr.err ? (uint32_t)pb_rd_uint(&tr) : 0u;
   if (!tr.err && leaf_ndescs > 0) {
      if (leaf_tab == NULL)
         leaf_tab = xcalloc(sizeof(mir_leaf_table_t));
      leaf_tab->ndescs = leaf_ndescs;
      leaf_tab->max_descs = leaf_ndescs;
      leaf_tab->descs = xcalloc_array(leaf_ndescs, sizeof(leaf_desc_t));
      for (uint32_t i = 0; i < leaf_ndescs && !tr.err; i++) {
         leaf_desc_t *ld = &leaf_tab->descs[i];
         ld->qual            = rd_str(p, &tr);
         ld->body_name       = rd_str(p, &tr);
         ld->port_base       = (uint32_t)pb_rd_uint(&tr);
         ld->nports          = pb_rd_u16(&tr);
         ld->flags           = pb_rd_u16(&tr);
         ld->param_vec2_mask = pb_rd_u32(&tr);
         ld->stage_base      = (uint32_t)pb_rd_uint(&tr);
         ld->nstages         = pb_rd_u16(&tr);
         ld->tcheck_off      = (uint32_t)pb_rd_uint(&tr);
         if (!tr.err && (ld->qual == NULL || ld->body_name == NULL
                         || 1u + 2u * (uint32_t)ld->nports
                            + ((ld->flags & LEAF_F_SDF_TCHECK) ? 1u : 0u)
                            > LEAF_MAX_ARGS
                         || (uint64_t)ld->port_base + ld->nports > leaf_nports
                         || (uint64_t)ld->stage_base + ld->nstages > leaf_nstages
                         || ((ld->flags & LEAF_F_SDF_TCHECK)
                             && ld->tcheck_off >= leaf_ntchk)))
            tr.err = true;
         if (!tr.err) {
            for (uint16_t k = 0; k < ld->nstages && !tr.err; k++) {
               const leaf_stage_t *ls = &leaf_tab->stages[ld->stage_base + k];
               const leaf_stage_shape_t *sh =
                  &leaf_tab->stage_shapes[ls->shape_idx];
               if (ls->port_idx >= ld->nports)
                  tr.err = true;
               for (uint16_t si = 0; si < sh->nsrcs && !tr.err; si++) {
                  const leaf_stage_src_t *src =
                     &leaf_tab->stage_srcs[sh->src_base + si];
                  if (src->port_idx >= ld->nports)
                     tr.err = true;
               }
            }
         }
      }
   }

   if (tr.err) {
      vlog_lower_free_persist_state(&vs);
      goto fail;
   }

   // Lazy stubs directory
   const uint32_t nlazy = (uint32_t)pb_rd_uint(&tr);
   if (tr.err || nlazy != hdr.nlazy) {
      vlog_lower_free_persist_state(&vs);
      goto fail;
   }

   const uint64_t lazy_base = hdr.eager_off + hdr.eager_comp_len;
   p->nstubs = nlazy;
   if (nlazy > 0) {
      p->stubs = xcalloc_array(nlazy, sizeof(mir_lazy_stub_t));
      p->stub_map = hash_new(MAX(64u, nlazy * 2u));
      for (uint32_t i = 0; i < nlazy && !tr.err; i++) {
         mir_lazy_stub_t *s = &(p->stubs[i]);
         s->name     = rd_str(p, &tr);
         s->object   = rd_obj(p, &tr);
         s->off      = lazy_base + pb_rd_uint(&tr);
         s->comp_len = (uint32_t)pb_rd_uint(&tr);
         s->raw_len  = (uint32_t)pb_rd_uint(&tr);
         s->adler32  = pb_rd_u32(&tr);
         s->flags    = pb_rd_u8(&tr);
         s->dir_idx  = i;
         pb_rd_bytes(&tr, s->digest, 32);

         if (!tr.err && (s->off + s->comp_len > hdr.file_size))
            tr.err = true;
         else if (!tr.err && s->name != NULL)
            hash_put(p->stub_map, s->name, s);
      }
   }

   if (tr.err || tr.pos != tr.len) {
      vlog_lower_free_persist_state(&vs);
      goto fail;
   }

   typedef struct {
      persist_unit_state_t state;
      void                *ptr;
   } rd_eager_item_t;
   A(rd_eager_item_t) eager_items = AINIT;
   hash_t *pending_eager = hash_new(MAX(64u, hdr.nunits - hdr.nlazy));

   // Eagerly materialize non-lazy units in topological order before mutating
   // mc->map so a corrupt payload never leaves partial state on fallback.
   pb_rd_t er = { .data = eager_raw, .len = hdr.eager_raw_len };
   while (er.pos < er.len && !er.err) {
      const uint8_t kind = pb_rd_u8(&er);
      if (kind == PERSIST_UNIT_GENERATED) {
         mir_unit_t *mu = rd_unit_payload(mc, p, &er, NULL, false,
                                          pending_eager);
         if (mu == NULL) {
            er.err = true;
            break;
         }
         APUSH(eager_items, ((rd_eager_item_t){
            .state = PERSIST_UNIT_GENERATED, .ptr = mu }));
         hash_put(pending_eager, mu->name, tag_pointer(mu, UNIT_GENERATED));
      }
      else if (kind == PERSIST_UNIT_FREED) {
         mir_shape_t *sh = rd_shape(mc, p, &er, pending_eager);
         if (sh == NULL) {
            er.err = true;
            break;
         }
         APUSH(eager_items, ((rd_eager_item_t){
            .state = PERSIST_UNIT_FREED, .ptr = sh }));
         hash_put(pending_eager, sh->name, tag_pointer(sh, UNIT_FREED));
      }
      else
         er.err = true;
   }

   hash_free(pending_eager);

   if (er.err) {
      for (unsigned i = 0; i < eager_items.count; i++) {
         if (eager_items.items[i].state == PERSIST_UNIT_GENERATED)
            mir_unit_discard(eager_items.items[i].ptr);
         else {
            mir_shape_t *sh = eager_items.items[i].ptr;
            hash_free(sh->objmap);
            sh->objmap = NULL;
         }
      }
      ACLEAR(eager_items);
      vlog_lower_free_persist_state(&vs);
      goto fail;
   }

   for (unsigned i = 0; i < eager_items.count; i++) {
      if (eager_items.items[i].state == PERSIST_UNIT_GENERATED)
         mir_put_unit(mc, eager_items.items[i].ptr);
      else {
         mir_shape_t *sh = eager_items.items[i].ptr;
         chash_put(mc->map, sh->name, tag_pointer(sh, UNIT_FREED));
      }
      p->eager_units++;
   }
   ACLEAR(eager_items);

   for (unsigned i = 0; i < ndefers; i++)
      mir_defer(mc, defers[i].name, defers[i].parent, defers[i].kind,
                defers[i].fn, defers[i].object);

   for (uint32_t i = 0; i < nlazy; i++)
      chash_put(mc->map, p->stubs[i].name,
                tag_pointer(&(p->stubs[i]), UNIT_LAZY_PERSIST));

   vlog_lower_import_persist_state(mc, &vs);
   vlog_lower_free_persist_state(&vs);

   if (leaf_tab != NULL) {
      mir_leaf_table_rebuild_index(leaf_tab);
      mir_leaf_table_free(mc->leaf_table);
      mc->leaf_table = leaf_tab;
      leaf_tab = NULL;
   }

   mc->persist = p;
   free(defers);
   free(eager_raw);
   free(toc_raw);
   return true;

 fail:
   mir_leaf_table_free(leaf_tab);
   free(defers);
   mir_persist_free(p);
   free(eager_raw);
   free(toc_raw);
   return false;
}

bool mir_persist_try_load(lib_t work, tree_t top, mir_context_t *mc,
                          cover_data_t *cover)
{
   if (!mir_persist_enabled() || work == NULL || top == NULL || mc == NULL)
      return false;

   if (MAX(0, env_int("NVC_SVSIM_STATS", 0)) > 0)
      return false;

   if (opt_get_str(OPT_LOWER_VERBOSE) != NULL)
      return false;

   LOCAL_TEXT_BUF path = tb_new();
   if (!lib_mir_path(work, tree_ident(top), path))
      return false;

   mir_persist_fp_t fp;
   uint8_t digest[32];
   mir_persist_fp_collect(&fp, digest, top, cover, false);

   if (mir_persist_load_file(tb_get(path), mc, top, &fp, digest, true, true))
      return true;

   if (!variants_enabled())
      return false;

   // The lowering an earlier run made for the same options
   uint8_t vdigest[32];
   variant_digest(digest, vdigest);

   LOCAL_TEXT_BUF vpath = tb_new();
   if (!variant_path(work, top, vdigest, vpath)
       || !mir_persist_load_file(tb_get(vpath), mc, top, &fp, vdigest,
                                 true, true))
      return false;

   mc->persist->variant = true;

   // The least recently used variant is the first to go
   (void)utime(tb_get(vpath), NULL);
   return true;
}

bool mir_persist_open(lib_t work, tree_t top, mir_context_t *mc)
{
   if (work == NULL || top == NULL || mc == NULL)
      return false;

   LOCAL_TEXT_BUF path = tb_new();
   if (!lib_mir_path(work, tree_ident(top), path))
      return false;

   return mir_persist_load_file(tb_get(path), mc, top, NULL, NULL,
                                false, false);
}

void mir_persist_get_stats(mir_context_t *mc, mir_persist_stats_t *out)
{
   memset(out, '\0', sizeof(*out));
   if (mc == NULL)
      return;

   out->recovered_units = atomic_load(&mc->missing_recovered);
   if (mc->persist == NULL)
      return;

   out->loaded            = true;
   out->variant           = mc->persist->variant;
   out->total_units       = mc->persist->total_units;
   out->eager_units       = mc->persist->eager_units;
   out->lazy_stubs        = mc->persist->nstubs;
   out->lazy_materialized = relaxed_load(&mc->persist->lazy_materialized);
}

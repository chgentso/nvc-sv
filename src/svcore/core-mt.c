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
#include "jit/jit.h"
#include "jit/jit-priv.h"
#include "rt/mspace.h"
#include "svcore/core-mt.h"

#include <assert.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __linux__
#include <linux/futex.h>
#include <sched.h>
#include <sys/syscall.h>
#include <unistd.h>
#elif defined(__MINGW32__)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <sched.h>
#endif

static inline void svcore_cpu_pause(void)
{
#if defined(__x86_64__) || defined(__i386__)
   __asm__ volatile ("pause" ::: "memory");
#elif defined(__aarch64__)
   __asm__ volatile ("yield; isb" ::: "memory");
#elif defined(__arm__)
   __asm__ volatile ("yield" ::: "memory");
#else
   spin_wait();
#endif
}

static inline void svcore_yield(void)
{
#ifdef __MINGW32__
   SwitchToThread();
#else
   sched_yield();
#endif
}

static inline void svcore_spin_backoff(uint32_t *spins)
{
   if (likely(++(*spins) < SVCORE_MT_BARRIER_SPIN_ITERS)) {
      svcore_cpu_pause();
   }
   else {
      *spins = 0;
      svcore_yield();
   }
}

////////////////////////////////////////////////////////////////////////////////
// Low-Latency Adaptive Spin-Futex Wakeup Primitive

#ifdef __linux__
static inline void svcore_futex_wait(uint32_t *addr, uint32_t expected)
{
   syscall(SYS_futex, addr, FUTEX_WAIT_PRIVATE, expected, NULL, NULL, 0);
}

static inline void svcore_futex_wake_all(uint32_t *addr)
{
   syscall(SYS_futex, addr, FUTEX_WAKE_PRIVATE, INT_MAX, NULL, NULL, 0);
}
#elif defined(__MINGW32__)
static SRWLOCK            svcore_win_mtx = SRWLOCK_INIT;
static CONDITION_VARIABLE svcore_win_cv  = CONDITION_VARIABLE_INIT;

static inline void svcore_futex_wait(uint32_t *addr, uint32_t expected)
{
   AcquireSRWLockExclusive(&svcore_win_mtx);
   if (__atomic_load_n(addr, __ATOMIC_SEQ_CST) == expected)
      SleepConditionVariableSRW(&svcore_win_cv, &svcore_win_mtx, INFINITE, 0);
   ReleaseSRWLockExclusive(&svcore_win_mtx);
}

static inline void svcore_futex_wake_all(uint32_t *addr)
{
   (void)addr;
   AcquireSRWLockExclusive(&svcore_win_mtx);
   WakeAllConditionVariable(&svcore_win_cv);
   ReleaseSRWLockExclusive(&svcore_win_mtx);
}
#else
static pthread_mutex_t svcore_fallback_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  svcore_fallback_cv  = PTHREAD_COND_INITIALIZER;

static inline void svcore_futex_wait(uint32_t *addr, uint32_t expected)
{
   pthread_mutex_lock(&svcore_fallback_mtx);
   if (__atomic_load_n(addr, __ATOMIC_SEQ_CST) == expected)
      pthread_cond_wait(&svcore_fallback_cv, &svcore_fallback_mtx);
   pthread_mutex_unlock(&svcore_fallback_mtx);
}

static inline void svcore_futex_wake_all(uint32_t *addr)
{
   (void)addr;
   pthread_mutex_lock(&svcore_fallback_mtx);
   pthread_cond_broadcast(&svcore_fallback_cv);
   pthread_mutex_unlock(&svcore_fallback_mtx);
}
#endif

static bool svcore_mt_force(void)
{
   static int cached = -1;
   if (unlikely(cached < 0)) {
      const char *env = getenv("NVC_SV_CORE_MT_FORCE");
      cached = (env != NULL && *env != '\0' && strcmp(env, "0") != 0) ? 1 : 0;
   }
   return cached != 0;
}

static uint64_t svcore_mt_min_nba_ns(void)
{
   static int64_t cached = -1;
   if (unlikely(cached < 0)) {
      const char *env = getenv("NVC_SV_CORE_MT_MIN_NS");
      cached = (env != NULL && *env != '\0')
         ? MAX(0, atoll(env))
         : (int64_t)SVCORE_MT_MIN_NBA_NS;
   }
   return (uint64_t)cached;
}

static uint64_t svcore_mt_spin_ns(void)
{
   static int64_t cached = -1;
   if (unlikely(cached < 0)) {
      const char *env = getenv("NVC_SV_CORE_MT_SPIN_NS");
      cached = (env != NULL && *env != '\0')
         ? MAX(0, atoll(env))
         : (int64_t)SVCORE_MT_SPIN_NS;
   }
   return (uint64_t)cached;
}

static uint32_t svcore_mt_warmup_epochs(void)
{
   static int64_t cached = -1;
   if (unlikely(cached < 0)) {
      const char *env = getenv("NVC_SV_CORE_MT_WARMUP");
      cached = (env != NULL && *env != '\0')
         ? MAX(0, atoll(env))
         : (int64_t)SVCORE_MT_WARMUP_EPOCHS;
   }
   return (uint32_t)cached;
}

static int cmp_u32(const void *a, const void *b)
{
   const uint32_t ua = *(const uint32_t *)a;
   const uint32_t ub = *(const uint32_t *)b;
   return ua < ub ? -1 : (ua > ub ? 1 : 0);
}

static uint64_t svcore_mt_median_ns(const uint32_t *samples, uint32_t count)
{
   if (count == 0u)
      return 0u;
   uint32_t buf[SVCORE_MT_PROBE_SAMPLES];
   const uint32_t n = MIN(count, SVCORE_MT_PROBE_SAMPLES);
   memcpy(buf, samples, n * sizeof(uint32_t));
   qsort(buf, n, sizeof(uint32_t), cmp_u32);
   return (uint64_t)buf[n / 2u];
}

bool svcore_mt_lazy_force(void)
{
   return svcore_mt_force() || svcore_mt_min_nba_ns() == 0u;
}

void svcore_mt_lazy_init(svcore_mt_lazy_t *lz, bool eligible)
{
   memset(lz, 0, sizeof(*lz));
   lz->eligible = eligible ? 1u : 0u;
   lz->force    = (eligible && svcore_mt_lazy_force()) ? 1u : 0u;
}

bool svcore_mt_lazy_record_st(svcore_mt_lazy_t *lz, uint64_t dt_ns,
                              bool valid_sample, bool jit_ready)
{
   if (!lz->eligible || lz->tried)
      return false;
   if (lz->force) {
      lz->tried = 1u;
      return true;
   }
   lz->st_epochs++;
   const uint32_t warmup = svcore_mt_warmup_epochs();
   if (lz->st_epochs < warmup)
      return false;
   if (!valid_sample) {
      if (jit_ready && ++lz->invalid_epochs >= 1024u) {
         lz->tried    = 1u;
         lz->bypassed = 1u;
      }
      return false;
   }
   const uint32_t idx = lz->st_samples++;
   lz->probe_ns[idx] = dt_ns > UINT32_MAX ? UINT32_MAX : (uint32_t)dt_ns;
   if (lz->st_samples < SVCORE_MT_PROBE_SAMPLES)
      return false;
   lz->tried = 1u;
   lz->ewma_nba_ns = svcore_mt_median_ns(lz->probe_ns, lz->st_samples);
   const uint64_t min_ns = svcore_mt_min_nba_ns();
   if (min_ns > 0u && lz->ewma_nba_ns < min_ns) {
      lz->bypassed = 1u;
      return false;
   }
   return true;
}

void svcore_mt_seed_from_lazy(svcore_mt_reg_t *mt, const svcore_mt_lazy_t *lz)
{
   if (mt == NULL || lz == NULL || lz->force)
      return;
   mt->ewma_nba_ns = lz->ewma_nba_ns;
   mt->st_probe_ns = lz->ewma_nba_ns;
   mt->mt_probe_ns = 0;
   mt->epoch_count = lz->st_epochs;
   mt->cal_samples = 0;
   mt->cal_phase   = 2u;   // Skip redundant ST probe; start directly in MT probe
   mt->mt_bypass   = false;
   mt->ewma_calibrated = false;
}

////////////////////////////////////////////////////////////////////////////////
// Lock-Free 64-Bit Affinity-First Task Claim (Owner-Pinned Grace Before Steal)

static inline bool pool_claim_task(svcore_mt_pool_t *pool, uint64_t aff,
                                   bool allow_steal, uint16_t *out,
                                   bool *was_steal)
{
   uint64_t cur = __atomic_load_n(&pool->ready_mask, __ATOMIC_ACQUIRE);
   while (cur != 0u) {
      const uint64_t pref = cur & aff;
      if (pref == 0u && !allow_steal)
         return false;
      const uint32_t bit = (uint32_t)__builtin_ctzll(pref != 0u ? pref : cur);
      const uint64_t next = cur & ~(UINT64_C(1) << bit);
      if (__atomic_compare_exchange_n(&pool->ready_mask, &cur, next, true,
                                      __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
         *out = (uint16_t)bit;
         *was_steal = (pref == 0u);
         return true;
      }
   }
   return false;
}

////////////////////////////////////////////////////////////////////////////////
// Worker Buffer Sizing & Per-Epoch Reset

static void worker_ensure_caps(svcore_mt_worker_t *w, const svcore_mt_reg_t *mt,
                               bool need_wdirty, uint32_t n_state_words)
{
   const uint32_t smw = MAX(1u, mt->smw);
   if (smw > w->smw_cap) {
      w->ran_steps_acc = xrealloc_array(w->ran_steps_acc, smw, sizeof(uint64_t));
      w->back_todo_acc = xrealloc_array(w->back_todo_acc, smw, sizeof(uint64_t));
      w->smw_cap = smw;
   }
   const uint32_t fmw = MAX(1u, mt->ff_mask_words);
   if (fmw > w->ff_mw_cap) {
      w->ff_dirty_acc   = xrealloc_array(w->ff_dirty_acc, fmw, sizeof(uint64_t));
      w->presampled_acc = xrealloc_array(w->presampled_acc, fmw, sizeof(uint64_t));
      w->ff_mw_cap = fmw;
   }
   if (need_wdirty && n_state_words > w->wdirty_nsw_cap) {
      const uint32_t nsw = MAX(1u, n_state_words);
      free(w->wdirty_bmap);
      free(w->wdirty_list);
      w->wdirty_bmap = xcalloc_array((nsw + 63u) / 64u, sizeof(uint64_t));
      w->wdirty_list = xcalloc_array(1u + nsw, sizeof(uint32_t));
      w->wdirty_nsw_cap = nsw;
   }
}

static inline void worker_reset_epoch_state(svcore_mt_worker_t *w,
                                            const svcore_mt_reg_t *mt,
                                            bool wdirty)
{
   w->mw_dirty_acc        = 0;
   w->n_changed_ff_hits   = 0;
   w->n_astar_step_hits   = 0;
   w->n_astar_ff_hits     = 0;
   w->any_state_changed   = false;
   w->any_step_changed    = false;
   w->out_pub_dirty       = false;
   w->deriv_clk_ff_chg    = false;
   w->deriv_arst_ff_chg   = false;
   w->deriv_clk_step_chg  = false;
   w->deriv_arst_step_chg = false;
   w->hit_back_edge       = false;

   w->st_comb_2s    = 0;
   w->st_comb_4s    = 0;
   w->st_comb_bails = 0;
   w->st_comb_ran   = 0;
   w->st_latch_2s   = 0;
   w->st_latch_4s   = 0;
   w->st_latch_bails = 0;
   w->st_ff_2s      = 0;
   w->st_ff_4s      = 0;
   w->st_ff_bails   = 0;
   w->st_ff_unchg   = 0;

   if (mt->smw > 0) {
      memset(w->ran_steps_acc, 0, mt->smw * sizeof(uint64_t));
      memset(w->back_todo_acc, 0, mt->smw * sizeof(uint64_t));
   }
   if (mt->ff_mask_words > 0) {
      memset(w->ff_dirty_acc, 0, mt->ff_mask_words * sizeof(uint64_t));
      if (mt->presample_enabled)
         memset(w->presampled_acc, 0, mt->ff_mask_words * sizeof(uint64_t));
   }

   if (unlikely(wdirty && w->wdirty_list != NULL && w->wdirty_list[0] != 0)) {
      const uint32_t cnt = w->wdirty_list[0];
      for (uint32_t i = 1u; i <= cnt; i++) {
         const uint32_t sl = w->wdirty_list[i];
         w->wdirty_bmap[sl >> 6] &= ~(UINT64_C(1) << (sl & 63u));
      }
      w->wdirty_list[0] = 0;
   }
}

////////////////////////////////////////////////////////////////////////////////
// 2-Level Registered-Tile + Acyclic Macro-Task Partitioner (M <= 64)

typedef struct {
   uint32_t id;
   uint32_t clk_dom;
} ff_sort_key_t;

static int cmp_ff_sort_key(const void *a, const void *b)
{
   const ff_sort_key_t *ka = (const ff_sort_key_t *)a;
   const ff_sort_key_t *kb = (const ff_sort_key_t *)b;
   if (ka->clk_dom != kb->clk_dom)
      return ka->clk_dom < kb->clk_dom ? -1 : 1;
   return ka->id < kb->id ? -1 : (ka->id > kb->id ? 1 : 0);
}

svcore_mt_reg_t *svcore_mt_reg_build(core_rt_region_t *reg,
                                     uint32_t nthreads,
                                     const svcore_mt_graph_in_t *g)
{
   const uint32_t S = g->n_steps;
   const uint32_t B = g->n_ff_banks;
   if (nthreads <= 1u || (S < 32u && B < 16u))
      return NULL;

   // Auto-cap active tiles to useful parallelism so smaller regions do not
   // over-subscribe workers (e.g. 4 tiles on ~200-step CPUs even at --threads=8).
   const uint32_t T = svcore_mt_tile_count(nthreads, S, B);
   if (T <= 1u)
      return NULL;

   const uint64_t build_t0 = get_timestamp_us();
   svcore_mt_reg_t *mt = xcalloc(sizeof(svcore_mt_reg_t));
   mt->reg                 = reg;
   mt->n_tiles             = T;
   mt->n_steps             = S;
   mt->n_ff_banks          = B;
   mt->smw                 = g->smw;
   mt->ff_mask_words       = g->ff_mask_words;
   mt->presample_elig_init = g->presample_enabled;
   mt->presample_enabled   = g->presample_enabled;
   mt->tiles               = xcalloc_array(T, sizeof(svcore_mt_tile_t));
   mt->ff_to_tile          = xcalloc_array(MAX(1u, B), sizeof(uint16_t));
   mt->step_to_task        = xcalloc_array(MAX(1u, S), sizeof(uint16_t));
   mt->step_local_idx      = xcalloc_array(MAX(1u, S), sizeof(uint32_t));
   mt->step_prev_x         = xcalloc_array(MAX(1u, S), 1);
   mt->ff_prev_x           = xcalloc_array(MAX(1u, B), 1);

   if (B > 0) {
      mt->pending_ff_mask   = xcalloc_array(MAX(1u, g->ff_mask_words), sizeof(uint64_t));
      mt->presampled_ff     = xcalloc_array(MAX(1u, g->ff_mask_words), sizeof(uint64_t));
      mt->presample_4s      = xcalloc_array(B, 1);
      mt->presample_has_x   = xcalloc_array(B, 1);
      mt->ff_presample_elig = xcalloc_array(B, 1);
      if (g->ff_presample_elig != NULL)
         memcpy(mt->ff_presample_elig, g->ff_presample_elig, B);
   }

   // -------------------------------------------------------------------------
   // Step A: Registered-Boundary Affinity Tiling (T tiles)
   // -------------------------------------------------------------------------
   uint16_t *step_tile LOCAL = xcalloc_array(MAX(1u, S), sizeof(uint16_t));
   uint64_t tile_ff_w[SVCORE_MT_MAX_THREADS]   = {};
   uint64_t tile_step_w[SVCORE_MT_MAX_THREADS] = {};

   // A1. Seed FF banks grouped by (clk_dom, bank_id) into T balanced buckets
   if (B > 0) {
      ff_sort_key_t *keys LOCAL = xmalloc_array(B, sizeof(ff_sort_key_t));
      uint64_t tot_ff_w = 0;
      for (uint32_t b = 0; b < B; b++) {
         keys[b].id      = b;
         keys[b].clk_dom = g->ff_clk_dom[b];
         tot_ff_w += MAX(1u, g->ff_nwords[b] * 4u);
      }
      qsort(keys, B, sizeof(ff_sort_key_t), cmp_ff_sort_key);

      const uint64_t target_ff = MAX(1u, (tot_ff_w + T - 1u) / T);
      uint32_t cur_t = 0;
      uint64_t acc_w = 0;
      for (uint32_t i = 0; i < B; i++) {
         const uint32_t b = keys[i].id;
         const uint64_t w = MAX(1u, g->ff_nwords[b] * 4u);
         if (cur_t + 1u < T && acc_w >= target_ff) {
            cur_t++;
            acc_w = 0;
         }
         mt->ff_to_tile[b] = (uint16_t)cur_t;
         tile_ff_w[cur_t] += w;
         acc_w += w;
      }
   }

   // Build reverse step->FF and FF->step incidence for affinity scoring
   uint32_t *step_in_ff_off LOCAL = xcalloc_array(S + 1u, sizeof(uint32_t));
   for (uint32_t b = 0; b < B; b++) {
      for (uint32_t e = g->ff_step_off[b]; e < g->ff_step_off[b + 1u]; e++) {
         const uint32_t si = g->ff_step_pool[e];
         if (si < S)
            step_in_ff_off[si + 1u]++;
      }
   }
   for (uint32_t si = 0; si < S; si++)
      step_in_ff_off[si + 1u] += step_in_ff_off[si];
   uint32_t *step_in_ff_pool LOCAL =
      xmalloc_array(MAX(1u, step_in_ff_off[S]), sizeof(uint32_t));
   {
      uint32_t *cur LOCAL = xmalloc_array(S + 1u, sizeof(uint32_t));
      memcpy(cur, step_in_ff_off, (S + 1u) * sizeof(uint32_t));
      for (uint32_t b = 0; b < B; b++) {
         for (uint32_t e = g->ff_step_off[b]; e < g->ff_step_off[b + 1u]; e++) {
            const uint32_t si = g->ff_step_pool[e];
            if (si < S)
               step_in_ff_pool[cur[si]++] = b;
         }
      }
   }

   // Build reverse step predecessor CSR (from forward step_succ)
   uint32_t *step_pred_off LOCAL = xcalloc_array(S + 1u, sizeof(uint32_t));
   for (uint32_t si = 0; si < S; si++) {
      for (uint32_t e = g->step_succ_off[si]; e < g->step_succ_off[si + 1u]; e++) {
         const uint32_t dst = g->step_succ_pool[e];
         if (dst > si && dst < S)
            step_pred_off[dst + 1u]++;
      }
   }
   for (uint32_t si = 0; si < S; si++)
      step_pred_off[si + 1u] += step_pred_off[si];
   uint32_t *step_pred_pool LOCAL =
      xmalloc_array(MAX(1u, step_pred_off[S]), sizeof(uint32_t));
   {
      uint32_t *cur LOCAL = xmalloc_array(S + 1u, sizeof(uint32_t));
      memcpy(cur, step_pred_off, (S + 1u) * sizeof(uint32_t));
      for (uint32_t si = 0; si < S; si++) {
         for (uint32_t e = g->step_succ_off[si]; e < g->step_succ_off[si + 1u]; e++) {
            const uint32_t dst = g->step_succ_pool[e];
            if (dst > si && dst < S)
               step_pred_pool[cur[dst]++] = si;
         }
      }
   }

   // A2. Seed step tiles from upstream/downstream FF affinity
   uint64_t tot_step_irs = 0;
   for (uint32_t si = 0; si < S; si++)
      tot_step_irs += MAX(1u, g->step_irs[si]);
   const uint64_t max_step_tile_w =
      MAX(1u, (uint64_t)((double)tot_step_irs * 1.12 / (double)T) + 1u);

   for (uint32_t si = 0; si < S; si++) {
      uint64_t score[SVCORE_MT_MAX_THREADS] = {};
      for (uint32_t e = step_in_ff_off[si]; e < step_in_ff_off[si + 1u]; e++) {
         const uint32_t b = step_in_ff_pool[e];
         score[mt->ff_to_tile[b]] += MAX(4u, g->ff_nwords[b] * 4u);
      }
      for (uint32_t e = g->step_ff_off[si]; e < g->step_ff_off[si + 1u]; e++) {
         const uint32_t b = g->step_ff_pool[e];
         if (b < B)
            score[mt->ff_to_tile[b]] += 8u;
      }
      for (uint32_t e = step_pred_off[si]; e < step_pred_off[si + 1u]; e++) {
         const uint32_t p = step_pred_pool[e];
         score[step_tile[p]] += 3u;
      }

      uint32_t best_t = 0;
      uint64_t best_s = 0;
      bool any_s = false;
      const uint32_t sw = MAX(1u, g->step_irs[si]);
      for (uint32_t t = 0; t < T; t++) {
         if (score[t] > 0 && tile_step_w[t] + sw <= max_step_tile_w) {
            if (!any_s || score[t] > best_s
                || (score[t] == best_s && tile_step_w[t] < tile_step_w[best_t])) {
               best_s = score[t];
               best_t = t;
               any_s  = true;
            }
         }
      }
      if (!any_s) {
         // Pick lightest tile
         best_t = 0;
         for (uint32_t t = 1u; t < T; t++) {
            if (tile_step_w[t] < tile_step_w[best_t])
               best_t = t;
         }
      }
      step_tile[si] = (uint16_t)best_t;
      tile_step_w[best_t] += sw;
   }

   // A3. 2-pass balanced greedy boundary refinement
   for (int pass = 0; pass < 2; pass++) {
      for (uint32_t si = 0; si < S; si++) {
         const uint32_t cur_t = step_tile[si];
         const uint32_t sw = MAX(1u, g->step_irs[si]);
         uint64_t score[SVCORE_MT_MAX_THREADS] = {};
         for (uint32_t e = step_in_ff_off[si]; e < step_in_ff_off[si + 1u]; e++)
            score[mt->ff_to_tile[step_in_ff_pool[e]]] += 4u;
         for (uint32_t e = g->step_ff_off[si]; e < g->step_ff_off[si + 1u]; e++) {
            const uint32_t b = g->step_ff_pool[e];
            if (b < B)
               score[mt->ff_to_tile[b]] += 8u;
         }
         for (uint32_t e = step_pred_off[si]; e < step_pred_off[si + 1u]; e++)
            score[step_tile[step_pred_pool[e]]] += 2u;
         for (uint32_t e = g->step_succ_off[si]; e < g->step_succ_off[si + 1u]; e++) {
            const uint32_t d = g->step_succ_pool[e];
            if (d > si && d < S)
               score[step_tile[d]] += 2u;
         }

         uint32_t best_t = cur_t;
         uint64_t best_s = score[cur_t];
         for (uint32_t t = 0; t < T; t++) {
            if (t == cur_t)
               continue;
            if (score[t] > best_s && tile_step_w[t] + sw <= max_step_tile_w) {
               best_s = score[t];
               best_t = t;
            }
         }
         if (best_t != cur_t) {
            tile_step_w[cur_t] -= sw;
            tile_step_w[best_t] += sw;
            step_tile[si] = (uint16_t)best_t;
         }
      }
   }

   // Populate each tile's FF bank lists (sorted ascending)
   if (B > 0) {
      uint32_t cnt_ff[SVCORE_MT_MAX_THREADS]  = {};
      uint32_t cnt_pre[SVCORE_MT_MAX_THREADS] = {};
      for (uint32_t b = 0; b < B; b++) {
         const uint32_t t = mt->ff_to_tile[b];
         cnt_ff[t]++;
         if (mt->presample_enabled && mt->ff_presample_elig[b])
            cnt_pre[t]++;
      }
      for (uint32_t t = 0; t < T; t++) {
         mt->tiles[t].ff_bank_mask   = xcalloc_array(MAX(1u, g->ff_mask_words), sizeof(uint64_t));
         mt->tiles[t].presample_mask = xcalloc_array(MAX(1u, g->ff_mask_words), sizeof(uint64_t));
         if (cnt_ff[t] > 0)
            mt->tiles[t].ff_banks = xmalloc_array(cnt_ff[t], sizeof(uint32_t));
         if (cnt_pre[t] > 0)
            mt->tiles[t].root_presample_ffs =
               xmalloc_array(cnt_pre[t], sizeof(uint32_t));
      }
      for (uint32_t b = 0; b < B; b++) {
         const uint32_t t = mt->ff_to_tile[b];
         mt->tiles[t].ff_banks[mt->tiles[t].n_ff_banks++] = b;
         mt->tiles[t].ff_bank_mask[b >> 6] |= UINT64_C(1) << (b & 63u);
         if (mt->presample_enabled && mt->ff_presample_elig[b]) {
            mt->tiles[t].root_presample_ffs[mt->tiles[t].n_root_presample_ffs++] = b;
            mt->tiles[t].presample_mask[b >> 6] |= UINT64_C(1) << (b & 63u);
         }
      }
   }

   // -------------------------------------------------------------------------
   // Step B: Guaranteed-Acyclic Level-Aware Wide Macro-Task Coarsening (M <= 64)
   // -------------------------------------------------------------------------
   if (S > 0) {
      // Compute topological level of each step so independent steps at the
      // same depth are distributed across all T tiles for maximum width.
      uint32_t *step_lvl LOCAL = xcalloc_array(S, sizeof(uint32_t));
      uint32_t max_lvl = 0;
      for (uint32_t si = 0; si < S; si++) {
         uint32_t lv = 0;
         for (uint32_t e = step_pred_off[si]; e < step_pred_off[si + 1u]; e++) {
            const uint32_t p = step_pred_pool[e];
            if (step_lvl[p] + 1u > lv)
               lv = step_lvl[p] + 1u;
         }
         step_lvl[si] = lv;
         if (lv > max_lvl)
            max_lvl = lv;
      }

      // Re-balance per-level tile assignment so every wide level spreads
      // evenly across all T tiles while keeping FF-affinity preference.
      uint32_t *lvl_cnt LOCAL = xcalloc_array(max_lvl + 1u, sizeof(uint32_t));
      for (uint32_t si = 0; si < S; si++)
         lvl_cnt[step_lvl[si]]++;

      uint64_t *lvl_tot_w LOCAL = xcalloc_array(max_lvl + 1u, sizeof(uint64_t));
      for (uint32_t si = 0; si < S; si++)
         lvl_tot_w[step_lvl[si]] += MAX(1u, g->step_irs[si]);

      // Track per-level per-tile weight for wide levels (cnt >= T)
      uint64_t (*lvl_tw)[SVCORE_MT_MAX_THREADS] LOCAL =
         xcalloc_array(max_lvl + 1u, sizeof(uint64_t[SVCORE_MT_MAX_THREADS]));
      for (uint32_t si = 0; si < S; si++) {
         const uint32_t lv = step_lvl[si];
         if (lvl_cnt[lv] < T)
            continue;
         const uint32_t sw = MAX(1u, g->step_irs[si]);
         const uint64_t cap = MAX(1u, (lvl_tot_w[lv] * 115u) / (100u * T) + sw);
         uint32_t pref = step_tile[si];
         if (lvl_tw[lv][pref] + sw <= cap) {
            lvl_tw[lv][pref] += sw;
         }
         else {
            uint32_t best = 0;
            for (uint32_t t = 1u; t < T; t++) {
               if (lvl_tw[lv][t] < lvl_tw[lv][best])
                  best = t;
            }
            step_tile[si] = (uint16_t)best;
            lvl_tw[lv][best] += sw;
         }
      }

      // Coarsen into T..2*T large level-aware static-assigned macro-tasks
      // (keeping m_target/m_cap >= 2*T when max_lvl > 0 so parallel root tasks
      // are preserved rather than merged into a serial dependency chain).
      const uint32_t m_min = (max_lvl > 0u) ? (2u * T) : T;
      const uint32_t m_cap =
         MIN(SVCORE_MT_MAX_TASKS, MAX(m_min, MIN(16u, 2u * T)));
      const uint32_t m_target =
         MIN(m_cap, MAX(m_min, MAX(1u, S / 32u)));
      const uint32_t irs_budget =
         (uint32_t)MAX(1u, (uint32_t)(tot_step_irs / MAX(1u, m_target)));

      uint32_t raw_m = 0;
      int32_t  open_task[SVCORE_MT_MAX_THREADS];
      for (uint32_t t = 0; t < T; t++)
         open_task[t] = -1;

      uint16_t raw_owner[SVCORE_MT_MAX_TASKS] = {};
      uint32_t raw_irs[SVCORE_MT_MAX_TASKS]   = {};
      uint32_t raw_cnt[SVCORE_MT_MAX_TASKS]   = {};
      uint64_t raw_preds[SVCORE_MT_MAX_TASKS] = {};
      uint64_t raw_succs[SVCORE_MT_MAX_TASKS] = {};
      uint64_t reach_desc[SVCORE_MT_MAX_TASKS] = {};
      uint16_t *raw_step_task LOCAL = xmalloc_array(S, sizeof(uint16_t));

      for (uint32_t si = 0; si < S; si++) {
         const uint32_t t = step_tile[si];
         const uint32_t sw = MAX(1u, g->step_irs[si]);

         uint64_t pred_m = 0;
         for (uint32_t e = step_pred_off[si]; e < step_pred_off[si + 1u]; e++) {
            const uint32_t p = step_pred_pool[e];
            pred_m |= (UINT64_C(1) << raw_step_task[p]);
         }

         int32_t chosen = -1;
         const int32_t u = open_task[t];
         const bool ext_pred =
            (u >= 0) && ((pred_m & ~(UINT64_C(1) << u)) != 0u);
         const bool protect_root =
            (u >= 0) && ext_pred && (raw_preds[u] == 0u) && (raw_m < m_cap);
         if (u >= 0
             && !protect_root
             && (((reach_desc[u] & ~(UINT64_C(1) << u)) & pred_m) == 0u)
             && (raw_irs[u] + sw <= irs_budget || raw_m >= m_cap)) {
            chosen = u;
         }
         else if (raw_m >= m_cap) {
            // Must merge into an existing macro-task without creating a cycle.
            // A proper descendant (d != cand) of cand must not be in pred_m.
            uint64_t best_irs = UINT64_MAX;
            for (uint32_t cand = 0; cand < raw_m; cand++) {
               if (((reach_desc[cand] & ~(UINT64_C(1) << cand)) & pred_m) != 0u)
                  continue;
               const bool cand_ext = (pred_m & ~(UINT64_C(1) << cand)) != 0u;
               const bool cand_root = (raw_preds[cand] == 0u);
               const uint64_t eff = (uint64_t)raw_irs[cand]
                  + (raw_owner[cand] == t ? 0u : UINT64_C(1000000))
                  + ((cand_ext && cand_root) ? UINT64_C(10000000) : 0u);
               if (eff < best_irs) {
                  best_irs = eff;
                  chosen = (int32_t)cand;
               }
            }
            assert(chosen >= 0);
         }

         if (chosen >= 0) {
            const uint32_t c = (uint32_t)chosen;
            raw_step_task[si] = (uint16_t)c;
            raw_irs[c] += sw;
            raw_cnt[c]++;
            const uint64_t new_p = pred_m & ~(UINT64_C(1) << c);
            if (new_p != 0u) {
               const uint64_t added = new_p & ~raw_preds[c];
               raw_preds[c] |= new_p;
               uint64_t pm = added;
               while (pm != 0u) {
                  const uint32_t p = (uint32_t)__builtin_ctzll(pm);
                  pm &= pm - 1u;
                  raw_succs[p] |= (UINT64_C(1) << c);
               }
               if (added != 0u) {
                  const uint64_t rdesc_c = reach_desc[c];
                  for (uint32_t a = 0; a < raw_m; a++) {
                     if ((reach_desc[a] & added) != 0u)
                        reach_desc[a] |= rdesc_c;
                  }
               }
            }
         }
         else {
            const uint32_t c = raw_m++;
            assert(c < SVCORE_MT_MAX_TASKS);
            raw_owner[c]     = (uint16_t)t;
            raw_irs[c]       = sw;
            raw_cnt[c]       = 1u;
            raw_preds[c]     = pred_m;
            raw_succs[c]     = 0u;
            reach_desc[c]    = (UINT64_C(1) << c);
            raw_step_task[si] = (uint16_t)c;
            open_task[t]     = (int32_t)c;

            uint64_t pm = pred_m;
            while (pm != 0u) {
               const uint32_t p = (uint32_t)__builtin_ctzll(pm);
               pm &= pm - 1u;
               raw_succs[p] |= (UINT64_C(1) << c);
            }
            if (pred_m != 0u) {
               const uint64_t bit_c = UINT64_C(1) << c;
               for (uint32_t a = 0; a < c; a++) {
                  if ((reach_desc[a] & pred_m) != 0u)
                     reach_desc[a] |= bit_c;
               }
            }
         }
      }

      // Kahn's topological sort of raw macro-tasks [0..raw_m-1]
      uint32_t indeg[SVCORE_MT_MAX_TASKS] = {};
      uint16_t queue[SVCORE_MT_MAX_TASKS];
      uint32_t qh = 0, qt = 0;
      for (uint32_t u = 0; u < raw_m; u++) {
         indeg[u] = (uint32_t)__builtin_popcountll(raw_preds[u]);
         if (indeg[u] == 0u)
            queue[qt++] = (uint16_t)u;
      }

      uint16_t old_to_new[SVCORE_MT_MAX_TASKS] = {};
      uint16_t new_to_old[SVCORE_MT_MAX_TASKS] = {};
      uint32_t sorted = 0;
      while (qh < qt) {
         const uint16_t u = queue[qh++];
         old_to_new[u] = (uint16_t)sorted;
         new_to_old[sorted] = u;
         sorted++;
         uint64_t sm = raw_succs[u];
         while (sm != 0u) {
            const uint32_t v = (uint32_t)__builtin_ctzll(sm);
            sm &= sm - 1u;
            if (--indeg[v] == 0u)
               queue[qt++] = (uint16_t)v;
         }
      }
      assert(sorted == raw_m);

      mt->n_tasks = raw_m;
      mt->tasks   = xcalloc_array(raw_m, sizeof(svcore_mt_task_t));
      mt->task_rt = xcalloc_aligned(64, raw_m * sizeof(svcore_mt_task_rt_t));
      mt->task_steps = xmalloc_array(S, sizeof(uint32_t));

      uint32_t step_cursor = 0;
      uint32_t slab_words  = 0;
      for (uint32_t nid = 0; nid < raw_m; nid++) {
         const uint32_t oid = new_to_old[nid];
         svcore_mt_task_t *tk = &(mt->tasks[nid]);
         tk->id         = (uint16_t)nid;
         tk->owner_tile = raw_owner[oid];
         tk->step_off   = step_cursor;
         tk->step_cnt   = raw_cnt[oid];
         tk->todo_words = (raw_cnt[oid] + 63u) / 64u;
         tk->est_irs    = raw_irs[oid];
         tk->static_indeg = (uint16_t)__builtin_popcountll(raw_preds[oid]);

         if (tk->todo_words > 7u) {
            tk->slab_off = slab_words;
            slab_words += tk->todo_words;
         }

         uint64_t sm = raw_succs[oid];
         uint64_t new_sm = 0;
         uint16_t sc = 0;
         while (sm != 0u) {
            const uint32_t ov = (uint32_t)__builtin_ctzll(sm);
            sm &= sm - 1u;
            const uint16_t nv = old_to_new[ov];
            assert(nv > nid);
            new_sm |= (UINT64_C(1) << nv);
            tk->succ_ids[sc++] = nv;
         }
         tk->succ_mask = new_sm;
         tk->succ_cnt  = sc;
         mt->tiles[tk->owner_tile].affinity_mask |= (UINT64_C(1) << nid);
         if (tk->static_indeg == 0u) {
            mt->tiles[tk->owner_tile].root_mtask_mask |= (UINT64_C(1) << nid);
            mt->all_root_mask |= (UINT64_C(1) << nid);
         }

         step_cursor += raw_cnt[oid];
      }
      assert(step_cursor == S);
      if (slab_words > 0)
         mt->task_todo_slab = xcalloc_array(slab_words, sizeof(uint64_t));

      uint32_t fill[SVCORE_MT_MAX_TASKS] = {};
      for (uint32_t si = 0; si < S; si++) {
         const uint16_t nid = old_to_new[raw_step_task[si]];
         const uint32_t li  = fill[nid]++;
         mt->step_to_task[si]   = nid;
         mt->step_local_idx[si] = li;
         mt->task_steps[mt->tasks[nid].step_off + li] = si;
      }
      // Steps were inserted in ascending si order, so each task's slice is sorted
   }

   mt->build_us = (uint32_t)MIN((uint64_t)UINT32_MAX, get_timestamp_us() - build_t0);
   return mt;
}

void svcore_mt_reg_free(svcore_mt_reg_t *mt)
{
   if (mt == NULL)
      return;
   for (uint32_t t = 0; t < mt->n_tiles; t++) {
      free(mt->tiles[t].ff_banks);
      free(mt->tiles[t].root_presample_ffs);
      free(mt->tiles[t].ff_bank_mask);
      free(mt->tiles[t].presample_mask);
   }
   free(mt->tiles);
   free(mt->tasks);
   xfree_aligned(mt->task_rt);
   free(mt->task_todo_slab);
   free(mt->task_steps);
   free(mt->step_to_task);
   free(mt->step_local_idx);
   free(mt->ff_to_tile);
   free(mt->step_prev_x);
   free(mt->ff_prev_x);
   free(mt->pending_ff_mask);
   free(mt->presampled_ff);
   free(mt->presample_4s);
   free(mt->presample_has_x);
   free(mt->ff_presample_elig);
   free(mt);
}

void svcore_mt_invalidate_presample(svcore_mt_reg_t *mt)
{
   if (mt == NULL || !mt->has_presampled)
      return;
   if (mt->presampled_ff != NULL && mt->ff_mask_words > 0) {
      svcore_rt_mt_restore_presampled_to_dirty(mt->reg, mt);
      memset(mt->presampled_ff, 0, mt->ff_mask_words * sizeof(uint64_t));
   }
   mt->has_presampled = false;
}

void svcore_mt_reg_clear_state(svcore_mt_reg_t *mt)
{
   if (mt == NULL)
      return;
   if (mt->presampled_ff != NULL && mt->ff_mask_words > 0)
      memset(mt->presampled_ff, 0, mt->ff_mask_words * sizeof(uint64_t));
   mt->has_presampled = false;
   if (mt->n_steps > 0)
      memset(mt->step_prev_x, 0, mt->n_steps);
   if (mt->n_ff_banks > 0)
      memset(mt->ff_prev_x, 0, mt->n_ff_banks);
}

void svcore_mt_reg_reset(svcore_mt_reg_t *mt)
{
   if (mt == NULL)
      return;
   svcore_mt_reg_clear_state(mt);
   mt->presample_enabled = mt->presample_elig_init;
   mt->presample_checked = false;
   mt->ewma_nba_ns       = 0;
   mt->st_probe_ns       = 0;
   mt->mt_probe_ns       = 0;
   mt->epoch_count       = 0;
   mt->mt_epochs         = 0;
   mt->presample_hits    = 0;
   mt->presample_misses  = 0;
   mt->total_steals      = 0;
   mt->cal_samples       = 0;
   mt->cal_phase         = 0;
   mt->mt_bypass         = false;
   mt->ewma_calibrated   = false;
}

////////////////////////////////////////////////////////////////////////////////
// Lock-Free Macro-Task DAG Execution & Worker Loop

static inline uint64_t *task_todo_ptr(svcore_mt_reg_t *mt, uint32_t u)
{
   return mt->tasks[u].todo_words <= 7u
      ? mt->task_rt[u].local_todo
      : (mt->task_todo_slab + mt->tasks[u].slab_off);
}

static void execute_one_mtask(svcore_mt_pool_t *pool, svcore_mt_reg_t *mt,
                              svcore_mt_worker_t *w, uint32_t start_u)
{
   const bool f4     = pool->epoch_f4;
   const bool wdirty = pool->epoch_wdirty;
   core_rt_region_t *reg = mt->reg;
   const uint32_t tid = w->tid;

   uint16_t ready_stack[SVCORE_MT_MAX_TASKS];
   uint32_t rsp = 0;
   ready_stack[rsp++] = (uint16_t)start_u;

   while (rsp > 0) {
      const uint32_t u = ready_stack[--rsp];
      const svcore_mt_task_t *tk = &(mt->tasks[u]);
      svcore_mt_task_rt_t *rt = &(mt->task_rt[u]);

      if (__atomic_load_n(&rt->dirty_any, __ATOMIC_ACQUIRE) != 0u) {
         const uint32_t tw = tk->todo_words;
         uint64_t todo_stack[8];
         uint64_t *todo_u = tw <= 8u
            ? todo_stack : xmalloc_array(tw, sizeof(uint64_t));
         uint64_t *src = task_todo_ptr(mt, u);
         for (uint32_t wi = 0; wi < tw; wi++) {
            todo_u[wi] = __atomic_load_n(&src[wi], __ATOMIC_ACQUIRE);
            __atomic_store_n(&src[wi], 0u, __ATOMIC_RELAXED);
         }
         __atomic_store_n(&rt->dirty_any, 0u, __ATOMIC_RELAXED);

         uint64_t cross_mask = 0;
         const uint32_t *tsteps = mt->task_steps + tk->step_off;
         for (uint32_t wi = 0; wi < tw; wi++) {
            while (todo_u[wi] != 0u) {
               const uint32_t bit = (uint32_t)__builtin_ctzll(todo_u[wi]);
               todo_u[wi] &= todo_u[wi] - 1u;
               const uint32_t li = wi * 64u + bit;
               if (likely(li < tk->step_cnt)) {
                  const uint32_t si = tsteps[li];
                  w->st_comb_ran++;
                  (void)svcore_rt_mt_eval_step(reg, mt, w, si, f4, wdirty,
                                               todo_u, u, &cross_mask);
               }
            }
         }
         if (unlikely(todo_u != todo_stack))
            free(todo_u);
      }

      __atomic_sub_fetch(&pool->tasks_rem, 1u, __ATOMIC_ACQ_REL);

      // Decrement pending_preds on all successors; resolve clean successors
      // and first local dirty successor inline, batch remote dirty into ready_mask.
      bool kept_dirty_inline = false;
      uint64_t push_mask = 0u;
      const uint16_t sc = tk->succ_cnt;
      for (uint16_t i = 0; i < sc; i++) {
         const uint16_t v = tk->succ_ids[i];
         if (__atomic_sub_fetch(&mt->task_rt[v].pending_preds, 1u,
                                __ATOMIC_ACQ_REL) == 0u) {
            if (__atomic_load_n(&mt->task_rt[v].dirty_any,
                                __ATOMIC_ACQUIRE) == 0u) {
               // Clean macro-task: resolve inline with 0 ready_mask traffic!
               ready_stack[rsp++] = v;
            }
            else if (!kept_dirty_inline && mt->tasks[v].owner_tile == tid) {
               ready_stack[rsp++] = v;
               kept_dirty_inline = true;
            }
            else {
               push_mask |= (UINT64_C(1) << v);
            }
         }
      }
      if (push_mask != 0u)
         __atomic_fetch_or(&pool->ready_mask, push_mask, __ATOMIC_RELEASE);
   }
}

static void worker_run_nba_fused(svcore_mt_pool_t *pool, svcore_mt_worker_t *w)
{
   svcore_mt_reg_t *mt = pool->active_mt_reg;
   core_rt_region_t *reg = mt->reg;
   const uint32_t tid = w->tid;
   const uint32_t T   = pool->active_threads;
   const bool f4      = pool->epoch_f4;
   const bool wdirty  = pool->epoch_wdirty;
   const svcore_mt_tile_t *tile = &(mt->tiles[tid]);

   worker_reset_epoch_state(w, mt, wdirty);

   // Sub-Phase 1: Parallel Tile FF-Bank Commit via bitmask intersection
   if (mt->n_ff_banks > 0) {
      const uint32_t fmw = mt->ff_mask_words;
      const uint64_t *tmask = tile->ff_bank_mask;
      const uint64_t *pmask = mt->pending_ff_mask;
      for (uint32_t wi = 0; wi < fmw; wi++) {
         uint64_t bits = tmask[wi] & pmask[wi];
         const uint32_t base = wi * 64u;
         while (bits != 0u) {
            const uint32_t bkid = base + (uint32_t)__builtin_ctzll(bits);
            bits &= bits - 1u;
            svcore_rt_mt_commit_ff_bank(reg, mt, w, bkid, wdirty);
         }
      }
   }

   // 300ns In-Register Sense Barrier (state_a/b & has_x now globally visible)
   if (__atomic_sub_fetch(&pool->phase1_rem, 1u, __ATOMIC_ACQ_REL) == 0u) {
      __atomic_store_n(&pool->phase1_go, 1u, __ATOMIC_RELEASE);
   }
   else {
      uint32_t sp = 0;
      while (__atomic_load_n(&pool->phase1_go, __ATOMIC_ACQUIRE) == 0u)
         svcore_spin_backoff(&sp);
   }

   // Sub-Phase 2: Static-Pinned Coarse Macro-Task DAG (grace before steal)
   if (mt->n_tasks > 0) {
      const uint64_t aff = tile->affinity_mask;
      uint32_t sp = 0;
      uint32_t miss_sp = 0;
      while (__atomic_load_n(&pool->tasks_rem, __ATOMIC_ACQUIRE) > 0u) {
         uint16_t u = 0;
         bool stole = false;
         const bool allow_steal =
            (aff == 0u || miss_sp >= SVCORE_MT_STEAL_GRACE_ITERS);
         if (pool_claim_task(pool, aff, allow_steal, &u, &stole)) {
            if (stole)
               w->st_steals++;
            sp = 0;
            miss_sp = 0;
            execute_one_mtask(pool, mt, w, u);
         }
         else {
            miss_sp++;
            svcore_spin_backoff(&sp);
         }
      }
   }

   // Sub-Phase 3: Fused Cache-Hot Next-Edge Root-Clock FF Pre-Sampling
   if (pool->epoch_do_presample && mt->n_ff_banks > 0) {
      if (__atomic_sub_fetch(&pool->phase2_rem, 1u, __ATOMIC_ACQ_REL) == 0u) {
         __atomic_store_n(&pool->phase2_go, 1u, __ATOMIC_RELEASE);
      }
      else {
         uint32_t sp = 0;
         while (__atomic_load_n(&pool->phase2_go, __ATOMIC_ACQUIRE) == 0u)
            svcore_spin_backoff(&sp);
      }

      bool any_back = false;
      for (uint32_t ti = 0; ti < T; ti++) {
         if (unlikely(pool->workers[ti].hit_back_edge)) {
            any_back = true;
            break;
         }
      }

      if (!any_back) {
         const uint32_t fmw = mt->ff_mask_words;
         const uint64_t *pmask = tile->presample_mask;
         const uint64_t *base_dirty = svcore_rt_mt_ff_dirty_ptr(reg);
         for (uint32_t wi = 0; wi < fmw; wi++) {
            const uint64_t tm = pmask[wi];
            if (tm == 0u)
               continue;
            uint64_t dm = base_dirty[wi];
            for (uint32_t ti = 0; ti < T; ti++)
               dm |= pool->workers[ti].ff_dirty_acc[wi];
            uint64_t bits = tm & dm;
            const uint32_t base = wi * 64u;
            while (bits != 0u) {
               const uint32_t bkid = base + (uint32_t)__builtin_ctzll(bits);
               bits &= bits - 1u;
               svcore_rt_mt_presample_ff_bank(reg, mt, w, bkid, f4);
            }
         }
      }
   }
}

static void worker_run_active_sample(svcore_mt_pool_t *pool, svcore_mt_worker_t *w)
{
   svcore_mt_reg_t *mt = pool->active_mt_reg;
   core_rt_region_t *reg = mt->reg;
   const uint32_t n = pool->n_sample_banks;
   const uint32_t *banks = pool->sample_banks;
   const bool f4 = pool->epoch_f4;
   const uint32_t T = pool->active_threads;
   const uint32_t tid = w->tid;

   w->st_ff_2s    = 0;
   w->st_ff_4s    = 0;
   w->st_ff_bails = 0;

   const uint32_t start = (tid * n) / T;
   const uint32_t end   = ((tid + 1u) * n) / T;
   for (uint32_t i = start; i < end; i++)
      svcore_rt_mt_sample_ff_bank(reg, mt, w, banks[i], f4);
}

static void worker_exec_epoch(svcore_mt_pool_t *pool, svcore_mt_worker_t *w)
{
   switch (pool->epoch_kind) {
   case SVCORE_EPOCH_NBA_FUSED:
      worker_run_nba_fused(pool, w);
      break;
   case SVCORE_EPOCH_ACTIVE_SAMPLE:
      worker_run_active_sample(pool, w);
      break;
   default:
      break;
   }
}

static void svcore_worker_guarded_loop(void *arg)
{
   svcore_mt_worker_t *w = (svcore_mt_worker_t *)arg;
   svcore_mt_pool_t *pool = w->pool;
   jit_t *jit = pool->jit;

   jit_batch_ctx_t bctx;
   jit_batch_begin(jit, &bctx);
   svcore_rt_mt_init_tls(jit, w->tlab, w->batch_args);

   const uint32_t my_bit = UINT32_C(1) << w->tid;
   const uint64_t spin_ns = svcore_mt_spin_ns();
   uint32_t my_seq = 0;
   for (;;) {
      bool got = false;
      uint32_t act = 0;
      uint64_t spin_t0 = 0u;
      for (uint32_t spin = 0; ; spin++) {
         if (unlikely(__atomic_load_n(&pool->stop, __ATOMIC_ACQUIRE) != 0u)) {
            jit_batch_end(&bctx);
            return;
         }
         const uint32_t seq = __atomic_load_n(&pool->epoch_seq, __ATOMIC_ACQUIRE);
         if ((seq & ~SVCORE_MT_ACT_MASK) != (my_seq & ~SVCORE_MT_ACT_MASK)) {
            my_seq = seq;
            act = seq & SVCORE_MT_ACT_MASK;
            if (w->tid < act) {
               got = true;
               break;
            }
            // Surplus worker for this epoch: absorb seq without resetting
            // spin_t0 so we naturally park once spin_ns elapses.
         }
         if (spin_ns == 0u)
            break;
         if (spin == 0u) {
            spin_t0 = get_timestamp_ns();
         }
         else if ((spin & 63u) == 63u
                  && (get_timestamp_ns() - spin_t0) >= spin_ns) {
            break;
         }
         svcore_cpu_pause();
      }

      if (!got) {
         __atomic_fetch_or(&pool->parked_mask, my_bit, __ATOMIC_SEQ_CST);
         for (;;) {
            if (__atomic_load_n(&pool->stop, __ATOMIC_SEQ_CST) != 0u)
               break;
            const uint32_t cur_seq =
               __atomic_load_n(&pool->epoch_seq, __ATOMIC_SEQ_CST);
            if ((cur_seq & ~SVCORE_MT_ACT_MASK) != (my_seq & ~SVCORE_MT_ACT_MASK)) {
               my_seq = cur_seq;
               act = cur_seq & SVCORE_MT_ACT_MASK;
               if (w->tid < act) {
                  got = true;
                  break;
               }
               // Still unneeded for this epoch; keep waiting on cur_seq.
            }
            svcore_futex_wait(&pool->epoch_seq, cur_seq);
         }
         __atomic_fetch_and(&pool->parked_mask, ~my_bit, __ATOMIC_SEQ_CST);

         if (unlikely(__atomic_load_n(&pool->stop, __ATOMIC_SEQ_CST) != 0u)) {
            jit_batch_end(&bctx);
            return;
         }
         if (!got)
            continue;
      }

      tlab_reset(w->tlab);
      worker_exec_epoch(pool, w);
      tlab_reset(w->tlab);
      __atomic_sub_fetch(&pool->workers_done, 1u, __ATOMIC_ACQ_REL);
   }
}

static void *svcore_worker_entry(void *arg)
{
   svcore_mt_worker_t *w = (svcore_mt_worker_t *)arg;
   mspace_stack_limit(MSPACE_CURRENT_FRAME);
   jit_init_thread();
   (void)jit_run_guarded(w->pool->jit, svcore_worker_guarded_loop, w);
   jit_exit_thread();
   return NULL;
}

////////////////////////////////////////////////////////////////////////////////
// Pool Lifecycle & Main-Thread Dispatch

svcore_mt_pool_t *svcore_mt_pool_new(rt_svcore_mgr_t *mgr, jit_t *jit,
                                     uint32_t nthreads)
{
   const uint32_t T = MIN(nthreads, SVCORE_MT_MAX_THREADS);
   if (T <= 1u)
      return NULL;

   svcore_mt_pool_t *pool = xcalloc_aligned(64, sizeof(svcore_mt_pool_t));
   pool->mgr      = mgr;
   pool->jit      = jit;
   pool->nthreads = T;
   pool->nworkers = T - 1u;
   pool->workers  = xcalloc_aligned(64, T * sizeof(svcore_mt_worker_t));

   for (uint32_t i = 0; i < T; i++) {
      svcore_mt_worker_t *w = &(pool->workers[i]);
      w->pool = pool;
      w->tid  = i;
      if (i > 0) {
         w->tlab   = tlab_acquire(jit);
         w->thread = thread_create(svcore_worker_entry, w, "svcore %u", i);
      }
   }
   return pool;
}

void svcore_mt_pool_free(svcore_mt_pool_t *pool)
{
   if (pool == NULL)
      return;

   __atomic_store_n(&pool->stop, 1u, __ATOMIC_SEQ_CST);
   __atomic_add_fetch(&pool->epoch_seq, (1u << SVCORE_MT_ACT_BITS),
                      __ATOMIC_SEQ_CST);
   if (__atomic_load_n(&pool->parked_mask, __ATOMIC_SEQ_CST) != 0u)
      svcore_futex_wake_all(&pool->epoch_seq);

   for (uint32_t i = 1u; i < pool->nthreads; i++) {
      if (pool->workers[i].thread != NULL)
         thread_join(pool->workers[i].thread);
      if (pool->workers[i].tlab != NULL)
         tlab_release(pool->jit, pool->workers[i].tlab);
   }

   for (uint32_t i = 0; i < pool->nthreads; i++) {
      svcore_mt_worker_t *w = &(pool->workers[i]);
      free(w->ff_dirty_acc);
      free(w->ran_steps_acc);
      free(w->back_todo_acc);
      free(w->presampled_acc);
      free(w->wdirty_bmap);
      free(w->wdirty_list);
      free(w->changed_ff_hits);
      free(w->astar_step_hits);
      free(w->astar_ff_hits);
   }
   xfree_aligned(pool->workers);
   xfree_aligned(pool);
}

static void pool_dispatch_and_wait(svcore_mt_pool_t *pool, uint32_t active_threads)
{
   assert(active_threads <= SVCORE_MT_MAX_THREADS);
   pool->active_threads = active_threads;
   __atomic_store_n(&pool->workers_done, active_threads, __ATOMIC_RELEASE);
   const uint32_t cur_seq =
      __atomic_load_n(&pool->epoch_seq, __ATOMIC_RELAXED);
   const uint32_t next_gen = (cur_seq & ~SVCORE_MT_ACT_MASK)
      + (1u << SVCORE_MT_ACT_BITS);
   const uint32_t next_seq = next_gen | (active_threads & SVCORE_MT_ACT_MASK);
   __atomic_store_n(&pool->epoch_seq, next_seq, __ATOMIC_SEQ_CST);

   const uint32_t act_mask = (UINT32_C(1) << active_threads) - 1u;
   if (unlikely((__atomic_load_n(&pool->parked_mask, __ATOMIC_SEQ_CST)
                 & act_mask) != 0u))
      svcore_futex_wake_all(&pool->epoch_seq);

   // Thread 0 participates as tile 0!
   worker_exec_epoch(pool, &(pool->workers[0]));

   __atomic_sub_fetch(&pool->workers_done, 1u, __ATOMIC_ACQ_REL);
   uint32_t sp = 0;
   while (__atomic_load_n(&pool->workers_done, __ATOMIC_ACQUIRE) > 0u)
      svcore_spin_backoff(&sp);
}

bool svcore_mt_should_run(svcore_mt_reg_t *mt)
{
   if (mt == NULL || mt->mt_bypass)
      return false;
   if (mt->ewma_calibrated)
      return true;
   if (svcore_mt_force() || svcore_mt_min_nba_ns() == 0u) {
      mt->cal_phase       = 3u;
      mt->ewma_calibrated = true;
      return true;
   }
   // Phase 0 (warmup 0..31) & Phase 1 (timed ST probe 32..95): run ST.
   // Phase 2 (timed MT probe 96..159): run MT and compare against ST.
   return mt->cal_phase == 2u;
}

void svcore_mt_record_st_sample(svcore_mt_reg_t *mt, uint64_t dt_ns)
{
   if (mt == NULL || mt->ewma_calibrated || mt->cal_phase >= 2u)
      return;
   mt->epoch_count++;
   if (mt->cal_phase == 0u) {
      if (mt->epoch_count >= svcore_mt_warmup_epochs()) {
         mt->cal_phase   = 1u;
         mt->cal_samples = 0;
         mt->st_probe_ns = 0;
      }
      return;
   }
   mt->probe_ns[mt->cal_samples++] =
      dt_ns > UINT32_MAX ? UINT32_MAX : (uint32_t)dt_ns;
   if (mt->cal_samples >= SVCORE_MT_PROBE_SAMPLES) {
      mt->ewma_nba_ns = svcore_mt_median_ns(mt->probe_ns, mt->cal_samples);
      mt->st_probe_ns = mt->ewma_nba_ns;
      const uint64_t min_ns = svcore_mt_min_nba_ns();
      if (min_ns > 0u && mt->ewma_nba_ns < min_ns) {
         mt->mt_bypass       = true;
         mt->cal_phase       = 3u;
         mt->ewma_calibrated = true;
      }
      else {
         mt->cal_phase   = 2u;
         mt->cal_samples = 0;
         mt->mt_probe_ns = 0;
      }
   }
}

void svcore_mt_record_mt_sample(svcore_mt_reg_t *mt, uint64_t dt_ns)
{
   if (mt == NULL || mt->ewma_calibrated || mt->cal_phase != 2u)
      return;
   mt->probe_ns[mt->cal_samples++] =
      dt_ns > UINT32_MAX ? UINT32_MAX : (uint32_t)dt_ns;
   if (mt->cal_samples >= SVCORE_MT_PROBE_SAMPLES) {
      mt->mt_probe_ns     = svcore_mt_median_ns(mt->probe_ns, mt->cal_samples);
      mt->cal_phase       = 3u;
      mt->ewma_calibrated = true;
      // Require median MT to beat median ST by >= 10% for short epochs
      // (< 100 us) and >= 5% for heavier epochs so noisy blips auto-demote
      // to single-thread and --threads > 1 never burns 4x CPU on regressions.
      const uint64_t margin = (mt->st_probe_ns < 100000ULL) ? 90u : 95u;
      if (mt->mt_probe_ns * 100u >= mt->st_probe_ns * margin) {
         svcore_mt_invalidate_presample(mt);
         mt->mt_bypass = true;
      }
   }
}

bool svcore_mt_run_nba_fused(svcore_mt_pool_t *pool, svcore_mt_reg_t *mt,
                             bool f4, bool wdirty, bool allow_presample,
                             bool *any_state_changed_out,
                             bool *any_step_changed_out)
{
   if (pool == NULL || mt == NULL || mt->mt_bypass)
      return false;

   mt->epoch_count++;

   assert(pool->nthreads >= mt->n_tiles);
   const uint32_t active_t = MIN(pool->nthreads, mt->n_tiles);
   const uint32_t nsw = svcore_rt_mt_state_words(mt->reg);
   for (uint32_t i = 0; i < active_t; i++)
      worker_ensure_caps(&(pool->workers[i]), mt, wdirty, nsw);

   // Reset per-task atomic indegree counters
   for (uint32_t u = 0; u < mt->n_tasks; u++)
      __atomic_store_n(&mt->task_rt[u].pending_preds,
                       mt->tasks[u].static_indeg, __ATOMIC_RELAXED);

   // Scatter any pre-existing dirty_steps (from MW/arst commits) into task_rt
   svcore_rt_mt_seed_initial_dirty(mt->reg, mt);

   pool->epoch_kind         = SVCORE_EPOCH_NBA_FUSED;
   pool->active_mt_reg      = mt;
   pool->epoch_f4           = f4;
   pool->epoch_wdirty       = wdirty;
   pool->epoch_do_presample = allow_presample && mt->presample_enabled && !f4;

   __atomic_store_n(&pool->phase1_rem, active_t, __ATOMIC_RELAXED);
   __atomic_store_n(&pool->phase1_go, 0u, __ATOMIC_RELAXED);
   __atomic_store_n(&pool->phase2_rem, active_t, __ATOMIC_RELAXED);
   __atomic_store_n(&pool->phase2_go, 0u, __ATOMIC_RELAXED);
   __atomic_store_n(&pool->ready_mask, mt->all_root_mask, __ATOMIC_RELAXED);
   __atomic_store_n(&pool->tasks_rem, mt->n_tasks, __ATOMIC_RELAXED);

   pool_dispatch_and_wait(pool, active_t);
   mt->mt_epochs++;

   // Deterministic reduction on thread 0
   bool any_st = false, any_step = false;
   for (uint32_t i = 0; i < active_t; i++) {
      any_st   |= pool->workers[i].any_state_changed;
      any_step |= pool->workers[i].any_step_changed;
      mt->total_steals += pool->workers[i].st_steals;
      pool->workers[i].st_steals = 0;
   }
   svcore_rt_mt_reduce_epoch(mt->reg, mt, pool, wdirty);

   *any_state_changed_out = any_st;
   *any_step_changed_out  = any_step;

   // Evaluate presample effectiveness after warmup (avoid permanently disabling
   // presampling during early reset or cold JIT compilation epochs).
   if (unlikely(mt->presample_enabled && !mt->presample_checked)) {
      const uint64_t ptot = mt->presample_hits + mt->presample_misses;
      const uint64_t min_ptot =
         MIN(UINT64_C(1024), UINT64_C(64) * MAX(1u, mt->n_ff_banks));
      if (mt->mt_epochs >= 512u && ptot >= min_ptot) {
         mt->presample_checked = true;
         if (mt->presample_hits * 2u < mt->presample_misses) {
            svcore_mt_invalidate_presample(mt);
            mt->presample_enabled = false;
         }
      }
      else if (mt->mt_epochs == 128u && ptot >= 1024u
               && mt->presample_hits * 4u < mt->presample_misses
               && !svcore_mt_lazy_force()) {
         mt->presample_checked = true;
         svcore_mt_invalidate_presample(mt);
         mt->presample_enabled = false;
      }
   }

   return true;
}

void svcore_mt_run_active_sample(svcore_mt_pool_t *pool, svcore_mt_reg_t *mt,
                                 const uint32_t *banks, uint32_t n_banks,
                                 bool f4)
{
   assert(pool->nthreads >= mt->n_tiles);
   pool->epoch_kind    = SVCORE_EPOCH_ACTIVE_SAMPLE;
   pool->active_mt_reg = mt;
   pool->sample_banks  = banks;
   pool->n_sample_banks = n_banks;
   pool->epoch_f4      = f4;
   pool->epoch_wdirty  = false;
   pool->epoch_do_presample = false;
   __atomic_store_n(&pool->sample_next, 0u, __ATOMIC_RELAXED);

   const uint32_t active_t = MIN(pool->nthreads, mt->n_tiles);
   pool_dispatch_and_wait(pool, active_t);
}

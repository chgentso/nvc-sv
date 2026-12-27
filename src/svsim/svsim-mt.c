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
#include "jit/jit-exits.h"
#include "jit/jit.h"
#include "rt/mspace.h"
#include "svsim/svsim-mt.h"
#include "thread.h"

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
#elif !defined(__MINGW32__)
#include <sched.h>
#endif

////////////////////////////////////////////////////////////////////////////////
// Portable spin-futex wakeup primitives

static inline void svsim_mt_park(svsim_mt_t *mt, uint32_t expected_seq)
{
   if (mt->stats_on)
      __atomic_add_fetch(&mt->n_worker_parks, 1u, __ATOMIC_RELAXED);
   __atomic_add_fetch(&mt->parked_count, 1u, __ATOMIC_SEQ_CST);
#ifdef __linux__
   if (__atomic_load_n(&mt->epoch_seq, __ATOMIC_SEQ_CST) == expected_seq
       && !__atomic_load_n(&mt->stop, __ATOMIC_SEQ_CST)) {
      syscall(SYS_futex, &mt->epoch_seq, FUTEX_WAIT_PRIVATE,
              expected_seq, NULL, NULL, 0);
   }
#elif defined(__MINGW32__)
   EnterCriticalSection(&mt->park_mtx);
   while (__atomic_load_n(&mt->epoch_seq, __ATOMIC_SEQ_CST) == expected_seq
          && !__atomic_load_n(&mt->stop, __ATOMIC_SEQ_CST))
      SleepConditionVariableCS(&mt->park_cv, &mt->park_mtx, INFINITE);
   LeaveCriticalSection(&mt->park_mtx);
#else
   pthread_mutex_lock(&mt->park_mtx);
   while (__atomic_load_n(&mt->epoch_seq, __ATOMIC_SEQ_CST) == expected_seq
          && !__atomic_load_n(&mt->stop, __ATOMIC_SEQ_CST))
      pthread_cond_wait(&mt->park_cv, &mt->park_mtx);
   pthread_mutex_unlock(&mt->park_mtx);
#endif
   __atomic_sub_fetch(&mt->parked_count, 1u, __ATOMIC_RELAXED);
}

static inline void svsim_mt_wake_all_force(svsim_mt_t *mt)
{
#ifdef __linux__
   syscall(SYS_futex, &mt->epoch_seq, FUTEX_WAKE_PRIVATE, INT_MAX,
           NULL, NULL, 0);
#elif defined(__MINGW32__)
   EnterCriticalSection(&mt->park_mtx);
   WakeAllConditionVariable(&mt->park_cv);
   LeaveCriticalSection(&mt->park_mtx);
#else
   pthread_mutex_lock(&mt->park_mtx);
   pthread_cond_broadcast(&mt->park_cv);
   pthread_mutex_unlock(&mt->park_mtx);
#endif
}

static inline void svsim_mt_wake_all(svsim_mt_t *mt)
{
   if (__atomic_load_n(&mt->parked_count, __ATOMIC_SEQ_CST) == 0u)
      return;
   svsim_mt_wake_all_force(mt);
}

static inline void svsim_mt_cpu_pause(void)
{
#if defined(__x86_64__) || defined(__i386__)
   __builtin_ia32_pause();
#elif defined(__aarch64__)
   __asm__ __volatile__("yield; isb" ::: "memory");
#else
   spin_wait();
#endif
}

static inline void svsim_mt_yield_cpu(void)
{
#if defined(__MINGW32__)
   SwitchToThread();
#else
   sched_yield();
#endif
}

static inline bool svsim_mt_phase1_wait(svsim_mt_t *mt, uint32_t my_seq)
{
   const uint32_t target = my_seq << 1;
   for (int spin = 0; spin < SVSIM_MT_BARRIER_SPIN; spin++) {
      const uint32_t cur = __atomic_load_n(&mt->phase1_seq, __ATOMIC_ACQUIRE);
      if ((cur & ~1u) == target)
         return (cur & 1u) != 0u;
      svsim_mt_cpu_pause();
   }
   for (int y = 0; y < 4; y++) {
      const uint32_t cur = __atomic_load_n(&mt->phase1_seq, __ATOMIC_ACQUIRE);
      if ((cur & ~1u) == target)
         return (cur & 1u) != 0u;
      svsim_mt_yield_cpu();
   }
#ifdef __linux__
   if (mt->stats_on)
      __atomic_add_fetch(&mt->n_p1_futex, 1u, __ATOMIC_RELAXED);
   __atomic_add_fetch(&mt->phase1_waiters, 1u, __ATOMIC_SEQ_CST);
   uint32_t got = 0;
   for (;;) {
      const uint32_t cur = __atomic_load_n(&mt->phase1_seq, __ATOMIC_ACQUIRE);
      if ((cur & ~1u) == target) {
         got = cur;
         break;
      }
      syscall(SYS_futex, &mt->phase1_seq, FUTEX_WAIT_PRIVATE,
              cur, NULL, NULL, 0);
   }
   __atomic_sub_fetch(&mt->phase1_waiters, 1u, __ATOMIC_RELAXED);
   return (got & 1u) != 0u;
#else
   for (;;) {
      const uint32_t cur = __atomic_load_n(&mt->phase1_seq, __ATOMIC_ACQUIRE);
      if ((cur & ~1u) == target)
         return (cur & 1u) != 0u;
      svsim_mt_yield_cpu();
   }
#endif
}

static inline bool svsim_mt_phase1_release(svsim_mt_t *mt, uint32_t my_seq)
{
   const uint32_t has_msgs =
      __atomic_load_n(&mt->epoch_has_msgs, __ATOMIC_ACQUIRE) ? 1u : 0u;
   const uint32_t val = (my_seq << 1) | has_msgs;
   __atomic_store_n(&mt->phase1_seq, val, __ATOMIC_SEQ_CST);
#ifdef __linux__
   if (unlikely(__atomic_load_n(&mt->phase1_waiters, __ATOMIC_SEQ_CST) != 0u))
      syscall(SYS_futex, &mt->phase1_seq, FUTEX_WAKE_PRIVATE, INT_MAX,
              NULL, NULL, 0);
#endif
   return has_msgs != 0u;
}

static inline void svsim_mt_workers_wait(svsim_mt_t *mt)
{
   for (int spin = 0; spin < SVSIM_MT_BARRIER_SPIN; spin++) {
      if (__atomic_load_n(&mt->workers_rem, __ATOMIC_ACQUIRE) == 0u)
         return;
      svsim_mt_cpu_pause();
   }
   for (int y = 0; y < 4; y++) {
      if (__atomic_load_n(&mt->workers_rem, __ATOMIC_ACQUIRE) == 0u)
         return;
      svsim_mt_yield_cpu();
   }
#ifdef __linux__
   if (mt->stats_on)
      __atomic_add_fetch(&mt->n_w_futex, 1u, __ATOMIC_RELAXED);
   __atomic_add_fetch(&mt->workers_waiters, 1u, __ATOMIC_SEQ_CST);
   for (;;) {
      const uint32_t cur = __atomic_load_n(&mt->workers_rem, __ATOMIC_ACQUIRE);
      if (cur == 0u)
         break;
      syscall(SYS_futex, &mt->workers_rem, FUTEX_WAIT_PRIVATE,
              cur, NULL, NULL, 0);
   }
   __atomic_sub_fetch(&mt->workers_waiters, 1u, __ATOMIC_RELAXED);
#else
   while (__atomic_load_n(&mt->workers_rem, __ATOMIC_ACQUIRE) != 0u)
      svsim_mt_yield_cpu();
#endif
}

static inline void svsim_mt_worker_done(svsim_mt_t *mt)
{
   if (__atomic_sub_fetch(&mt->workers_rem, 1u, __ATOMIC_SEQ_CST) == 0u) {
#ifdef __linux__
      if (unlikely(__atomic_load_n(&mt->workers_waiters, __ATOMIC_SEQ_CST) != 0u))
         syscall(SYS_futex, &mt->workers_rem, FUTEX_WAKE_PRIVATE, 1,
                 NULL, NULL, 0);
#endif
   }
}

////////////////////////////////////////////////////////////////////////////////
// Per-tile private delay queue (min-heap + open-addressed slot map + ovf pool)

static inline svsim_mt_dslot_t *svsim_mt_dmap_get(const svsim_mt_tile_t *t,
                                                  uint64_t key)
{
   const svsim_mt_dslot_ent_t *tab = t->dly_slot_map;
   const uint32_t mask = t->dly_slot_cap - 1;
   uint32_t i = (uint32_t)mix_bits_64(key) & mask;
   for (;;) {
      svsim_mt_dslot_t *v = tab[i].val;
      if (v == NULL)
         return NULL;
      if (tab[i].key == key)
         return v;
      i = (i + 1) & mask;
   }
}

static void svsim_mt_dmap_insert_raw(svsim_mt_dslot_ent_t *tab, uint32_t mask,
                                     uint64_t key, svsim_mt_dslot_t *val)
{
   uint32_t i = (uint32_t)mix_bits_64(key) & mask;
   while (tab[i].val != NULL)
      i = (i + 1) & mask;
   tab[i].key = key;
   tab[i].val = val;
}

static void svsim_mt_dmap_resize(svsim_mt_tile_t *t, uint32_t new_cap)
{
   svsim_mt_dslot_ent_t *old = t->dly_slot_map;
   const uint32_t old_cap = t->dly_slot_cap;
   svsim_mt_dslot_ent_t *tab = xcalloc_array(new_cap,
                                             sizeof(svsim_mt_dslot_ent_t));
   const uint32_t mask = new_cap - 1;
   if (old != NULL) {
      for (uint32_t i = 0; i < old_cap; i++) {
         if (old[i].val != NULL)
            svsim_mt_dmap_insert_raw(tab, mask, old[i].key, old[i].val);
      }
      free(old);
   }
   t->dly_slot_map = tab;
   t->dly_slot_cap = new_cap;
}

static inline void svsim_mt_dmap_put(svsim_mt_tile_t *t, uint64_t key,
                                     svsim_mt_dslot_t *val)
{
   if (unlikely((t->dly_slot_cnt + 1) * 2 > t->dly_slot_cap))
      svsim_mt_dmap_resize(t, MAX(t->dly_slot_cap * 2, 64u));
   svsim_mt_dslot_ent_t *tab = t->dly_slot_map;
   const uint32_t mask = t->dly_slot_cap - 1;
   uint32_t i = (uint32_t)mix_bits_64(key) & mask;
   for (;;) {
      if (tab[i].val == NULL) {
         tab[i].key = key;
         tab[i].val = val;
         t->dly_slot_cnt++;
         return;
      }
      if (tab[i].key == key) {
         tab[i].val = val;
         return;
      }
      i = (i + 1) & mask;
   }
}

static inline void svsim_mt_dmap_del(svsim_mt_tile_t *t, uint64_t key)
{
   svsim_mt_dslot_ent_t *tab = t->dly_slot_map;
   const uint32_t mask = t->dly_slot_cap - 1;
   uint32_t i = (uint32_t)mix_bits_64(key) & mask;
   for (;;) {
      svsim_mt_dslot_t *v = tab[i].val;
      if (v == NULL)
         return;
      if (tab[i].key == key)
         break;
      i = (i + 1) & mask;
   }
   t->dly_slot_cnt--;
   uint32_t j = i;
   for (;;) {
      j = (j + 1) & mask;
      if (tab[j].val == NULL) {
         tab[i].val = NULL;
         break;
      }
      const uint32_t k = (uint32_t)mix_bits_64(tab[j].key) & mask;
      if ((i <= j) ? (k <= i || k > j) : (k <= i && k > j)) {
         tab[i] = tab[j];
         i = j;
      }
   }
   if (unlikely(t->dly_slot_cap > 1024
                && t->dly_slot_cnt * 8 < t->dly_slot_cap))
      svsim_mt_dmap_resize(t, t->dly_slot_cap >> 2);
}

static void svsim_mt_bdy_push(svsim_mt_tile_t *t, uint64_t when)
{
   if (t->bdy_heap_cnt == t->bdy_heap_cap) {
      t->bdy_heap_cap = MAX(t->bdy_heap_cap * 2, 16u);
      t->bdy_heap = xrealloc_array(t->bdy_heap, t->bdy_heap_cap,
                                   sizeof(uint64_t));
   }
   uint32_t i = t->bdy_heap_cnt++;
   while (i > 0) {
      const uint32_t p = (i - 1) >> 1;
      if (t->bdy_heap[p] <= when)
         break;
      t->bdy_heap[i] = t->bdy_heap[p];
      i = p;
   }
   t->bdy_heap[i] = when;
}

static void svsim_mt_bdy_pop(svsim_mt_tile_t *t)
{
   assert(t->bdy_heap_cnt > 0);
   const uint32_t n = --t->bdy_heap_cnt;
   if (n > 0) {
      const uint64_t last = t->bdy_heap[n];
      uint32_t i = 0;
      for (;;) {
         const uint32_t l = 2 * i + 1;
         if (l >= n)
            break;
         const uint32_t r = l + 1;
         const uint32_t s = (r < n && t->bdy_heap[r] < t->bdy_heap[l]) ? r : l;
         if (last <= t->bdy_heap[s])
            break;
         t->bdy_heap[i] = t->bdy_heap[s];
         i = s;
      }
      t->bdy_heap[i] = last;
   }
}

void svsim_mt_safe_heap_push(svsim_mt_tile_t *t, uint64_t safe_when,
                             uint64_t when)
{
   if (unlikely(t->safe_heap_cnt == t->safe_heap_cap)) {
      t->safe_heap_cap = MAX(t->safe_heap_cap * 2, 32u);
      t->safe_heap = xrealloc_array(t->safe_heap, t->safe_heap_cap,
                                    sizeof(svsim_mt_safe_ent_t));
   }
   uint32_t i = t->safe_heap_cnt++;
   while (i > 0) {
      const uint32_t p = (i - 1) >> 1;
      if (t->safe_heap[p].safe_when <= safe_when)
         break;
      t->safe_heap[i] = t->safe_heap[p];
      i = p;
   }
   t->safe_heap[i] = (svsim_mt_safe_ent_t){
      .safe_when = safe_when,
      .when      = when,
   };
}

static inline void svsim_mt_safe_heap_pop(svsim_mt_tile_t *t)
{
   assert(t->safe_heap_cnt > 0);
   const uint32_t n = --t->safe_heap_cnt;
   if (n > 0) {
      const svsim_mt_safe_ent_t last = t->safe_heap[n];
      uint32_t i = 0;
      for (;;) {
         const uint32_t l = 2 * i + 1;
         if (l >= n)
            break;
         const uint32_t r = l + 1;
         const uint32_t s = (r < n
                             && t->safe_heap[r].safe_when < t->safe_heap[l].safe_when)
            ? r : l;
         if (last.safe_when <= t->safe_heap[s].safe_when)
            break;
         t->safe_heap[i] = t->safe_heap[s];
         i = s;
      }
      t->safe_heap[i] = last;
   }
}

void svsim_mt_mark_popped(svsim_mt_t *mt, uint64_t up_to_inclusive)
{
   const uint64_t done_before = (up_to_inclusive < TIME_HIGH)
      ? (up_to_inclusive + 1u) : TIME_HIGH;
   for (uint32_t t = 0; t < mt->n_tiles; t++) {
      svsim_mt_tile_t *tile = &(mt->tiles[t]);
      if (done_before > tile->safe_done_before)
         tile->safe_done_before = done_before;
   }
}

static inline uint64_t svsim_mt_twheel_block(uint64_t t)
{
   return t & ~(SVSIM_MT_WHEEL_HORIZON - 1);
}

static inline bool svsim_mt_twheel_next(const svsim_mt_tile_t *t,
                                        uint64_t *when)
{
   const svsim_mt_twheel_t *w = t->twheel;
   if (w == NULL || w->l0_map == 0)
      return false;
   const uint32_t g = (uint32_t)__builtin_ctzll(w->l0_map);
   const uint32_t b = (uint32_t)__builtin_ctzll(w->l1_map[g]);
   const svsim_mt_dslot_t *ds = w->slots[g * 64u + b];
   assert(ds != NULL);
   *when = ds->when;
   return true;
}

static inline svsim_mt_dslot_t *svsim_mt_twheel_take(svsim_mt_tile_t *t,
                                                     uint64_t now)
{
   svsim_mt_twheel_t *w = t->twheel;
   if (w == NULL || w->l0_map == 0)
      return NULL;
   const uint32_t g = (uint32_t)__builtin_ctzll(w->l0_map);
   const uint32_t b = (uint32_t)__builtin_ctzll(w->l1_map[g]);
   const uint32_t idx = g * 64u + b;
   svsim_mt_dslot_t *ds = w->slots[idx];
   assert(ds != NULL);
   w->slots[idx] = ds->next;
   ds->next = NULL;
   if (w->slots[idx] == NULL) {
      w->l1_map[g] &= ~(UINT64_C(1) << b);
      if (w->l1_map[g] == 0)
         w->l0_map &= ~(UINT64_C(1) << g);
   }
   if (w->l0_map == 0)
      w->base_time = svsim_mt_twheel_block(now);
   return ds;
}

static svsim_mt_dslot_t *svsim_mt_twheel_get_slot(svsim_mt_tile_t *t,
                                                  uint64_t when, uint64_t now)
{
   svsim_mt_twheel_t *w = t->twheel;
   if (w == NULL || when < now || when - now >= SVSIM_MT_WHEEL_HORIZON)
      return NULL;
   uint64_t base = w->l0_map != 0 ? w->base_time : svsim_mt_twheel_block(now);
   if (when < base || when - base >= SVSIM_MT_WHEEL_HORIZON)
      return NULL;
   if (w->l0_map == 0)
      w->base_time = base;

   const uint32_t idx = (uint32_t)((when - base) >> SVSIM_MT_WHEEL_SHIFT);
   svsim_mt_dslot_t **pp = &(w->slots[idx]);
   while (*pp != NULL && (*pp)->when < when)
      pp = &((*pp)->next);
   if (*pp != NULL && (*pp)->when == when)
      return *pp;

   svsim_mt_dslot_t *ds;
   if (t->dly_pool_cnt > 0)
      ds = t->dly_pool[--t->dly_pool_cnt];
   else
      ds = xcalloc(sizeof(svsim_mt_dslot_t));
   ds->when = when;
   ds->min_safe = TIME_HIGH;
   ds->has_bdy = false;
   ds->nets.count = 0;
   ds->next = *pp;
   *pp = ds;

   const uint32_t g = idx >> 6;
   w->l1_map[g] |= UINT64_C(1) << (idx & 63);
   w->l0_map |= UINT64_C(1) << g;
   return ds;
}

static void svsim_mt_twheel_clear(svsim_mt_tile_t *t, bool recycle)
{
   svsim_mt_twheel_t *w = t->twheel;
   if (w == NULL)
      return;
   for (uint32_t i = 0; i < SVSIM_MT_WHEEL_SIZE; i++) {
      svsim_mt_dslot_t *ds = w->slots[i];
      w->slots[i] = NULL;
      while (ds != NULL) {
         svsim_mt_dslot_t *next = ds->next;
         ds->next = NULL;
         if (recycle)
            svsim_mt_dslot_recycle(t, ds);
         else {
            ACLEAR(ds->nets);
            free(ds);
         }
         ds = next;
      }
   }
   w->l0_map = 0;
   memset(w->l1_map, 0, sizeof(w->l1_map));
   w->base_time = 0;
}

static void svsim_mt_dheap_push(svsim_mt_tile_t *t, svsim_mt_dslot_t *ds)
{
   if (t->dly_heap_cnt == t->dly_heap_cap) {
      t->dly_heap_cap = MAX(t->dly_heap_cap * 2, 16u);
      t->dly_heap = xrealloc_array(t->dly_heap, t->dly_heap_cap,
                                   sizeof(svsim_mt_dslot_t *));
   }
   uint32_t i = t->dly_heap_cnt++;
   while (i > 0) {
      const uint32_t p = (i - 1) >> 1;
      if (t->dly_heap[p]->when <= ds->when)
         break;
      t->dly_heap[i] = t->dly_heap[p];
      i = p;
   }
   t->dly_heap[i] = ds;

   if (t->dly_slot_map != NULL)
      svsim_mt_dmap_put(t, ds->when, ds);
   else if (t->dly_heap_cnt > 16) {
      svsim_mt_dmap_resize(t, 64u);
      for (uint32_t k = 0; k < t->dly_heap_cnt; k++)
         svsim_mt_dmap_put(t, t->dly_heap[k]->when, t->dly_heap[k]);
   }
}

svsim_mt_dslot_t *svsim_mt_dheap_pop(svsim_mt_tile_t *t)
{
   assert(t->dly_heap_cnt > 0);
   svsim_mt_dslot_t *top = t->dly_heap[0];
   if (t->dly_last_slot == top)
      t->dly_last_slot = NULL;
   if (t->dly_slot_map != NULL)
      svsim_mt_dmap_del(t, top->when);

   if (unlikely(top->has_bdy)) {
      while (t->bdy_heap_cnt > 0 && t->bdy_heap[0] <= top->when)
         svsim_mt_bdy_pop(t);
   }

   const uint32_t n = --t->dly_heap_cnt;
   if (n > 0) {
      svsim_mt_dslot_t *last = t->dly_heap[n];
      uint32_t i = 0;
      for (;;) {
         const uint32_t l = 2 * i + 1;
         if (l >= n)
            break;
         const uint32_t r = l + 1;
         const uint32_t s = (r < n && t->dly_heap[r]->when < t->dly_heap[l]->when)
            ? r : l;
         if (last->when <= t->dly_heap[s]->when)
            break;
         t->dly_heap[i] = t->dly_heap[s];
         i = s;
      }
      t->dly_heap[i] = last;
   }
   return top;
}

void svsim_mt_dslot_recycle(svsim_mt_tile_t *t, svsim_mt_dslot_t *ds)
{
   ds->nets.count = 0;
   ds->has_bdy = false;
   ds->next = NULL;
   ds->when = 0;
   ds->min_safe = TIME_HIGH;
   if (t->dly_pool_cnt < 64) {
      if (t->dly_pool_cnt == t->dly_pool_cap) {
         t->dly_pool_cap = MAX(t->dly_pool_cap * 2, 16u);
         t->dly_pool = xrealloc_array(t->dly_pool, t->dly_pool_cap,
                                      sizeof(svsim_mt_dslot_t *));
      }
      t->dly_pool[t->dly_pool_cnt++] = ds;
   }
   else {
      ACLEAR(ds->nets);
      free(ds);
   }
}

void svsim_mt_dslot_set_bdy(svsim_mt_tile_t *t, svsim_mt_dslot_t *ds,
                            uint64_t when)
{
   ds->has_bdy = true;
   svsim_mt_bdy_push(t, when);
}

svsim_mt_dslot_t *svsim_mt_dslot_get_slow(svsim_mt_tile_t *t, uint64_t when,
                                          bool is_bdy, uint64_t now)
{
   svsim_mt_dslot_t *ds = svsim_mt_twheel_get_slot(t, when, now);
   if (likely(ds != NULL)) {
      if (unlikely(is_bdy && !ds->has_bdy)) {
         ds->has_bdy = true;
         svsim_mt_bdy_push(t, when);
      }
      return ds;
   }

   ds = t->dly_last_slot;
   if (likely(ds != NULL && ds->when == when)) {
      if (unlikely(is_bdy && !ds->has_bdy)) {
         ds->has_bdy = true;
         svsim_mt_bdy_push(t, when);
      }
      return ds;
   }

   if (t->dly_slot_map != NULL)
      ds = svsim_mt_dmap_get(t, when);
   else {
      ds = NULL;
      for (uint32_t i = 0; i < t->dly_heap_cnt; i++) {
         if (t->dly_heap[i]->when == when) {
            ds = t->dly_heap[i];
            break;
         }
      }
   }

   if (ds == NULL) {
      if (t->dly_pool_cnt > 0)
         ds = t->dly_pool[--t->dly_pool_cnt];
      else
         ds = xcalloc(sizeof(svsim_mt_dslot_t));
      ds->when = when;
      ds->min_safe = TIME_HIGH;
      ds->has_bdy = is_bdy;
      ds->nets.count = 0;
      ds->next = NULL;
      svsim_mt_dheap_push(t, ds);
      if (unlikely(is_bdy))
         svsim_mt_bdy_push(t, when);
   }
   else if (unlikely(is_bdy && !ds->has_bdy)) {
      ds->has_bdy = true;
      svsim_mt_bdy_push(t, when);
   }
   t->dly_last_slot = ds;
   return ds;
}

svsim_mt_dslot_t *svsim_mt_dslot_pop(svsim_mt_tile_t *t)
{
   uint64_t ww = TIME_HIGH;
   const bool have_w = svsim_mt_twheel_next(t, &ww);
   const uint64_t hw = t->dly_heap_cnt > 0 ? t->dly_heap[0]->when : TIME_HIGH;
   if (have_w && ww < hw) {
      svsim_mt_dslot_t *ds = svsim_mt_twheel_take(t, ww);
      if (unlikely(ds->has_bdy)) {
         while (t->bdy_heap_cnt > 0 && t->bdy_heap[0] <= ds->when)
            svsim_mt_bdy_pop(t);
      }
      return ds;
   }
   assert(t->dly_heap_cnt > 0);
   return svsim_mt_dheap_pop(t);
}

bool svsim_mt_tile_next_when(const svsim_mt_tile_t *t, uint64_t *when_out)
{
   uint64_t w = TIME_HIGH;
   if (!svsim_mt_twheel_next(t, &w))
      w = TIME_HIGH;
   if (t->dly_heap_cnt > 0 && t->dly_heap[0]->when < w)
      w = t->dly_heap[0]->when;
   if (w == TIME_HIGH)
      return false;
   *when_out = w;
   return true;
}

const svsim_mt_dslot_t *svsim_mt_tile_next_slot(const svsim_mt_tile_t *t)
{
   const svsim_mt_twheel_t *w = t->twheel;
   const svsim_mt_dslot_t *ds = NULL;
   if (w != NULL && w->l0_map != 0) {
      const uint32_t g = (uint32_t)__builtin_ctzll(w->l0_map);
      const uint32_t b = (uint32_t)__builtin_ctzll(w->l1_map[g]);
      ds = w->slots[g * 64u + b];
   }
   if (t->dly_heap_cnt > 0
       && (ds == NULL || t->dly_heap[0]->when < ds->when))
      ds = t->dly_heap[0];
   return ds;
}

uint32_t svsim_mt_ovf_alloc(svsim_mt_tile_t *t)
{
   if (t->dly_ovf_free != 0) {
      const uint32_t idx = t->dly_ovf_free - 1;
      t->dly_ovf_free = t->dly_ovf[idx].next;
      return idx + 1;
   }
   if (t->dly_ovf_cnt == t->dly_ovf_cap) {
      t->dly_ovf_cap = MAX(t->dly_ovf_cap * 2, 64u);
      t->dly_ovf = xrealloc_array(t->dly_ovf, t->dly_ovf_cap,
                                  sizeof(svsim_mt_ovf_t));
   }
   return ++t->dly_ovf_cnt;
}

void svsim_mt_ovf_free_chain(svsim_mt_tile_t *t, uint32_t head)
{
   while (head != 0) {
      const uint32_t idx = head - 1;
      const uint32_t next = t->dly_ovf[idx].next;
      t->dly_ovf[idx].next = t->dly_ovf_free;
      t->dly_ovf_free = head;
      head = next;
   }
}

void svsim_mt_outbox_push(svsim_mt_tile_t *src, uint32_t dst_tid,
                          const svsim_mt_msg_t *msg)
{
   svsim_mt_outbox_t *ob = &(src->outbox[dst_tid]);
   if (unlikely(ob->count == ob->cap)) {
      ob->cap = MAX(ob->cap * 2, 64u);
      ob->items = xrealloc_array(ob->items, ob->cap, sizeof(svsim_mt_msg_t));
   }
   ob->items[ob->count++] = *msg;
   src->st_cross_msgs++;
   if (unlikely(!src->sent_msg)) {
      src->sent_msg = true;
      __atomic_store_n(&src->mt->epoch_has_msgs, 1u, __ATOMIC_RELEASE);
   }
}

bool svsim_mt_global_next_due(const svsim_mt_t *mt, uint64_t *when_out)
{
   uint64_t best = TIME_HIGH;
   for (uint32_t t = 0; t < mt->n_tiles; t++) {
      uint64_t w;
      if (svsim_mt_tile_next_when(&(mt->tiles[t]), &w) && w < best)
         best = w;
   }
   if (best == TIME_HIGH)
      return false;
   if (when_out != NULL)
      *when_out = best;
   return true;
}

////////////////////////////////////////////////////////////////////////////////
// Union-Find & Positive-Delay Min-Cut Partitioner

static inline uint32_t dsu_find(uint32_t *par, uint32_t x)
{
   while (par[x] != x) {
      par[x] = par[par[x]];
      x = par[x];
   }
   return x;
}

static inline void dsu_union(uint32_t *par, uint32_t *sz,
                             uint32_t a, uint32_t b)
{
   a = dsu_find(par, a);
   b = dsu_find(par, b);
   if (a == b)
      return;
   if (sz[a] < sz[b]) {
      uint32_t tmp = a;
      a = b;
      b = tmp;
   }
   par[b] = a;
   sz[a] += sz[b];
}

static int cmp_u64(const void *pa, const void *pb)
{
   const uint64_t a = *(const uint64_t *)pa;
   const uint64_t b = *(const uint64_t *)pb;
   return (a < b) ? -1 : (a > b) ? 1 : 0;
}

typedef struct {
   uint32_t id;
   uint32_t weight;
} svsim_sc_sort_t;

static int cmp_sc_desc(const void *pa, const void *pb)
{
   const svsim_sc_sort_t *a = pa;
   const svsim_sc_sort_t *b = pb;
   if (a->weight != b->weight)
      return (a->weight > b->weight) ? -1 : 1;
   return (a->id < b->id) ? -1 : (a->id > b->id) ? 1 : 0;
}

static bool svsim_mt_try_threshold(uint32_t n_base,
                                   const uint32_t *base_w,
                                   const svsim_mt_pedge_t *bedges,
                                   uint32_t n_bedges,
                                   uint64_t tau,
                                   uint32_t n_tiles,
                                   uint64_t total_w,
                                   uint32_t *sc_par,
                                   uint32_t *sc_sz,
                                   uint32_t *sc_w)
{
   for (uint32_t i = 0; i < n_base; i++) {
      sc_par[i] = i;
      sc_sz[i] = 1;
      sc_w[i] = base_w[i];
   }

   for (uint32_t i = 0; i < n_bedges; i++) {
      if (bedges[i].d_min < tau) {
         uint32_t a = dsu_find(sc_par, bedges[i].src_net);
         uint32_t b = dsu_find(sc_par, bedges[i].dst_net);
         if (a != b) {
            if (sc_sz[a] < sc_sz[b]) {
               uint32_t tmp = a;
               a = b;
               b = tmp;
            }
            sc_par[b] = a;
            sc_sz[a] += sc_sz[b];
            sc_w[a] += sc_w[b];
         }
      }
   }

   uint32_t n_nonempty = 0;
   uint32_t max_w = 0;
   for (uint32_t i = 0; i < n_base; i++) {
      if (sc_par[i] == i && sc_w[i] > 0) {
         n_nonempty++;
         if (sc_w[i] > max_w)
            max_w = sc_w[i];
      }
   }

   // Require at least n_tiles non-empty super-components and bounded max size
   const uint64_t limit = MAX(1u, (total_w * 125u) / (n_tiles * 100u));
   return (n_nonempty >= n_tiles) && (max_w <= limit);
}

////////////////////////////////////////////////////////////////////////////////
// Worker thread entry point

static void svsim_mt_drain_dst_outboxes(svsim_mt_t *mt, uint32_t dst)
{
   rt_svsim_mgr_t *mgr = mt->mgr;
   svsim_mt_tile_t *dt = &(mt->tiles[dst]);
   const uint32_t n_tiles = mt->n_tiles;
   for (uint32_t src = 0; src < n_tiles; src++) {
      svsim_mt_outbox_t *ob = &(mt->tiles[src].outbox[dst]);
      const uint32_t cnt = ob->count;
      if (cnt == 0)
         continue;
      const svsim_mt_msg_t *items = ob->items;
      for (uint32_t i = 0; i < cnt; i++) {
         const svsim_mt_msg_t *msg = &(items[i]);
         svsim_mt_rt_sched_local(mgr, dt, msg->q, msg->bits,
                                 msg->src_now, msg->after, msg->reject);
      }
      ob->count = 0;
   }
}

typedef struct {
   rt_svsim_mgr_t  *mgr;
   svsim_mt_tile_t *tile;
   uint64_t         horizon;
} svsim_mt_exec_ctx_t;

static void svsim_mt_exec_tile_cb(void *arg)
{
   svsim_mt_exec_ctx_t *ctx = arg;
   svsim_mt_rt_exec_tile_epoch(ctx->mgr, ctx->tile, ctx->horizon);
}

static inline void svsim_mt_exec_tile_guarded(svsim_mt_t *mt,
                                              svsim_mt_tile_t *tile,
                                              uint64_t horizon)
{
   if (likely(mt->jit != NULL)) {
      svsim_mt_exec_ctx_t ctx = {
         .mgr     = mt->mgr,
         .tile    = tile,
         .horizon = horizon,
      };
      if (unlikely(!jit_run_guarded(mt->jit, svsim_mt_exec_tile_cb, &ctx))) {
         svsim_mt_rt_clear_tls();
         tile->hit_error = true;
      }
   }
   else {
      svsim_mt_rt_exec_tile_epoch(mt->mgr, tile, horizon);
   }
}

static void *svsim_mt_worker_entry(void *arg)
{
   mspace_stack_limit(MSPACE_CURRENT_FRAME);
   jit_init_thread();

   svsim_mt_tile_t *tile = arg;
   svsim_mt_t *mt = tile->mt;
   uint32_t my_seq = 0;

   for (;;) {
      bool got_work = false;
      for (int spin = 0; spin < SVSIM_MT_SPIN_ITERS; spin++) {
         if (unlikely(__atomic_load_n(&mt->stop, __ATOMIC_SEQ_CST))) {
            jit_exit_thread();
            return NULL;
         }
         const uint32_t seq = __atomic_load_n(&mt->epoch_seq, __ATOMIC_ACQUIRE);
         if (seq != my_seq) {
            my_seq = seq;
            got_work = true;
            break;
         }
         svsim_mt_cpu_pause();
      }

      if (!got_work) {
         if (unlikely(__atomic_load_n(&mt->stop, __ATOMIC_SEQ_CST))) {
            jit_exit_thread();
            return NULL;
         }
         svsim_mt_park(mt, my_seq);
         continue;
      }

      if (unlikely(__atomic_load_n(&mt->stop, __ATOMIC_SEQ_CST))) {
         jit_exit_thread();
         return NULL;
      }

      // Phase 1: execute tile epoch up to horizon
      tile->sent_msg = false;
      if (tile->active_in_epoch) {
         const uint64_t horizon = mt->epoch_horizon;
         svsim_mt_exec_tile_guarded(mt, tile, horizon);
      }

      // Sense barrier before parallel per-dst outbox drain (skipped if no msgs)
      bool need_drain;
      if (__atomic_sub_fetch(&mt->phase1_rem, 1u, __ATOMIC_ACQ_REL) == 0u)
         need_drain = svsim_mt_phase1_release(mt, my_seq);
      else
         need_drain = svsim_mt_phase1_wait(mt, my_seq);

      // Phase 2: drain all incoming outboxes[0..T-1][tid] in canonical src order
      if (need_drain)
         svsim_mt_drain_dst_outboxes(mt, tile->tid);

      svsim_mt_worker_done(mt);
   }
}

////////////////////////////////////////////////////////////////////////////////
// Lifecycle: create, reset, destroy, stats

svsim_mt_t *svsim_mt_create(rt_svsim_mgr_t *mgr, jit_t *jit,
                            const svsim_mt_graph_t *g, uint32_t req_threads)
{
   if (req_threads <= 1 || g->nnets < 4 || g->n_pedges == 0)
      return NULL;

   const char *fenv = getenv("NVC_SVSIM_MT_FORCE");
   const bool force_mt = (fenv != NULL && *fenv != '\0' && strcmp(fenv, "0") != 0);

   uint32_t n_tiles = MIN(req_threads, SVSIM_MT_MAX_TILES);
   if (!force_mt) {
      const uint32_t useful = g->nstages / SVSIM_MT_MIN_STAGES_PER_TILE;
      if (useful < 2u)
         return NULL;
      if (n_tiles > useful)
         n_tiles = useful;
   }
   if (n_tiles < 2)
      return NULL;

   // Step 1: Base zero-delay Union-Find over global nets
   uint32_t *par = xmalloc_array(g->nnets, sizeof(uint32_t));
   uint32_t *sz  = xmalloc_array(g->nnets, sizeof(uint32_t));
   for (uint32_t i = 0; i < g->nnets; i++) {
      par[i] = i;
      sz[i]  = 1;
   }

   for (uint32_t i = 0; i < g->n_zedges; i++) {
      const uint32_t u = g->zedges[i].u;
      const uint32_t v = g->zedges[i].v;
      if (u < g->nnets && v < g->nnets)
         dsu_union(par, sz, u, v);
   }

   // Compress base components to dense indices 0 .. n_base - 1
   uint32_t *net_base = xmalloc_array(g->nnets, sizeof(uint32_t));
   uint32_t *root_to_base = xmalloc_array(g->nnets, sizeof(uint32_t));
   memset(root_to_base, 0xff, g->nnets * sizeof(uint32_t));
   uint32_t n_base = 0;
   for (uint32_t i = 0; i < g->nnets; i++) {
      const uint32_t r = dsu_find(par, i);
      if (root_to_base[r] == UINT32_MAX)
         root_to_base[r] = n_base++;
      net_base[i] = root_to_base[r];
   }

   uint32_t *base_w   = xcalloc_array(n_base, sizeof(uint32_t));
   uint8_t  *base_bdy = xcalloc_array(n_base, sizeof(uint8_t));
   uint64_t  total_w  = 0;
   for (uint32_t i = 0; i < g->nnets; i++) {
      const uint32_t b = net_base[i];
      base_w[b] += g->net_weight[i];
      total_w += g->net_weight[i];
      if (g->net_bdy[i])
         base_bdy[b] = 1;
   }

   free(par);
   free(sz);
   free(root_to_base);

   if (n_base < 2 || total_w == 0) {
      free(net_base);
      free(base_w);
      free(base_bdy);
      return NULL;
   }

   // Cap n_tiles to number of non-empty base components
   uint32_t nonempty_base = 0;
   for (uint32_t b = 0; b < n_base; b++) {
      if (base_w[b] > 0)
         nonempty_base++;
   }
   if (nonempty_base < 2) {
      free(net_base);
      free(base_w);
      free(base_bdy);
      return NULL;
   }
   if (n_tiles > nonempty_base)
      n_tiles = nonempty_base;

   // Step 2: Filter positive-delay edges between distinct base components
   svsim_mt_pedge_t *bedges = xmalloc_array(MAX(g->n_pedges, 1u),
                                            sizeof(svsim_mt_pedge_t));
   uint32_t n_bedges = 0;
   for (uint32_t i = 0; i < g->n_pedges; i++) {
      const uint32_t u = g->pedges[i].src_net;
      const uint32_t v = g->pedges[i].dst_net;
      if (u >= g->nnets || v >= g->nnets || g->pedges[i].d_min == 0)
         continue;
      const uint32_t bu = net_base[u];
      const uint32_t bv = net_base[v];
      if (bu != bv) {
         bedges[n_bedges++] = (svsim_mt_pedge_t){
            .src_net = bu,
            .dst_net = bv,
            .d_min   = g->pedges[i].d_min,
         };
      }
   }

   // Step 3: Find largest feasible threshold tau via sorted unique d_min values
   uint32_t *sc_par = xmalloc_array(n_base, sizeof(uint32_t));
   uint32_t *sc_sz  = xmalloc_array(n_base, sizeof(uint32_t));
   uint32_t *sc_w   = xmalloc_array(n_base, sizeof(uint32_t));

   uint64_t best_tau = 0;
   if (n_bedges == 0) {
      // Disconnected base components: no cross-tile edges at all!
      for (uint32_t i = 0; i < n_base; i++) {
         sc_par[i] = i;
         sc_sz[i]  = 1;
         sc_w[i]   = base_w[i];
      }
      best_tau = UINT64_C(10000000000);   // 10 us window
   }
   else {
      uint64_t *dvals = xmalloc_array(n_bedges, sizeof(uint64_t));
      for (uint32_t i = 0; i < n_bedges; i++)
         dvals[i] = bedges[i].d_min;
      qsort(dvals, n_bedges, sizeof(uint64_t), cmp_u64);

      // Deduplicate sorted delays
      uint32_t n_uniq = 0;
      for (uint32_t i = 0; i < n_bedges; i++) {
         if (n_uniq == 0 || dvals[i] != dvals[n_uniq - 1])
            dvals[n_uniq++] = dvals[i];
      }

      // Binary search for largest feasible tau in dvals[0 .. n_uniq - 1]
      int32_t lo = 0, hi = (int32_t)n_uniq - 1, found = -1;
      while (lo <= hi) {
         const int32_t mid = lo + ((hi - lo) >> 1);
         if (svsim_mt_try_threshold(n_base, base_w, bedges, n_bedges,
                                    dvals[mid], n_tiles, total_w,
                                    sc_par, sc_sz, sc_w)) {
            found = mid;
            lo = mid + 1;
         }
         else
            hi = mid - 1;
      }

      if (found >= 0) {
         best_tau = dvals[found];
         svsim_mt_try_threshold(n_base, base_w, bedges, n_bedges,
                                best_tau, n_tiles, total_w,
                                sc_par, sc_sz, sc_w);
      }
      else {
         // Even smallest positive delay could not keep max_w <= 1.18 * avg;
         // check if tau = dvals[0] at least yields >= 2 non-empty components.
         best_tau = dvals[0];
         for (uint32_t i = 0; i < n_base; i++) {
            sc_par[i] = i;
            sc_sz[i]  = 1;
            sc_w[i]   = base_w[i];
         }
      }
      free(dvals);
   }

   // Compress super-components to 0 .. n_sc - 1
   uint32_t *base_to_sc = xmalloc_array(n_base, sizeof(uint32_t));
   uint32_t *sc_root_map = xmalloc_array(n_base, sizeof(uint32_t));
   memset(sc_root_map, 0xff, n_base * sizeof(uint32_t));
   uint32_t n_sc = 0;
   for (uint32_t b = 0; b < n_base; b++) {
      const uint32_t r = dsu_find(sc_par, b);
      if (sc_root_map[r] == UINT32_MAX)
         sc_root_map[r] = n_sc++;
      base_to_sc[b] = sc_root_map[r];
   }

   uint32_t *comp_w = xcalloc_array(n_sc, sizeof(uint32_t));
   for (uint32_t b = 0; b < n_base; b++)
      comp_w[base_to_sc[b]] += base_w[b];

   free(sc_par);
   free(sc_sz);
   free(sc_w);
   free(sc_root_map);

   // Build unweighted undirected adjacency list between super-components
   // for BFS/LPT initial partitioning + multi-pass FM min-cut refinement.
   // Minimizing raw cut count directly cuts cross-tile outbox traffic and
   // maximizes interior safe_dist lookahead horizons.
   uint32_t *adj_cnt = xcalloc_array(n_sc, sizeof(uint32_t));
   for (uint32_t i = 0; i < n_bedges; i++) {
      const uint32_t su = base_to_sc[bedges[i].src_net];
      const uint32_t sv = base_to_sc[bedges[i].dst_net];
      if (su != sv) {
         adj_cnt[su]++;
         adj_cnt[sv]++;
      }
   }
   uint32_t *adj_lo = xmalloc_array(n_sc + 1, sizeof(uint32_t));
   adj_lo[0] = 0;
   for (uint32_t c = 0; c < n_sc; c++)
      adj_lo[c + 1] = adj_lo[c] + adj_cnt[c];
   const uint32_t total_adj = adj_lo[n_sc];
   uint32_t *adj = xmalloc_array(MAX(total_adj, 1u), sizeof(uint32_t));
   uint32_t *adj_cur = xmalloc_array(n_sc, sizeof(uint32_t));
   memcpy(adj_cur, adj_lo, n_sc * sizeof(uint32_t));
   for (uint32_t i = 0; i < n_bedges; i++) {
      const uint32_t su = base_to_sc[bedges[i].src_net];
      const uint32_t sv = base_to_sc[bedges[i].dst_net];
      if (su != sv) {
         adj[adj_cur[su]++] = sv;
         adj[adj_cur[sv]++] = su;
      }
   }
   free(adj_cnt);
   free(adj_cur);

   // Step 4: Try two deterministic initializers (BFS region-growing from
   // farthest-apart seeds, and balanced LPT) each followed by 8-pass FM
   // min-cut refinement; keep whichever yields fewer cut edges.
   svsim_sc_sort_t *order = xmalloc_array(n_sc, sizeof(svsim_sc_sort_t));
   for (uint32_t c = 0; c < n_sc; c++)
      order[c] = (svsim_sc_sort_t){ .id = c, .weight = comp_w[c] };
   qsort(order, n_sc, sizeof(svsim_sc_sort_t), cmp_sc_desc);

   uint8_t  *sc_tile_bfs = xmalloc_array(n_sc, sizeof(uint8_t));
   uint32_t *tile_w_bfs  = xcalloc_array(n_tiles, sizeof(uint32_t));
   memset(sc_tile_bfs, 0xff, n_sc);

   // Pick farthest-apart heavy seeds via BFS distance (deterministic)
   uint32_t seeds[SVSIM_MT_MAX_TILES] = { 0 };
   uint32_t *bfs_dist = xmalloc_array(n_sc, sizeof(uint32_t));
   uint32_t *bfs_q    = xmalloc_array(n_sc, sizeof(uint32_t));
   for (uint32_t c = 0; c < n_sc; c++)
      bfs_dist[c] = UINT32_MAX;

   uint32_t s0 = order[0].id;
   uint32_t best_deg = adj_lo[s0 + 1] - adj_lo[s0];
   for (uint32_t i = 0; i < MIN(n_sc, 256u); i++) {
      const uint32_t c = order[i].id;
      const uint32_t deg = adj_lo[c + 1] - adj_lo[c];
      if (deg > best_deg) {
         best_deg = deg;
         s0 = c;
      }
   }
   seeds[0] = s0;

   for (uint32_t t = 0; t < n_tiles; t++) {
      if (t > 0) {
         uint32_t best_c = UINT32_MAX, best_d = 0, best_cw = 0;
         for (uint32_t c = 0; c < n_sc; c++) {
            if (comp_w[c] == 0 || bfs_dist[c] == 0)
               continue;
            const uint32_t d = bfs_dist[c];
            if (d != UINT32_MAX
                && (d > best_d || (d == best_d && comp_w[c] > best_cw))) {
               best_d = d;
               best_c = c;
               best_cw = comp_w[c];
            }
         }
         if (best_c == UINT32_MAX) {
            for (uint32_t i = 0; i < n_sc; i++) {
               const uint32_t c = order[i].id;
               if (comp_w[c] > 0 && bfs_dist[c] != 0) {
                  best_c = c;
                  break;
               }
            }
         }
         seeds[t] = (best_c != UINT32_MAX) ? best_c : order[t % n_sc].id;
      }
      uint32_t qh = 0, qt = 0;
      bfs_dist[seeds[t]] = 0;
      bfs_q[qt++] = seeds[t];
      while (qh < qt) {
         const uint32_t u = bfs_q[qh++];
         const uint32_t nd = bfs_dist[u] + 1u;
         for (uint32_t e = adj_lo[u]; e < adj_lo[u + 1]; e++) {
            const uint32_t v = adj[e];
            if (nd < bfs_dist[v]) {
               bfs_dist[v] = nd;
               bfs_q[qt++] = v;
            }
         }
      }
   }
   free(bfs_dist);

   uint32_t *front_q[SVSIM_MT_MAX_TILES];
   uint32_t  front_h[SVSIM_MT_MAX_TILES] = { 0 };
   uint32_t  front_t[SVSIM_MT_MAX_TILES] = { 0 };
   uint32_t  front_cap[SVSIM_MT_MAX_TILES] = { 0 };
   uint32_t  assigned = 0, fallback_idx = 0;
   for (uint32_t t = 0; t < n_tiles; t++) {
      front_cap[t] = MAX(64u, (n_sc / n_tiles) + 16u);
      front_q[t] = xmalloc_array(front_cap[t], sizeof(uint32_t));
      const uint32_t s = seeds[t];
      if (sc_tile_bfs[s] == 0xffu) {
         sc_tile_bfs[s] = (uint8_t)t;
         tile_w_bfs[t] += comp_w[s];
         assigned++;
         for (uint32_t e = adj_lo[s]; e < adj_lo[s + 1]; e++) {
            const uint32_t v = adj[e];
            if (sc_tile_bfs[v] == 0xffu) {
               if (front_t[t] == front_cap[t]) {
                  front_cap[t] *= 2u;
                  front_q[t] = xrealloc_array(front_q[t], front_cap[t],
                                              sizeof(uint32_t));
               }
               front_q[t][front_t[t]++] = v;
            }
         }
      }
   }
   while (assigned < n_sc) {
      uint32_t pick_t = n_tiles, min_tw = UINT32_MAX;
      for (uint32_t t = 0; t < n_tiles; t++) {
         while (front_h[t] < front_t[t]
                && sc_tile_bfs[front_q[t][front_h[t]]] != 0xffu)
            front_h[t]++;
         if (front_h[t] < front_t[t] && tile_w_bfs[t] < min_tw) {
            min_tw = tile_w_bfs[t];
            pick_t = t;
         }
      }
      uint32_t c;
      if (pick_t < n_tiles) {
         c = front_q[pick_t][front_h[pick_t]++];
      }
      else {
         while (fallback_idx < n_sc
                && sc_tile_bfs[order[fallback_idx].id] != 0xffu)
            fallback_idx++;
         if (fallback_idx >= n_sc)
            break;
         c = order[fallback_idx++].id;
         uint32_t best_t = 0, best_tw = UINT32_MAX;
         for (uint32_t t = 0; t < n_tiles; t++) {
            if (tile_w_bfs[t] < best_tw) {
               best_tw = tile_w_bfs[t];
               best_t = t;
            }
         }
         pick_t = best_t;
      }
      sc_tile_bfs[c] = (uint8_t)pick_t;
      tile_w_bfs[pick_t] += comp_w[c];
      assigned++;
      for (uint32_t e = adj_lo[c]; e < adj_lo[c + 1]; e++) {
         const uint32_t v = adj[e];
         if (sc_tile_bfs[v] == 0xffu) {
            if (front_t[pick_t] == front_cap[pick_t]) {
               front_cap[pick_t] *= 2u;
               front_q[pick_t] = xrealloc_array(front_q[pick_t],
                                                front_cap[pick_t],
                                                sizeof(uint32_t));
            }
            front_q[pick_t][front_t[pick_t]++] = v;
         }
      }
   }
   for (uint32_t t = 0; t < n_tiles; t++)
      free(front_q[t]);
   free(bfs_q);

   // Candidate 2: balanced LPT initial assignment
   uint8_t  *sc_tile_lpt = xmalloc_array(n_sc, sizeof(uint8_t));
   uint32_t *tile_w_lpt  = xcalloc_array(n_tiles, sizeof(uint32_t));
   memset(sc_tile_lpt, 0xff, n_sc);
   for (uint32_t i = 0; i < n_sc; i++) {
      const uint32_t c = order[i].id;
      const uint32_t w = order[i].weight;
      uint32_t aff[SVSIM_MT_MAX_TILES] = { 0 };
      for (uint32_t e = adj_lo[c]; e < adj_lo[c + 1]; e++) {
         const uint8_t nt = sc_tile_lpt[adj[e]];
         if (nt < n_tiles)
            aff[nt]++;
      }
      uint32_t min_tw = UINT32_MAX;
      for (uint32_t t = 0; t < n_tiles; t++) {
         if (tile_w_lpt[t] < min_tw)
            min_tw = tile_w_lpt[t];
      }
      const uint32_t slack = min_tw + MAX(1u, (uint32_t)(total_w / (n_tiles * 16u)));
      uint32_t best_t = 0, best_aff = 0, best_tw = UINT32_MAX;
      for (uint32_t t = 0; t < n_tiles; t++) {
         if (tile_w_lpt[t] <= slack
             && (aff[t] > best_aff
                 || (aff[t] == best_aff && tile_w_lpt[t] < best_tw))) {
            best_t = t;
            best_aff = aff[t];
            best_tw = tile_w_lpt[t];
         }
      }
      sc_tile_lpt[c] = (uint8_t)best_t;
      tile_w_lpt[best_t] += w;
   }

   // Refine both candidates with 8-pass unweighted FM (balance <= 1.18 * avg)
   const uint32_t max_tile_w = MAX(1u, (uint32_t)((total_w * 118u)
                                                   / (n_tiles * 100u)));
   uint8_t  *cands[2] = { sc_tile_bfs, sc_tile_lpt };
   uint32_t *cand_tw[2] = { tile_w_bfs, tile_w_lpt };
   uint32_t  cand_cuts[2] = { 0, 0 };
   for (int k = 0; k < 2; k++) {
      uint8_t *st = cands[k];
      uint32_t *tw = cand_tw[k];
      for (int pass = 0; pass < 8; pass++) {
         bool moved = false;
         for (uint32_t idx = 0; idx < n_sc; idx++) {
            const uint32_t i = (pass & 1) ? (n_sc - 1u - idx) : idx;
            const uint32_t c = order[i].id;
            const uint32_t w = order[i].weight;
            const uint32_t cur_t = st[c];
            if (adj_lo[c] == adj_lo[c + 1])
               continue;
            uint32_t aff[SVSIM_MT_MAX_TILES] = { 0 };
            for (uint32_t e = adj_lo[c]; e < adj_lo[c + 1]; e++)
               aff[st[adj[e]]]++;
            uint32_t best_t = cur_t;
            uint32_t best_aff = aff[cur_t];
            uint32_t best_tw = tw[cur_t];
            for (uint32_t t = 0; t < n_tiles; t++) {
               if (t == cur_t || tw[t] + w > max_tile_w)
                  continue;
               if (aff[t] > best_aff
                   || (aff[t] == best_aff && tw[t] + w < best_tw)) {
                  best_t = t;
                  best_aff = aff[t];
                  best_tw = tw[t];
               }
            }
            if (best_t != cur_t) {
               tw[cur_t] -= w;
               tw[best_t] += w;
               st[c] = (uint8_t)best_t;
               moved = true;
            }
         }
         if (!moved)
            break;
      }
      uint32_t cuts = 0;
      for (uint32_t c = 0; c < n_sc; c++) {
         for (uint32_t e = adj_lo[c]; e < adj_lo[c + 1]; e++) {
            if (adj[e] > c && st[c] != st[adj[e]])
               cuts++;
         }
      }
      cand_cuts[k] = cuts;
   }

   uint8_t *sc_tile;
   uint32_t *tile_w;
   if (cand_cuts[0] <= cand_cuts[1]) {
      sc_tile = sc_tile_bfs;
      tile_w = tile_w_bfs;
      free(sc_tile_lpt);
      free(tile_w_lpt);
   }
   else {
      sc_tile = sc_tile_lpt;
      tile_w = tile_w_lpt;
      free(sc_tile_bfs);
      free(tile_w_bfs);
   }

   free(order);
   free(adj_lo);
   free(adj);
   free(comp_w);

   // Step 5: Compute exact achieved delta_cut across all cross-tile stage edges
   uint64_t delta_cut = UINT64_MAX;
   uint32_t n_cut_edges = 0;
   uint64_t tile_min_out[SVSIM_MT_MAX_TILES];
   uint32_t tile_cut_cnt[SVSIM_MT_MAX_TILES] = { 0 };
   for (uint32_t t = 0; t < SVSIM_MT_MAX_TILES; t++)
      tile_min_out[t] = UINT64_MAX;
   for (uint32_t i = 0; i < n_bedges; i++) {
      const uint8_t tu = sc_tile[base_to_sc[bedges[i].src_net]];
      const uint8_t tv = sc_tile[base_to_sc[bedges[i].dst_net]];
      if (tu != tv) {
         n_cut_edges++;
         tile_cut_cnt[tu]++;
         if (bedges[i].d_min < tile_min_out[tu])
            tile_min_out[tu] = bedges[i].d_min;
         if (bedges[i].d_min < delta_cut)
            delta_cut = bedges[i].d_min;
      }
   }
   if (n_cut_edges == 0)
      delta_cut = best_tau;

   // Check that at least 2 tiles have positive weight and delta_cut > 0
   uint32_t active_tiles = 0;
   for (uint32_t t = 0; t < n_tiles; t++) {
      if (tile_w[t] > 0)
         active_tiles++;
   }

   if (active_tiles < 2 || delta_cut == 0 || delta_cut == UINT64_MAX) {
      free(net_base);
      free(base_w);
      free(base_bdy);
      free(bedges);
      free(base_to_sc);
      free(sc_tile);
      free(tile_w);
      return NULL;
   }

   // Exact reverse Dijkstra: compute base_safe_dist[b] = shortest positive-delay
   // directed path from base component b to either:
   //   (a) any cross-tile cut edge (u -> v, d_min) with tile(u) != tile(v)
   //       (contributing d_min to u), or
   //   (b) any true kernel boundary component (base_bdy[v] == 1, distance 0).
   // Any pending event (q, ts) with dly_bdy[q] == 0 can only emit a cross-tile
   // message or trigger a true boundary event at timestamp >= ts + safe_dist[q].
   uint64_t *safe_dist = xmalloc_array(n_base, sizeof(uint64_t));
   for (uint32_t b = 0; b < n_base; b++)
      safe_dist[b] = base_bdy[b] ? 0u : TIME_HIGH;

   uint32_t *rev_cnt = xcalloc_array(n_base, sizeof(uint32_t));
   for (uint32_t i = 0; i < n_bedges; i++)
      rev_cnt[bedges[i].dst_net]++;
   uint32_t *rev_lo = xmalloc_array(n_base + 1, sizeof(uint32_t));
   rev_lo[0] = 0;
   for (uint32_t b = 0; b < n_base; b++)
      rev_lo[b + 1] = rev_lo[b] + rev_cnt[b];
   const uint32_t rev_tot = rev_lo[n_base];
   uint32_t *rev_src = xmalloc_array(MAX(rev_tot, 1u), sizeof(uint32_t));
   uint64_t *rev_dly = xmalloc_array(MAX(rev_tot, 1u), sizeof(uint64_t));
   uint32_t *rev_cur = xmalloc_array(n_base, sizeof(uint32_t));
   memcpy(rev_cur, rev_lo, n_base * sizeof(uint32_t));
   for (uint32_t i = 0; i < n_bedges; i++) {
      const uint32_t u = bedges[i].src_net;
      const uint32_t v = bedges[i].dst_net;
      const uint64_t d = bedges[i].d_min;
      const uint32_t p = rev_cur[v]++;
      rev_src[p] = u;
      rev_dly[p] = d;
      if (sc_tile[base_to_sc[u]] != sc_tile[base_to_sc[v]] && d < safe_dist[u])
         safe_dist[u] = d;
   }
   free(rev_cnt);
   free(rev_cur);

   // Min-heap for Dijkstra
   typedef struct { uint64_t dist; uint32_t node; } dijk_ent_t;
   uint32_t pq_cap = MAX(64u, n_base);
   uint32_t pq_cnt = 0;
   dijk_ent_t *pq = xmalloc_array(pq_cap, sizeof(dijk_ent_t));
#define DIJK_PUSH(d_, n_) do {                                          \
      if (unlikely(pq_cnt == pq_cap)) {                                 \
         pq_cap *= 2u;                                                  \
         pq = xrealloc_array(pq, pq_cap, sizeof(dijk_ent_t));           \
      }                                                                 \
      uint32_t _i = pq_cnt++;                                           \
      while (_i > 0) {                                                  \
         const uint32_t _p = (_i - 1u) >> 1;                            \
         if (pq[_p].dist <= (d_)) break;                                \
         pq[_i] = pq[_p]; _i = _p;                                      \
      }                                                                 \
      pq[_i] = (dijk_ent_t){ (d_), (n_) };                              \
   } while (0)

   for (uint32_t b = 0; b < n_base; b++) {
      if (safe_dist[b] < TIME_HIGH)
         DIJK_PUSH(safe_dist[b], b);
   }

   while (pq_cnt > 0) {
      const dijk_ent_t top = pq[0];
      const uint32_t pn = --pq_cnt;
      if (pn > 0) {
         const dijk_ent_t last = pq[pn];
         uint32_t i = 0;
         for (;;) {
            const uint32_t l = 2u * i + 1u;
            if (l >= pn) break;
            const uint32_t r = l + 1u;
            const uint32_t s = (r < pn && pq[r].dist < pq[l].dist) ? r : l;
            if (last.dist <= pq[s].dist) break;
            pq[i] = pq[s];
            i = s;
         }
         pq[i] = last;
      }
      if (top.dist != safe_dist[top.node])
         continue;
      const uint32_t v = top.node;
      for (uint32_t e = rev_lo[v]; e < rev_lo[v + 1]; e++) {
         const uint32_t u = rev_src[e];
         const uint64_t d = rev_dly[e];
         if (d >= TIME_HIGH - top.dist)
            continue;
         const uint64_t cand = top.dist + d;
         if (cand < safe_dist[u]) {
            safe_dist[u] = cand;
            DIJK_PUSH(cand, u);
         }
      }
   }
#undef DIJK_PUSH
   free(pq);
   free(rev_lo);
   free(rev_src);
   free(rev_dly);

   // Step 6: Allocate svsim_mt_t and populate tile maps
   svsim_mt_t *mt = xcalloc_aligned(64, sizeof(svsim_mt_t));
   mt->mgr          = mgr;
   mt->jit          = jit;
   mt->n_tiles      = n_tiles;
   mt->delta_cut    = delta_cut;
   mt->n_cut_edges  = n_cut_edges;
   mt->dly_cap      = g->dly_cap;
   mt->net_tile     = xmalloc_array(g->nnets, sizeof(uint8_t));
   mt->dly_tile     = xcalloc_array(MAX(g->dly_cap, 1u), sizeof(uint8_t));
   mt->dly_bdy      = xcalloc_array(MAX(g->dly_cap, 1u), sizeof(uint8_t));
   mt->dly_safe     = xcalloc_array(MAX(g->dly_cap, 1u), sizeof(uint64_t));
   mt->comb_to_local = xmalloc_array(MAX(g->ncomb, 1u), sizeof(uint32_t));
   mt->tile_weights = tile_w;
   for (uint32_t t = 0; t < SVSIM_MT_MAX_TILES; t++)
      mt->tile_min_cut[t] = (t < n_tiles && tile_min_out[t] != UINT64_MAX)
         ? tile_min_out[t] : 0;

   uint32_t n_bdy = 0;
   for (uint32_t i = 0; i < g->nnets; i++) {
      const uint32_t b = net_base[i];
      mt->net_tile[i] = sc_tile[base_to_sc[b]];
      if (base_bdy[b])
         n_bdy++;
   }
   mt->n_bdy_nets = n_bdy;

   for (uint32_t q = 0; q < g->dly_cnt; q++) {
      const uint32_t ng = g->dly_q_net[q];
      if (ng != SVSIM_NONE && ng < g->nnets) {
         const uint32_t b = net_base[ng];
         mt->dly_tile[q] = sc_tile[base_to_sc[b]];
         mt->dly_bdy[q]  = base_bdy[b];
         mt->dly_safe[q] = base_bdy[b] ? 0u : safe_dist[b];
      }
      else {
         mt->dly_tile[q] = 0;
         mt->dly_bdy[q]  = 1;
         mt->dly_safe[q] = 0;
      }
   }

   free(safe_dist);

   free(net_base);
   free(base_w);
   free(base_bdy);
   free(bedges);
   free(base_to_sc);
   free(sc_tile);

   // Build per-tile local combinational cone indices (preserving global order!)
   mt->tiles = xcalloc_aligned(64, n_tiles * sizeof(svsim_mt_tile_t));
   uint32_t tile_ncomb[SVSIM_MT_MAX_TILES] = { 0 };
   for (uint32_t c = 0; c < g->ncomb; c++) {
      const uint32_t ng = g->comb_net[c];
      const uint8_t t = (ng != SVSIM_NONE && ng < g->nnets)
         ? mt->net_tile[ng] : 0;
      mt->comb_to_local[c] = tile_ncomb[t]++;
   }

   for (uint32_t t = 0; t < n_tiles; t++) {
      svsim_mt_tile_t *tile = &(mt->tiles[t]);
      tile->mt        = mt;
      tile->mgr       = mgr;
      tile->tid       = t;
      tile->cur_ff    = SVSIM_NONE;
      tile->n_comb    = tile_ncomb[t];
      tile->l0_nw     = MAX((tile->n_comb + 63u) >> 6, 1u);
      tile->l0_lo     = tile->l0_nw;
      tile->l0_w      = xcalloc_array(tile->l0_nw, sizeof(uint64_t));
      tile->l0_s      = xcalloc_array(MAX((tile->l0_nw + 63u) >> 6, 1u),
                                      sizeof(uint64_t));
      tile->local_to_comb = xmalloc_array(MAX(tile->n_comb, 1u),
                                          sizeof(uint32_t));
      const char *nw_env = getenv("NVC_SVSIM_NO_WHEEL");
      const bool use_wheel = !(nw_env != NULL && *nw_env != '\0'
                               && strcmp(nw_env, "0") != 0);
      tile->twheel = use_wheel ? xcalloc(sizeof(svsim_mt_twheel_t)) : NULL;
      tile->trig_cur  = &(tile->trig_a);
      tile->trig_next = &(tile->trig_b);
   }

   uint32_t tile_fill[SVSIM_MT_MAX_TILES] = { 0 };
   for (uint32_t c = 0; c < g->ncomb; c++) {
      const uint32_t ng = g->comb_net[c];
      const uint8_t t = (ng != SVSIM_NONE && ng < g->nnets)
         ? mt->net_tile[ng] : 0;
      mt->tiles[t].local_to_comb[tile_fill[t]++] = c;
   }

   const char *senv = getenv("NVC_SVSIM_MT_STATS");
   const char *senv2 = getenv("NVC_SVSIM_STATS");
   mt->stats_on = (senv != NULL && atoi(senv) > 0)
      || (senv2 != NULL && atoi(senv2) > 0);
   mt->force_mt = force_mt;

#if defined(__MINGW32__)
   InitializeCriticalSection(&mt->park_mtx);
   InitializeConditionVariable(&mt->park_cv);
#elif !defined(__linux__)
   pthread_mutex_init(&mt->park_mtx, NULL);
   pthread_cond_init(&mt->park_cv, NULL);
#endif

   // Spawn n_tiles - 1 worker threads (tid 0 runs on the main simulation thread)
   for (uint32_t t = 1; t < n_tiles; t++) {
      svsim_mt_tile_t *tile = &(mt->tiles[t]);
      tile->tlab = jit != NULL ? tlab_acquire(jit) : NULL;
      tile->thread = thread_create(svsim_mt_worker_entry, tile,
                                   "svsim-mt %u", t);
   }

   return mt;
}

void svsim_mt_reset(svsim_mt_t *mt)
{
   if (mt == NULL)
      return;
   for (uint32_t t = 0; t < mt->n_tiles; t++) {
      svsim_mt_tile_t *tile = &(mt->tiles[t]);
      uint64_t nw;
      while (svsim_mt_tile_next_when(tile, &nw))
         svsim_mt_dslot_recycle(tile, svsim_mt_dslot_pop(tile));
      svsim_mt_twheel_clear(tile, true);
      tile->bdy_heap_cnt = 0;
      tile->safe_heap_cnt = 0;
      tile->safe_done_before = 0;
      tile->sent_msg = false;
      tile->dly_ovf_cnt  = 0;
      tile->dly_ovf_free = 0;
      tile->dly_last_slot = NULL;
      if (tile->dly_slot_map != NULL) {
         memset(tile->dly_slot_map, 0,
                tile->dly_slot_cap * sizeof(svsim_mt_dslot_ent_t));
         tile->dly_slot_cnt = 0;
      }
      memset(tile->l0_w, 0, tile->l0_nw * sizeof(uint64_t));
      memset(tile->l0_s, 0, MAX((tile->l0_nw + 63u) >> 6, 1u) * sizeof(uint64_t));
      tile->l0_lo = tile->l0_nw;
      tile->trig_a.count = 0;
      tile->trig_b.count = 0;
      tile->ff_chg.count = 0;
      tile->commits.count = 0;
      tile->sequdp_chg.count = 0;
      svsim_mt_rt_clear_tile_queued(mt->mgr, tile);
      tile->stage_q.count = 0;
      tile->tc_dirty.count = 0;
      tile->pubq.count = 0;
      tile->viols.count = 0;
      for (uint32_t d = 0; d < mt->n_tiles; d++)
         tile->outbox[d].count = 0;
   }
}

void svsim_mt_print_stats(const svsim_mt_t *mt)
{
   if (mt == NULL || !mt->stats_on)
      return;
   printf("SVSIM-MT: tiles=%u delta_cut=%"PRIu64"fs (%.1fps) cut_edges=%u "
          "bdy_nets=%u epochs=%"PRIu64" (par=%"PRIu64" single=%"PRIu64") "
          "steps=%"PRIu64" cross_msgs=%"PRIu64"%s weights=[",
          mt->n_tiles, mt->delta_cut, (double)mt->delta_cut / 1000.0,
          mt->n_cut_edges, mt->n_bdy_nets,
          mt->n_epochs, mt->n_par_epochs, mt->n_single_epochs,
          mt->n_steps_coalesced, mt->n_cross_msgs,
          mt->demoted ? " demoted=1" : "");
   for (uint32_t t = 0; t < mt->n_tiles; t++)
      printf("%s%u", t ? "," : "", mt->tile_weights[t]);
   printf("]\n");
   printf("SVSIM-MT-SYNC: adv=%"PRIu64" bdy_stops=%"PRIu64" kern_stops=%"PRIu64
          " zero_msg_par=%"PRIu64" parks=%"PRIu64" p1_futex=%"PRIu64
          " w_futex=%"PRIu64" avg_win=%.1fps (clamped: cut=%"PRIu64
          " bdy=%"PRIu64" kern=%"PRIu64") tile_min_cut=[",
          mt->n_adv_calls, mt->n_bdy_stops, mt->n_kern_stops,
          mt->n_zero_msg_epochs, mt->n_worker_parks, mt->n_p1_futex,
          mt->n_w_futex,
          mt->n_epochs ? (double)mt->horizon_sum_fs / (1000.0 * (double)mt->n_epochs) : 0.0,
          mt->n_cut_clamped, mt->n_bdy_clamped, mt->n_kern_clamped);
   for (uint32_t t = 0; t < mt->n_tiles; t++)
      printf("%s%.1fps", t ? "," : "", (double)mt->tile_min_cut[t] / 1000.0);
   printf("]\n");
}

void svsim_mt_destroy(svsim_mt_t *mt)
{
   if (mt == NULL)
      return;

   svsim_mt_print_stats(mt);

   __atomic_store_n(&mt->stop, 1u, __ATOMIC_SEQ_CST);
   __atomic_add_fetch(&mt->epoch_seq, 1u, __ATOMIC_SEQ_CST);
   svsim_mt_wake_all_force(mt);

   for (uint32_t t = 1; t < mt->n_tiles; t++) {
      svsim_mt_tile_t *tile = &(mt->tiles[t]);
      if (tile->thread != NULL)
         thread_join(tile->thread);
      if (tile->tlab != NULL)
         tlab_release(mt->jit, tile->tlab);
   }

#if defined(__MINGW32__)
   DeleteCriticalSection(&mt->park_mtx);
#elif !defined(__linux__)
   pthread_mutex_destroy(&mt->park_mtx);
   pthread_cond_destroy(&mt->park_cv);
#endif

   for (uint32_t t = 0; t < mt->n_tiles; t++) {
      svsim_mt_tile_t *tile = &(mt->tiles[t]);
      svsim_mt_twheel_clear(tile, false);
      free(tile->twheel);
      tile->twheel = NULL;
      for (uint32_t i = 0; i < tile->dly_heap_cnt; i++) {
         ACLEAR(tile->dly_heap[i]->nets);
         free(tile->dly_heap[i]);
      }
      free(tile->dly_heap);
      for (uint32_t i = 0; i < tile->dly_pool_cnt; i++) {
         ACLEAR(tile->dly_pool[i]->nets);
         free(tile->dly_pool[i]);
      }
      free(tile->dly_pool);
      free(tile->dly_slot_map);
      free(tile->bdy_heap);
      free(tile->safe_heap);
      free(tile->dly_ovf);
      free(tile->l0_w);
      free(tile->l0_s);
      free(tile->local_to_comb);
      ACLEAR(tile->trig_a);
      ACLEAR(tile->trig_b);
      ACLEAR(tile->ff_chg);
      ACLEAR(tile->commits);
      ACLEAR(tile->sequdp_chg);
      ACLEAR(tile->stage_q);
      ACLEAR(tile->tc_dirty);
      ACLEAR(tile->pubq);
      ACLEAR(tile->self_snap);
      ACLEAR(tile->viols);
      for (uint32_t d = 0; d < mt->n_tiles; d++)
         free(tile->outbox[d].items);
   }

   xfree_aligned(mt->tiles);
   free(mt->net_tile);
   free(mt->dly_tile);
   free(mt->dly_bdy);
   free(mt->dly_safe);
   free(mt->comb_to_local);
   free(mt->tile_weights);
   xfree_aligned(mt);
}

////////////////////////////////////////////////////////////////////////////////
// YAWNS Conservative Positive-Delay Epoch Window Loop

typedef struct {
   svsim_mt_viol_t v;
   uint32_t        tid;
   uint32_t        seq;
} svsim_mt_viol_sort_t;

static int cmp_viol_sort(const void *pa, const void *pb)
{
   const svsim_mt_viol_sort_t *a = pa;
   const svsim_mt_viol_sort_t *b = pb;
   if (a->v.now != b->v.now)
      return (a->v.now < b->v.now) ? -1 : 1;
   if (a->tid != b->tid)
      return (a->tid < b->tid) ? -1 : 1;
   return (a->seq < b->seq) ? -1 : (a->seq > b->seq) ? 1 : 0;
}

bool svsim_mt_advance_loop(rt_model_t *m, rt_svsim_mgr_t *mgr,
                           svsim_mt_t *mt, uint64_t stop_time,
                           uint32_t *serial_io)
{
   if (!svsim_mt_rt_can_advance(mgr))
      return false;

   const uint32_t n_tiles = mt->n_tiles;
   if (mt->stats_on) mt->n_adv_calls++;

   // Fast check before calling model_next_non_svsim_time (which walks eventq_heap):
   // if there is no pending event, or a true boundary event is due right now,
   // bounce back to model_cycle immediately.
   uint64_t t_min0 = TIME_HIGH;
   uint64_t t_bdy0 = TIME_HIGH;
   for (uint32_t t = 0; t < n_tiles; t++) {
      const svsim_mt_tile_t *tile = &(mt->tiles[t]);
      uint64_t w;
      if (svsim_mt_tile_next_when(tile, &w) && w < t_min0)
         t_min0 = w;
      if (tile->bdy_heap_cnt > 0 && tile->bdy_heap[0] < t_bdy0)
         t_bdy0 = tile->bdy_heap[0];
   }
   if (t_min0 == TIME_HIGH || t_min0 > stop_time || t_bdy0 <= t_min0) {
      if (mt->stats_on && t_min0 != TIME_HIGH && t_bdy0 <= t_min0)
         mt->n_bdy_stops++;
      return false;
   }

   // Expose the earliest external kernel event (popping any leading svsim
   // timeout callbacks; we will re-arm a fresh timeout before returning).
   svsim_mt_rt_disarm_dly(mgr);
   const uint64_t t_next_kernel =
      model_next_non_svsim_time(m, svsim_mt_rt_timeout_fn(), stop_time);

   bool did_any = false;
   uint64_t max_exec = model_now(m, NULL);

   for (;;) {
      uint64_t t_min = TIME_HIGH;
      uint64_t t_bdy = TIME_HIGH;
      uint64_t t_safe = TIME_HIGH;
      for (uint32_t t = 0; t < n_tiles; t++) {
         svsim_mt_tile_t *tile = &(mt->tiles[t]);
         uint64_t w;
         if (svsim_mt_tile_next_when(tile, &w) && w < t_min)
            t_min = w;
         if (tile->bdy_heap_cnt > 0 && tile->bdy_heap[0] < t_bdy)
            t_bdy = tile->bdy_heap[0];
         while (tile->safe_heap_cnt > 0
                && tile->safe_heap[0].when < tile->safe_done_before)
            svsim_mt_safe_heap_pop(tile);
         if (tile->safe_heap_cnt > 0 && tile->safe_heap[0].safe_when < t_safe)
            t_safe = tile->safe_heap[0].safe_when;
      }

      if (t_min == TIME_HIGH || t_min >= t_next_kernel || t_min > stop_time) {
         if (mt->stats_on) mt->n_kern_stops++;
         break;
      }
      if (t_bdy <= t_min) {
         if (mt->stats_on) mt->n_bdy_stops++;
         break;   // Boundary event due right now: let model_cycle handle it
      }

      uint64_t t_horizon = t_safe;
      if (t_horizon <= t_min) {
         // Defensive floor: non-boundary events always have safe_dist >= 1,
         // so this can only trigger if a stale entry slipped past.
         t_horizon = t_min + 1u;
      }
      int clamp = 0;
      if (t_horizon > t_next_kernel) {
         t_horizon = t_next_kernel;
         clamp = 2;
      }
      if (t_horizon > t_bdy) {
         t_horizon = t_bdy;
         clamp = 1;
      }
      if (mt->stats_on) {
         if (clamp == 0) mt->n_cut_clamped++;
         else if (clamp == 1) mt->n_bdy_clamped++;
         else mt->n_kern_clamped++;
         if (t_horizon < TIME_HIGH && t_horizon > t_min) {
            const uint64_t delta = t_horizon - t_min;
            if (delta <= UINT64_MAX - mt->horizon_sum_fs)
               mt->horizon_sum_fs += delta;
            else
               mt->horizon_sum_fs = UINT64_MAX;
         }
      }

      uint32_t n_active = 0;
      uint32_t solo_tid = 0;
      uint32_t top_nets = 0;
      const uint32_t base_serial = *serial_io + 1u;
      for (uint32_t t = 0; t < n_tiles; t++) {
         svsim_mt_tile_t *tile = &(mt->tiles[t]);
         uint64_t w = TIME_HIGH;
         const bool act = svsim_mt_tile_next_when(tile, &w) && w < t_horizon;
         tile->active_in_epoch = act;
         tile->serial          = base_serial;
         tile->max_exec_now    = 0;
         tile->hit_error       = false;
         if (act) {
            n_active++;
            solo_tid = t;
            const svsim_mt_dslot_t *ns = svsim_mt_tile_next_slot(tile);
            top_nets += ns != NULL ? ns->nets.count : 0;
         }
      }

      if (n_active == 0)
         break;

      mt->n_epochs++;
      did_any = true;
      bool par_ran = false;

      if (n_active == 1) {
         // Single active tile in window: run directly on thread 0 (0 wakeups)
         mt->n_single_epochs++;
         svsim_mt_tile_t *tile = &(mt->tiles[solo_tid]);
         tile->sent_msg = false;
         tlab_t *saved_tlab = tile->tlab;
         tile->tlab = rt_svsim_model_tlab(m);
         svsim_mt_exec_tile_guarded(mt, tile, t_horizon);
         tile->tlab = saved_tlab;
      }
      else if (n_active == 2 && top_nets <= 4u) {
         // Tiny 2-tile window: faster inline on thread 0 than waking workers
         mt->n_single_epochs++;
         for (uint32_t t = 0; t < n_tiles; t++) {
            if (!mt->tiles[t].active_in_epoch)
               continue;
            svsim_mt_tile_t *tile = &(mt->tiles[t]);
            tile->sent_msg = false;
            tlab_t *saved_tlab = tile->tlab;
            tile->tlab = rt_svsim_model_tlab(m);
            svsim_mt_exec_tile_guarded(mt, tile, t_horizon);
            tile->tlab = saved_tlab;
         }
      }
      else {
         // Multi-tile parallel YAWNS epoch + optional parallel outbox drain
         par_ran = true;
         mt->n_par_epochs++;
         mt->epoch_horizon = t_horizon;
         __atomic_store_n(&mt->epoch_has_msgs, 0u, __ATOMIC_RELAXED);
         __atomic_store_n(&mt->phase1_rem, n_tiles, __ATOMIC_RELAXED);
         __atomic_store_n(&mt->workers_rem, n_tiles - 1u, __ATOMIC_RELAXED);
         const uint32_t cur_seq =
            __atomic_add_fetch(&mt->epoch_seq, 1u, __ATOMIC_SEQ_CST);
         svsim_mt_wake_all(mt);

         mt->tiles[0].sent_msg = false;
         if (mt->tiles[0].active_in_epoch) {
            mt->tiles[0].tlab = rt_svsim_model_tlab(m);
            svsim_mt_exec_tile_guarded(mt, &(mt->tiles[0]), t_horizon);
         }

         bool need_drain;
         if (__atomic_sub_fetch(&mt->phase1_rem, 1u, __ATOMIC_ACQ_REL) == 0u)
            need_drain = svsim_mt_phase1_release(mt, cur_seq);
         else
            need_drain = svsim_mt_phase1_wait(mt, cur_seq);

         if (need_drain)
            svsim_mt_drain_dst_outboxes(mt, 0u);

         svsim_mt_workers_wait(mt);
      }

      // Deterministic post-epoch reduction on thread 0:
      // 1. Collect per-tile stats (and drain outboxes serially for inline epochs)
      uint32_t max_serial = base_serial;
      uint32_t total_viols = 0;
      uint64_t epoch_work = 0;
      uint64_t epoch_msgs = 0;
      bool any_err = false;
      for (uint32_t src = 0; src < n_tiles; src++) {
         svsim_mt_tile_t *st = &(mt->tiles[src]);
         if (st->max_exec_now > max_exec)
            max_exec = st->max_exec_now;
         if (st->serial > max_serial)
            max_serial = st->serial;
         if (st->hit_error)
            any_err = true;
         total_viols += st->viols.count;
         mt->n_steps_coalesced += st->st_steps;
         mt->n_cross_msgs += st->st_cross_msgs;
         epoch_msgs += st->st_cross_msgs;
         if (par_ran && !mt->adapt_done)
            epoch_work += st->st_steps + st->st_lut_evals + st->st_ff_runs
               + st->st_stage_net + st->st_stage_path;
         svsim_mt_rt_flush_stats(mgr, st);

         if (!par_ran) {
            for (uint32_t dst = 0; dst < n_tiles; dst++) {
               svsim_mt_outbox_t *ob = &(st->outbox[dst]);
               if (ob->count == 0)
                  continue;
               svsim_mt_tile_t *dt = &(mt->tiles[dst]);
               for (uint32_t i = 0; i < ob->count; i++) {
                  const svsim_mt_msg_t *msg = &(ob->items[i]);
                  svsim_mt_rt_sched_local(mgr, dt, msg->q, msg->bits,
                                          msg->src_now, msg->after, msg->reject);
               }
               ob->count = 0;
            }
         }
      }
      *serial_io = max_serial + 1u;
      if (!any_err) {
         for (uint32_t t = 0; t < n_tiles; t++) {
            if (t_horizon > mt->tiles[t].safe_done_before)
               mt->tiles[t].safe_done_before = t_horizon;
         }
      }
      if (mt->stats_on && par_ran && epoch_msgs == 0)
         mt->n_zero_msg_epochs++;

      // Adaptive work-per-epoch guardrail: after warmup, sample activity and
      // demote to single-threaded svsim if parallel work cannot amortize barriers.
      if (unlikely(!mt->adapt_done && !mt->force_mt)) {
         if (mt->n_epochs > SVSIM_MT_ADAPT_WARMUP) {
            mt->adapt_epochs++;
            if (par_ran) {
               mt->adapt_par_epochs++;
               mt->adapt_par_work += epoch_work;
            }
            if (mt->n_epochs >= SVSIM_MT_ADAPT_WINDOW) {
               mt->adapt_done = true;
               if (mt->adapt_par_epochs * 10u < mt->adapt_epochs
                   || (mt->adapt_par_epochs > 0
                       && mt->adapt_par_work < mt->adapt_par_epochs * 12u)) {
                  mt->demoted = true;
               }
            }
         }
      }

      // 2. Report any deferred timing check violations in chronological order
      if (unlikely(total_viols > 0)) {
         svsim_mt_viol_sort_t *vs = xmalloc_array(total_viols,
                                                  sizeof(svsim_mt_viol_sort_t));
         uint32_t k = 0;
         for (uint32_t t = 0; t < n_tiles; t++) {
            svsim_mt_tile_t *tile = &(mt->tiles[t]);
            for (uint32_t i = 0; i < tile->viols.count; i++) {
               vs[k++] = (svsim_mt_viol_sort_t){
                  .v   = tile->viols.items[i],
                  .tid = t,
                  .seq = i,
               };
            }
            tile->viols.count = 0;
         }
         qsort(vs, total_viols, sizeof(svsim_mt_viol_sort_t), cmp_viol_sort);
         bool force_stopped = false;
         for (uint32_t i = 0; i < total_viols; i++) {
            model_svsim_mt_set_now(m, vs[i].v.now);
            svsim_mt_rt_report_viol(m, &(vs[i].v));
            if (unlikely(model_svsim_mt_force_stopped(m))) {
               max_exec = vs[i].v.now;
               force_stopped = true;
               break;
            }
         }
         free(vs);
         if (unlikely(force_stopped))
            break;
      }

      if (unlikely(any_err)) {
         model_stop(m);
         break;
      }
      if (unlikely(mt->demoted))
         break;
   }

   if (did_any) {
      model_svsim_mt_set_now(m, max_exec);
      for (uint32_t t = 0; t < n_tiles; t++) {
         if (mt->tiles[t].pubq.count > 0)
            svsim_mt_rt_flush_pubq(mgr, &(mt->tiles[t]));
      }
   }

   svsim_mt_rt_arm_earliest(mgr);
   return did_any;
}

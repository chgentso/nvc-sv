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
#include "cpustate.h"
#include "diag.h"
#include "mask.h"
#include "option.h"
#include "rt/mspace.h"
#include "thread.h"

#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <inttypes.h>

#define LINE_SIZE  32
#define LARGE_OBJECT 4096
#define LINE_WORDS (LINE_SIZE / sizeof(intptr_t))
#define MAX_HEAP   (UINT64_C(0x100000000) * LINE_SIZE)

// Per-thread lockless bump slabs: 64-line (2 KB) aligned so distinct threads
// never share a 64-bit word of headmask.
#define MSPACE_SLAB_ALIGN   (64 * LINE_SIZE)
#define MSPACE_SLAB_SIZE    (32 * 1024)
#define MSPACE_SLAB_MAX_OBJ 512

STATIC_ASSERT(OVERRUN_MARGIN % LINE_SIZE == 0);
STATIC_ASSERT(MSPACE_SLAB_SIZE % MSPACE_SLAB_ALIGN == 0);
STATIC_ASSERT(MSPACE_SLAB_MAX_OBJ < MSPACE_SLAB_ALIGN);

struct _mptr {
   void       *ptr;
   mptr_t      prev;
   mptr_t      next;
#ifdef DEBUG
   const char *name;
#endif
};

typedef struct {
   bit_mask_t        markmask;
   uint32_t         *active_words;
   uint64_t         *pending;
   uint32_t          nactive;
   struct cpu_state  cpu[MAX_THREADS];
#if ASAN_ENABLED
   void             *fake_stack[MAX_THREADS];
#endif
} gc_state_t;

typedef struct _free_list free_list_t;

#define FREE_END ((free_list_t *)1)   // Hint: no block is large enough

struct _free_list {
   free_list_t *next;
   free_list_t *prev;
   char        *ptr;
   size_t       size;
};

typedef struct {
   char *base;
   char *ptr;
   char *end;
   int   in_alloc;
} __attribute__((aligned(64))) mspace_slab_t;

struct _mspace {
   nvc_lock_t        lock;
   size_t            maxsize;
   size_t            maxlines;
   size_t            allocated;
   size_t            gc_limit;
   uint64_t          last_gc_us;
   char             *space;
   char             *faulted_hwm;
   bit_mask_t        headmask;
   mptr_t            roots;
   mptr_t            free_mptrs;
   free_list_t      *free_list;
   free_list_t      *free_tail;
   unsigned          nallocs;   // Samples the debug check of the hints
   free_list_t      *hints[LARGE_OBJECT / LINE_SIZE + 1];
   free_list_t      *slab_hint;
   uint64_t          create_us;
   mspace_handler_t  handler;
   unsigned          total_gc;
   unsigned          num_cycles;
#ifdef DEBUG
   bool              stress;
#endif
   mspace_slab_t     slabs[MAX_THREADS];
};

static intptr_t *stack_limit[MAX_THREADS];

static void mspace_gc_locked(mspace_t *m);
#ifdef DEBUG
static void mspace_gc(mspace_t *m);
#endif
static bool is_mspace_ptr(mspace_t *m, char *p);

mspace_t *mspace_new(size_t size, const mspace_handler_t *h)
{
   mspace_t *m = xcalloc_aligned(_Alignof(mspace_t), sizeof(mspace_t));
   assert_type_aligned(m);
   const size_t min_size = OVERRUN_MARGIN + MSPACE_SLAB_ALIGN;
   m->maxsize  = ALIGN_UP(MAX(size, min_size), LINE_SIZE);
   m->maxlines = (m->maxsize - OVERRUN_MARGIN) / LINE_SIZE;
   m->gc_limit = MIN(m->maxsize, 16 * 1024 * 1024);

   if (m->maxsize > MAX_HEAP)
      fatal("the maximum supported heap size is %"PRIu64"g",
            MAX_HEAP / 1024 / 1024 / 1024);

   DEBUG_ONLY(m->stress = opt_get_int(OPT_GC_STRESS));

   // Align the heap base to MSPACE_SLAB_ALIGN so thread-local slabs stay
   // 64-line aligned relative to m->space and never share headmask words.
   m->space = map_huge_pages(MSPACE_SLAB_ALIGN, m->maxsize);
   m->faulted_hwm = m->space;

   ASAN_POISON(m->space, m->maxsize);

   mask_init(&(m->headmask), m->maxlines);
   mask_setall(&(m->headmask));

   free_list_t *f = xmalloc(sizeof(free_list_t));
   f->next = NULL;
   f->prev = NULL;
   f->ptr  = m->space;
   f->size = m->maxsize - OVERRUN_MARGIN;

   m->free_list = m->free_tail = f;

   if (h != NULL)
      m->handler = *h;

   m->create_us = get_timestamp_us();
   return m;
}

void mspace_destroy(mspace_t *m)
{
#ifdef DEBUG
   if (m->roots != NULL) {
      LOCAL_TEXT_BUF tb = tb_new();
      int n = 0;
      for (mptr_t p = m->roots; p; p = p->next)
         tb_printf(tb, "%s%s", n++ > 0 ? ", " : "", p->name);
      fatal_trace("destroying mspace with %d live mptrs: %s", n, tb_get(tb));
   }
#endif

   if (opt_get_verbose(OPT_GC_VERBOSE, NULL) && m->num_cycles > 0) {
      const uint64_t destroy_us = get_timestamp_us();
      const double gc_frac = m->total_gc / (double)(destroy_us - m->create_us);
      debugf("GC: %d collection cycles; %d us total; %.1f%% of overall "
             "run time", m->num_cycles, m->total_gc, gc_frac * 100.0);
   }

   for (free_list_t *it = m->free_list, *tmp; it; it = tmp) {
      tmp = it->next;
      free(it);
   }

   for (mptr_t p = m->free_mptrs, tmp; p; p = tmp) {
      tmp = p->next;
      free(p);
   }

   mask_free(&(m->headmask));
   nvc_munmap(m->space, m->maxsize);
   xfree_aligned(m);
}

void mspace_stack_limit(void *limit)
{
   atomic_store(&(stack_limit[thread_id()]), limit);
}

void *mspace_get_stack_limit(void)
{
   return atomic_load(&(stack_limit[thread_id()]));
}

#define MAX_PARKED 256

static struct {
   const intptr_t *lo;
   const intptr_t *hi;
} parked[MAX_PARKED];

void mspace_park_range(const void *lo, const void *hi)
{
   for (int i = 0; i < MAX_PARKED; i++) {
      if (atomic_cas(&(parked[i].lo), NULL, lo)) {
         atomic_store(&(parked[i].hi), hi);
         return;
      }
   }

   fatal_trace("too many suspended foreign calls");
}

void mspace_unpark_range(const void *lo)
{
   for (int i = 0; i < MAX_PARKED; i++) {
      if (atomic_load(&(parked[i].lo)) == lo) {
         atomic_store(&(parked[i].hi), NULL);
         atomic_store(&(parked[i].lo), NULL);
         return;
      }
   }
}

#ifndef NDEBUG
static free_list_t *mspace_naive_fit(mspace_t *m, size_t asize)
{
   // Reference implementation of the search without hints: the first block
   // that fits for a small object and the last for a large one

   free_list_t *last = NULL;
   for (free_list_t *it = m->free_list; it; it = it->next) {
      if (it->size >= asize) {
         if (asize < LARGE_OBJECT)
            return it;
         last = it;
      }
   }

   return last;
}
#endif

bool mspace_check_free_list(mspace_t *m)
{
   // Consistency of the free list and hints for the tests; the lock must
   // be held or the space quiescent

   SCOPED_LOCK(m->lock);

   free_list_t *prev = NULL;
   for (free_list_t *it = m->free_list; it; prev = it, it = it->next) {
      if (it->prev != prev || it->size == 0 || it->size % LINE_SIZE != 0)
         return false;
      else if ((uintptr_t)it->ptr % LINE_SIZE != 0)
         return false;
      else if (it->ptr < m->space || it->ptr + it->size > m->space + m->maxsize)
         return false;
      else if (prev != NULL && prev->ptr + prev->size > it->ptr)
         return false;   // Not in address order or overlapping
   }

   if (m->free_tail != prev)
      return false;

   // Every block before a hint is too small for its size
   for (int n = 1; n < ARRAY_LEN(m->hints); n++) {
      free_list_t *hint = m->hints[n];
      if (hint == NULL)
         continue;

      for (free_list_t *it = m->free_list; it != hint && it != NULL;
           it = it->next) {
         if (it->size >= n * LINE_SIZE)
            return false;
      }

      if (hint != FREE_END) {
         bool found = false;
         for (free_list_t *it = m->free_list; it; it = it->next)
            found |= (it == hint);
         if (!found)
            return false;
      }
   }

   if (m->slab_hint != NULL && m->slab_hint != FREE_END) {
      bool found = false;
      for (free_list_t *it = m->free_list; it; it = it->next)
         found |= (it == m->slab_hint);
      if (!found)
         return false;
   }

   return true;
}

static inline void mspace_clear_slab_tail(mspace_t *m, char *base,
                                          size_t nlines)
{
   assert(m->headmask.size > 64);
   assert(nlines >= 2 && nlines <= 64);

   const size_t start = (size_t)(base - m->space) / LINE_SIZE + 1;
   const size_t count = nlines - 1;
   const size_t w0 = start >> 6;
   const unsigned b0 = (unsigned)(start & 63u);

   if (likely(b0 + count <= 64u)) {
      const uint64_t mask = ((UINT64_C(1) << count) - 1u) << b0;
      m->headmask.ptr[w0] &= ~mask;
   }
   else {
      const unsigned lo = 64u - b0;
      m->headmask.ptr[w0] &= ~(((UINT64_C(1) << lo) - 1u) << b0);
      m->headmask.ptr[w0 + 1] &= ~((UINT64_C(1) << (count - lo)) - 1u);
   }
}

static void mspace_touch_pages(mspace_t *m, char *base, size_t len)
{
#if !ASAN_ENABLED
   // Make sure the first fault to each page is a write to allocate THP on Linux
   char *end = base + len;
   if (end > m->faulted_hwm) {
      char *p = (base > m->faulted_hwm) ? base : m->faulted_hwm;
      p = (char *)((uintptr_t)p & ~(uintptr_t)4095);
      if (p < base)
         p = base;
      for (; p < end; p += 4096)
         *(volatile char *)p = 0;
      m->faulted_hwm = end;
   }
#else
   (void)m;
   (void)base;
   (void)len;
#endif
}

static void *mspace_try_refill_slab(mspace_t *m, mspace_slab_t *slab,
                                    size_t size, size_t nlines, size_t asize,
                                    bool soft)
{
   // Never let per-thread slabs reserve more than half the heap so
   // concurrent non-slab allocations always have headroom on many-core hosts.
   const size_t half = m->maxsize / 2;
   if (m->allocated + MSPACE_SLAB_ALIGN > half)
      return NULL;

   size_t want = MSPACE_SLAB_SIZE;
   const size_t per_thread_cap = (m->maxsize / 128) & ~(size_t)(MSPACE_SLAB_ALIGN - 1);
   if (per_thread_cap < want)
      want = MAX((size_t)MSPACE_SLAB_ALIGN, per_thread_cap);

   const size_t headroom = half - m->allocated;
   if (headroom < want)
      want = headroom & ~(size_t)(MSPACE_SLAB_ALIGN - 1);

   if (soft && m->gc_limit < m->maxsize) {
      if (m->allocated >= m->gc_limit)
         return NULL;
      const size_t avail = m->gc_limit - m->allocated;
      if (avail < want)
         want = avail & ~(size_t)(MSPACE_SLAB_ALIGN - 1);
   }

   if (want < MSPACE_SLAB_ALIGN || want < asize)
      return NULL;

   if (m->slab_hint == FREE_END)
      return NULL;

   free_list_t *f = NULL;
   char *aligned = NULL;
   size_t take = 0;
   free_list_t *it = m->slab_hint == NULL ? m->free_list : m->slab_hint;
   for (; it != NULL && it != FREE_END; it = it->next) {
      if (it->size < MSPACE_SLAB_ALIGN)
         continue;
      char *a = (char *)ALIGN_UP((uintptr_t)it->ptr, MSPACE_SLAB_ALIGN);
      char *end = it->ptr + it->size;
      if (a >= end)
         continue;
      const size_t rem = (size_t)(end - a) & ~(size_t)(MSPACE_SLAB_ALIGN - 1);
      if (rem >= MSPACE_SLAB_ALIGN && rem >= asize) {
         f = it;
         aligned = a;
         take = MIN(want, rem);
         break;
      }
   }

   if (f == NULL) {
      m->slab_hint = FREE_END;
      return NULL;
   }

   char *orig_end = f->ptr + f->size;
   const size_t prefix = (size_t)(aligned - f->ptr);
   const size_t suffix = (size_t)(orig_end - (aligned + take));

   if (prefix == 0 && suffix == 0) {
      free_list_t *next_hint = f->next != NULL ? f->next : FREE_END;
      for (int i = 0; i < ARRAY_LEN(m->hints); i++) {
         if (m->hints[i] == f)
            m->hints[i] = next_hint;
      }
      m->slab_hint = next_hint;
      if (f->prev != NULL)
         f->prev->next = f->next;
      else
         m->free_list = f->next;

      if (f->next != NULL)
         f->next->prev = f->prev;
      else
         m->free_tail = f->prev;

      free(f);
   }
   else if (prefix == 0) {
      f->ptr += take;
      f->size -= take;
      free_list_t *next_hint = f->next != NULL ? f->next : FREE_END;
      for (int i = 1; i < ARRAY_LEN(m->hints); i++) {
         if (m->hints[i] == f && f->size < (size_t)i * LINE_SIZE)
            m->hints[i] = next_hint;
      }
      m->slab_hint = f->size >= MSPACE_SLAB_ALIGN ? f : next_hint;
   }
   else if (suffix == 0) {
      f->size = prefix;
      free_list_t *next_hint = f->next != NULL ? f->next : FREE_END;
      for (int i = 1; i < ARRAY_LEN(m->hints); i++) {
         if (m->hints[i] == f && f->size < (size_t)i * LINE_SIZE)
            m->hints[i] = next_hint;
      }
      m->slab_hint = next_hint;
   }
   else {
      free_list_t *rem_node = xmalloc(sizeof(free_list_t));
      rem_node->ptr  = aligned + take;
      rem_node->size = suffix;
      rem_node->prev = f;
      rem_node->next = f->next;
      if (f->next != NULL)
         f->next->prev = rem_node;
      else
         m->free_tail = rem_node;
      f->next = rem_node;
      f->size = prefix;
      for (int i = 1; i < ARRAY_LEN(m->hints); i++) {
         if (m->hints[i] == f && f->size < (size_t)i * LINE_SIZE)
            m->hints[i] = rem_node;
      }
      m->slab_hint = suffix >= MSPACE_SLAB_ALIGN
         ? rem_node
         : (rem_node->next != NULL ? rem_node->next : FREE_END);
   }

   mspace_touch_pages(m, aligned, take);

   m->allocated += take;
   if (!soft && m->allocated > m->gc_limit)
      m->gc_limit = MIN(m->maxsize, MAX(m->gc_limit * 2, m->allocated * 2));

#if ASAN_ENABLED
   // Leave an OVERRUN_MARGIN guard line at both ends of each slab under ASan
   // so ASAN_UNPOISON(obj, size + OVERRUN_MARGIN - 1) on an adjacent object
   // before `aligned` or on the last object in this slab never races on
   // shadow bytes across slab boundaries.
   char *obj = aligned + OVERRUN_MARGIN;
   assert(obj + asize + OVERRUN_MARGIN <= aligned + take);
#else
   char *obj = aligned;
#endif

   relaxed_store(&(slab->base), aligned);
   relaxed_store(&(slab->ptr), obj + asize);
   relaxed_store(&(slab->end), aligned + take);

   if (nlines > 1)
      mspace_clear_slab_tail(m, obj, nlines);

   ASAN_UNPOISON(obj, size + OVERRUN_MARGIN - 1);
#if ASAN_ENABLED
   *(volatile char *)obj = 0;
#endif

   return obj;
}

static void *mspace_try_alloc_locked(mspace_t *m, size_t size, bool soft)
{
   if (unlikely(size > m->maxsize - OVERRUN_MARGIN))
      return NULL;

   // Add one to size before rounding up to LINE_SIZE to allow a valid
   // pointer to point at one element past the end of an array
   const size_t nlines = (size + LINE_SIZE) / LINE_SIZE;
   const size_t asize = nlines * LINE_SIZE;

   if (size < MSPACE_SLAB_MAX_OBJ && m->maxsize >= 2 * MSPACE_SLAB_SIZE) {
      mspace_slab_t *slab = &(m->slabs[thread_id()]);
      void *p = mspace_try_refill_slab(m, slab, size, nlines, asize, soft);
      if (p != NULL)
         return p;
   }

   // Trigger collection at the adaptive soft threshold before growing RSS
   // into the full virtual reservation.
   if (soft && m->gc_limit < m->maxsize && m->allocated + asize > m->gc_limit)
      return NULL;

   // Large objects are carved from the end of the last free block that
   // fits so they do not fragment the space between small long-lived
   // objects, otherwise a growing array can never reuse the holes left
   // by its own previous incarnations
   // The list is in address order so the last block that fits is found
   // by searching backwards from the tail, which is quick when the end of
   // the space is free
   // Blocks only shrink between collections so every block before the
   // hint for this size is too small and need not be searched again
   free_list_t *f = NULL;
   if (asize < LARGE_OBJECT) {
      free_list_t **hint = &(m->hints[nlines]);
      free_list_t *it = *hint == NULL ? m->free_list : *hint;
      for (; it != NULL && it != FREE_END; it = it->next) {
         assert(it->size % LINE_SIZE == 0);
         if (it->size >= asize) {
            f = it;
            break;
         }
      }

      *hint = f != NULL ? f : FREE_END;
   }
   else {
      for (free_list_t *it = m->free_tail; it; it = it->prev) {
         assert(it->size % LINE_SIZE == 0);
         if (it->size >= asize) {
            f = it;
            break;
         }
      }
   }

   // Blocks never grow or merge outside a collection, which rebuilds the
   // list and clears the hints, so the hints cannot skip a fit
   assert((m->nallocs++ % 64) != 0 || f == mspace_naive_fit(m, asize));

   if (f != NULL) {
      const bool from_end = asize >= LARGE_OBJECT && f->size > asize;
      char *base = from_end ? f->ptr + f->size - asize : f->ptr;
      assert((uintptr_t)base % LINE_SIZE == 0);
      assert(base >= m->space);
      assert(base < m->space + m->maxsize);

      ASAN_UNPOISON(base, size + OVERRUN_MARGIN - 1);

      const ptrdiff_t line = (base - m->space) / LINE_SIZE;
      mask_set(&(m->headmask), line);
      if (nlines > 1)
         mask_clear_range(&(m->headmask), line + 1, nlines - 1);

      if (f->size == asize) {
         free_list_t *next_hint = f->next != NULL ? f->next : FREE_END;
         for (int i = 0; i < ARRAY_LEN(m->hints); i++) {
            if (m->hints[i] == f)
               m->hints[i] = next_hint;
         }
         if (m->slab_hint == f)
            m->slab_hint = next_hint;

         if (f->prev != NULL)
            f->prev->next = f->next;
         else
            m->free_list = f->next;

         if (f->next != NULL)
            f->next->prev = f->prev;
         else
            m->free_tail = f->prev;

         free(f);
      }
      else {
         f->size -= asize;
         if (!from_end)
            f->ptr += asize;
      }

      // Make sure the first fault to the page is a write to
      // allocate THP on Linux
      *(volatile char *)base = 0;

      m->allocated += asize;
      if (!soft && m->allocated > m->gc_limit)
         m->gc_limit = MIN(m->maxsize, MAX(m->gc_limit * 2, m->allocated * 2));

      return base;
   }

   return NULL;
}

void *mspace_alloc(mspace_t *m, size_t size)
{
   if (unlikely(size == 0))
      return NULL;

#ifdef DEBUG
   if (stack_limit[thread_id()] == NULL)
      fatal_trace("cannot allocate without setting stack limit");
   else if (m->stress)
      mspace_gc(m);
#endif

   if (likely(size < MSPACE_SLAB_MAX_OBJ)) {
      const size_t nlines = (size + LINE_SIZE) / LINE_SIZE;
      const size_t asize  = nlines * LINE_SIZE;
      mspace_slab_t *slab = &(m->slabs[thread_id()]);

      // Publish in_alloc before reading slab->ptr/end so stop_world() in
      // mspace_gc() never clears an in-flight slab out from under us.
      relaxed_store(&(slab->in_alloc), 1);
#if defined __x86_64__ || defined __i386__
      __atomic_signal_fence(__ATOMIC_SEQ_CST);
#else
      __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif

      char *base = relaxed_load(&(slab->ptr));
      char *end  = relaxed_load(&(slab->end));
#if ASAN_ENABLED
      const size_t need = asize + OVERRUN_MARGIN;
#else
      const size_t need = asize;
#endif
      if (likely(base < end && (size_t)(end - base) >= need)) {
         relaxed_store(&(slab->ptr), base + asize);
         if (unlikely(nlines > 1))
            mspace_clear_slab_tail(m, base, nlines);
         ASAN_UNPOISON(base, size + OVERRUN_MARGIN - 1);
#if ASAN_ENABLED
         *(volatile char *)base = 0;
#endif
#if defined __x86_64__ || defined __i386__
         __atomic_signal_fence(__ATOMIC_SEQ_CST);
#else
         __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
         store_release(&(slab->in_alloc), 0);
         return base;
      }

#if defined __x86_64__ || defined __i386__
      __atomic_signal_fence(__ATOMIC_SEQ_CST);
#else
      __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
      store_release(&(slab->in_alloc), 0);
   }

   {
      // Hold m->lock across GC and the hard retry so concurrent threads
      // resuming after start_world() cannot starve the caller into a
      // spurious OOM or trigger redundant back-to-back collections.
      SCOPED_LOCK(m->lock);

      void *ptr = mspace_try_alloc_locked(m, size, true);
      if (ptr != NULL)
         return ptr;

      mspace_gc_locked(m);

      ptr = mspace_try_alloc_locked(m, size, false);
      if (ptr != NULL)
         return ptr;
   }

   if (m->handler.oom != NULL) {
      (*m->handler.oom)(m, size, m->handler.context);
      return NULL;
   }
   else
      fatal_trace("out of memory attempting to allocate %zu byte object", size);
}

void *mspace_alloc_array(mspace_t *m, int nelems, size_t size)
{
   if (unlikely(nelems < 0))
      fatal_trace("negative array length %d", nelems);

   size_t total;
   if (unlikely(__builtin_mul_overflow((size_t)nelems, size, &total)))
      fatal_trace("array allocation overflow (%d * %zu)", nelems, size);

   return mspace_alloc(m, total);
}

void *mspace_alloc_flex(mspace_t *m, size_t fixed, int nelems, size_t size)
{
   if (unlikely(nelems < 0))
      fatal_trace("negative flex array length %d", nelems);

   size_t tail, total;
   if (unlikely(__builtin_mul_overflow((size_t)nelems, size, &tail)
                || __builtin_add_overflow(fixed, tail, &total)))
      fatal_trace("flex allocation overflow (%zu + %d * %zu)",
                  fixed, nelems, size);

   return mspace_alloc(m, total);
}

mptr_t mptr_new(mspace_t *m, const char *name)
{
   SCOPED_LOCK(m->lock);

   mptr_t ptr;
   if (m->free_mptrs != NULL) {
      ptr = m->free_mptrs;
      m->free_mptrs = ptr->next;
   }
   else
      ptr = xmalloc(sizeof(struct _mptr));

   if (m->roots != NULL) {
      assert(m->roots->prev == NULL);
      m->roots->prev = ptr;
   }

   ptr->ptr = NULL;
   ptr->next = m->roots;
   ptr->prev = NULL;
   DEBUG_ONLY(ptr->name = name);

   return (m->roots = ptr);
}

void mptr_free(mspace_t *m, mptr_t *ptr)
{
   if (*ptr == MPTR_INVALID)
      return;

   SCOPED_LOCK(m->lock);

   if ((*ptr)->next != NULL)
      (*ptr)->next->prev = (*ptr)->prev;

   if ((*ptr)->prev != NULL)
      (*ptr)->prev->next = (*ptr)->next;
   else {
      assert(m->roots == *ptr);
      m->roots = (*ptr)->next;
   }

   (*ptr)->prev = NULL;
   (*ptr)->ptr  = NULL;
   DEBUG_ONLY((*ptr)->name = NULL);

   (*ptr)->next = m->free_mptrs;
   m->free_mptrs = *ptr;

   *ptr = NULL;
}

void **mptr_get(mptr_t ptr)
{
   assert(ptr != MPTR_INVALID);
   return &(ptr->ptr);
}

__attribute__((always_inline))
static inline bool is_mspace_ptr(mspace_t *m, char *p)
{
   return p >= m->space && p < m->space + m->maxsize - OVERRUN_MARGIN;
}

static void mspace_mark_root(mspace_t *m, intptr_t p, gc_state_t *state)
{
   if (is_mspace_ptr(m, (char *)p)) {
      ptrdiff_t line = ((char *)p - m->space) / LINE_SIZE;
      assert(line < UINT32_MAX);   // Enforced by MAX_HEAP

      // Scan backwards to the start of the object
      line = mask_scan_backwards(&(m->headmask), line);
      assert(line != -1);

      if (!mask_test_and_set(&(state->markmask), line)) {
         const uint32_t word = line / 64;
         if (state->pending[word] == 0)
            state->active_words[state->nactive++] = word;

         state->pending[word] |= UINT64_C(1) << (line % 64);
      }
   }
}

static void mspace_suspend_cb(int thread_id, struct cpu_state *cpu, void *arg)
{
   gc_state_t *state = arg;
   assert(thread_id < MAX_THREADS);
   state->cpu[thread_id] = *cpu;
#if ASAN_ENABLED
   state->fake_stack[thread_id] = __asan_get_current_fake_stack();
#endif
}

__attribute__((no_sanitize_address, noinline))
static void mspace_gc_locked(mspace_t *m)
{
   const uint64_t start_ticks = get_timestamp_us();

#ifdef DEBUG
   if (stack_limit[thread_id()] == NULL)
      fatal_trace("GC requested without setting stack limit");
#endif

#if defined __SANITIZE_THREAD__ && !defined __APPLE__
   return;   // Cannot reliably suspend threads with tsan
#endif

   gc_state_t state = {};
   mask_init(&(state.markmask), m->maxlines);

   const int npending = (m->maxlines + 63) / 64;
   state.pending = xcalloc_array(npending, sizeof(uint64_t));
   state.active_words = xmalloc_array(npending, sizeof(uint32_t));

   stop_world(mspace_suspend_cb, &state);

   // Any thread suspended mid-fast-path keeps its 64-line-aligned slab
   // pinned live across this cycle so sweep never touches its memory or
   // headmask words after start_world().
   bool pinned_slab[MAX_THREADS] = {};
   for (int i = 0; i < MAX_THREADS; i++) {
      if (load_acquire(&(m->slabs[i].in_alloc)) != 0
          && m->slabs[i].end != NULL)
         pinned_slab[i] = true;
      else {
         m->slabs[i].base = NULL;
         m->slabs[i].ptr  = NULL;
         m->slabs[i].end  = NULL;
      }
   }

   // Be very careful not to call library functions that could take
   // locks such as malloc between here and the start_world call below

   for (int i = 0; i < MAX_THREADS; i++) {
      if (get_thread(i) == NULL)
         continue;

      intptr_t *limit = atomic_load(&(stack_limit[i]));
      if (limit == NULL)
         continue;

      for (int j = 0; j < MAX_CPU_REGS; j++)
         mspace_mark_root(m, state.cpu[i].regs[j], &state);

      intptr_t *stack_top = (intptr_t *)state.cpu[i].sp;
      assert(stack_top <= limit);   // Stack must grow down
#if defined __x86_64__ && !defined __MINGW32__
      // SysV x86-64 ABI defines a 128-byte red zone below RSP that leaf
      // functions may use for temporaries without adjusting RSP.
      stack_top -= 128 / sizeof(intptr_t);
#endif

      for (intptr_t *p = stack_top; p < limit; p++) {
         mspace_mark_root(m, *p, &state);

#if ASAN_ENABLED
         // Address sanitiser relocates possibly-escaping stack
         // allocations to a "fake stack" on the heap which we also need
         // to scan to find roots
         if (state.fake_stack[i] != NULL) {
            void *beg, *end;
            if (__asan_addr_is_in_fake_stack(state.fake_stack[i], (void *)*p,
                                             &beg, &end)) {
               for (intptr_t *p2 = beg; p2 < (intptr_t *)end; p2++)
                  mspace_mark_root(m, *p2, &state);
            }
         }
#endif
      }
   }

   for (int i = 0; i < MAX_PARKED; i++) {
      const intptr_t *lo = atomic_load(&(parked[i].lo));
      const intptr_t *hi = atomic_load(&(parked[i].hi));
      if (lo == NULL || hi == NULL)
         continue;

      for (const intptr_t *p = lo; p < hi; p++)
         mspace_mark_root(m, *p, &state);
   }

   for (mptr_t p = m->roots; p; p = p->next)
      mspace_mark_root(m, (intptr_t)p->ptr, &state);

   if (m->handler.mark != NULL)
      (*m->handler.mark)(m, &state, m->handler.context);

   while (state.nactive > 0) {
      const uint32_t word = state.active_words[state.nactive - 1];
      const int bit = __builtin_ctzll(state.pending[word]);

      state.pending[word] &= ~(UINT64_C(1) << bit);
      if (state.pending[word] == 0)
         state.nactive--;

      const uint32_t line = word * 64 + bit;

      size_t objlen = 1;
      if (line + 1 < m->maxlines)
         objlen += mask_count_clear(&(m->headmask), line + 1);

      mask_set_range(&(state.markmask), line, objlen);

      for (size_t i = 0; i < objlen; i++) {
         const ptrdiff_t off = (uintptr_t)(line + i) * LINE_SIZE;
         intptr_t *words = (intptr_t *)(m->space + off);
         for (int j = 0; j < LINE_WORDS; j++)
            mspace_mark_root(m, words[j], &state);
      }
   }

   for (int i = 0; i < MAX_THREADS; i++) {
      if (pinned_slab[i]) {
         const size_t first = (size_t)(m->slabs[i].base - m->space) / LINE_SIZE;
         const size_t count = (size_t)(m->slabs[i].end - m->slabs[i].base) / LINE_SIZE;
         mask_set_range(&(state.markmask), first, count);
      }
   }

   start_world();

   for (free_list_t *it = m->free_list, *tmp; it; it = tmp) {
      tmp = it->next;
      free(it);
   }
   m->free_list = m->free_tail = NULL;
   memset(m->hints, '\0', sizeof(m->hints));
   m->slab_hint = NULL;

   int freefrags = 0;
   size_t freelines = 0;
   free_list_t **tail = &(m->free_list);
   for (size_t line = 0; line < m->maxlines;) {
      const size_t clear = mask_count_clear(&(state.markmask), line);
      if (clear == 0)
         line++;
      else {
         free_list_t *f = xmalloc(sizeof(free_list_t));
         f->next = NULL;
         f->prev = m->free_tail;
         f->ptr  = m->space + line * LINE_SIZE;
         f->size = clear * LINE_SIZE;

         ASAN_POISON(f->ptr, f->size);

         *tail = f;
         tail = &(f->next);
         m->free_tail = f;

         mask_set_range(&(m->headmask), line, clear);

         freefrags++;
         freelines += clear;

         line += clear;
      }
   }

   const uint64_t now_us = get_timestamp_us();
   const uint64_t gc_us = now_us - start_ticks;
   const size_t live = (m->maxlines - freelines) * LINE_SIZE;
   m->allocated = live;
   if (live > m->gc_limit / 2)
      m->gc_limit = MIN(m->maxsize, MAX(m->gc_limit * 2, live * 2));
   else if (m->last_gc_us != 0 && now_us - m->last_gc_us < 100000
            && (gc_us * 20 > now_us - m->last_gc_us
                || now_us - m->last_gc_us < 25000)
            && m->gc_limit < 256 * 1024 * 1024)
      m->gc_limit = MIN(m->maxsize,
                        MIN((size_t)256 * 1024 * 1024, m->gc_limit * 2));
   m->last_gc_us = now_us;

   if (opt_get_verbose(OPT_GC_VERBOSE, NULL)) {
      const int ticks = get_timestamp_us() - start_ticks;
      const double frag = freelines > 0
         ? ((double)(freefrags - 1) / (double)freelines) * 100.0
         : 0.0;
      debugf("GC: allocated %zd/%zu; fragmentation %.2g%% [%d us]",
             mask_popcount(&(state.markmask)) * LINE_SIZE, m->maxsize,
             frag, ticks);

      m->total_gc += ticks;
      m->num_cycles++;
   }

   mask_free(&(state.markmask));
   free(state.active_words);
   free(state.pending);
}

#ifdef DEBUG
static void mspace_gc(mspace_t *m)
{
   SCOPED_LOCK(m->lock);
   mspace_gc_locked(m);
}
#endif

void mspace_user_mark(mspace_t *m, void *cookie, const void *ptr, size_t size)
{
   assert((uintptr_t)ptr % sizeof(void *) == 0);
   assert(size % sizeof(void *) == 0);

   for (const void *p = ptr; p < ptr + size; p += sizeof(intptr_t))
      mspace_mark_root(m, *(intptr_t *)p, cookie);
}

void *mspace_find(mspace_t *m, void *ptr, size_t *size)
{
   if (!is_mspace_ptr(m, ptr)) {
      *size = 0;
      return NULL;
   }

   ptrdiff_t line = ((char *)ptr - m->space) / LINE_SIZE;

   SCOPED_LOCK(m->lock);

   // Scan backwards to the start of the object
   line = mask_scan_backwards(&(m->headmask), line);
   assert(line != -1);

   size_t objlen = 1;
   if (line + 1 < m->maxlines)
      objlen += mask_count_clear(&(m->headmask), line + 1);

   *size = objlen * LINE_SIZE;
   return m->space + line * LINE_SIZE;
}

void *mspace_find_live(mspace_t *m, void *ptr, size_t *size)
{
   // Like mspace_find but also checks that the block has been allocated
   // and not freed by a collection, for a pointer of unknown origin.  The
   // block memory is not read so this is safe for a stale pointer.

   void *start = mspace_find(m, ptr, size);
   if (start == NULL)
      return NULL;

   SCOPED_LOCK(m->lock);

   for (free_list_t *it = m->free_list; it != NULL; it = it->next) {
      if ((char *)start >= it->ptr && (char *)start < it->ptr + it->size) {
         *size = 0;
         return NULL;
      }
   }

   for (int i = 0; i < MAX_THREADS; i++) {
      char *sptr = relaxed_load(&(m->slabs[i].ptr));
      char *send = relaxed_load(&(m->slabs[i].end));
      if ((char *)start >= sptr && (char *)start < send) {
         *size = 0;
         return NULL;
      }
   }

   return start;
}

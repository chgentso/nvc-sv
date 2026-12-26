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
#include "array.h"
#include "hash.h"
#include "jit/jit-exits.h"
#include "rt/model.h"
#include "rt/sparse.h"
#include "rt/structs.h"
#include "thread.h"
#include "vlog/vlog-node.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
   rt_scope_t *scope;
   object_t   *where;
} sparse_key_t;

struct _sv_sparse {
   uint64_t          id;
   int64_t           count;
   uint64_t          num_pages;
   uint32_t          cell_bytes;
   uint32_t          width;
   uint32_t          nwords;
   uint32_t          words_per_cell;
   sv_sparse_kind_t  kind;
   bool              use_flat;
   bool              default_is_zero;

   void             *default_cell;
   uint64_t         *default_words;
   void             *sink_cell;
   uint64_t         *sink_words;

   void            **flat_dir;
   ihash_t          *hash_dir;

   nvc_lock_t        lock;
   void            **alloc_pages;
   uint64_t          n_alloc_pages;
   uint64_t          cap_alloc_pages;

   sparse_key_t      key;
   sv_sparse_t      *scope_next;
};

struct _rt_sparse_mgr {
   nvc_lock_t       lock;
   A(sv_sparse_t *) arrays;
   ghash_t         *by_key;
};

typedef struct {
   uint64_t id;
   int64_t  page_idx;
   void    *page;
} sparse_mru_t;

#define SPARSE_MRU_SIZE 64u
#define SPARSE_MRU_MASK (SPARSE_MRU_SIZE - 1u)

static uint64_t next_sparse_id = 1;
static __thread sparse_mru_t tls_mru[SPARSE_MRU_SIZE];
static __thread uint64_t tls_sink[8];

static uint32_t sparse_key_hash(const void *p)
{
   const sparse_key_t *k = p;
   uint64_t h = (uintptr_t)k->scope * UINT64_C(0x9e3779b97f4a7c15)
      ^ (uintptr_t)k->where;
   h = (h ^ (h >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
   h = (h ^ (h >> 27)) * UINT64_C(0x94d049bb133111eb);
   return (uint32_t)(h ^ (h >> 31));
}

static bool sparse_key_cmp(const void *a, const void *b)
{
   const sparse_key_t *ka = a;
   const sparse_key_t *kb = b;
   return ka->scope == kb->scope && ka->where == kb->where;
}

static rt_sparse_mgr_t *sparse_mgr_get_or_create(rt_model_t *m)
{
   rt_sparse_mgr_t **slot = rt_sparse_model_ref(m);
   rt_sparse_mgr_t *mgr = load_acquire(slot);
   if (likely(mgr != NULL))
      return mgr;

   rt_sparse_mgr_t *fresh = xcalloc(sizeof(rt_sparse_mgr_t));
   fresh->by_key = ghash_new(16, sparse_key_hash, sparse_key_cmp);

   if (atomic_cas(slot, NULL, fresh))
      return fresh;

   ghash_free(fresh->by_key);
   free(fresh);
   return load_acquire(slot);
}

static inline bool sparse_is_wide(sv_sparse_kind_t kind)
{
   return kind == SV_SPARSE_WIDE2 || kind == SV_SPARSE_WIDE4;
}

static void init_default_cell(sv_sparse_t *s, const void *default_cell)
{
   s->default_cell = xcalloc(s->cell_bytes);

   if (sparse_is_wide(s->kind)) {
      const bool four = (s->kind == SV_SPARSE_WIDE4);
      const uint32_t nwords = (s->width + 63u) / 64u;
      const uint32_t nplanes = four ? 2u : 1u;
      s->nwords = nwords;
      s->words_per_cell = nplanes * nwords;
      s->default_words = xcalloc_array(s->words_per_cell, sizeof(uint64_t));

      if (default_cell != NULL) {
         const uint64_t *const *ptrs = default_cell;
         if (ptrs[0] != NULL)
            memcpy(s->default_words, ptrs[0], (size_t)nwords * sizeof(uint64_t));
         if (four && ptrs[1] != NULL)
            memcpy(s->default_words + nwords, ptrs[1],
                   (size_t)nwords * sizeof(uint64_t));
      }
      else if (four) {
         uint64_t *abits = s->default_words;
         uint64_t *bbits = s->default_words + nwords;
         for (uint32_t i = 0; i < nwords; i++) {
            const uint32_t rem = s->width - i * 64u;
            const uint64_t mask = rem >= 64u
               ? ~UINT64_C(0)
               : (~UINT64_C(0) >> (64u - rem));
            abits[i] = mask;
            bbits[i] = mask;
         }
      }

      uint64_t **dptrs = s->default_cell;
      dptrs[0] = s->default_words;
      if (four)
         dptrs[1] = s->default_words + nwords;

      bool all_zero = true;
      for (uint32_t i = 0; i < s->words_per_cell; i++) {
         if (s->default_words[i] != 0) {
            all_zero = false;
            break;
         }
      }
      s->default_is_zero = all_zero;
      return;
   }

   if (default_cell != NULL)
      memcpy(s->default_cell, default_cell, s->cell_bytes);
   else {
      switch (s->kind) {
      case SV_SPARSE_VEC2:
      case SV_SPARSE_REAL:
         // Zero bits: 0 for 2-state integral, +0.0 for IEEE-754 real
         break;

      case SV_SPARSE_VEC4:
         {
            assert(s->cell_bytes >= 2 * sizeof(uint64_t));
            // 4-state 'x': abits=1, bbits=1, masked to lower width bits
            uint64_t mask = 0;
            if (s->width >= 64)
               mask = ~UINT64_C(0);
            else if (s->width > 0)
               mask = ~UINT64_C(0) >> (64 - s->width);

            const uint64_t words[2] = { mask, mask };
            memcpy(s->default_cell, words, sizeof(words));
         }
         break;

      default:
         fatal_trace("invalid sparse array kind %u", (unsigned)s->kind);
      }
   }

   bool all_zero = true;
   const uint8_t *p = s->default_cell;
   for (uint32_t i = 0; i < s->cell_bytes; i++) {
      if (p[i] != 0) {
         all_zero = false;
         break;
      }
   }
   s->default_is_zero = all_zero;
}

static size_t sparse_page_bytes(const sv_sparse_t *s)
{
   size_t bytes = (size_t)SV_SPARSE_PAGE_SIZE * s->cell_bytes;
   if (sparse_is_wide(s->kind))
      bytes += (size_t)SV_SPARSE_PAGE_SIZE * s->words_per_cell
         * sizeof(uint64_t);
   return bytes;
}

static void *alloc_page(const sv_sparse_t *s)
{
   if (sparse_is_wide(s->kind)) {
      const bool four = (s->kind == SV_SPARSE_WIDE4);
      const size_t cell_area = (size_t)SV_SPARSE_PAGE_SIZE * s->cell_bytes;
      const size_t total = sparse_page_bytes(s);
      const size_t word_bytes = (size_t)s->words_per_cell * sizeof(uint64_t);

      uint8_t *page = s->default_is_zero ? xcalloc(total) : xmalloc(total);
      uint64_t *words = (uint64_t *)(page + cell_area);

      for (uint32_t i = 0; i < SV_SPARSE_PAGE_SIZE; i++) {
         uint64_t *slot = words + (size_t)i * s->words_per_cell;
         if (!s->default_is_zero)
            memcpy(slot, s->default_words, word_bytes);

         uint64_t **ptrs = (uint64_t **)(page + (size_t)i * s->cell_bytes);
         ptrs[0] = slot;
         if (four)
            ptrs[1] = slot + s->nwords;
      }

      return page;
   }

   const size_t page_bytes = (size_t)SV_SPARSE_PAGE_SIZE * s->cell_bytes;

   if (s->default_is_zero)
      return xcalloc(page_bytes);

   void *page = xmalloc(page_bytes);
   if (s->cell_bytes == sizeof(uint64_t)) {
      uint64_t v0;
      memcpy(&v0, s->default_cell, sizeof(v0));
      uint64_t *p = page;
      for (uint32_t i = 0; i < SV_SPARSE_PAGE_SIZE; i++)
         p[i] = v0;
   }
   else if (s->cell_bytes == 2 * sizeof(uint64_t)) {
      uint64_t v0, v1;
      memcpy(&v0, s->default_cell, sizeof(v0));
      memcpy(&v1, (const uint8_t *)s->default_cell + sizeof(v0), sizeof(v1));
      uint64_t *p = page;
      for (uint32_t i = 0; i < SV_SPARSE_PAGE_SIZE; i++) {
         p[2 * i]     = v0;
         p[2 * i + 1] = v1;
      }
   }
   else {
      uint8_t *p = page;
      for (uint32_t i = 0; i < SV_SPARSE_PAGE_SIZE; i++)
         memcpy(p + (size_t)i * s->cell_bytes, s->default_cell, s->cell_bytes);
   }

   return page;
}

static void record_alloc_page_locked(sv_sparse_t *s, void *page)
{
   if (s->n_alloc_pages == s->cap_alloc_pages) {
      const uint64_t new_cap =
         s->cap_alloc_pages > 0 ? s->cap_alloc_pages * 2 : 16;
      s->alloc_pages = xrealloc_array(s->alloc_pages, new_cap, sizeof(void *));
      s->cap_alloc_pages = new_cap;
   }
   s->alloc_pages[s->n_alloc_pages++] = page;
}

static void record_alloc_page(sv_sparse_t *s, void *page)
{
   SCOPED_LOCK(s->lock);
   record_alloc_page_locked(s, page);
}

sv_sparse_t *x_sv_sparse_new(int64_t count, uint32_t cell_bytes, uint32_t kind,
                             uint32_t width, const void *default_cell,
                             object_t *where)
{
   assert(count >= 0);
   assert(cell_bytes > 0);
   if (count < 0)
      count = 0;

   sv_sparse_t *s = xcalloc(sizeof(sv_sparse_t));
   s->id         = atomic_fetch_add(&next_sparse_id, 1);
   s->count      = count;
   s->num_pages  = count > 0
      ? (((uint64_t)(count - 1) >> SV_SPARSE_PAGE_SHIFT) + 1) : 0;
   s->cell_bytes = cell_bytes;
   s->width      = width;
   s->kind       = (sv_sparse_kind_t)kind;
   s->use_flat   = (count <= SV_SPARSE_FLAT_MAX_COUNT);

   init_default_cell(s, default_cell);
   s->sink_cell = xcalloc(cell_bytes);
   if (sparse_is_wide(s->kind)) {
      s->sink_words = xcalloc_array(s->words_per_cell, sizeof(uint64_t));
      uint64_t **sptrs = s->sink_cell;
      sptrs[0] = s->sink_words;
      if (s->kind == SV_SPARSE_WIDE4)
         sptrs[1] = s->sink_words + s->nwords;
   }

   rt_model_t *m = get_model_or_null();
   if (m != NULL) {
      rt_scope_t *scope = get_active_scope(m);
      s->key.scope = scope;
      s->key.where = where;

      rt_sparse_mgr_t *mgr = sparse_mgr_get_or_create(m);
      SCOPED_LOCK(mgr->lock);
      APUSH(mgr->arrays, s);
      if (where != NULL) {
         ghash_put(mgr->by_key, &s->key, s);
         if (scope != NULL) {
            s->scope_next = scope->sparse;
            store_release(&scope->sparse, s);
         }
      }
   }

   return s;
}

void *x_sv_sparse_ref(sv_sparse_t *s, int64_t index, int32_t for_write)
{
   if (unlikely((uint64_t)index >= (uint64_t)s->count)) {
      if (!for_write)
         return s->default_cell;
      else if (likely(!sparse_is_wide(s->kind)
                      && s->cell_bytes <= sizeof(tls_sink)))
         return tls_sink;
      else
         return s->sink_cell;
   }

   const int64_t page_idx = index >> SV_SPARSE_PAGE_SHIFT;
   const uint32_t elem_off = (uint32_t)(index & SV_SPARSE_PAGE_MASK);

   sparse_mru_t *mru = &tls_mru[s->id & SPARSE_MRU_MASK];
   if (likely(mru->id == s->id && mru->page_idx == page_idx))
      return (uint8_t *)mru->page + (size_t)elem_off * s->cell_bytes;

   void *page = NULL;
   if (likely(s->use_flat)) {
      void **dir = load_acquire(&s->flat_dir);
      if (dir == NULL) {
         if (!for_write)
            return s->default_cell;

         SCOPED_LOCK(s->lock);
         dir = load_acquire(&s->flat_dir);
         if (dir == NULL) {
            dir = xcalloc_array(s->num_pages, sizeof(void *));
            store_release(&s->flat_dir, dir);
         }
      }

      page = load_acquire(&dir[page_idx]);
      if (page == NULL) {
         if (!for_write)
            return s->default_cell;

         void *new_page = alloc_page(s);
         if (atomic_cas(&dir[page_idx], NULL, new_page)) {
            page = new_page;
            record_alloc_page(s, page);
         }
         else {
            free(new_page);
            page = load_acquire(&dir[page_idx]);
            assert(page != NULL);
         }
      }
   }
   else {
      if (!for_write) {
         if (load_acquire(&s->hash_dir) == NULL)
            return s->default_cell;

         SCOPED_LOCK(s->lock);
         if (s->hash_dir != NULL)
            page = ihash_get(s->hash_dir, (uint64_t)page_idx);
         if (page == NULL)
            return s->default_cell;
      }
      else {
         if (load_acquire(&s->hash_dir) != NULL) {
            SCOPED_LOCK(s->lock);
            if (s->hash_dir != NULL)
               page = ihash_get(s->hash_dir, (uint64_t)page_idx);
         }

         if (page == NULL) {
            void *new_page = alloc_page(s);
            bool won = false;
            {
               SCOPED_LOCK(s->lock);
               if (s->hash_dir == NULL)
                  store_release(&s->hash_dir, ihash_new(64));

               page = ihash_get(s->hash_dir, (uint64_t)page_idx);
               if (page == NULL) {
                  ihash_put(s->hash_dir, (uint64_t)page_idx, new_page);
                  record_alloc_page_locked(s, new_page);
                  page = new_page;
                  won = true;
               }
            }
            if (!won)
               free(new_page);
         }
      }
   }

   mru->id       = s->id;
   mru->page_idx = page_idx;
   mru->page     = page;

   return (uint8_t *)page + (size_t)elem_off * s->cell_bytes;
}

void x_sv_sparse_store_wide(void *dst_cell, const void *src_val,
                            uint32_t nwords, uint32_t is_4state)
{
   uint64_t *const *dst = dst_cell;
   const uint64_t *const *src = src_val;
   const size_t nbytes = (size_t)nwords * sizeof(uint64_t);

   if (dst[0] != NULL) {
      if (src[0] != NULL) {
         if (dst[0] != src[0])
            memmove(dst[0], src[0], nbytes);
      }
      else
         memset(dst[0], 0, nbytes);
   }

   if (is_4state && dst[1] != NULL) {
      if (src[1] != NULL) {
         if (dst[1] != src[1])
            memmove(dst[1], src[1], nbytes);
      }
      else
         memset(dst[1], 0, nbytes);
   }
}

sv_sparse_t *rt_sparse_find(rt_scope_t *scope, vlog_node_t decl)
{
   if (decl == NULL)
      return NULL;

   object_t *where = vlog_to_object(decl);

   rt_model_t *m = get_model_or_null();
   if (m != NULL) {
      rt_sparse_mgr_t *mgr = load_acquire(rt_sparse_model_ref(m));
      if (mgr != NULL) {
         SCOPED_LOCK(mgr->lock);
         sparse_key_t probe = { .scope = scope, .where = where };
         sv_sparse_t *found = ghash_get(mgr->by_key, &probe);
         if (found != NULL)
            return found;
      }
   }

   if (scope != NULL) {
      for (sv_sparse_t *s = load_acquire(&scope->sparse);
           s != NULL; s = s->scope_next) {
         if (s->key.where == where)
            return s;
      }
   }

   return NULL;
}

bool rt_sparse_page_present(sv_sparse_t *s, int64_t index)
{
   if (s == NULL || (uint64_t)index >= (uint64_t)s->count)
      return false;

   const int64_t page_idx = index >> SV_SPARSE_PAGE_SHIFT;
   if (s->use_flat) {
      void **dir = load_acquire(&s->flat_dir);
      if (dir == NULL)
         return false;
      return load_acquire(&dir[page_idx]) != NULL;
   }
   else {
      if (load_acquire(&s->hash_dir) == NULL)
         return false;

      SCOPED_LOCK(s->lock);
      return s->hash_dir != NULL
         && ihash_get(s->hash_dir, (uint64_t)page_idx) != NULL;
   }
}

void rt_sparse_stats(rt_model_t *m, uint64_t *arrays, uint64_t *pages,
                     uint64_t *bytes)
{
   uint64_t n_arrays = 0, n_pages = 0, n_bytes = 0;

   if (m != NULL) {
      rt_sparse_mgr_t *mgr = load_acquire(rt_sparse_model_ref(m));
      if (mgr != NULL) {
         SCOPED_LOCK(mgr->lock);
         n_arrays = mgr->arrays.count;
         for (unsigned i = 0; i < mgr->arrays.count; i++) {
            sv_sparse_t *s = mgr->arrays.items[i];
            SCOPED_LOCK(s->lock);
            n_pages += s->n_alloc_pages;
            n_bytes += s->n_alloc_pages * (uint64_t)sparse_page_bytes(s);
            if (s->use_flat && load_acquire(&s->flat_dir) != NULL)
               n_bytes += s->num_pages * sizeof(void *);
         }
      }
   }

   if (arrays != NULL) *arrays = n_arrays;
   if (pages != NULL)  *pages  = n_pages;
   if (bytes != NULL)  *bytes  = n_bytes;
}

void rt_sparse_destroy(sv_sparse_t *s)
{
   if (s == NULL)
      return;

   for (uint64_t i = 0; i < s->n_alloc_pages; i++)
      free(s->alloc_pages[i]);
   free(s->alloc_pages);
   free(s->flat_dir);
   if (s->hash_dir != NULL)
      ihash_free(s->hash_dir);
   free(s->default_cell);
   free(s->default_words);
   free(s->sink_cell);
   free(s->sink_words);
   free(s);
}

void rt_sparse_free(rt_model_t *m)
{
   if (m == NULL)
      return;

   rt_sparse_mgr_t **slot = rt_sparse_model_ref(m);
   rt_sparse_mgr_t *mgr = *slot;
   if (mgr == NULL)
      return;

   *slot = NULL;

   if (mgr->by_key != NULL)
      ghash_free(mgr->by_key);

   for (unsigned i = 0; i < mgr->arrays.count; i++) {
      sv_sparse_t *s = mgr->arrays.items[i];
      if (s->key.scope != NULL)
         s->key.scope->sparse = NULL;
      rt_sparse_destroy(s);
   }
   ACLEAR(mgr->arrays);
   free(mgr);
}

int64_t rt_sparse_count(const sv_sparse_t *s)
{
   return s->count;
}

uint32_t rt_sparse_cell_bytes(const sv_sparse_t *s)
{
   return s->cell_bytes;
}

sv_sparse_kind_t rt_sparse_kind(const sv_sparse_t *s)
{
   return s->kind;
}

uint32_t rt_sparse_width(const sv_sparse_t *s)
{
   return s->width;
}

uint32_t rt_sparse_nwords(const sv_sparse_t *s)
{
   return s->nwords;
}

const void *rt_sparse_default_cell(const sv_sparse_t *s)
{
   return s->default_cell;
}

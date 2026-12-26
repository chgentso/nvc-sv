//
//  Copyright (C) 2011-2024  Nick Gasson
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
#include "rt/defs.h"
#include "rt/heap.h"

#include <assert.h>
#include <inttypes.h>
#include <stdlib.h>

#define PARENT(i) (i >> 1)
#define LEFT(i)   (i << 1)
#define RIGHT(i)  ((i << 1) + 1)

struct heap_node {
   void     *user;
   uint64_t key;
   uint64_t seq;
};

#define NODE(h, i) (h->nodes[i - 1])
#define KEY(h, i)  (NODE(h, i).key)
#define USER(h, i) (NODE(h, i).user)
#define SEQ(h, i)  (NODE(h, i).seq)

// Entries with the same key come out in the order they went in
#define LESS(h, i, j) \
   (KEY(h, i) < KEY(h, j) || (KEY(h, i) == KEY(h, j) && SEQ(h, i) < SEQ(h, j)))

static inline void exchange(heap_t *h, size_t i, size_t j)
{
   heap_node_t tmp = NODE(h, j);
   NODE(h, j) = NODE(h, i);
   NODE(h, i) = tmp;
}

static void min_heapify(heap_t *h, size_t i)
{
   const size_t size = h->size;
   if (size == 0)
      return;
   const heap_node_t tmp = NODE(h, i);
   for (;;) {
      const size_t l = LEFT(i);
      if (l > size)
         break;
      const size_t r = l + 1;
      size_t smallest = l;
      if (r <= size && LESS(h, r, l))
         smallest = r;

      const heap_node_t *s = &(NODE(h, smallest));
      if (tmp.key < s->key || (tmp.key == s->key && tmp.seq <= s->seq))
         break;

      NODE(h, i) = *s;
      i = smallest;
   }
   NODE(h, i) = tmp;
}

static inline void heap_decrease_key(heap_t *h, size_t i, uint64_t key)
{
   assert(key <= KEY(h, i));

   KEY(h, i) = key;
   while (i > 1 && LESS(h, i, PARENT(i))) {
      exchange(h, i, PARENT(i));
      i = PARENT(i);
   }
}

heap_t *heap_new(size_t init_size)
{
   heap_t *h = xcalloc(sizeof(heap_t));
   h->nodes    = xmalloc_array(init_size, sizeof(heap_node_t));
   h->max_size = init_size;
   h->size     = 0;
   return h;
}

void heap_free(heap_t *h)
{
   free(h->nodes);
   free(h);
}

void *heap_extract_min(heap_t *h)
{
   RT_LOCK(h->lock);

   assert(h->size >= 1);

   void *min = USER(h, 1);
   const size_t new_size = --(h->size);
   if (new_size > 0) {
      NODE(h, 1) = NODE(h, new_size + 1);
      if (new_size > 1)
         min_heapify(h, 1);
   }
   return min;
}

void *heap_min(heap_t *h)
{
   RT_LOCK(h->lock);
   assert(h->size >= 1);
   return USER(h, 1);
}

uint64_t heap_min_key(heap_t *h)
{
   RT_LOCK(h->lock);
   assert(h->size >= 1);
   return KEY(h, 1);
}

void heap_insert(heap_t *h, uint64_t key, void *user)
{
   RT_LOCK(h->lock);

   if (unlikely(h->size == h->max_size)) {
      h->max_size *= 2;
      h->nodes = xrealloc_array(h->nodes, h->max_size, sizeof(heap_node_t));
   }

   const size_t sz = ++(h->size);
   if (likely(sz == 1)) {
      KEY(h, 1) = key;
      USER(h, 1) = user;
      SEQ(h, 1) = 0;
      return;
   }

   KEY(h, sz) = UINT64_MAX;
   USER(h, sz) = user;
   SEQ(h, sz) = 0;

   heap_decrease_key(h, sz, key);
}

void heap_insert_ordered(heap_t *h, uint64_t key, void *user)
{
   RT_LOCK(h->lock);

   if (unlikely(h->size == h->max_size)) {
      h->max_size *= 2;
      h->nodes = xrealloc_array(h->nodes, h->max_size, sizeof(heap_node_t));
   }

   ++(h->size);

   KEY(h, h->size) = UINT64_MAX;
   USER(h, h->size) = user;
   SEQ(h, h->size) = ++(h->next_seq);

   heap_decrease_key(h, h->size, key);
}

void heap_walk(heap_t *h, heap_walk_fn_t fn, void *context)
{
   RT_LOCK(h->lock);

   for (size_t i = 1; i <= h->size; i++)
      (*fn)(KEY(h, i), USER(h, i), context);
}

bool heap_delete(heap_t *h, heap_delete_fn_t fn, void *context)
{
   RT_LOCK(h->lock);

   for (size_t i = 1; i <= h->size; i++) {
      if ((*fn)(KEY(h, i), USER(h, i), context)) {
         if (i == h->size)
            --(h->size);
         else if (i < h->size) {
            NODE(h, i) = NODE(h, h->size);
            --(h->size);
            heap_decrease_key(h, i, KEY(h, i));
            min_heapify(h, i);
         }
         return true;
      }
   }

   return false;
}

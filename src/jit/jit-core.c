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
#include "common.h"
#include "cov/cov-api.h"
#include "debug.h"
#include "diag.h"
#include "hash.h"
#include "jit/jit-priv.h"
#include "jit/jit.h"
#include "lib.h"
#include "lower.h"
#include "mir/mir-node.h"
#include "mir/mir-persist.h"
#include "mir/mir-unit.h"
#include "object.h"
#include "option.h"
#include "rt/model.h"
#include "rt/mspace.h"
#include "rt/structs.h"
#include "thread.h"
#include "tree.h"
#include "type.h"
#include "vcode.h"
#include "vlog/vlog-node.h"

#include <assert.h>
#include <ctype.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __MINGW32__
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef CRITICAL_SECTION   jit_mutex_t;
typedef CONDITION_VARIABLE jit_cond_t;
static inline void jit_mutex_init(jit_mutex_t *m)    { InitializeCriticalSection(m); }
static inline void jit_mutex_init_recursive(jit_mutex_t *m) { InitializeCriticalSection(m); }
static inline void jit_mutex_destroy(jit_mutex_t *m) { DeleteCriticalSection(m); }
static inline void jit_mutex_lock(jit_mutex_t *m)    { EnterCriticalSection(m); }
static inline void jit_mutex_unlock(jit_mutex_t *m)  { LeaveCriticalSection(m); }
static inline void jit_cond_init(jit_cond_t *c)      { InitializeConditionVariable(c); }
static inline void jit_cond_destroy(jit_cond_t *c)   { (void)c; }
static inline void jit_cond_signal(jit_cond_t *c)    { WakeConditionVariable(c); }
static inline void jit_cond_broadcast(jit_cond_t *c) { WakeAllConditionVariable(c); }
static inline void jit_cond_wait(jit_cond_t *c, jit_mutex_t *m) {
   SleepConditionVariableCS(c, m, INFINITE);
}
#else
#include <pthread.h>
typedef pthread_mutex_t jit_mutex_t;
typedef pthread_cond_t  jit_cond_t;
static inline void jit_mutex_init(jit_mutex_t *m)    { pthread_mutex_init(m, NULL); }
static inline void jit_mutex_init_recursive(jit_mutex_t *m)
{
   pthread_mutexattr_t attr;
   pthread_mutexattr_init(&attr);
   pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
   pthread_mutex_init(m, &attr);
   pthread_mutexattr_destroy(&attr);
}
static inline void jit_mutex_destroy(jit_mutex_t *m) { pthread_mutex_destroy(m); }
static inline void jit_mutex_lock(jit_mutex_t *m)    { pthread_mutex_lock(m); }
static inline void jit_mutex_unlock(jit_mutex_t *m)  { pthread_mutex_unlock(m); }
static inline void jit_cond_init(jit_cond_t *c)      { pthread_cond_init(c, NULL); }
static inline void jit_cond_destroy(jit_cond_t *c)   { pthread_cond_destroy(c); }
static inline void jit_cond_signal(jit_cond_t *c)    { pthread_cond_signal(c); }
static inline void jit_cond_broadcast(jit_cond_t *c) { pthread_cond_broadcast(c); }
static inline void jit_cond_wait(jit_cond_t *c, jit_mutex_t *m) {
   pthread_cond_wait(c, m);
}
#endif

#define FUNC_HASH_SZ         1024
#define FUNC_LIST_SZ         512
#define COMPILE_TIMEOUT      10000
#define SVCORE_COLD_MIR_RING 2048

typedef struct _linked_tlab linked_tlab_t;
typedef struct _jit_pool    jit_pool_t;

typedef struct {
   jit_func_t *func;
   jit_tier_t *tier;
   uint8_t     prep;   // 1: compile ahead of use, 2: only if hot in an earlier run
   uint8_t     spec;   // 1: speculative compile from pool->spec
} jit_job_t;

struct _jit_pool {
   jit_t         *jit;
   jit_pool_t    *next;
   unsigned       nworkers;
   nvc_thread_t **workers;
   jit_job_t     *queue;
   unsigned       head;
   unsigned       tail;
   unsigned       count;
   unsigned       cap;
   unsigned       in_flight;
   unsigned       next_worker;
   jit_func_t   **spec;
   unsigned       spec_head;
   unsigned       spec_count;
   unsigned       spec_cap;
   jit_func_t   **cold;
   unsigned       cold_head;
   unsigned       cold_count;
   unsigned       cold_cap;
   bool           stop;
   bool           abandoned;   // A worker was left inside a compile
   bool           done[MAX_THREADS];
   jit_mutex_t    mtx;
   jit_cond_t     cv;
};

typedef struct _jit_tier {
   jit_tier_t    *next;
   int            threshold;
   jit_plugin_t   plugin;
   void          *context;
   unsigned       precompile_hits;
} jit_tier_t;

typedef struct {
   size_t      length;
   jit_func_t *items[0];
} func_array_t;

typedef struct _linked_tlab {
   linked_tlab_t *next;
   linked_tlab_t *prev;
   tlab_t         tlab;
} linked_tlab_t;

typedef struct _jit {
   chash_t          *index;
   mspace_t         *mspace;
   void             *lower_ctx;
   bool              silent;
   bool              fold_limit;
   bool              force_interp;   // silent || fold_limit
   unsigned          suppressed;
   uint64_t          fold_backedges;
   bool              shutdown;
   bool              ext_abandoned;
   int               exit_status;
   jit_tier_t       *tiers;
   func_array_t     *funcs;
   unsigned          next_handle;
   nvc_lock_t        lock;
   jit_mutex_t       mir_lock;
   jit_irq_fn_t      interrupt;
   void             *interrupt_ctx;
   unit_registry_t  *registry;
   mir_context_t    *mir;
   linked_tlab_t    *live_tlabs;
   linked_tlab_t    *free_tlabs;
   jit_pool_t       *pool;
   jit_func_t       *cold_mir_ring[SVCORE_COLD_MIR_RING];
   unsigned          cold_mir_pos;
   mir_eval_scratch_t mir_eval;
} jit_t;

static void jit_transition(jit_thread_local_t *thread, jit_t *j,
                           jit_state_t from, jit_state_t to);
static void jit_diag_cb(diag_t *d, void *arg);
static bool jit_pool_destroy(jit_t *j);

static void jit_oom_cb(mspace_t *m, size_t size, void *ctx)
{
   diag_t *d = diag_new(DIAG_FATAL, NULL);
   diag_printf(d, "out of memory attempting to allocate %zu byte object", size);

   // The heap must hold the new object as well as the live ones
   const size_t heapsize = opt_get_size(OPT_HEAP_SIZE);
   const size_t suggest =
      MAX(heapsize * 2, heapsize + size + heapsize / 4);
   diag_hint(d, NULL, "the current heap size is %zu bytes which you can "
             "increase with the $bold$-H$$ option, for example $bold$-H %zum$$",
             heapsize, MAX(1, ALIGN_UP(suggest, 1 << 20) / 1024 / 1024));

   diag_emit(d);
   jit_abort_with_status(EXIT_FAILURE);
}

static void jit_mark_cb(mspace_t *m, void *cookie, void *ctx)
{
   jit_t *j = ctx;

   for (linked_tlab_t *lt = load_acquire(&j->live_tlabs); lt; lt = lt->next)
      mspace_user_mark(m, cookie, lt->tlab.data, lt->tlab.alloc);
}

__attribute__((always_inline))
static inline jit_thread_local_t **jit_thread_local_ptr(void)
{
   static __thread jit_thread_local_t *local = NULL;
   return &local;
}

__attribute__((cold, noinline))
static jit_thread_local_t *jit_alloc_thread_local(void)
{
   jit_thread_local_t *thread = xcalloc(sizeof(jit_thread_local_t));
   thread->state = JIT_IDLE;
   return thread;
}

jit_thread_local_t *jit_thread_local(void)
{
   jit_thread_local_t **ptr = jit_thread_local_ptr();

   if (unlikely(*ptr == NULL))
      *ptr = jit_alloc_thread_local();

   return *ptr;
}

void jit_init_thread(void)
{
   (void)jit_thread_local();
}

void jit_exit_thread(void)
{
   // The block is only reachable through thread-local storage, which is
   // gone once a worker thread exits
   jit_thread_local_t **ptr = jit_thread_local_ptr();
   free(*ptr);
   *ptr = NULL;
}

jit_t *jit_new(unit_registry_t *ur, mir_context_t *mc)
{
   jit_t *j = xcalloc(sizeof(jit_t));
   j->registry    = ur;
   j->index       = chash_new(FUNC_HASH_SZ);
   j->exit_status = INT_MIN;
   j->mir         = mc;
   jit_mutex_init_recursive(&j->mir_lock);

   const mspace_handler_t mspace_handler = {
      .oom     = jit_oom_cb,
      .mark    = jit_mark_cb,
      .context = j,
   };

   j->mspace = mspace_new(opt_get_size(OPT_HEAP_SIZE), &mspace_handler);

   j->funcs = xcalloc_flex(sizeof(func_array_t),
                           FUNC_LIST_SZ, sizeof(jit_func_t *));
   j->funcs->length = FUNC_LIST_SZ;

   // Ensure we can resolve symbols from the executable
   ffi_load_dll(NULL);

   diag_add_hint_fn(jit_diag_cb, j);

   return j;
}

static void jit_free_func(jit_func_t *f)
{
   mptr_free(f->jit->mspace, &(f->privdata));
   free(f->irbuf);
   free(f->linktab);
   free(f->cpool);
   free(f->relocs);
   free(f->loci_map);
   free(f->frame);
   if (f->spec_owned)
      free((void *)f->spec.ext);
   free(f);
}

static void jit_pool_drain(jit_pool_t *pool);

void jit_mark_abandoned(jit_t *j)
{
   if (j != NULL)
      store_release(&j->ext_abandoned, true);
}

bool jit_free(jit_t *j)
{
   jit_pool_drain(load_acquire(&j->pool));
   store_release(&j->shutdown, true);
   if (jit_pool_destroy(j) || load_acquire(&j->ext_abandoned))
      return false;   // A worker is still compiling: leave the state to it

   async_barrier();

   for (int i = 0; i < j->next_handle; i++)
      jit_free_func(j->funcs->items[i]);
   free(j->funcs);

   for (jit_tier_t *it = j->tiers, *tmp; it; it = tmp) {
      tmp = it->next;
      (*it->plugin.cleanup)(it->context);
      free(it);
   }

   diag_remove_hint_fn(jit_diag_cb, j);

   assert(j->live_tlabs == NULL);
   for (linked_tlab_t *lt = j->free_tlabs, *tmp; lt; lt = tmp) {
      tmp = lt->next;
      free(lt);
   }

   mspace_destroy(j->mspace);
   chash_free(j->index);
   jit_mutex_destroy(&j->mir_lock);
   mir_eval_scratch_free(&j->mir_eval);
   free(j);
   return true;
}

bool jit_is_shutdown(jit_t *j)
{
   return load_acquire(&j->shutdown);
}

mspace_t *jit_get_mspace(jit_t *j)
{
   return j->mspace;
}

void *jit_mspace_alloc(size_t size)
{
   jit_thread_local_t *thread = jit_thread_local();
   assert(thread->state == JIT_RUNNING);
   return mspace_alloc(thread->jit->mspace, size);
}

static void jit_install(jit_t *j, jit_func_t *f)
{
   assert_lock_held(&(j->lock));

   func_array_t *list = j->funcs;
   if (f->handle >= list->length) {
      const size_t newlen = MAX(f->handle + 1, list->length * 2);
      func_array_t *new = xcalloc_flex(sizeof(func_array_t),
                                       newlen, sizeof(jit_func_t *));
      new->length = newlen;
      for (size_t i = 0; i < list->length; i++)
         new->items[i] = list->items[i];

      // Synchronises with load_acquire in jit_get_func
      store_release(&(j->funcs), new);

      async_free(list);
      list = new;
   }

   // Synchronises with load_acquire in jit_get_func
   store_release(&(list->items[f->handle]), f);

   chash_put(j->index, f->name, f);
}

static jit_handle_t jit_lazy_compile_locked(jit_t *j, ident_t name)
{
   assert_lock_held(&j->lock);

   jit_func_t *f = chash_get(j->index, name);
   if (f != NULL)
      return f->handle;

   jit_entry_fn_t entry = jit_bind_intrinsic(name) ?: jit_interp;

   f = xcalloc(sizeof(jit_func_t));
   f->name      = name;
   f->state     = JIT_FUNC_PLACEHOLDER;
   f->jit       = j;
   f->handle    = j->next_handle++;
   f->next_tier = j->tiers;
   f->hotness   = f->next_tier ? f->next_tier->threshold : 0;
   const bool is_svcore = entry == jit_interp && name != NULL
      && strstr(istr(name), ".$svsim_core_") != NULL;
   f->is_svcore = is_svcore ? 1 : 0;
   if (f->hotness > 10 && is_svcore)
      f->hotness = 10;
   f->entry     = entry;
   f->c_entry   = entry != jit_interp;

   // Checked at the first call: a function that was hot in an earlier run
   // is then looked up in the code cache instead of being interpreted until
   // it reaches the threshold again
   if (f->next_tier != NULL && entry == jit_interp
       && f->next_tier->plugin.was_hot != NULL)
      f->hint_pending = 1;

   // Install now to allow circular references in relocations
   jit_install(j, f);

   return f->handle;
}

jit_handle_t jit_lazy_compile(jit_t *j, ident_t name)
{
   jit_func_t *f = chash_get(j->index, name);
   if (f != NULL)
      return f->handle;

   SCOPED_LOCK(j->lock);
   return jit_lazy_compile_locked(j, name);
}

void jit_mark_run_once(jit_t *j, jit_handle_t handle)
{
   jit_func_t *f = jit_get_func(j, handle);
   if (load_acquire(&f->state) == JIT_FUNC_PLACEHOLDER
       && load_acquire(&f->entry) == jit_interp) {
      store_release(&f->next_tier, NULL);
      f->hotness = 0;
      f->hint_pending = 0;
      f->mir_hash_state = 2;   // Ineligible for code cache
   }
}

void jit_release_run_once(jit_t *j, jit_handle_t handle, bool free_mir)
{
   jit_func_t *f = jit_get_func(j, handle);
   if (load_acquire(&f->entry) != jit_interp
       || load_acquire(&f->state) != JIT_FUNC_READY
       || relaxed_load(&f->next_tier) != NULL
       || f->nvars != 0)
      return;

   free(f->irbuf);
   f->irbuf = NULL;
   f->nirs = 0;

   free(f->cpool);
   f->cpool = NULL;
   f->cpoolsz = 0;

   free(f->relocs);
   f->relocs = NULL;
   f->nrelocs = 0;

   free(f->loci_map);
   f->loci_map = NULL;
   f->nloci = 0;

   f->ir_released = 1;

   if (free_mir && j->mir != NULL) {
      jit_mutex_lock(&j->mir_lock);
      mir_free_function(j->mir, f->name);
      jit_mutex_unlock(&j->mir_lock);
   }
}

void jit_release_instance_inits(jit_t *j, bool free_mir)
{
   if (j == NULL || j->mir == NULL)
      return;

   func_array_t *list = load_acquire(&(j->funcs));
   const unsigned count = j->next_handle;

   for (unsigned i = 0; i < count; i++) {
      jit_func_t *f = load_acquire(&(list->items[i]));
      if (f == NULL || load_acquire(&f->state) != JIT_FUNC_READY
          || f->irbuf == NULL)
         continue;

      jit_mutex_lock(&j->mir_lock);
      const bool is_inst = mir_is_instance(j->mir, f->name);
      jit_mutex_unlock(&j->mir_lock);

      if (!is_inst)
         continue;

      // Never race with an in-flight background tier-up compile
      const bool can_release =
         j->tiers == NULL
         || atomic_xchg(&f->next_tier, NULL) != NULL
         || load_acquire(&f->entry) != jit_interp;

      if (!can_release)
         continue;

      f->hotness = 0;
      f->hint_pending = 0;
      f->mir_hash_state = 2;
      f->ir_released = 1;

      // Keep f->linktab, f->nvars, f->framesz, and f->cpool intact:
      // VPI/waves/ename/child irgen read linktab, and frame variables or
      // descriptors may point into cpool.
      free(f->irbuf);
      f->irbuf = NULL;
      f->nirs = 0;

      free(f->relocs);
      f->relocs = NULL;
      f->nrelocs = 0;

      free(f->loci_map);
      f->loci_map = NULL;
      f->nloci = 0;

      if (free_mir) {
         jit_mutex_lock(&j->mir_lock);
         mir_free_instance(j->mir, f->name);
         jit_mutex_unlock(&j->mir_lock);
      }
   }
}

bool jit_is_fused_proc(jit_t *j, ident_t name)
{
   return j != NULL && j->registry != NULL
      && unit_registry_is_fused(j->registry, name);
}

jit_func_t *jit_get_func(jit_t *j, jit_handle_t handle)
{
   assert(handle != JIT_HANDLE_INVALID);

   // Synchronises with store_release in jit_install
   func_array_t *list = load_acquire(&(j->funcs));
   assert(handle < list->length);

   // Synchronises with store_release in jit_install
   jit_func_t *f = load_acquire(&(list->items[handle]));
   assert(f != NULL);
   return f;
}

bool jit_func_signal_only(jit_t *j, jit_handle_t handle)
{
   if (handle == JIT_HANDLE_INVALID)
      return false;

   jit_func_t *f = jit_get_func(j, handle);
   return load_acquire(&(f->state)) == JIT_FUNC_READY && f->signal_only;
}

__attribute__((noreturn))
static void jit_missing_unit(jit_func_t *f)
{
   tree_t unit = lib_get_qualified(f->name);
   if (unit != NULL && tree_kind(unit) == T_PACKAGE)
      jit_msg(tree_loc(unit), DIAG_FATAL, "missing body for package %s",
              istr(f->name));
   else
      jit_msg(NULL, DIAG_FATAL, "missing body for %s", istr(f->name));

   __builtin_unreachable();
}

static mir_unit_t *jit_resolve_mir_unit_locked(jit_t *j, ident_t name)
{
   mir_unit_t *mu = mir_get_unit(j->mir, name);
   if (mu == NULL && j->registry != NULL) {
      (void)unit_registry_get(j->registry, name);
      mu = mir_get_unit(j->mir, name);
   }
   if (mu == NULL)
      mu = mir_try_recover_missing(j->mir, name);

   return mu;
}

bool jit_func_stored_mir_hash(jit_func_t *f)
{
   // The digest kept with the persisted MIR of the function, if any: unlike
   // jit_func_mir_hash this never reads the unit back to hash it

   if (f->mir_hash_state != 0)
      return f->mir_hash_state == 1;
   if (f->name == NULL || f->jit->mir == NULL || !opt_get_int(OPT_JIT_CACHE)
       || jit_is_shutdown(f->jit))
      return false;

   jit_mutex_lock(&f->jit->mir_lock);
   if (jit_is_shutdown(f->jit)) {
      jit_mutex_unlock(&f->jit->mir_lock);
      return false;
   }

   if (f->mir_hash_state == 0) {
      uint8_t digest[32];
      object_t *pre_obj = NULL;
      bool has_loci = false;
      if (mir_get_precomputed_hash(f->jit->mir, f->name, digest, &pre_obj,
                                   &has_loci)) {
         memcpy(f->mir_digest, digest, sizeof(f->mir_digest));
         if (f->object == NULL)
            f->object = pre_obj;
         f->mir_has_loci = has_loci ? 1 : 0;
         f->mir_hash_stored = 1;
         f->mir_hash_state = 1;
      }
   }

   const bool ok = (f->mir_hash_state == 1);
   jit_mutex_unlock(&f->jit->mir_lock);
   return ok;
}

bool jit_func_mir_hash(jit_func_t *f)
{
   if (f->mir_hash_state == 1)
      return true;
   if (f->mir_hash_state == 2)
      return false;
   if (f->name == NULL || f->jit->mir == NULL) {
      f->mir_hash_state = 2;
      return false;
   }
   if (jit_is_shutdown(f->jit))
      return false;

   jit_mutex_lock(&f->jit->mir_lock);
   if (jit_is_shutdown(f->jit)) {
      jit_mutex_unlock(&f->jit->mir_lock);
      return false;
   }

   if (f->mir_hash_state != 0) {
      const bool ok = (f->mir_hash_state == 1);
      jit_mutex_unlock(&f->jit->mir_lock);
      return ok;
   }

   uint8_t digest[32];
   object_t *pre_obj = NULL;
   bool has_loci = false;
   if (mir_get_precomputed_hash(f->jit->mir, f->name, digest, &pre_obj,
                                &has_loci)) {
      memcpy(f->mir_digest, digest, sizeof(f->mir_digest));
      if (f->object == NULL)
         f->object = pre_obj;
      f->mir_has_loci = has_loci ? 1 : 0;
      f->mir_hash_stored = 1;
      f->mir_hash_state = 1;
      jit_mutex_unlock(&f->jit->mir_lock);
      return true;
   }

   mir_unit_t *mu = jit_resolve_mir_unit_locked(f->jit, f->name);

   if (mu == NULL) {
      f->mir_hash_state = 2;
      jit_mutex_unlock(&f->jit->mir_lock);
      return false;
   }

   if (f->object == NULL)
      f->object = mir_get_object(mu);

   has_loci = false;
   const bool ok = mir_unit_cache_hash_loci(mu, f->mir_digest, NULL, NULL,
                                            &has_loci);
   f->mir_has_loci = has_loci ? 1 : 0;
   f->mir_hash_state = ok ? 1 : 2;

   jit_mutex_unlock(&f->jit->mir_lock);
   return ok;
}

bool jit_func_lookup_locus(jit_func_t *f, uint32_t node_id, object_t **out)
{
   *out = NULL;
   if (f->name == NULL || f->jit->mir == NULL || jit_is_shutdown(f->jit))
      return false;

   jit_mutex_lock(&f->jit->mir_lock);
   if (jit_is_shutdown(f->jit)) {
      jit_mutex_unlock(&f->jit->mir_lock);
      return false;
   }

   mir_unit_t *mu = jit_resolve_mir_unit_locked(f->jit, f->name);

   bool ok = false;
   if (mu != NULL)
      ok = mir_get_locus_by_id(mu, node_id, out);
   else if (f->loci_map != NULL) {
      for (unsigned i = 0; i < f->nloci; i++) {
         if (f->loci_map[i].node_id == node_id) {
            *out = f->loci_map[i].locus;
            ok = true;
            break;
         }
      }
   }

   jit_mutex_unlock(&f->jit->mir_lock);
   return ok;
}

bool jit_func_claim_for_cache(jit_func_t *f)
{
   for (;;) {
      const func_state_t state = load_acquire(&f->state);
      if (state == JIT_FUNC_PLACEHOLDER) {
         if (atomic_cas(&f->state, JIT_FUNC_PLACEHOLDER, JIT_FUNC_COMPILING))
            return true;
      }
      else if (state == JIT_FUNC_COMPILING)
         thread_sleep(100);
      else
         return false;
   }
}

void jit_func_finish_cache(jit_func_t *f, bool ok)
{
   if (ok) {
      store_release(&f->state, JIT_FUNC_READY);
      return;
   }

   free(f->cpool);
   f->cpool = NULL;
   f->cpoolsz = 0;
   if (f->spec_owned) {
      free((void *)f->spec.ext);
      f->spec_owned = 0;
   }
   f->spec.bits = 0;
   f->nirs = 0;
   f->signal_only = 0;
   store_release(&f->reopt, 0);
   store_release(&f->state, JIT_FUNC_PLACEHOLDER);
}

static void jit_pool_enqueue_cold(jit_func_t *f);

static void jit_cold_mir_untrack_locked(jit_t *j, jit_func_t *f)
{
   if (!f->in_cold_ring)
      return;
   for (unsigned i = 0; i < SVCORE_COLD_MIR_RING; i++) {
      if (j->cold_mir_ring[i] == f)
         j->cold_mir_ring[i] = NULL;
   }
   f->in_cold_ring = 0;
}

static void jit_cold_mir_track_locked(jit_t *j, jit_func_t *f)
{
   if (f->in_cold_ring)
      return;

   jit_func_t *old = j->cold_mir_ring[j->cold_mir_pos];
   if (old != NULL) {
      old->in_cold_ring = 0;
      mir_persist_evict_unit(j->mir, old->name);
   }

   j->cold_mir_ring[j->cold_mir_pos] = f;
   f->in_cold_ring = 1;
   j->cold_mir_pos = (j->cold_mir_pos + 1) % SVCORE_COLD_MIR_RING;
}

bool jit_interp_svcore_mir(jit_func_t *f, jit_scalar_t *args)
{
   STATIC_ASSERT(sizeof(jit_scalar_t) == sizeof(int64_t));

   if (f->mir_eval_state == 3
       || load_acquire(&f->state) != JIT_FUNC_PLACEHOLDER)
      return false;

   jit_t *j = f->jit;
   jit_mutex_lock(&j->mir_lock);

   bool ok = false;
   if (load_acquire(&f->state) == JIT_FUNC_PLACEHOLDER) {
      mir_unit_t *mu = jit_resolve_mir_unit_locked(j, f->name);
      if (mu != NULL) {
         uint8_t st = f->mir_eval_state;
         ok = mir_eval_svcore(mu, &j->mir_eval, &args[0].integer, &st);
         f->mir_eval_state = st;
         if (ok && load_acquire(&f->state) == JIT_FUNC_PLACEHOLDER)
            jit_cold_mir_track_locked(j, f);
      }
   }

   jit_mutex_unlock(&j->mir_lock);

   if (ok && !f->cold_queued) {
      f->cold_queued = 1;
      jit_pool_enqueue_cold(f);
   }

   return ok;
}

void jit_fill_irbuf(jit_func_t *f)
{
   func_state_t prev_state = JIT_FUNC_PLACEHOLDER;

 again:
   {
      const func_state_t state = load_acquire(&(f->state));
      switch (state) {
      case JIT_FUNC_READY:
         if (f->irbuf != NULL)
            return;
         if (f->ir_released)
            fatal_trace("cannot re-enter released one-shot function %s",
                        istr(f->name));
         // Fall-through
      case JIT_FUNC_PLACEHOLDER:
         if (jit_is_shutdown(f->jit))
            return;
         if (atomic_cas(&(f->state), state, JIT_FUNC_COMPILING)) {
            prev_state = state;
            break;
         }
         // Fall-through
      case JIT_FUNC_COMPILING:
         // Another thread is compiling or loading this function
         for (int timeout = 0; load_acquire(&(f->state)) == JIT_FUNC_COMPILING; ) {
            if (jit_is_shutdown(f->jit))
               return;
            if (++timeout % COMPILE_TIMEOUT == 0)
               warnf("waiting for %s to finish compiling", istr(f->name));
            thread_sleep(100);
         }
         goto again;
      case JIT_FUNC_ERROR:
         jit_missing_unit(f);
         break;
      default:
         fatal_trace("illegal function state for %s", istr(f->name));
      }
   }

   assert(f->irbuf == NULL);

   jit_thread_local_t *thread = jit_thread_local();
   const jit_state_t oldstate = thread->state;
   jit_transition(thread, f->jit, oldstate, JIT_COMPILING);

   mir_unit_t *mu;
   {
      // Unit registry and MIR import is not thread-safe; use a dedicated
      // recursive mutex because lazy MIR lowering may fold constants via
      // jit_call_thunk2 -> jit_lazy_compile (j->lock) or nested mir_get_unit.
      jit_mutex_lock(&f->jit->mir_lock);
      if (jit_is_shutdown(f->jit)) {
         jit_mutex_unlock(&f->jit->mir_lock);
         store_release(&(f->state), prev_state);
         jit_transition(thread, f->jit, JIT_COMPILING, oldstate);
         return;
      }
      if (opt_get_int(OPT_JIT_CACHE) && f->mir_hash_state == 0) {
         uint8_t digest[32];
         object_t *pre_obj = NULL;
         bool has_loci = false;
         if (mir_get_precomputed_hash(f->jit->mir, f->name, digest, &pre_obj,
                                      &has_loci)) {
            memcpy(f->mir_digest, digest, sizeof(f->mir_digest));
            if (f->object == NULL)
               f->object = pre_obj;
            f->mir_has_loci = has_loci ? 1 : 0;
            f->mir_hash_stored = 1;
            f->mir_hash_state = 1;
         }
      }
      if (f->is_svcore)
         jit_cold_mir_untrack_locked(f->jit, f);
      mu = jit_resolve_mir_unit_locked(f->jit, f->name);
      if (mu != NULL && opt_get_int(OPT_JIT_CACHE)
          && (f->mir_hash_state == 0
              || (f->mir_hash_state == 1 && f->mir_has_loci
                  && f->loci_map == NULL))) {
         bool has_loci = false;
         mir_locus_map_t *loci = NULL;
         unsigned nloci = 0;
         const bool ok = mir_unit_cache_hash_loci(mu, f->mir_digest, &loci,
                                                  &nloci, &has_loci);
         free(f->loci_map);
         f->loci_map = loci;
         f->nloci = nloci;
         f->mir_has_loci = has_loci ? 1 : 0;
         f->mir_hash_state = ok ? 1 : 2;
      }
      jit_mutex_unlock(&f->jit->mir_lock);
   }

   if (mu == NULL) {
      if (jit_is_shutdown(f->jit)) {
         store_release(&(f->state), prev_state);
         jit_transition(thread, f->jit, JIT_COMPILING, oldstate);
         return;
      }
      store_release(&(f->state), JIT_FUNC_ERROR);
      jit_missing_unit(f);
   }

   if (jit_is_shutdown(f->jit)) {
      store_release(&(f->state), prev_state);
      jit_transition(thread, f->jit, JIT_COMPILING, oldstate);
      return;
   }

   jit_irgen(f, mu);

   if (mir_get_kind(mu) == MIR_UNIT_PROCESS) {
      // A process is compiled once and its code is no longer needed:
      // only the shape is kept for units nested inside it
      jit_mutex_lock(&f->jit->mir_lock);
      if (!jit_is_shutdown(f->jit))
         mir_unit_free(mu);
      jit_mutex_unlock(&f->jit->mir_lock);
   }
   else if (f->is_svcore && mir_get_kind(mu) == MIR_UNIT_FUNCTION) {
      // Release the materialized MIR body back to its persisted lazy stub
      // (a no-op during elaboration before mir_persist_write).
      jit_mutex_lock(&f->jit->mir_lock);
      if (!jit_is_shutdown(f->jit))
         mir_persist_evict_unit(f->jit->mir, f->name);
      jit_mutex_unlock(&f->jit->mir_lock);
   }

   jit_transition(thread, f->jit, JIT_COMPILING, oldstate);
}

jit_handle_t jit_compile(jit_t *j, ident_t name)
{
   jit_handle_t handle = jit_lazy_compile(j, name);
   if (handle == JIT_HANDLE_INVALID)
      return handle;

   jit_func_t *f = jit_get_func(j, handle);
   if (!f->ir_released)
      jit_fill_irbuf(f);

   return handle;
}

static bool jit_exit_is_mt_safe(jit_exit_t exit)
{
   switch (exit) {
   case JIT_EXIT_INDEX_FAIL:
   case JIT_EXIT_OVERFLOW:
   case JIT_EXIT_NULL_DEREF:
   case JIT_EXIT_LENGTH_FAIL:
   case JIT_EXIT_UNREACHABLE:
   case JIT_EXIT_DIV_ZERO:
   case JIT_EXIT_EXPONENT_FAIL:
   case JIT_EXIT_RANGE_FAIL:
   case JIT_EXIT_DIR_FAIL:
      return true;
   default:
      return false;
   }
}

static bool jit_intrinsic_is_mt_safe(ident_t name)
{
   const char *s = istr(name);
   if (strncmp(s, "IEEE.STD_LOGIC_1164.", 20) == 0
       || strncmp(s, "IEEE.NUMERIC_STD.", 17) == 0
       || strncmp(s, "IEEE.MATH_REAL.", 15) == 0
       || strncmp(s, "STD.STANDARD.", 13) == 0)
      return true;

   return strcmp(s, "__sv_bits_to_real") == 0
      || strcmp(s, "__sv_real_to_int") == 0
      || strcmp(s, "__sv_real_to_word") == 0
      || strcmp(s, "__sv_words_to_real") == 0
      || strcmp(s, "__sv_real_finite") == 0
      || strcmp(s, "__sv_wildcard_eq") == 0
      || strcmp(s, "__sv_logic_to_std") == 0
      || strcmp(s, "__sv_std_to_logic") == 0;
}

static void jit_prepare_deps(jit_t *j, jit_func_t *f)
{
   if (f->deps_prepared)
      return;

   f->deps_prepared = 1;

   for (unsigned i = 0; i < f->nirs; i++) {
      const jit_ir_t *ir = &(f->irbuf[i]);
      if (ir->op == MACRO_EXIT) {
         if (!jit_exit_is_mt_safe(ir->arg1.exit))
            f->mt_unsafe = 1;
      }
      else if (ir->op == MACRO_PUTPRIV)
         f->mt_unsafe = 1;
      else if (ir->op == J_CALL && ir->arg1.kind != JIT_VALUE_HANDLE)
         f->mt_unsafe = 1;
   }

   for (unsigned i = 0; i < f->nirs; i++) {
      const jit_ir_t *ir = &(f->irbuf[i]);
      if (ir->op == J_CALL && ir->arg1.kind == JIT_VALUE_HANDLE) {
         if (!jit_prepare_call(j, ir->arg1.handle, 0))
            f->mt_unsafe = 1;
      }
   }
}

static bool jit_func_is_linked_pkg(const jit_func_t *f)
{
   if (f->irbuf == NULL || f->nirs < 5)
      return false;
   if (f->irbuf[0].op != MACRO_GETPRIV
       || f->irbuf[0].arg1.kind != JIT_VALUE_HANDLE
       || f->irbuf[0].arg1.handle != f->handle)
      return false;
   if (f->irbuf[1].op != J_CMP || f->irbuf[2].op != J_JUMP
       || f->irbuf[3].op != J_SEND || f->irbuf[4].op != J_RET)
      return false;

   const mptr_t mp = load_acquire(&f->privdata);
   return mp != MPTR_INVALID && *mptr_get(mp) != NULL;
}

bool jit_prepare_call(jit_t *j, jit_handle_t handle, unsigned count)
{
   if (handle == JIT_HANDLE_INVALID)
      return true;

   jit_func_t *f = jit_get_func(j, handle);
   const jit_entry_fn_t entry = load_acquire(&f->entry);
   const func_state_t state = load_acquire(&f->state);

   if (entry != jit_interp && state == JIT_FUNC_PLACEHOLDER) {
      if (!f->deps_prepared) {
         f->deps_prepared = 1;
         if (!jit_intrinsic_is_mt_safe(f->name))
            f->mt_unsafe = 1;
      }
      return !f->mt_unsafe;
   }

   if (!f->deps_prepared) {
      if (state != JIT_FUNC_READY || f->irbuf == NULL)
         jit_fill_irbuf(f);
      if (jit_func_is_linked_pkg(f))
         f->deps_prepared = 1;
      else
         jit_prepare_deps(j, f);
   }
   else if (f->mt_unsafe && f->irbuf != NULL && jit_func_is_linked_pkg(f)) {
      f->mt_unsafe = 0;
   }

   if (entry == jit_interp && relaxed_load(&f->next_tier) != NULL && count > 0) {
      if (unlikely(f->hint_pending))
         jit_check_hint(f);
      if (f->hotness <= count) {
         f->hotness = 0;
         jit_tier_up(f);
      }
      else
         f->hotness -= count;
   }

   return !f->mt_unsafe;
}

void *jit_link(jit_t *j, jit_handle_t handle)
{
   if (handle == JIT_HANDLE_INVALID)
      return NULL;

   jit_func_t *f = jit_get_func(j, handle);
   void **privptr = jit_get_privdata_ptr(j, f);
   void *existing = load_acquire(privptr);
   if (existing != NULL)
      return existing;

   jit_fill_irbuf(f);

   tlab_t tlab = jit_null_tlab(j);
   jit_scalar_t p1 = { .pointer = NULL }, p2 = p1, result;
   if (!jit_fastcall(j, f->handle, &result, p1, p2, &tlab)) {
      error_at(&(f->object->loc), "failed to initialise %s", istr(f->name));
      result.pointer = NULL;
   }
   else if (result.pointer == NULL)
      fatal_trace("link %s returned NULL", istr(f->name));
   else if (f->privdata == MPTR_INVALID)
      fatal_trace("cannot link unit %s", istr(f->name));

   // Initialisation should save the context pointer
   assert(result.pointer == *mptr_get(f->privdata));

   return result.pointer;
}

void **jit_get_privdata_ptr(jit_t *j, jit_func_t *f)
{
   if (unlikely(load_acquire(&f->privdata) == MPTR_INVALID)) {
      SCOPED_LOCK(j->lock);
      if (f->privdata == MPTR_INVALID)
         store_release(&f->privdata, mptr_new(j->mspace, "privdata"));
   }

   return mptr_get(f->privdata);
}

void *jit_get_frame_var(jit_t *j, jit_handle_t handle, void *p, ident_t name)
{
   jit_func_t *f = jit_get_func(j, handle);
   if (!f->ir_released)
      jit_fill_irbuf(f);

   for (int i = 0; i < f->nvars; i++) {
      if (f->linktab[i].name == name)
         return p + f->linktab[i].offset;
   }

   fatal_trace("%s has no variable %s", istr(f->name), istr(name));
}

void *jit_get_frame_slot(jit_t *j, jit_handle_t handle, void *p, unsigned slot)
{
   jit_func_t *f = jit_get_func(j, handle);
   if (unlikely(load_acquire(&(f->linktab)) == NULL))
      jit_fill_irbuf(f);

   if (unlikely(slot >= f->nvars))
      fatal_trace("corrupt .elab.mir frame slot %u >= %u", slot, f->nvars);
   return (char *)p + f->linktab[slot].offset;
}

#ifdef DEBUG
unsigned jit_get_arg_slots(jit_t *j, jit_handle_t handle)
{
   jit_func_t *f = jit_get_func(j, handle);

   jit_mutex_lock(&j->mir_lock);
   mir_unit_t *mu = jit_resolve_mir_unit_locked(j, f->name);
   unsigned slots = 0;
   if (mu != NULL) {
      const mir_unit_kind_t kind = mir_get_kind(mu);
      if (kind == MIR_UNIT_INSTANCE || kind == MIR_UNIT_PROCESS)
         slots = 1;   // Context pointer

      const int nparams = mir_count_params(mu);
      for (int i = 0; i < nparams; i++) {
         mir_value_t p = mir_get_param(mu, i);
         slots += mir_get_slots(mu, mir_get_type(mu, p));
      }
   }
   jit_mutex_unlock(&j->mir_lock);
   return slots;
}
#endif

// Name the process of an RTL island function that contains LOC.  A process
// longer than a loc_t line delta can express (DELTA_INVALID) contains every
// line after its first: the one starting last before LOC is taken when no
// process range contains it.
static bool find_island_proc_loc_r(tree_t blk, const loc_t *loc,
                                   text_buf_t *tb, int depth, bool open_end,
                                   unsigned *best_line, text_buf_t *best)
{
   if (blk == NULL || loc == NULL || depth > 16)
      return false;

   const int nstmts = tree_stmts(blk);
   for (int i = 0; i < nstmts; i++) {
      tree_t st = tree_stmt(blk, i);
      if (tree_kind(st) == T_PROCESS) {
         const loc_t *pl = tree_loc(st);
         if (pl->file_ref != loc->file_ref || loc->first_line < pl->first_line)
            continue;
         if (loc->first_line <= pl->first_line + pl->line_delta) {
            tb_append(tb, ':');
            tb_istr(tb, ident_downcase(tree_ident(st)));
            return true;
         }
         else if (open_end && pl->line_delta == DELTA_INVALID
                  && (*best_line == 0 || pl->first_line > *best_line)) {
            *best_line = pl->first_line;
            tb_rewind(best);
            tb_cat(best, tb_get(tb));
            tb_append(best, ':');
            tb_istr(best, ident_downcase(tree_ident(st)));
         }
      }
      else if (tree_kind(st) == T_BLOCK && tree_decls(st) > 0
               && tree_kind(tree_decl(st, 0)) == T_HIER) {
         tree_t unit = tree_ref(tree_decl(st, 0));
         if (unit != NULL && !is_design_unit(unit)
             && tree_kind(unit) != T_COMPONENT) {
            const size_t mark = tb_len(tb);
            tb_append(tb, ':');
            tb_istr(tb, ident_downcase(tree_ident(st)));
            if (find_island_proc_loc_r(st, loc, tb, depth + 1, open_end,
                                       best_line, best))
               return true;
            tb_trim(tb, mark);
         }
      }
   }
   return false;
}

static bool find_island_proc_loc(tree_t blk, const loc_t *loc, text_buf_t *tb)
{
   LOCAL_TEXT_BUF best = tb_new();
   unsigned best_line = 0;
   if (find_island_proc_loc_r(blk, loc, tb, 0, true, &best_line, best))
      return true;
   else if (best_line == 0)
      return false;
   tb_rewind(tb);
   tb_cat(tb, tb_get(best));
   return true;
}

// The process named by the last stack trace of an RTL island function
static __thread ident_t last_island_proc = NULL;
static __thread const char *active_island_proc_suffix = NULL;

ident_t jit_last_island_proc(void)
{
   return last_island_proc;
}

void jit_set_island_proc_suffix(const char *suffix)
{
   active_island_proc_suffix = suffix;
}

static void jit_emit_trace(diag_t *d, const loc_t *loc, object_t *enclosing,
                           const char *symbol)
{
   tree_t tree = tree_from_object(enclosing);
   if (tree != NULL) {
      switch (tree_kind(tree)) {
      case T_PROCESS:
         {
            rt_proc_t *proc = get_active_proc();
            ident_t name = proc ? proc->name : tree_ident(tree);
            diag_trace(d, loc, "Process$$ %pi", name);
         }
         break;
      case T_ATTR_SPEC:
         assert(ident_casecmp(tree_ident(tree), well_known(W_FOREIGN)));
         diag_trace(d, loc, "Subprogram$$ %pT", tree_type(tree_ref(tree)));
         break;
      case T_FUNC_BODY:
      case T_FUNC_DECL:
         diag_trace(d, loc, "Function$$ %pT", tree_type(tree));
         break;
      case T_PROC_BODY:
      case T_PROC_DECL:
         diag_trace(d, loc, "Procedure$$ %pT", tree_type(tree));
         break;
      case T_TYPE_DECL:
         if (strstr(symbol, "$value"))
            diag_trace(d, loc, "Attribute$$ %pI'VALUE", tree_ident(tree));
         else
            diag_trace(d, loc, "Type$$ %pI", tree_ident(tree));
         break;
      case T_BLOCK:
         if (symbol != NULL) {
            const char *tag = strstr(symbol, ".$vhdl_island_");
            const char *dot = tag != NULL ? strchr(symbol, '.') : NULL;
            if (dot != NULL && dot < tag) {
               LOCAL_TEXT_BUF tb = tb_new();
               for (const char *p = dot; p < tag; p++)
                  tb_append(tb, *p == '.' ? ':' : tolower_iso88591(*p));
               if (active_island_proc_suffix != NULL)
                  tb_cat(tb, active_island_proc_suffix);
               else
                  find_island_proc_loc(tree, loc, tb);
               diag_trace(d, loc, "Process$$ %s", tb_get(tb));
               last_island_proc = ident_new(tb_get(tb));
               break;
            }
         }
         diag_trace(d, loc, "Process$$ (init)");
         break;
      case T_PACKAGE:
      case T_PACK_BODY:
      case T_PACK_INST:
         diag_trace(d, loc, "Package$$ %pI", tree_ident(tree));
         break;
      case T_INERTIAL:
         diag_trace(d, loc, "Equivalent process");
         break;
      case T_TYPE_CONV:
         diag_trace(d, loc, "Type conversion %pT", tree_type(tree));
         break;
      case T_PARAM_DECL:
         diag_trace(d, loc, "Parameter %pI", tree_ident(tree));
         break;
      case T_PARAM:
         diag_trace(d, loc, "Port conversion");
         break;
      case T_ASSOC:
         diag_trace(d, loc, "Resolution wrapper");
         break;
      default:
         {
            const char *class = class_str(class_of(tree));
            diag_trace(d, loc, "%c%s %s", toupper_iso88591(class[0]),
                       class + 1, istr(tree_ident(tree)));
         }
         break;
      }
   }

   vlog_node_t v = vlog_from_object(enclosing);
   if (v != NULL) {
      switch (vlog_kind(v)) {
      case V_INITIAL:
         diag_trace(d, loc, "Initial procedure %pQ", vlog_ident(v));
         break;
      case V_ALWAYS:
         diag_trace(d, loc, "Always procedure %pQ", vlog_ident(v));
         break;
      case V_FINAL:
         diag_trace(d, loc, "Final procedure");
         break;
      case V_ASSIGN:
         diag_trace(d, loc, "Continuous assignment");
         break;
      case V_NET_DECL:
         diag_trace(d, loc, "Net %pQ", vlog_ident(v));
         break;
      case V_GATE_INST:
         diag_trace(d, loc, "Gate instance");
         break;
      case V_PORT_MAP:
         diag_trace(d, loc, "Port connection for %pQ",
                    vlog_ident(vlog_ref(v)));
         break;
      case V_INST_BODY:
         diag_trace(d, loc, "Instance %pQ", vlog_ident(v));
         break;
      case V_TCHECK:
         diag_trace(d, loc, "Timing check");
         break;
      case V_FUNC_DECL:
      case V_TASK_DECL:
      case V_CONSTRUCTOR:
      case V_CLASS_DECL:
      case V_NAMESPACE:
      case V_PACKAGE:
         diag_trace(d, loc, "%pQ", vlog_ident(v));
         break;
      default:   // Statement in a fork block
         diag_trace(d, loc, "Forked process");
      }
   }
}

void jit_lower_file(jit_t *j, jit_file_fn_t fn, void *ctx)
{
   jit_mutex_lock(&j->mir_lock);

   if (j->registry != NULL)
      unit_registry_lower_file(j->registry, fn, ctx);

   if (j->mir != NULL)
      mir_lower_file(j->mir, fn, ctx);

   jit_mutex_unlock(&j->mir_lock);
}

int jit_stack_depth(void)
{
   // Number of frames of jit_stack_trace without building them
   int count = 0;
   for (jit_anchor_t *a = jit_thread_local()->anchor; a; a = a->caller)
      count++;
   return count;
}

jit_stack_trace_t *jit_stack_trace(void)
{
   jit_thread_local_t *thread = jit_thread_local();

   int count = 0;
   for (jit_anchor_t *a = thread->anchor; a; a = a->caller)
      count++;

   jit_stack_trace_t *stack =
      xmalloc_flex(sizeof(jit_stack_trace_t), count, sizeof(jit_frame_t));
   stack->count = count;

   jit_frame_t *frame = stack->frames;
   for (jit_anchor_t *a = thread->anchor; a; a = a->caller, frame++) {
      frame->loc    = LOC_INVALID;
      frame->symbol = a->func->name;
      frame->object = NULL;

      jit_fill_irbuf(a->func);

      frame->object = a->func->object;

      // Scan backwards to find the last debug info
      assert(a->irpos < a->func->nirs);
      frame->loc = frame->object ? frame->object->loc : LOC_INVALID;
      for (jit_ir_t *ir = &(a->func->irbuf[a->irpos]);
           ir >= a->func->irbuf; ir--) {
         if (ir->op == J_DEBUG) {
            frame->loc = ir->arg1.loc;
            break;
         }
         else if (ir->target)
            break;
      }
   }

   return stack;
}

static void jit_diag_cb(diag_t *d, void *arg)
{
   jit_t *j = arg;

   last_island_proc = NULL;

   if (j == NULL || jit_is_shutdown(j)
       || jit_thread_local()->state != JIT_RUNNING)
      return;
   else if (j->silent) {
      diag_suppress(d, true);
      j->suppressed++;
      return;
   }

   jit_stack_trace_t *stack LOCAL = jit_stack_trace();

   // The innermost frame has no debug info before the operation that raised
   // the diagnostic so its location falls back to the declaration of the
   // subprogram or process: the diagnostic knows the statement
   const loc_t *dloc = diag_get_loc(d);
   if (stack->count > 0 && dloc != NULL && !loc_invalid_p(dloc)) {
      jit_frame_t *inner = &(stack->frames[0]);
      if (inner->object != NULL && inner->loc.first_line == inner->object->loc.first_line
          && inner->loc.first_column == inner->object->loc.first_column
          && inner->loc.file_ref == inner->object->loc.file_ref)
         inner->loc = *dloc;
   }

   for (int i = 0; i < stack->count; i++) {
      jit_frame_t *frame = &(stack->frames[i]);

      if (frame->object != NULL)
         jit_emit_trace(d, &(frame->loc), frame->object, istr(frame->symbol));
      else
         diag_trace(d, &(frame->loc), "%s", istr(frame->symbol));
   }
}

static void jit_transition(jit_thread_local_t *thread, jit_t *j,
                           jit_state_t from, jit_state_t to)
{
#ifdef DEBUG
   if (thread->state != from)
      fatal_trace("expected thread state %d but have %d", from, thread->state);
#endif

   thread->state = to;

   switch (to) {
   case JIT_RUNNING:
      if (from != JIT_RUNNING)
         thread->jit = j;
      else
         assert(thread->jit == j);
      break;
   case JIT_IDLE:
   case JIT_COMPILING:
      if (from == JIT_RUNNING)
         thread->jit = NULL;
      break;
   }
}

static bool jit_try_vcall(jit_t *j, jit_func_t *f, jit_scalar_t *args,
                          tlab_t *tlab)
{
   jit_thread_local_t *thread = jit_thread_local();
   const jit_state_t oldstate = thread->state;

   jit_transition(thread, j, oldstate, JIT_RUNNING);
   bool ok = jit_trampoline(thread, f, args, tlab);
   jit_transition(thread, j, JIT_RUNNING, oldstate);

   return ok;
}

static bool jit_try_warm_cached(jit_func_t *f, bool allow_threshold1)
{
   if (f->irbuf != NULL || thread_id() != 0 || jit_is_silent(f->jit))
      return false;

   jit_tier_t *tier = relaxed_load(&f->next_tier);
   if (tier == NULL || tier->plugin.cached == NULL)
      return false;

   if (unlikely(f->hint_pending))
      jit_check_hint(f);

   // A unit of the core engine that never reaches the threshold (it runs
   // only while the design settles after time zero, say) would have its
   // MIR read back and interpreted in every run: its code is looked up
   // once by the digest stored with the persisted MIR, which costs nothing
   // to compute, and is there when an earlier run compiled it in the
   // background (jit_pool_enqueue_cold)
   bool cold_probe = false;
   if (!f->was_hot && f->is_svcore && !f->cache_probed) {
      f->cache_probed = 1;
      cold_probe = jit_func_stored_mir_hash(f);
   }

   if (!f->was_hot && !cold_probe && (!allow_threshold1 || f->hotness > 1))
      return false;

   tier = atomic_xchg(&f->next_tier, NULL);
   if (tier == NULL)
      return false;

   const bool was_hot = f->was_hot;
   f->cold_tier = cold_probe;
   const bool hit = (*tier->plugin.cached)(f->jit, f->handle, tier->context);
   if (!hit)
      f->cold_tier = 0;
   if (hit) {
      f->hotness = 0;
      f->was_hot = 0;
      // Only what reached the threshold is hinted as hot: the elaboration
      // compiles the hinted units ahead of the run
      if (!was_hot && !cold_probe && tier->plugin.mark_hot != NULL)
         (*tier->plugin.mark_hot)(f->jit, f->handle, tier->context);
      return true;
   }

   store_release(&f->next_tier, tier);
   return false;
}

static void jit_unpack_args(jit_func_t *f, jit_scalar_t *args, va_list ap)
{
   if (!ffi_spec_valid(f->spec)) {
      (void)jit_try_warm_cached(f, true);
      if (!ffi_spec_valid(f->spec)
          && load_acquire(&f->state) != JIT_FUNC_READY)
         jit_fill_irbuf(f);  // Ensure FFI spec is set
   }

   int wptr = 0;
   for (int i = 1; ffi_spec_has(f->spec, i); i++) {
      switch (ffi_spec_get(f->spec, i)) {
      case FFI_POINTER:
         args[wptr++].pointer = va_arg(ap, void *);
         break;
      case FFI_FLOAT:
         args[wptr++].real = va_arg(ap, double);
         break;
      case FFI_UARRAY:
         args[wptr++].pointer = va_arg(ap, void *);
         args[wptr++].integer = va_arg(ap, int32_t);
         args[wptr++].integer = va_arg(ap, int32_t);
         break;
      case FFI_INT8:
      case FFI_INT16:
      case FFI_INT32:
         args[wptr++].integer = va_arg(ap, int32_t);
         break;
      case FFI_UINT8:
      case FFI_UINT16:
      case FFI_UINT32:
         args[wptr++].integer = va_arg(ap, uint32_t);
         break;
      default:
         args[wptr++].integer = va_arg(ap, int64_t);
         break;
      }
   }
}

bool jit_try_call(jit_t *j, jit_handle_t handle, jit_scalar_t *result, ...)
{
   va_list ap;
   va_start(ap, result);

   jit_func_t *f = jit_get_func(j, handle);

   jit_scalar_t args[JIT_MAX_ARGS];
   jit_unpack_args(f, args, ap);

   va_end(ap);

   tlab_t tlab = jit_null_tlab(j);
   if (!jit_try_vcall(j, f, args, &tlab))
      return false;

   *result = args[0];
   return true;
}

bool jit_try_call_tlab(jit_t *j, jit_handle_t handle, tlab_t *tlab,
                       jit_scalar_t *result, ...)
{
   va_list ap;
   va_start(ap, result);

   jit_func_t *f = jit_get_func(j, handle);

   jit_scalar_t args[JIT_MAX_ARGS];
   jit_unpack_args(f, args, ap);

   va_end(ap);

   if (!jit_try_vcall(j, f, args, tlab))
      return false;

   *result = args[0];
   return true;
}

jit_scalar_t jit_call(jit_t *j, jit_handle_t handle, ...)
{
   va_list ap;
   va_start(ap, handle);

   jit_func_t *f = jit_get_func(j, handle);

   jit_scalar_t args[JIT_MAX_ARGS];
   jit_unpack_args(f, args, ap);

   va_end(ap);

   tlab_t tlab = jit_null_tlab(j);

   if (!jit_try_vcall(j, f, args, &tlab))
      fatal_trace("call to %s failed", istr(jit_get_func(j, handle)->name));

   return args[0];
}

bool jit_fastcall(jit_t *j, jit_handle_t handle, jit_scalar_t *result,
                  jit_scalar_t p1, jit_scalar_t p2, tlab_t *tlab)
{
   jit_func_t *f = jit_get_func(j, handle);

   jit_scalar_t args[JIT_MAX_ARGS];
   args[0] = p1;
   args[1] = p2;

   if (!jit_try_vcall(j, f, args, tlab))
      return false;

   *result = args[0];
   return true;
}

bool jit_vfastcall(jit_t *j, jit_handle_t handle, const jit_scalar_t *inargs,
                   unsigned nargs, jit_scalar_t *results, unsigned nresults,
                   tlab_t *tlab)
{
   jit_func_t *f = jit_get_func(j, handle);

   jit_scalar_t args[JIT_MAX_ARGS];
   memcpy(args, inargs, nargs * sizeof(jit_scalar_t));

   if (!jit_try_vcall(j, f, args, tlab))
      return false;

   if (nresults > 0)
      memcpy(results, args, nresults * sizeof(jit_scalar_t));

   return true;
}

bool jit_call_closure(jit_t *j, ffi_closure_t *closure, jit_scalar_t *result,
                      jit_scalar_t arg, tlab_t *tlab)
{
   jit_func_t *f = jit_get_func(j, closure->handle);

   jit_scalar_t args[JIT_MAX_ARGS];
   assert(closure->nargs + 2 <= JIT_MAX_ARGS);
   if (likely(closure->nargs == 1)) {
      args[0] = closure->args[0];
      args[1] = arg;
   }
   else {
      memcpy(args, closure->args, closure->nargs * sizeof(jit_scalar_t));
      args[closure->nargs] = arg;
   }

   if (!jit_try_vcall(j, f, args, tlab))
      return false;

   *result = args[0];
   return true;
}

bool jit_run_guarded(jit_t *j, void (*fn)(void *), void *ctx)
{
   return jit_trampoline_guard(jit_thread_local(), fn, ctx);
}

void jit_call_closure_guarded(jit_t *j, ffi_closure_t *closure,
                              jit_scalar_t *result, jit_scalar_t arg,
                              tlab_t *tlab)
{
   jit_func_t *f = jit_get_func(j, closure->handle);

   jit_thread_local_t *thread = jit_thread_local();
   assert(thread->jmp_buf != NULL);
   assert(thread->guard_args != NULL);

   jit_scalar_t *args = thread->guard_args;
   if (likely(closure->nargs == 1)) {
      args[0] = closure->args[0];
      args[1] = arg;
   }
   else {
      assert(closure->nargs + 2 <= JIT_MAX_ARGS);
      memcpy(args, closure->args, closure->nargs * sizeof(jit_scalar_t));
      args[closure->nargs] = arg;
   }

   const jit_state_t oldstate = thread->state;
   jit_anchor_t *saved_anchor = thread->anchor;
   jit_t *saved_jit = thread->jit;
   thread->state = JIT_RUNNING;
   thread->jit = j;

   jit_entry_fn_t entry = jit_call_entry(f);
   (*entry)(f, NULL, args, tlab);

   thread->anchor = saved_anchor;
   thread->state = oldstate;
   thread->jit = saved_jit;

   *result = args[0];
}

void jit_fastcall_guarded(jit_t *j, jit_handle_t handle, jit_scalar_t *result,
                          jit_scalar_t p1, jit_scalar_t p2, tlab_t *tlab)
{
   jit_func_t *f = jit_get_func(j, handle);

   jit_thread_local_t *thread = jit_thread_local();
   assert(thread->jmp_buf != NULL);
   assert(thread->guard_args != NULL);

   jit_scalar_t *args = thread->guard_args;
   args[0] = p1;
   args[1] = p2;

   const jit_state_t oldstate = thread->state;
   jit_anchor_t *saved_anchor = thread->anchor;
   jit_t *saved_jit = thread->jit;
   thread->state = JIT_RUNNING;
   thread->jit = j;

   jit_entry_fn_t entry = jit_call_entry(f);
   (*entry)(f, NULL, args, tlab);

   thread->anchor = saved_anchor;
   thread->state = oldstate;
   thread->jit = saved_jit;

   *result = args[0];
}

// Inside a batch (jit_batch_begin): call HANDLE with the arguments
// already in ARGS (the batch argument array); results replace them
void jit_call_args_guarded(jit_t *j, jit_handle_t handle, jit_scalar_t *args,
                           tlab_t *tlab)
{
   jit_func_t *f = jit_get_func(j, handle);
   jit_entry_fn_t entry = jit_call_entry(f);
   (*entry)(f, NULL, args, tlab);
}

void jit_batch_begin(jit_t *j, jit_batch_ctx_t *ctx)
{
   jit_thread_local_t *thread = jit_thread_local();
   assert(thread->jmp_buf != NULL);
   assert(thread->guard_args != NULL);

   ctx->thread       = thread;
   ctx->saved_anchor = thread->anchor;
   ctx->saved_jit    = thread->jit;
   ctx->saved_state  = thread->state;
   ctx->args         = thread->guard_args;

   thread->state = JIT_RUNNING;
   thread->jit   = j;
}

void jit_batch_end(const jit_batch_ctx_t *ctx)
{
   jit_thread_local_t *thread = ctx->thread;
   thread->anchor = ctx->saved_anchor;
   thread->state  = (jit_state_t)ctx->saved_state;
   thread->jit    = ctx->saved_jit;
}

void *jit_try_resolve_native(jit_t *j, jit_handle_t handle,
                             jit_fast_entry_fn_t *entry_out)
{
   jit_func_t *f = jit_get_func(j, handle);
   func_state_t state = load_acquire(&f->state);
   if (state == JIT_FUNC_PLACEHOLDER && load_acquire(&f->entry) == jit_interp) {
      if (jit_try_warm_cached(f, false))
         state = load_acquire(&f->state);
   }
   if (state != JIT_FUNC_READY)
      return NULL;
   if (relaxed_load(&f->next_tier) != NULL)
      return NULL;
   jit_entry_fn_t entry = load_acquire(&f->entry);
   if (entry == NULL || entry == jit_interp)
      return NULL;
   // Do not cache the reopt stub of a huge function: wait until the O2
   // recompile replaces f->entry with the optimised entry point
   if (entry == relaxed_load(&f->reopt_stub))
      return NULL;
   *entry_out = (jit_fast_entry_fn_t)entry;
   return f;
}

void *jit_call_thunk(jit_t *j, vcode_unit_t unit, void *context,
                     thunk_result_fn_t fn, void *arg)
{
   assert(vcode_unit_kind(unit) == VCODE_UNIT_THUNK);

   jit_func_t *f = xcalloc(sizeof(jit_func_t));
   f->state  = JIT_FUNC_COMPILING;
   f->jit    = j;
   f->handle = JIT_HANDLE_INVALID;
   f->entry  = jit_interp;
   f->object = vcode_unit_object(unit);

   mir_unit_t *mu = mir_import(f->jit->mir, unit);
   jit_irgen(f, mu);
   mir_unit_free(mu);

   jit_scalar_t args[JIT_MAX_ARGS];
   args[0].pointer = context;

   tlab_t tlab = jit_null_tlab(j);

   void *user = NULL;
   if (jit_try_vcall(j, f, args, &tlab))
      user = (*fn)(args, arg);

   jit_free_func(f);
   return user;
}

void *jit_call_thunk2(jit_t *j, mir_unit_t *mu, void *context,
                      thunk_result_fn_t fn, void *arg)
{
   assert(mir_get_kind(mu) == MIR_UNIT_THUNK);

   jit_func_t *f = xcalloc(sizeof(jit_func_t));
   f->state  = JIT_FUNC_COMPILING;
   f->jit    = j;
   f->handle = JIT_HANDLE_INVALID;
   f->entry  = jit_interp;
   f->object = mir_get_object(mu);

   jit_irgen(f, mu);

   jit_scalar_t args[JIT_MAX_ARGS];
   args[0].pointer = context;

   tlab_t tlab = jit_null_tlab(j);

   void *user = NULL;
   if (jit_try_vcall(j, f, args, &tlab) && fn != NULL)
      user = (*fn)(args, arg);

   jit_free_func(f);
   return user;
}

tlab_t jit_null_tlab(jit_t *j)
{
   tlab_t t = { .mspace = j->mspace };
   return t;
}

unsigned jit_suppressed_count(jit_t *j)
{
   return j->suppressed;
}

bool jit_set_silent(jit_t *j, bool silent)
{
   const bool prev = j->silent;
   j->silent = silent;
   j->force_interp = silent || j->fold_limit;
   return prev;
}

bool jit_is_silent(jit_t *j)
{
   return j->silent;
}

bool jit_set_fold_limit(jit_t *j, bool active)
{
   const bool prev = j->fold_limit;
   j->fold_limit = active;
   j->force_interp = j->silent || active;
   return prev;
}

bool jit_has_fold_limit(jit_t *j)
{
   return j->fold_limit;
}

bool jit_interp_limited(jit_t *j)
{
   return j->force_interp;
}

void jit_reset_fold_backedges(jit_t *j)
{
   j->fold_backedges = 0;
}

bool jit_count_fold_backedge(jit_t *j)
{
   // Called once every INTERP_LOOP_WEIGHT (256) loop backedges during
   // silent/constant evaluation: 16384 * 256 = 4,194,304 iterations
   return ++(j->fold_backedges) <= 16384;
}

bool jit_fold_limit_hit(jit_t *j)
{
   return j->fold_backedges > 16384;
}

bool jit_force_interp(jit_func_t *f, jit_entry_fn_t entry)
{
   // Speculative constant folding relies on the depth guard in jit_interp
   // to stop unbounded recursion, which generated code does not have, so
   // run everything through the interpreter while folding silently
   return unlikely(f->jit->force_interp) && entry != jit_interp && !f->c_entry;
}

jit_entry_fn_t jit_call_entry(jit_func_t *f)
{
   jit_entry_fn_t entry = load_acquire(&f->entry);
   if (unlikely(f->jit->force_interp))
      return (entry != jit_interp && !f->c_entry) ? jit_interp : entry;
   return entry;
}

void jit_msg(const loc_t *where, diag_level_t level, const char *fmt, ...)
{
   diag_t *d = diag_new(level, where);

   va_list ap;
   va_start(ap, fmt);
   diag_vprintf(d, fmt, ap);
   va_end(ap);

   diag_emit(d);

   if (level == DIAG_FATAL)
      jit_abort_with_status(EXIT_FAILURE);
}

void jit_abort(void)
{
   jit_thread_local_t *thread = jit_thread_local();

   switch (thread->state) {
   case JIT_IDLE:
   case JIT_COMPILING:
      fatal_exit(1);
      break;
   case JIT_RUNNING:
      if (relaxed_load(&thread->jmp_buf) != NULL)
         jit_unwind(thread);
      else {
         const int code = atomic_load(&thread->jit->exit_status);
         fatal_exit(code);
      }
      break;
   }

   __builtin_unreachable();
}

void jit_abort_with_status(int code)
{
   assert(code != INT_MIN);

   jit_thread_local_t *thread = jit_thread_local();
   if (thread->jit != NULL)
      atomic_store(&(thread->jit->exit_status), code);

   jit_abort();
}

void jit_reset_exit_status(jit_t *j)
{
   atomic_store(&(j->exit_status), INT_MIN);
}

bool jit_exit_status(jit_t *j, int *status)
{
   if (j->exit_status != INT_MIN) {
      *status = j->exit_status;
      return true;
   }
   else
      return false;
}

static nvc_lock_t  jit_pools_lock = 0;
static jit_pool_t *jit_pools_head = NULL;
static bool        jit_pools_atexit_registered = false;

static void jit_pool_drain(jit_pool_t *pool)
{
   if (pool == NULL)
      return;

   // Opt-in (NVC_JIT_CACHE_DRAIN=<seconds>): when the simulation ends with
   // the code cache enabled, let the workers finish the compile queue so
   // that the next run finds those functions in the cache.  Without this,
   // every job still queued at exit is dropped and a design with many hot
   // functions needs a run per few seconds of compile work to warm up.
   if (!opt_get_int(OPT_JIT_CACHE) || jit_is_shutdown(pool->jit))
      return;

   const char *env = getenv("NVC_JIT_CACHE_DRAIN");
   const int secs = env != NULL ? atoi(env) : 0;
   if (secs <= 0)
      return;

   const uint64_t deadline = get_timestamp_us() + (uint64_t)secs * 1000000;
   for (;;) {
      jit_mutex_lock(&pool->mtx);
      const bool idle = pool->count == 0 && pool->spec_count == 0
         && pool->cold_count == 0 && pool->in_flight == 0;
      jit_mutex_unlock(&pool->mtx);

      if (idle || get_timestamp_us() >= deadline)
         break;

      usleep(2000);
   }
}

// How long to wait for a worker that is still compiling when the pool is
// stopped before abandoning it
#define JIT_POOL_GRACE_MS 200

static void jit_pool_stop_and_join(jit_pool_t *pool)
{
   if (pool == NULL)
      return;

   store_release(&pool->jit->shutdown, true);

   jit_mutex_lock(&pool->mtx);
   pool->stop  = true;
   pool->head  = 0;
   pool->tail  = 0;
   pool->count = 0;
   pool->spec_head  = 0;
   pool->spec_count = 0;
   pool->cold_head  = 0;
   pool->cold_count = 0;
   jit_cond_broadcast(&pool->cv);
   jit_mutex_unlock(&pool->mtx);

   // A compile by the code generator cannot be interrupted and its result
   // is no longer wanted (the simulation is over): rather than wait for it
   // the worker is left running, the JIT state it uses is kept alive and
   // the process ends without running static destructors
   const uint64_t deadline = get_timestamp_us() + JIT_POOL_GRACE_MS * 1000;
   for (;;) {
      bool all_done = true;
      jit_mutex_lock(&pool->mtx);
      for (unsigned i = 0; i < pool->nworkers; i++) {
         if (pool->workers[i] != NULL
             && !pool->done[thread_get_id(pool->workers[i])])
            all_done = false;
      }
      jit_mutex_unlock(&pool->mtx);

      if (all_done || get_timestamp_us() >= deadline)
         break;

      usleep(500);
   }

   for (unsigned i = 0; i < pool->nworkers; i++) {
      nvc_thread_t *t = pool->workers[i];
      if (t == NULL)
         continue;

      jit_mutex_lock(&pool->mtx);
      const bool done = pool->done[thread_get_id(t)];
      jit_mutex_unlock(&pool->mtx);

      if (!done && thread_abandon(t))
         pool->abandoned = true;
      else
         thread_join(t);

      pool->workers[i] = NULL;
   }
}

static void jit_pools_shutdown_atexit(void)
{
   if (thread_attached() && thread_id() != 0)
      return;

   jit_pool_t *list;
   {
      SCOPED_LOCK(jit_pools_lock);
      list = jit_pools_head;
      jit_pools_head = NULL;
   }

   for (jit_pool_t *p = list; p != NULL; p = p->next)
      jit_pool_drain(p);

   for (jit_pool_t *p = list; p != NULL; p = p->next)
      jit_pool_stop_and_join(p);
}

static void *jit_pool_worker(void *arg)
{
   mspace_stack_limit(MSPACE_CURRENT_FRAME);
   jit_init_thread();

   jit_pool_t *pool = arg;

   // With more than one worker the second one prefers the functions that
   // were hot in an earlier run, so those start compiling at their first
   // call while all workers still drain the current-hot queue whenever
   // there is no speculative work pending
   jit_mutex_lock(&pool->mtx);
   const unsigned id = pool->next_worker++;
   const bool prefer_spec = (pool->nworkers > 1 && id == 1);
   // The first worker of several never starts on a cold function, so a
   // function that turns hot is not kept waiting behind one
   const bool take_cold = (pool->nworkers == 1 || id != 0);
   jit_mutex_unlock(&pool->mtx);

   for (;;) {
      jit_mutex_lock(&pool->mtx);
      while (!pool->stop && pool->count == 0 && pool->spec_count == 0
             && (!take_cold || pool->cold_count == 0))
         jit_cond_wait(&pool->cv, &pool->mtx);

      if (pool->stop) {
         pool->done[thread_id()] = true;
         jit_mutex_unlock(&pool->mtx);
         jit_exit_thread();
         return NULL;
      }

      jit_job_t job;
      if (pool->count > 0 && (!prefer_spec || pool->spec_count == 0)) {
         job = pool->queue[pool->head];
         pool->head = (pool->head + 1u) & (pool->cap - 1u);
         pool->count--;
      }
      else if (pool->spec_count == 0) {
         // Functions of the core engine that were interpreted but are not
         // hot: compiled when there is nothing else to do, so that a later
         // run finds them in the code cache at their first call
         assert(take_cold && pool->cold_count > 0);
         jit_func_t *f = pool->cold[pool->cold_head];
         pool->cold_head = (pool->cold_head + 1u) & (pool->cold_cap - 1u);
         pool->cold_count--;
         job = (jit_job_t){
            .func = f,
            .tier = atomic_xchg(&f->next_tier, NULL),
            .prep = 3,
         };
         if (job.tier == NULL) {
            jit_mutex_unlock(&pool->mtx);
            continue;
         }
      }
      else {
         // Functions that were hot in an earlier run but are not in the
         // cache: compiled ahead of the threshold unless the main thread
         // has claimed them since
         jit_func_t *f = pool->spec[pool->spec_head];
         pool->spec_head = (pool->spec_head + 1u) & (pool->spec_cap - 1u);
         pool->spec_count--;
         job = (jit_job_t){
            .func = f,
            .tier = atomic_xchg(&f->next_tier, NULL),
            .spec = 1,
         };
         if (job.tier == NULL) {
            jit_mutex_unlock(&pool->mtx);
            continue;
         }
      }
      pool->in_flight++;
      jit_mutex_unlock(&pool->mtx);

      // Test hook: make every compile take this many milliseconds longer
      const char *slow = getenv("NVC_JIT_SLOW_COMPILE");
      if (slow != NULL && !jit_is_shutdown(job.func->jit))
         usleep(atoi(slow) * 1000);

      if (job.prep && !jit_is_shutdown(job.func->jit)) {
         // Ahead-of-time compile (jit_precompile): the main thread has not
         // generated IR, so ask the code cache by MIR key first
         jit_func_t *f = job.func;
         if (job.prep == 2 && job.tier->plugin.was_hot != NULL
             && !(*job.tier->plugin.was_hot)(f->jit, f->handle,
                                             job.tier->context)) {
            // Left for the run: compiled when it turns out hot there
            store_release(&f->next_tier, job.tier);
            goto done;
         }
         // A function that was interpreted without reaching the threshold
         // is compiled without optimisation, which is many times cheaper,
         // and compiled again the usual way if it ever turns hot
         if (job.prep == 3)
            f->cold_tier = 1;
         const bool hit = job.tier->plugin.cached != NULL
            && (*job.tier->plugin.cached)(f->jit, f->handle,
                                          job.tier->context);
         if (hit) {
            f->hotness = 0;
            relaxed_add(&job.tier->precompile_hits, 1);
         }
         else if (!jit_is_shutdown(f->jit)) {
            jit_fill_irbuf(f);
            if (jit_is_shutdown(f->jit) || f->irbuf == NULL)
               goto done;
            // Cold code counts the calls that were left before the
            // function would have been hot
            if (job.prep != 3)
               f->hotness = 0;
            (*job.tier->plugin.cgen)(f->jit, f->handle, job.tier->context);
         }
      }
      else if (!jit_is_shutdown(job.func->jit)) {
         (*job.tier->plugin.cgen)(job.func->jit, job.func->handle,
                                  job.tier->context);
         if (!job.spec && !jit_is_shutdown(job.func->jit)
             && job.tier->plugin.mark_hot != NULL)
            (*job.tier->plugin.mark_hot)(job.func->jit, job.func->handle,
                                         job.tier->context);
      }

   done:

      jit_mutex_lock(&pool->mtx);
      pool->in_flight--;
      jit_mutex_unlock(&pool->mtx);
   }
}

static jit_pool_t *jit_pool_ensure(jit_t *j)
{
   jit_pool_t *pool = load_acquire(&j->pool);
   if (likely(pool != NULL))
      return pool;

   SCOPED_LOCK(j->lock);
   if (j->pool != NULL)
      return j->pool;
   if (jit_is_shutdown(j))
      return NULL;

   const int req = opt_get_int(OPT_JIT_WORKERS);
   if (req <= 0)
      return NULL;

   const int sim_threads = MAX(1, opt_get_int(OPT_SIM_THREADS));
   const int budget = MAX(1, MAX_THREADS - sim_threads - 4);
   const unsigned nworkers = (unsigned)MIN(req, budget);

   pool = xcalloc(sizeof(jit_pool_t));
   pool->jit      = j;
   pool->nworkers = nworkers;
   pool->cap      = 64;
   pool->queue    = xcalloc_array(pool->cap, sizeof(jit_job_t));
   pool->workers  = xcalloc_array(nworkers, sizeof(nvc_thread_t *));
   jit_mutex_init(&pool->mtx);
   jit_cond_init(&pool->cv);

   {
      SCOPED_LOCK(jit_pools_lock);
      if (!jit_pools_atexit_registered) {
         atexit(jit_pools_shutdown_atexit);
         jit_pools_atexit_registered = true;
      }
      pool->next = jit_pools_head;
      jit_pools_head = pool;
   }

   for (unsigned i = 0; i < nworkers; i++)
      pool->workers[i] = thread_create(jit_pool_worker, pool, "jit %u", i + 1u);

   store_release(&j->pool, pool);
   return pool;
}

static void jit_pool_enqueue_job(jit_pool_t *pool, jit_job_t job)
{
   jit_mutex_lock(&pool->mtx);
   if (pool->stop || jit_is_shutdown(pool->jit)) {
      jit_mutex_unlock(&pool->mtx);
      return;
   }

   if (pool->count == pool->cap) {
      const unsigned newcap = pool->cap * 2u;
      jit_job_t *newq = xcalloc_array(newcap, sizeof(jit_job_t));
      const unsigned first = pool->cap - pool->head;
      memcpy(newq, pool->queue + pool->head, first * sizeof(jit_job_t));
      if (pool->head > 0)
         memcpy(newq + first, pool->queue, pool->head * sizeof(jit_job_t));
      free(pool->queue);
      pool->queue = newq;
      pool->head  = 0;
      pool->tail  = pool->count;
      pool->cap   = newcap;
   }

   pool->queue[pool->tail] = job;
   pool->tail = (pool->tail + 1u) & (pool->cap - 1u);
   pool->count++;
   jit_cond_signal(&pool->cv);
   jit_mutex_unlock(&pool->mtx);
}

static void jit_pool_enqueue(jit_pool_t *pool, jit_func_t *f, jit_tier_t *tier)
{
   jit_pool_enqueue_job(pool, (jit_job_t){ .func = f, .tier = tier });
}

static void jit_pool_enqueue_spec(jit_pool_t *pool, jit_func_t *f)
{
   jit_mutex_lock(&pool->mtx);
   if (pool->stop || jit_is_shutdown(pool->jit)) {
      jit_mutex_unlock(&pool->mtx);
      return;
   }

   if (pool->spec_count == pool->spec_cap) {
      const unsigned newcap = MAX(64, pool->spec_cap * 2u);
      jit_func_t **newq = xcalloc_array(newcap, sizeof(jit_func_t *));
      for (unsigned i = 0; i < pool->spec_count; i++)
         newq[i] = pool->spec[(pool->spec_head + i) & (pool->spec_cap - 1u)];
      free(pool->spec);
      pool->spec      = newq;
      pool->spec_head = 0;
      pool->spec_cap  = newcap;
   }

   const unsigned tail =
      (pool->spec_head + pool->spec_count) & (pool->spec_cap - 1u);
   pool->spec[tail] = f;
   pool->spec_count++;
   jit_cond_signal(&pool->cv);
   jit_mutex_unlock(&pool->mtx);
}

static void jit_pool_enqueue_cold(jit_func_t *f)
{
   // Called by the main thread the first time it interprets the MIR of a
   // core engine function.  The compile only fills the code cache for
   // later runs, so it is not started without one, and the function may
   // still reach the threshold and be compiled as hot in this run.
   jit_t *j = f->jit;
   jit_tier_t *tier = relaxed_load(&f->next_tier);
   if (tier == NULL || tier->plugin.cached == NULL || thread_id() != 0
       || !opt_get_int(OPT_JIT_CACHE) || !opt_get_int(OPT_JIT_ASYNC)
       || opt_get_int(OPT_JIT_WORKERS) <= 0 || jit_is_silent(j)
       || jit_is_shutdown(j))
      return;

   jit_pool_t *pool = jit_pool_ensure(j);
   if (pool == NULL)
      return;

   jit_mutex_lock(&pool->mtx);
   if (pool->stop || jit_is_shutdown(j)) {
      jit_mutex_unlock(&pool->mtx);
      return;
   }

   if (pool->cold_count == pool->cold_cap) {
      const unsigned newcap = MAX(64, pool->cold_cap * 2u);
      jit_func_t **newq = xcalloc_array(newcap, sizeof(jit_func_t *));
      for (unsigned i = 0; i < pool->cold_count; i++)
         newq[i] = pool->cold[(pool->cold_head + i) & (pool->cold_cap - 1u)];
      free(pool->cold);
      pool->cold      = newq;
      pool->cold_head = 0;
      pool->cold_cap  = newcap;
   }

   const unsigned tail =
      (pool->cold_head + pool->cold_count) & (pool->cold_cap - 1u);
   pool->cold[tail] = f;
   pool->cold_count++;
   // Not every worker takes cold functions: a signal could wake one that
   // does not and be lost
   jit_cond_broadcast(&pool->cv);
   jit_mutex_unlock(&pool->mtx);
}

static bool jit_pool_destroy(jit_t *j)
{
   jit_pool_t *pool = load_acquire(&j->pool);
   if (pool == NULL)
      return false;

   {
      SCOPED_LOCK(jit_pools_lock);
      for (jit_pool_t **pp = &jit_pools_head; *pp != NULL; pp = &((*pp)->next)) {
         if (*pp == pool) {
            *pp = pool->next;
            break;
         }
      }
   }

   jit_pool_stop_and_join(pool);
   if (pool->abandoned)
      return true;   // The worker still uses the pool

   assert(pool->in_flight == 0);

   jit_cond_destroy(&pool->cv);
   jit_mutex_destroy(&pool->mtx);
   free(pool->queue);
   free(pool->spec);
   free(pool->cold);
   free(pool->workers);
   free(pool);
   store_release(&j->pool, NULL);
   return false;
}

void jit_check_hint(jit_func_t *f)
{
   // Called by the main thread at the first call of a function that has
   // not reached the next tier yet (hint hashes only f->name)
   if (jit_is_silent(f->jit))
      return;   // Constant folding relies on the interpreter's depth guard

   f->hint_pending = 0;

   jit_tier_t *tier = relaxed_load(&f->next_tier);
   if (tier != NULL && (*tier->plugin.was_hot)(f->jit, f->handle,
                                               tier->context)) {
      f->was_hot = 1;
      f->hotness = 1;
   }
}

void jit_tier_up(jit_func_t *f)
{
   assert(f->hotness <= 0);

   if (jit_is_silent(f->jit)) {
      // Speculative constant folding relies on the depth guard in
      // jit_interp to stop unbounded recursion.  Native code has no such
      // guard and a compile thread may install it at any point, so the
      // outcome would depend on timing: stay in the interpreter and tier
      // up at the next call outside constant folding
      f->hotness = 1;
      return;
   }

   jit_tier_t *tier = atomic_xchg(&f->next_tier, NULL);
   if (tier == NULL)
      return;

   f->hotness = 0;

   // Try MIR-keyed cache lookup before paying for IR generation
   if (f->irbuf == NULL && tier->plugin.cached != NULL
       && (*tier->plugin.cached)(f->jit, f->handle, tier->context)) {
      const bool was_hot = f->was_hot;
      f->was_hot = 0;
      if (!was_hot && tier->plugin.mark_hot != NULL)
         (*tier->plugin.mark_hot)(f->jit, f->handle, tier->context);
      return;
   }

   if (load_acquire(&f->state) != JIT_FUNC_READY || f->irbuf == NULL)
      jit_fill_irbuf(f);

   const bool async = opt_get_int(OPT_JIT_ASYNC)
      && opt_get_int(OPT_JIT_WORKERS) > 0;

   if (f->was_hot) {
      const bool hit = tier->plugin.cached != NULL
         && (*tier->plugin.cached)(f->jit, f->handle, tier->context);
      f->was_hot = 0;
      if (hit)
         return;

      // Not in the cache: this call counts towards the threshold, so the
      // compile queue stays ordered by what is hot in this run, and a
      // second compile thread compiles it before that
      if ((f->hotness = tier->threshold - 1) > 0) {
         store_release(&f->next_tier, tier);
         jit_pool_t *pool = async ? jit_pool_ensure(f->jit) : NULL;
         if (pool != NULL)
            jit_pool_enqueue_spec(pool, f);
         return;
      }
      f->hotness = 0;
   }

   if (async) {
      jit_pool_t *pool = jit_pool_ensure(f->jit);
      if (pool != NULL) {
         jit_pool_enqueue(pool, f, tier);
         return;
      }
   }

   if (!jit_is_shutdown(f->jit)) {
      (*tier->plugin.cgen)(f->jit, f->handle, tier->context);
      if (!jit_is_shutdown(f->jit) && tier->plugin.mark_hot != NULL)
         (*tier->plugin.mark_hot)(f->jit, f->handle, tier->context);
   }
}

unsigned jit_precompile(jit_t *j, const ident_t *names, unsigned count,
                        unsigned nworkers, bool hot_only, unsigned *hits)
{
   // Compile the named functions on nworkers threads and wait for them, so
   // that they are in the code cache when the simulation starts.  A function
   // already in the cache is only looked up.  Returns the number queued.
   if (hits != NULL)
      *hits = 0;

   jit_tier_t *tier = j->tiers;
   if (tier == NULL || count == 0 || nworkers == 0
       || !opt_get_int(OPT_JIT_CACHE) || jit_is_shutdown(j))
      return 0;

   unsigned local_hits = 0;
   unsigned queued = 0;
   jit_pool_t *pool = NULL;
   for (unsigned i = 0; i < count; i++) {
      jit_func_t *f = jit_get_func(j, jit_lazy_compile(j, names[i]));
      if (hot_only && tier->plugin.was_hot != NULL
          && !(*tier->plugin.was_hot)(j, f->handle, tier->context))
         continue;
      if (tier->plugin.cached_exists != NULL
          && (*tier->plugin.cached_exists)(j, f->handle, tier->context)) {
         local_hits++;
         continue;
      }
      if (atomic_xchg(&f->next_tier, NULL) == NULL)
         continue;   // Already compiled, queued or not eligible
      if (pool == NULL) {
         const int saved = opt_get_int(OPT_JIT_WORKERS);
         opt_set_int(OPT_JIT_WORKERS, (int)nworkers);
         pool = jit_pool_ensure(j);
         opt_set_int(OPT_JIT_WORKERS, saved);
         if (pool == NULL)
            break;
      }
      jit_pool_enqueue_job(pool, (jit_job_t){
            .func = f, .tier = tier, .prep = 1 });
      queued++;
   }

   if (pool != NULL) {
      for (;;) {
         jit_mutex_lock(&pool->mtx);
         const bool idle = pool->count == 0 && pool->in_flight == 0;
         jit_mutex_unlock(&pool->mtx);
         if (idle)
            break;
         usleep(1000);
      }
   }

   if (hits != NULL)
      *hits = local_hits + relaxed_load(&tier->precompile_hits);
   return queued;
}

void jit_enqueue_async(jit_t *j, jit_handle_t handle)
{
   jit_tier_t *tier = j->tiers;
   if (tier == NULL || jit_is_shutdown(j))
      return;

   jit_func_t *f = jit_get_func(j, handle);
   if (atomic_xchg(&f->next_tier, NULL) == NULL)
      return;

   jit_pool_t *pool = opt_get_int(OPT_JIT_ASYNC) ? jit_pool_ensure(j) : NULL;
   if (pool != NULL)
      jit_pool_enqueue_job(pool, (jit_job_t){
            .func = f, .tier = tier, .prep = 1 });
   else
      store_release(&f->next_tier, tier);
}

void jit_tier_recompile(jit_func_t *f,
                        void (*cgen)(jit_t *, jit_handle_t, void *))
{
   // Compile a function again with the tier that compiled it, e.g. with
   // optimisation once unoptimised code for a huge function turns out hot
   jit_tier_t *tier = f->jit->tiers;
   for (; tier != NULL && tier->plugin.cgen != cgen; tier = tier->next)
      ;

   if (tier == NULL || jit_is_shutdown(f->jit))
      return;

   if (load_acquire(&f->state) != JIT_FUNC_READY || f->irbuf == NULL)
      jit_fill_irbuf(f);

   if (opt_get_int(OPT_JIT_ASYNC) && opt_get_int(OPT_JIT_WORKERS) > 0) {
      jit_pool_t *pool = jit_pool_ensure(f->jit);
      if (pool != NULL) {
         jit_pool_enqueue(pool, f, tier);
         return;
      }
   }

   (*cgen)(f->jit, f->handle, tier->context);
}

void *jit_find_tier_context(jit_t *j, void (*cgen)(jit_t *, jit_handle_t, void *))
{
   if (j == NULL)
      return NULL;
   for (jit_tier_t *t = j->tiers; t != NULL; t = t->next) {
      if (t->plugin.cgen == cgen)
         return t->context;
   }
   return NULL;
}

void jit_add_tier(jit_t *j, int threshold, const jit_plugin_t *plugin)
{
   assert(threshold > 0);

   jit_tier_t *t = xcalloc(sizeof(jit_tier_t));
   t->next      = j->tiers;
   t->threshold = threshold;
   t->plugin    = *plugin;
   t->context   = (*plugin->init)(j);

   j->tiers = t;
}

ident_t jit_get_name(jit_t *j, jit_handle_t handle)
{
   return jit_get_func(j, handle)->name;
}

object_t *jit_get_object(jit_t *j, jit_handle_t handle)
{
   jit_func_t *f = jit_get_func(j, handle);
   if (f->object == NULL)
      jit_fill_irbuf(f);
   return f->object;
}

bool jit_writes_flags(jit_ir_t *ir)
{
   return ir->op == J_CMP || ir->op == J_FCMP
      || ir->op == J_CCMP || ir->op == J_FCCMP
      || (ir->op == J_ADD && ir->cc != JIT_CC_NONE)
      || (ir->op == J_SUB && ir->cc != JIT_CC_NONE)
      || (ir->op == J_MUL && ir->cc != JIT_CC_NONE)
      || (ir->op == MACRO_EXP && ir->cc != JIT_CC_NONE);
}

bool jit_reads_flags(jit_ir_t *ir)
{
   return (ir->op == J_JUMP && ir->cc != JIT_CC_NONE)
      || ir->op == J_CSET || ir->op == J_CSEL || ir->op == J_CCMP
      || ir->op == J_FCCMP;
}

jit_handle_t jit_assemble(jit_t *j, ident_t name, const char *text)
{
   jit_func_t *f = chash_get(j->index, name);
   if (f != NULL)
      return f->handle;

   {
      SCOPED_LOCK(j->lock);

      f = xcalloc(sizeof(jit_func_t));

      f->name      = name;
      f->state     = JIT_FUNC_READY;
      f->jit       = j;
      f->handle    = j->next_handle++;
      f->next_tier = j->tiers;
      f->hotness   = f->next_tier ? f->next_tier->threshold : 0;
      f->entry     = jit_interp;

      jit_install(j, f);
   }

   enum { LABEL, INS, CCSIZE, RESULT, ARG1, ARG2, NEWLINE, CP } state = LABEL;

   static const struct {
      const char *name;
      jit_op_t    op;
      int         nresult;
      int         nargs;
   } optab[] = {
      { "MOV",     J_MOV,        1, 1 },
      { "ADD",     J_ADD,        1, 2 },
      { "SUB",     J_SUB,        1, 2 },
      { "MUL",     J_MUL,        1, 2 },
      { "DIV",     J_DIV,        1, 2 },
      { "REM",     J_REM,        1, 2 },
      { "RECV",    J_RECV,       1, 1 },
      { "SEND",    J_SEND,       0, 2 },
      { "RET",     J_RET,        0, 0 },
      { "CMP",     J_CMP,        0, 2 },
      { "CCMP",    J_CCMP,       0, 2 },
      { "JUMP",    J_JUMP,       0, 1 },
      { "CSEL",    J_CSEL,       1, 2 },
      { "CSET",    J_CSET,       1, 0 },
      { "NOP",     J_NOP,        0, 0 },
      { "CLAMP",   J_CLAMP,      1, 1 },
      { "CALL",    J_CALL,       0, 1 },
      { "STORE",   J_STORE,      0, 2 },
      { "LOAD",    J_LOAD,       1, 1 },
      { "ULOAD",   J_ULOAD,      1, 1 },
      { "SHL",     J_SHL,        1, 2 },
      { "SHR",     J_SHR,        1, 2 },
      { "ASR",     J_ASR,        1, 2 },
      { "LEA",     J_LEA,        1, 1 },
      { "AND",     J_AND,        1, 2 },
      { "OR",      J_OR,         1, 2 },
      { "XOR",     J_XOR,        1, 2 },
      { "NOT",     J_NOT,        1, 1 },
      { "NEG",     J_NEG,        1, 1 },
      { "FADD",    J_FADD,       1, 2 },
      { "FSUB",    J_FSUB,       1, 2 },
      { "FMUL",    J_FMUL,       1, 2 },
      { "FDIV",    J_FDIV,       1, 2 },
      { "FNEG",    J_FNEG,       1, 1 },
      { "FCMP",    J_FCMP,       0, 2 },
      { "FCVTNS",  J_FCVTNS,     1, 1 },
      { "SCVTF",   J_SCVTF,      1, 1 },
      { "$EXIT",   MACRO_EXIT,   0, 1 },
      { "$COPY",   MACRO_COPY,   1, 2 },
      { "$MOVE",   MACRO_MOVE,   1, 2 },
      { "$CASE",   MACRO_CASE,   1, 2 },
      { "$SALLOC", MACRO_SALLOC, 1, 2 },
      { "$LALLOC", MACRO_LALLOC, 1, 1 },
      { "$BZERO",  MACRO_BZERO,  1, 1 },
      { "$MEMSET", MACRO_MEMSET, 1, 2 },
      { "$EXP",    MACRO_EXP,    1, 2 },
      { "$FEXP",   MACRO_FEXP,   1, 2 },
   };

   static const struct {
      const char *name;
      jit_cc_t    cc;
   } cctab[] = {
      { "T",  JIT_CC_T },
      { "F",  JIT_CC_F },
      { "EQ", JIT_CC_EQ },
      { "NE", JIT_CC_NE },
      { "O",  JIT_CC_O },
      { "NO", JIT_CC_NO },
      { "C",  JIT_CC_C },
      { "NC", JIT_CC_NC },
      { "LT", JIT_CC_LT },
      { "LE", JIT_CC_LE },
      { "GT", JIT_CC_GT },
      { "GE", JIT_CC_GE },
      { "ULT", JIT_CC_C },
      { "ULE", JIT_CC_NO },
      { "UGT", JIT_CC_O },
      { "UGE", JIT_CC_NC },
   };

   const unsigned bufsz = 128;
   f->irbuf = xcalloc_array(bufsz, sizeof(jit_ir_t));

   SCOPED_A(int) lpatch = AINIT;
   int *labels LOCAL = NULL, maxlabel = 0;
   jit_ir_t *ir = NULL;
   int nresult = 0, nargs = 0, cpoolptr = 0;
   char *copy LOCAL = xstrdup(text);
   for (char *tok = strtok(copy, " \r\t"); tok; tok = strtok(NULL, " \r\t")) {
   again:
      switch (state) {
      case LABEL:
         assert(f->nirs < bufsz);
         ir = &(f->irbuf[f->nirs++]);

         if (tok[0] == 'L' && isdigit((int)tok[1])) {
            char *eptr = NULL;
            const int lab = strtol(tok + 1, &eptr, 10);
            if (*eptr != ':')
               fatal_trace("cannot parse label '%s'", tok);

            if (lab > maxlabel) {
               maxlabel = next_power_of_2(lab);
               labels = xrealloc_array(labels, maxlabel + 1, sizeof(int));
            }

            ir->target = 1;
            labels[lab] = ir - f->irbuf;
            state = INS;
         }
         else if (isdigit((int)tok[1])) {
            state = CP;
            goto again;
         }
         else {
            state = INS;
            goto again;
         }
         break;

      case INS:
         {
            char *dot = strchr(tok, '.');
            if (dot != NULL)
               *dot++ = '\0';

            int ipos = 0;
            for (; ipos < ARRAY_LEN(optab)
                    && strcmp(optab[ipos].name, tok); ipos++);

            if (ipos == ARRAY_LEN(optab))
               fatal_trace("illegal instruction %s", tok);

            nargs = optab[ipos].nargs;
            nresult = optab[ipos].nresult;

            ir->op = optab[ipos].op;
            ir->size = JIT_SZ_UNSPEC;
            ir->result = JIT_REG_INVALID;

            if (dot != NULL) {
               tok = dot;
               state = CCSIZE;
               goto again;
            }

            state = nresult > 0 ? RESULT : (nargs > 0 ? ARG1 : NEWLINE);
         }
         break;

      case CCSIZE:
         {
            char *dot = strchr(tok, '.');
            if (dot != NULL)
               *dot++ = '\0';

            if (isdigit((int)tok[0])) {
               switch (atoi(tok)) {
               case 8: ir->size = JIT_SZ_8; break;
               case 16: ir->size = JIT_SZ_16; break;
               case 32: ir->size = JIT_SZ_32; break;
               case 64: ir->size = JIT_SZ_64; break;
               default:
                  fatal_trace("illegal operation size %s", tok);
               }
            }
            else {
               int cpos = 0;
               for (; cpos < ARRAY_LEN(cctab)
                       && strcmp(cctab[cpos].name, tok); cpos++)
                  ;

               if (cpos == ARRAY_LEN(cctab))
                  fatal_trace("illegal condition code %s", tok);

               ir->cc = cctab[cpos].cc;
            }

            if (dot != NULL) {
               tok = dot;
               state = CCSIZE;
               goto again;
            }

            state = nresult > 0 ? RESULT : (nargs > 0 ? ARG1 : NEWLINE);
         }
         break;

      case RESULT:
         if (tok[0] != 'R')
            fatal_trace("expected register name but got '%s'", tok);

         ir->result = atoi(tok + 1);
         f->nregs = MAX(ir->result + 1, f->nregs);
         state = nargs > 0 ? ARG1 : NEWLINE;
         break;

      case ARG1:
      case ARG2:
         {
            jit_value_t arg;
            size_t toklen = strlen(tok);
            if (tok[0] == 'R') {
               arg.kind = JIT_VALUE_REG;
               arg.reg  = atoi(tok + 1);
               f->nregs = MAX(arg.reg + 1, f->nregs);
            }
            else if (tok[0] == '#') {
               arg.kind  = JIT_VALUE_INT64;
               arg.int64 = strtoll(tok + 1, NULL, 0);
            }
            else if (tok[0] == '%') {
               arg.kind  = JIT_VALUE_DOUBLE;
               arg.dval = strtod(tok + 1, NULL);
            }
            else if (tok[0] == 'L') {
               APUSH(lpatch, ir - f->irbuf);
               arg.kind = JIT_VALUE_LABEL;
               arg.label = atoi(tok + 1);
            }
            else if (tok[0] == '[' && tok[1] == 'R') {
               char *eptr = NULL;
               arg.kind = JIT_ADDR_REG;
               arg.reg = strtol(tok + 2, &eptr, 0);
               if (*eptr == '+' || *eptr == '-')
                  arg.disp = strtol(eptr, &eptr, 0);
               else
                  arg.disp = 0;
               if (*eptr != ']')
                  fatal_trace("invalid address %s", tok);
               f->nregs = MAX(arg.reg + 1, f->nregs);
            }
            else if (tok[0] == '[' && tok[1] == 'C' && tok[2] == 'P') {
               char *eptr = NULL;
               arg.int64 = strtol(tok + 4, &eptr, 0);
               arg.kind = JIT_ADDR_CPOOL;
               if (tok[3] != '+' || *eptr != ']')
                  fatal_trace("invalid address %s", tok);
            }
            else if (tok[0] == '<' && tok[toklen - 1] == '>') {
               tok[toklen - 1] = '\0';
               arg.kind = JIT_VALUE_HANDLE;
               arg.handle = jit_lazy_compile(j, ident_new(tok + 1));
            }
            else if (tok[0] == '\n')
               fatal_trace("got newline, expecting argument");
            else
               fatal_trace("cannot parse argument '%s'", tok);

            if (state == ARG1)
               ir->arg1 = arg;
            else
               ir->arg2 = arg;

            state = state == ARG1 && nargs > 1 ? ARG2 : NEWLINE;
         }
         break;

      case NEWLINE:
         if (*tok != '\n')
            fatal_trace("expected newline, got '%s'", tok);
         if (ir->op == MACRO_SALLOC)
            f->framesz += ALIGN_UP(ir->arg2.int64, 8);
         state = LABEL;
         if (*++tok != '\0')
            goto again;
         break;

      case CP:
         {
            if (*tok == '\n' && *++tok == '\0')
               continue;

            char *eptr = NULL;
            unsigned long byte = strtoul(tok, &eptr, 16);
            if (*eptr != '\0' || byte >= 256)
               fatal_trace("invalid constant pool value '%s'", tok);

            if (f->cpool == NULL)
               f->cpool = xmalloc((f->cpoolsz = 64));
            else if (cpoolptr == f->cpoolsz)
               fatal_trace("constant pool overflow");

            f->cpool[cpoolptr++] = byte;
         }
         break;
      }
   }

   f->cpoolsz = cpoolptr;

   for (int i = 0; i < lpatch.count; i++) {
      jit_ir_t *ir = &(f->irbuf[lpatch.items[i]]);
      if (ir->arg1.kind == JIT_VALUE_LABEL)
         ir->arg1.label = labels[ir->arg1.label];
      else
         ir->arg2.label = labels[ir->arg2.label];
   }

   return f->handle;
}

bool jit_will_abort(jit_ir_t *ir)
{
   if (ir->op == MACRO_EXIT) {
      return ir->arg1.exit == JIT_EXIT_INDEX_FAIL
         || ir->arg1.exit == JIT_EXIT_OVERFLOW
         || ir->arg1.exit == JIT_EXIT_NULL_DEREF
         || ir->arg1.exit == JIT_EXIT_UNREACHABLE
         || ir->arg1.exit == JIT_EXIT_LENGTH_FAIL
         || ir->arg1.exit == JIT_EXIT_DIV_ZERO
         || ir->arg1.exit == JIT_EXIT_EXPONENT_FAIL
         || ir->arg1.exit == JIT_EXIT_RANGE_FAIL;
   }
   else
      return ir->op == J_TRAP;
}

void jit_interrupt(jit_t *j, jit_irq_fn_t fn, void *ctx)
{
   relaxed_store(&j->interrupt_ctx, ctx);
   if (!atomic_cas(&j->interrupt, NULL, fn))
      fatal_exit(1);
}

__attribute__((cold, noinline))
static void jit_handle_interrupt(jit_t *j)
{
   jit_irq_fn_t fn = load_acquire(&j->interrupt);
   if (!atomic_cas(&j->interrupt, fn, NULL))
      return;

   (*fn)(j, relaxed_load(&j->interrupt_ctx));
}

void jit_check_interrupt(jit_t *j)
{
   if (unlikely(relaxed_load(&j->interrupt) != NULL))
      jit_handle_interrupt(j);
}

void jit_reset(jit_t *j)
{
   SCOPED_LOCK(j->lock);

   for (int i = 0; i < j->next_handle; i++) {
      jit_func_t *f = j->funcs->items[i];
      if (f->privdata != MPTR_INVALID)
         *mptr_get(f->privdata) = NULL;
   }

   jit_reset_exit_status(j);
}

mir_context_t *jit_get_mir(jit_t *j)
{
   return j->mir;
}

void jit_get_stats(jit_t *j, unsigned *nfuncs, unsigned *nirfuncs,
                   size_t *irbytes)
{
   // Number of functions and the memory used by their intermediate code

   SCOPED_LOCK(j->lock);

   *nfuncs = j->next_handle;
   *nirfuncs = 0;
   *irbytes = 0;

   for (int i = 0; i < j->next_handle; i++) {
      jit_func_t *f = j->funcs->items[i];
      if (f->irbuf != NULL) {
         (*nirfuncs)++;
         *irbytes += f->nirs * sizeof(jit_ir_t);
      }
   }
}

jit_t *jit_for_thread(void)
{
   jit_thread_local_t *thread = jit_thread_local();

   if (unlikely(thread->jit == NULL))
      fatal_trace("thread not attached to JIT");

   return thread->jit;
}

jit_thread_local_t *jit_attach_thread(jit_anchor_t *anchor)
{
   jit_thread_local_t *thread = *jit_thread_local_ptr();
   assert(thread != NULL);

   thread->anchor = anchor;

   jit_check_interrupt(thread->jit);

   return thread;
}


#ifdef DEBUG
static bool tlab_on_list(linked_tlab_t *lt, linked_tlab_t *list)
{
   for (linked_tlab_t *it = list; it; it = it->next) {
      if (it == lt)
         return true;
   }

   return false;
}
#endif

tlab_t *tlab_acquire(jit_t *j)
{
   SCOPED_LOCK(j->lock);

   linked_tlab_t *lt = j->free_tlabs;
   if (lt == NULL) {
      lt = xmalloc(sizeof(linked_tlab_t) + TLAB_SIZE);
      lt->tlab.mspace = j->mspace;
   }
   else {
      assert(!tlab_on_list(lt, j->live_tlabs));
      assert(lt->prev == NULL);
      j->free_tlabs = lt->next;
   }

   lt->next = j->live_tlabs;
   lt->prev = NULL;

   if (j->live_tlabs != NULL) {
      assert(j->live_tlabs->prev == NULL);
      j->live_tlabs->prev = lt;
   }

   // Ensure proper starting alignment on 32-bit systems
   const size_t data_off = offsetof(tlab_t, data);
   lt->tlab.alloc = ALIGN_UP(data_off, sizeof(double)) - data_off;
   lt->tlab.limit = TLAB_SIZE - OVERRUN_MARGIN;
   lt->tlab.mem_dirty = 0;
   lt->tlab.quiet = NULL;

   // Publish only after every field is initialized so stop_world marks
   // cannot observe stale alloc/limit values
   store_release(&j->live_tlabs, lt);

   return &(lt->tlab);
}

void tlab_release(jit_t *j, tlab_t *t)
{
   if (t == NULL)
      return;

   SCOPED_LOCK(j->lock);

   linked_tlab_t *lt = container_of(t, linked_tlab_t, tlab);

   assert(t->alloc <= t->limit);
   assert(!tlab_on_list(lt, j->free_tlabs));
   assert(tlab_on_list(lt, j->live_tlabs));

   if (lt->prev == NULL)
      j->live_tlabs = lt->next;
   else {
      assert(lt->prev->next == lt);
      lt->prev->next = lt->next;
   }

   if (lt->next != NULL)
      lt->next->prev = lt->prev;

   assert(!tlab_on_list(lt, j->live_tlabs));

   lt->prev = NULL;
   lt->next = j->free_tlabs;
   j->free_tlabs = lt;
}

void *tlab_alloc(tlab_t *t, size_t size)
{
   assert(t->alloc <= t->limit);
   assert((t->alloc & (sizeof(double) - 1)) == 0);

   if ((size > 0 || t->limit > 0) && size <= t->limit
       && t->alloc <= t->limit - size) {
      void *p = t->data + t->alloc;
      t->alloc += ALIGN_UP(size, sizeof(double));
      return p;
   }
   else
      return mspace_alloc(t->mspace, size);
}

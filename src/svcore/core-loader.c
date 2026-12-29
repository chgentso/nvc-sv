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

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "svcore/core-loader.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <pthread.h>
#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
#include <sys/mman.h>
#define CORE_LOADER_USE_SLAB 1
#endif
#endif

#ifdef ENABLE_LLVM
#include <llvm-c/Core.h>
#include <llvm-c/Error.h>
#include <llvm-c/LLJIT.h>
#include <llvm-c/Orc.h>
#include <llvm-c/OrcEE.h>
#include <llvm-c/Support.h>
#include <llvm-c/Target.h>

#ifdef CORE_LOADER_USE_SLAB
#define CORE_SLAB_HUGE_ALIGN  ((size_t)2u * 1024u * 1024u)
#define CORE_SLAB_CODE_MIN    ((size_t)4u * 1024u * 1024u)
#define CORE_SLAB_CODE_ALIGN  ((size_t)64u)
#define CORE_SLAB_INIT_OFFSET ((size_t)0x8000u)

#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif

// Permanent RWX slabs keep each object's code, rodata, data, and stubs inside
// one contiguous 2 MB-aligned region (avoiding R_X86_64_PC32 / ADRP cross-slab
// splits and concurrent mprotect races while previously loaded kernels run).
typedef struct core_slab {
   struct core_slab *next;
   uint8_t          *base;
   size_t            cap;
   size_t            used;
   size_t            flushed;
} core_slab_t;

typedef struct {
   core_slab_t *slabs;
   int          obj_first_code;
} core_slab_pool_t;
#endif

struct core_loader {
   LLVMOrcLLJITRef                 lljit;
   LLVMOrcExecutionSessionRef      es;
   LLVMOrcSymbolStringPoolEntryRef entry_sym;
   unsigned long long              seq;
   char                            global_prefix;
#ifdef CORE_LOADER_USE_SLAB
   core_slab_pool_t                slabs;
#endif
#ifdef _WIN32
   CRITICAL_SECTION                lock;
#else
   pthread_mutex_t                 lock;
#endif
};

#ifdef _WIN32
static INIT_ONCE g_llvm_init_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK core_loader_init_target_cb(PINIT_ONCE once, PVOID param,
                                                PVOID *ctx)
{
   (void)once; (void)param; (void)ctx;
   LLVMInitializeNativeTarget();
   LLVMInitializeNativeAsmPrinter();
   LLVMLoadLibraryPermanently(NULL);
#if defined(__MINGW32__) && defined(__x86_64__)
   extern void ___chkstk_ms(void);
   LLVMAddSymbol("___chkstk_ms", (void *)(uintptr_t)&___chkstk_ms);
#endif
   return TRUE;
}

void core_loader_init_target(void)
{
   InitOnceExecuteOnce(&g_llvm_init_once, core_loader_init_target_cb,
                       NULL, NULL);
}

static inline void core_loader_lock_init(core_loader_t *ld)
{
   InitializeCriticalSection(&ld->lock);
}

static inline void core_loader_lock(core_loader_t *ld)
{
   EnterCriticalSection(&ld->lock);
}

static inline void core_loader_unlock(core_loader_t *ld)
{
   LeaveCriticalSection(&ld->lock);
}

static inline void core_loader_lock_destroy(core_loader_t *ld)
{
   DeleteCriticalSection(&ld->lock);
}
#else
static pthread_once_t g_llvm_init_once = PTHREAD_ONCE_INIT;

static void core_loader_init_target_cb(void)
{
   LLVMInitializeNativeTarget();
   LLVMInitializeNativeAsmPrinter();
   LLVMLoadLibraryPermanently(NULL);
#if defined(__MINGW32__) && defined(__x86_64__)
   extern void ___chkstk_ms(void);
   LLVMAddSymbol("___chkstk_ms", (void *)(uintptr_t)&___chkstk_ms);
#endif
}

void core_loader_init_target(void)
{
   pthread_once(&g_llvm_init_once, core_loader_init_target_cb);
}

static inline void core_loader_lock_init(core_loader_t *ld)
{
   pthread_mutex_init(&ld->lock, NULL);
}

static inline void core_loader_lock(core_loader_t *ld)
{
   pthread_mutex_lock(&ld->lock);
}

static inline void core_loader_unlock(core_loader_t *ld)
{
   pthread_mutex_unlock(&ld->lock);
}

static inline void core_loader_lock_destroy(core_loader_t *ld)
{
   pthread_mutex_destroy(&ld->lock);
}
#endif

static void core_loader_log_error(const char *what, LLVMErrorRef err)
{
   char *msg = LLVMGetErrorMessage(err);
   fprintf(stderr, "core-loader: %s: %s\n", what, msg ? msg : "unknown error");
   LLVMDisposeErrorMessage(msg);
}

static void core_loader_report_error(void *ctx, LLVMErrorRef err)
{
   (void)ctx;
   core_loader_log_error("ORC error", err);
}

#ifdef CORE_LOADER_USE_SLAB
static bool core_slab_align_up(size_t val, size_t align, size_t *out)
{
   if (align == 0u)
      align = 1u;
   // Round non-power-of-two alignments up to the next power of two.
   if ((align & (align - 1u)) != 0u) {
      size_t p = 1u;
      while (p < align) {
         if (p > SIZE_MAX / 2u)
            return false;
         p *= 2u;
      }
      align = p;
   }
   const size_t mask = align - 1u;
   if (val > SIZE_MAX - mask)
      return false;
   *out = (val + mask) & ~mask;
   return true;
}

static uint8_t *core_slab_map(size_t sz, int prot, int huge_align)
{
   if (huge_align) {
      if (sz > SIZE_MAX - CORE_SLAB_HUGE_ALIGN)
         return NULL;
      const size_t total = sz + CORE_SLAB_HUGE_ALIGN;
      const int map_prot = (prot & PROT_EXEC) ? (PROT_READ | PROT_WRITE) : prot;
      void *raw = mmap(NULL, total, map_prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
      if (raw == MAP_FAILED)
         return NULL;

      const uintptr_t raw_addr = (uintptr_t)raw;
      const uintptr_t aligned_addr =
         (raw_addr + CORE_SLAB_HUGE_ALIGN - 1u) & ~(CORE_SLAB_HUGE_ALIGN - 1u);
      const size_t lead = (size_t)(aligned_addr - raw_addr);
      const size_t trail = total - lead - sz;
      if (lead > 0)
         munmap(raw, lead);
      if (trail > 0)
         munmap((void *)(aligned_addr + sz), trail);

#ifdef MADV_HUGEPAGE
      (void)madvise((void *)aligned_addr, sz, MADV_HUGEPAGE);
#endif
      if (prot != map_prot && mprotect((void *)aligned_addr, sz, prot) != 0) {
         munmap((void *)aligned_addr, sz);
         return NULL;
      }
      return (uint8_t *)aligned_addr;
   }

   void *raw = mmap(NULL, sz, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
   return (raw == MAP_FAILED) ? NULL : (uint8_t *)raw;
}

static uint8_t *core_slab_alloc(core_slab_t **head, size_t size, size_t align,
                                size_t min_slab_sz, size_t map_align,
                                int prot, int huge_align)
{
   if (align < 1u)
      align = 1u;
   if (size == 0u)
      size = 1u;

   core_slab_t *s = *head;
   if (s != NULL) {
      size_t off = 0;
      if (core_slab_align_up(s->used, align, &off)
          && off <= s->cap && size <= s->cap - off) {
         s->used = off + size;
         return s->base + off;
      }
   }

   size_t start_off = 0;
   if (!core_slab_align_up(CORE_SLAB_INIT_OFFSET, align, &start_off))
      return NULL;
   if (size > SIZE_MAX - start_off)
      return NULL;
   size_t need = 0;
   if (!core_slab_align_up(start_off + size, map_align, &need))
      return NULL;
   const size_t cap = (need > min_slab_sz) ? need : min_slab_sz;
   uint8_t *mem = core_slab_map(cap, prot, huge_align);
   if (mem == NULL)
      return NULL;

   core_slab_t *ns = calloc(1, sizeof(*ns));
   if (ns == NULL) {
      munmap(mem, cap);
      return NULL;
   }
   ns->next    = *head;
   ns->base    = mem;
   ns->cap     = cap;
   ns->used    = start_off + size;
   ns->flushed = start_off;
   *head = ns;
   return mem + start_off;
}

static void core_slab_free_list(core_slab_t *head)
{
   while (head != NULL) {
      core_slab_t *next = head->next;
      if (head->base != NULL && head->cap > 0)
         munmap(head->base, head->cap);
      free(head);
      head = next;
   }
}

static void *core_slab_create_ctx(void *ctx_ctx)
{
   return ctx_ctx;
}

static void core_slab_notify_terminating(void *ctx_ctx)
{
   (void)ctx_ctx;
}

static void core_slab_destroy(void *ctx)
{
   (void)ctx;
}

static uint8_t *core_slab_alloc_code(void *ctx, uintptr_t size,
                                     unsigned alignment, unsigned section_id,
                                     const char *section_name)
{
   (void)section_id; (void)section_name;
   core_loader_t *ld = (core_loader_t *)ctx;
   size_t align = (alignment > 16u) ? (size_t)alignment : (size_t)16u;
   if (ld->slabs.obj_first_code) {
      if (align < CORE_SLAB_CODE_ALIGN)
         align = CORE_SLAB_CODE_ALIGN;
      ld->slabs.obj_first_code = 0;
   }
   return core_slab_alloc(&ld->slabs.slabs, (size_t)size, align,
                          CORE_SLAB_CODE_MIN, CORE_SLAB_HUGE_ALIGN,
                          PROT_READ | PROT_WRITE | PROT_EXEC, 1);
}

static uint8_t *core_slab_alloc_data(void *ctx, uintptr_t size,
                                     unsigned alignment, unsigned section_id,
                                     const char *section_name,
                                     LLVMBool is_read_only)
{
   (void)section_id; (void)section_name; (void)is_read_only;
   core_loader_t *ld = (core_loader_t *)ctx;
   // Allocate data/rodata from the same RWX slab as code so RIP-relative
   // R_X86_64_PC32 / ADRP relocations inside an object stay tightly within
   // the same slab (never straddling distant mmap regions or guard holes).
   const size_t align = (alignment > 16u) ? (size_t)alignment : (size_t)16u;
   return core_slab_alloc(&ld->slabs.slabs, (size_t)size, align,
                          CORE_SLAB_CODE_MIN, CORE_SLAB_HUGE_ALIGN,
                          PROT_READ | PROT_WRITE | PROT_EXEC, 1);
}

static bool core_slab_reserve_for_obj(core_slab_pool_t *pool, size_t obj_sz)
{
   // Ensure the object's code, rodata, data, and stubs fit in one slab so
   // intra-object small-code-model relocations cannot cross slab boundaries.
   const size_t est = (obj_sz > (size_t)(SIZE_MAX / 4u - 65536u))
      ? obj_sz : (obj_sz * 4u + 65536u);
   core_slab_t *s = pool->slabs;
   if (s != NULL) {
      size_t off = 0;
      if (core_slab_align_up(s->used, CORE_SLAB_CODE_ALIGN, &off)
          && off <= s->cap && est <= s->cap - off)
         return true;
   }
   if (est > SIZE_MAX - CORE_SLAB_INIT_OFFSET)
      return false;
   size_t need = 0;
   if (!core_slab_align_up(est + CORE_SLAB_INIT_OFFSET, CORE_SLAB_HUGE_ALIGN,
                           &need))
      return false;
   const size_t cap = (need > CORE_SLAB_CODE_MIN) ? need : CORE_SLAB_CODE_MIN;
   uint8_t *mem = core_slab_map(cap, PROT_READ | PROT_WRITE | PROT_EXEC, 1);
   if (mem == NULL)
      return false;
   core_slab_t *ns = calloc(1, sizeof(*ns));
   if (ns == NULL) {
      munmap(mem, cap);
      return false;
   }
   ns->next = pool->slabs;
   ns->base = mem;
   ns->cap  = cap;
   // Offset initial placement past offset 0 so hot svcore kernels do not
   // alias jit-code's 2MB-aligned offset-0 pages in BTB / L1i sets.
   ns->used    = CORE_SLAB_INIT_OFFSET;
   ns->flushed = CORE_SLAB_INIT_OFFSET;
   pool->slabs = ns;
   return true;
}

static LLVMBool core_slab_finalize(void *ctx, char **err_msg)
{
   (void)err_msg;
   core_loader_t *ld = (core_loader_t *)ctx;
#if defined(__aarch64__)
   for (core_slab_t *s = ld->slabs.slabs; s != NULL; s = s->next) {
      if (s->used > s->flushed) {
         __builtin___clear_cache((char *)s->base + s->flushed,
                                 (char *)s->base + s->used);
         s->flushed = s->used;
      }
   }
#else
   (void)ld;
#endif
   return 0;
}

static LLVMOrcObjectLayerRef core_loader_create_obj_layer(
   void *ctx, LLVMOrcExecutionSessionRef es, const char *triple)
{
   (void)triple;
   return LLVMOrcCreateRTDyldObjectLinkingLayerWithMCJITMemoryManagerLikeCallbacks(
      es, ctx,
      core_slab_create_ctx,
      core_slab_notify_terminating,
      core_slab_alloc_code,
      core_slab_alloc_data,
      core_slab_finalize,
      core_slab_destroy);
}
#elif defined(_WIN32)
static LLVMOrcObjectLayerRef core_loader_create_obj_layer(
   void *ctx, LLVMOrcExecutionSessionRef es, const char *triple)
{
   (void)ctx;
   (void)triple;
   LLVMOrcObjectLayerRef layer = NULL;
   LLVMErrorRef err =
      LLVMOrcCreateObjectLinkingLayerWithInProcessMemoryManager(&layer, es);
   if (err == NULL && layer != NULL)
      return layer;
   if (err != NULL)
      core_loader_log_error(
         "LLVMOrcCreateObjectLinkingLayerWithInProcessMemoryManager", err);
   return LLVMOrcCreateRTDyldObjectLinkingLayerWithSectionMemoryManagerReserveAlloc(
      es, 1);
}
#endif

core_loader_t *core_loader_new(void)
{
   core_loader_init_target();

   core_loader_t *ld = calloc(1, sizeof(*ld));
   if (ld == NULL)
      return NULL;

   // LLVMOrcCreateLLJIT always consumes builder ownership, even on failure.
   LLVMOrcLLJITBuilderRef builder = LLVMOrcCreateLLJITBuilder();
#if defined(CORE_LOADER_USE_SLAB) || defined(_WIN32)
   LLVMOrcLLJITBuilderSetObjectLinkingLayerCreator(
      builder, core_loader_create_obj_layer, ld);
#endif
   LLVMErrorRef err = LLVMOrcCreateLLJIT(&ld->lljit, builder);
   if (err != NULL) {
      core_loader_log_error("LLVMOrcCreateLLJIT", err);
      free(ld);
      return NULL;
   }

   ld->es = LLVMOrcLLJITGetExecutionSession(ld->lljit);
   ld->global_prefix = LLVMOrcLLJITGetGlobalPrefix(ld->lljit);

   LLVMOrcExecutionSessionSetErrorReporter(ld->es, core_loader_report_error,
                                           NULL);

   ld->entry_sym = LLVMOrcLLJITMangleAndIntern(ld->lljit, "__nvc_entry");
   core_loader_lock_init(ld);
   return ld;
}

static LLVMErrorRef core_loader_sym_gen(
   LLVMOrcDefinitionGeneratorRef gen_obj, void *ctx,
   LLVMOrcLookupStateRef *lookup_state, LLVMOrcLookupKind kind,
   LLVMOrcJITDylibRef jd, LLVMOrcJITDylibLookupFlags jd_lookup_flags,
   LLVMOrcCLookupSet lookup_set, size_t lookup_set_size)
{
   (void)gen_obj; (void)lookup_state; (void)kind; (void)jd_lookup_flags;
   if (lookup_set == NULL || lookup_set_size == 0)
      return LLVMErrorSuccess;

   core_loader_t *ld = (core_loader_t *)ctx;
   LLVMOrcCSymbolMapPairs pairs = calloc(lookup_set_size, sizeof(*pairs));
   if (pairs == NULL)
      return LLVMErrorSuccess;

   size_t n = 0;
   for (size_t i = 0; i < lookup_set_size; i++) {
      LLVMOrcSymbolStringPoolEntryRef sym = lookup_set[i].Name;
      if (sym == NULL)
         continue;
      const char *name = LLVMOrcSymbolStringPoolEntryStr(sym);
      if (name == NULL)
         continue;
      const char *unmangled = name;
      if (ld->global_prefix != '\0' && unmangled[0] == ld->global_prefix)
         unmangled++;

      void *addr = LLVMSearchForAddressOfSymbol(unmangled);
      if (addr == NULL)
         continue;

      LLVMOrcRetainSymbolStringPoolEntry(sym);
      pairs[n].Name = sym;
      pairs[n].Sym.Address = (LLVMOrcExecutorAddress)(uintptr_t)addr;
      pairs[n].Sym.Flags.GenericFlags = LLVMJITSymbolGenericFlagsExported;
      pairs[n].Sym.Flags.TargetFlags = 0;
      n++;
   }

   LLVMErrorRef err = LLVMErrorSuccess;
   if (n > 0) {
      // LLVMOrcAbsoluteSymbols consumes the retained Name entries.
      LLVMOrcMaterializationUnitRef mu = LLVMOrcAbsoluteSymbols(pairs, n);
      err = LLVMOrcJITDylibDefine(jd, mu);
      if (err != NULL)
         LLVMOrcDisposeMaterializationUnit(mu);
   }
   free(pairs);
   return err;
}

typedef struct {
   int                    done;
   LLVMOrcExecutorAddress addr;
   LLVMErrorRef           err;
} core_loader_lookup_t;

static void core_loader_lookup_cb(LLVMErrorRef err,
                                  LLVMOrcCSymbolMapPairs result,
                                  size_t num_pairs, void *ctx)
{
   core_loader_lookup_t *lc = (core_loader_lookup_t *)ctx;
   lc->done = 1;
   if (err != NULL) {
      lc->err = err;
      return;
   }
   if (num_pairs > 0 && result != NULL)
      lc->addr = result[0].Sym.Address;
}

void *core_loader_load_obj(core_loader_t *ld, const char *name,
                           const void *obj_data, size_t obj_sz)
{
   if (ld == NULL || obj_data == NULL || obj_sz == 0)
      return NULL;

   core_loader_lock(ld);
#ifdef CORE_LOADER_USE_SLAB
   ld->slabs.obj_first_code = 1;
   if (!core_slab_reserve_for_obj(&ld->slabs, obj_sz)) {
      core_loader_unlock(ld);
      return NULL;
   }
#endif

   char jd_name[64];
   snprintf(jd_name, sizeof(jd_name), "svcore_%llu", ++ld->seq);
   LLVMOrcJITDylibRef jd =
      LLVMOrcExecutionSessionCreateBareJITDylib(ld->es, jd_name);

   // Attach a lightweight custom symbol generator backed by the process table
   // initialized once in core_loader_init_target_cb (no per-object dlopen).
   LLVMOrcDefinitionGeneratorRef gen =
      LLVMOrcCreateCustomCAPIDefinitionGenerator(core_loader_sym_gen, ld, NULL);
   if (gen != NULL)
      LLVMOrcJITDylibAddGenerator(jd, gen);

   LLVMMemoryBufferRef membuf = LLVMCreateMemoryBufferWithMemoryRangeCopy(
      (const char *)obj_data, obj_sz, name != NULL ? name : "svcore_obj");
   // LLVMOrcLLJITAddObjectFile takes ownership of membuf on all paths.
   LLVMErrorRef err = LLVMOrcLLJITAddObjectFile(ld->lljit, jd, membuf);
   if (err != NULL) {
      core_loader_log_error("LLVMOrcLLJITAddObjectFile", err);
      core_loader_unlock(ld);
      return NULL;
   }

   // Lookup retains ownership of each symbol Name passed in the lookup set.
   LLVMOrcRetainSymbolStringPoolEntry(ld->entry_sym);
   LLVMOrcCJITDylibSearchOrderElement search_order[2] = {
      { jd, LLVMOrcJITDylibLookupFlagsMatchExportedSymbolsOnly },
      { NULL, 0 },
   };
   LLVMOrcCLookupSetElement symbols[2] = {
      { ld->entry_sym, LLVMOrcSymbolLookupFlagsRequiredSymbol },
      { NULL, 0 },
   };
   core_loader_lookup_t lc = { 0, 0, NULL };
   LLVMOrcExecutionSessionLookup(ld->es, LLVMOrcLookupKindStatic,
                                 search_order, 1,
                                 symbols, 1,
                                 core_loader_lookup_cb, &lc);

   core_loader_unlock(ld);

   if (lc.err != NULL) {
      core_loader_log_error("LLVMOrcExecutionSessionLookup", lc.err);
      return NULL;
   }
   if (!lc.done || lc.addr == 0)
      return NULL;

   return (void *)(uintptr_t)lc.addr;
}

void core_loader_free(core_loader_t *ld)
{
   if (ld == NULL)
      return;

   if (ld->entry_sym != NULL)
      LLVMOrcReleaseSymbolStringPoolEntry(ld->entry_sym);
   if (ld->lljit != NULL) {
      LLVMErrorRef err = LLVMOrcDisposeLLJIT(ld->lljit);
      if (err != NULL)
         core_loader_log_error("LLVMOrcDisposeLLJIT", err);
   }
#ifdef CORE_LOADER_USE_SLAB
   core_slab_free_list(ld->slabs.slabs);
#endif
   core_loader_lock_destroy(ld);
   free(ld);
}

#else

void core_loader_init_target(void)
{
}

core_loader_t *core_loader_new(void)
{
   return NULL;
}

void *core_loader_load_obj(core_loader_t *ld, const char *name,
                           const void *obj_data, size_t obj_sz)
{
   (void)ld; (void)name; (void)obj_data; (void)obj_sz;
   return NULL;
}

void core_loader_free(core_loader_t *ld)
{
   (void)ld;
}

#endif  // ENABLE_LLVM

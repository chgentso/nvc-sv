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

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

#ifdef ENABLE_LLVM
#include <llvm-c/Core.h>
#include <llvm-c/Error.h>
#include <llvm-c/LLJIT.h>
#include <llvm-c/Orc.h>
#include <llvm-c/Target.h>

struct core_loader {
   LLVMOrcLLJITRef                 lljit;
   LLVMOrcExecutionSessionRef      es;
   LLVMOrcJITDylibRef              main_jd;
   LLVMOrcSymbolStringPoolEntryRef entry_sym;
   unsigned long long              seq;
   char                            global_prefix;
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
   return TRUE;
}

static void core_loader_init_target(void)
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
}

static void core_loader_init_target(void)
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

core_loader_t *core_loader_new(void)
{
   core_loader_init_target();

   core_loader_t *ld = calloc(1, sizeof(*ld));
   if (ld == NULL)
      return NULL;

   // LLVMOrcCreateLLJIT always consumes builder ownership, even on failure.
   LLVMOrcLLJITBuilderRef builder = LLVMOrcCreateLLJITBuilder();
   LLVMErrorRef err = LLVMOrcCreateLLJIT(&ld->lljit, builder);
   if (err != NULL) {
      core_loader_log_error("LLVMOrcCreateLLJIT", err);
      free(ld);
      return NULL;
   }

   ld->es = LLVMOrcLLJITGetExecutionSession(ld->lljit);
   ld->main_jd = LLVMOrcLLJITGetMainJITDylib(ld->lljit);
   ld->global_prefix = LLVMOrcLLJITGetGlobalPrefix(ld->lljit);

   LLVMOrcExecutionSessionSetErrorReporter(ld->es, core_loader_report_error,
                                           NULL);

   LLVMOrcDefinitionGeneratorRef gen = NULL;
   err = LLVMOrcCreateDynamicLibrarySearchGeneratorForProcess(
      &gen, ld->global_prefix, NULL, NULL);
   if (err != NULL) {
      core_loader_log_error("process search generator", err);
      LLVMErrorRef derr = LLVMOrcDisposeLLJIT(ld->lljit);
      if (derr != NULL)
         core_loader_log_error("LLVMOrcDisposeLLJIT", derr);
      free(ld);
      return NULL;
   }
   LLVMOrcJITDylibAddGenerator(ld->main_jd, gen);

   ld->entry_sym = LLVMOrcLLJITMangleAndIntern(ld->lljit, "__nvc_entry");
   core_loader_lock_init(ld);
   return ld;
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

   char jd_name[64];
   snprintf(jd_name, sizeof(jd_name), "svcore_%llu", ++ld->seq);
   LLVMOrcJITDylibRef jd =
      LLVMOrcExecutionSessionCreateBareJITDylib(ld->es, jd_name);

   // Attach a process symbol generator directly to this JITDylib so JITLink
   // resolves unresolved external intrinsics (memcpy, memset, __udivti3, ...)
   // during relocation inside jd. The C API does not expose AddToLinkOrder.
   LLVMOrcDefinitionGeneratorRef gen = NULL;
   LLVMErrorRef err = LLVMOrcCreateDynamicLibrarySearchGeneratorForProcess(
      &gen, ld->global_prefix, NULL, NULL);
   if (err != NULL) {
      core_loader_log_error("per-object process generator", err);
      core_loader_unlock(ld);
      return NULL;
   }
   LLVMOrcJITDylibAddGenerator(jd, gen);

   LLVMMemoryBufferRef membuf = LLVMCreateMemoryBufferWithMemoryRangeCopy(
      (const char *)obj_data, obj_sz, name != NULL ? name : "svcore_obj");
   // LLVMOrcLLJITAddObjectFile takes ownership of membuf on all paths.
   err = LLVMOrcLLJITAddObjectFile(ld->lljit, jd, membuf);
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
   core_loader_lock_destroy(ld);
   free(ld);
}

#else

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

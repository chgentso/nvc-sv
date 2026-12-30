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
#include "hash.h"
#include "ident.h"
#include "jit/jit-cache.h"
#include "jit/jit-exits.h"
#include "jit/jit-priv.h"
#include "lib.h"
#include "object.h"
#include "option.h"
#include "rt/defs.h"
#include "rt/structs.h"
#include "svsim/svsim.h"
#include "thread.h"
#include "tree.h"
#include "vlog/vlog-node.h"

#include <assert.h>
#include <libgen.h>
#include <stdlib.h>
#include <limits.h>
#include <string.h>
#include <stdint.h>

#include <llvm-c/Analysis.h>
#include <llvm-c/Core.h>
#include <llvm-c/DebugInfo.h>
#include <llvm-c/Error.h>
#include <llvm-c/Support.h>
#include <llvm-c/TargetMachine.h>
#include <llvm/Config/llvm-config.h>

#if HAVE_GIT_SHA
#include "gitsha.h"
#endif

#if LLVM_HAS_PASS_BUILDER
#include <llvm-c/Transforms/PassBuilder.h>
#else
#include <llvm-c/Transforms/Scalar.h>
#include <llvm-c/Transforms/PassManagerBuilder.h>
#endif

typedef enum {
   LLVM_VOID,
   LLVM_PTR,
   LLVM_INT1,
   LLVM_INT8,
   LLVM_INT16,
   LLVM_INT32,
   LLVM_INT64,
   LLVM_INTPTR,
   LLVM_DOUBLE,

   LLVM_PAIR_I8_I1,
   LLVM_PAIR_I16_I1,
   LLVM_PAIR_I32_I1,
   LLVM_PAIR_I64_I1,

   LLVM_ENTRY_FN,
   LLVM_ANCHOR,
   LLVM_TLAB,
   LLVM_STRTAB,

   LLVM_LAST_TYPE
} llvm_type_t;

typedef enum {
   LLVM_ADD_OVERFLOW_S8,
   LLVM_ADD_OVERFLOW_S16,
   LLVM_ADD_OVERFLOW_S32,
   LLVM_ADD_OVERFLOW_S64,

   LLVM_ADD_OVERFLOW_U8,
   LLVM_ADD_OVERFLOW_U16,
   LLVM_ADD_OVERFLOW_U32,
   LLVM_ADD_OVERFLOW_U64,

   LLVM_SUB_OVERFLOW_S8,
   LLVM_SUB_OVERFLOW_S16,
   LLVM_SUB_OVERFLOW_S32,
   LLVM_SUB_OVERFLOW_S64,

   LLVM_SUB_OVERFLOW_U8,
   LLVM_SUB_OVERFLOW_U16,
   LLVM_SUB_OVERFLOW_U32,
   LLVM_SUB_OVERFLOW_U64,

   LLVM_MUL_OVERFLOW_S8,
   LLVM_MUL_OVERFLOW_S16,
   LLVM_MUL_OVERFLOW_S32,
   LLVM_MUL_OVERFLOW_S64,

   LLVM_MUL_OVERFLOW_U8,
   LLVM_MUL_OVERFLOW_U16,
   LLVM_MUL_OVERFLOW_U32,
   LLVM_MUL_OVERFLOW_U64,

   LLVM_EXP_OVERFLOW_S8,
   LLVM_EXP_OVERFLOW_S16,
   LLVM_EXP_OVERFLOW_S32,
   LLVM_EXP_OVERFLOW_S64,

   LLVM_EXP_OVERFLOW_U8,
   LLVM_EXP_OVERFLOW_U16,
   LLVM_EXP_OVERFLOW_U32,
   LLVM_EXP_OVERFLOW_U64,

   LLVM_ADD_SAT_U8,
   LLVM_ADD_SAT_U16,
   LLVM_ADD_SAT_U32,
   LLVM_ADD_SAT_U64,

   LLVM_MEMSET_U8,
   LLVM_MEMSET_U16,
   LLVM_MEMSET_U32,
   LLVM_MEMSET_U64,

   LLVM_POW_F64,
   LLVM_COPYSIGN_F64,
   LLVM_MEMSET_INLINE,
   LLVM_MEMCPY_INLINE,

   LLVM_DO_EXIT,
   LLVM_PUTPRIV,
   LLVM_MSPACE_ALLOC,
   LLVM_TLAB_ALLOC,
   LLVM_SCHED_WAVEFORM,
   LLVM_SCHED_WAVEFORM_S0,
   LLVM_SCHED_WAVEFORM_0,
   LLVM_TEST_EVENT,
   LLVM_LAST_EVENT,
   LLVM_SCHED_PROCESS,
   LLVM_PACK,
   LLVM_UNPACK,
   LLVM_VEC4OP,
   LLVM_DRIVE_SIGNAL,
   LLVM_SCHED_EVENT,
   LLVM_SCHED_ACTIVE,
   LLVM_CLEAR_EVENT,
   LLVM_ENABLE_TRIGGER,
   LLVM_DISABLE_TRIGGER,
   LLVM_DEPOSIT_SIGNAL,
   LLVM_SCHED_DEPOSIT,
   LLVM_PUT_DRIVER,
   LLVM_DEPOSIT_PACKED,
   LLVM_SCHED_DEPOSIT_PACKED,
   LLVM_PUT_DRIVER_PACKED,
   LLVM_SCHED_INACTIVE,
   LLVM_LENGTH_FAIL,
   LLVM_INDEX_FAIL,
   LLVM_SVSIM_MARK,
   LLVM_SVSIM_MARK_FAST,
   LLVM_BYTE_VEC_EQ,
   LLVM_IEEE_TO_INT,
   LLVM_IEEE_CMP_VEC,
   LLVM_IEEE_ADDSUB,
   LLVM_IEEE_TO_VEC,
   LLVM_IEEE_RESIZE,

   LLVM_LAST_FN,
} llvm_fn_t;

typedef enum {
   LLVM_O0,
   LLVM_O1,
   LLVM_O2,
   LLVM_O3
} llvm_opt_level_t;

typedef struct _cgen_func  cgen_func_t;
typedef struct _cgen_block cgen_block_t;

#define DEBUG_METADATA_VERSION 3
#define ARGCACHE_SIZE          6
#define ENABLE_DWARF           0
#define INLINE_LIMIT           0

#if defined __APPLE__ && defined ARCH_ARM64
#define JIT_CODE_MODEL LLVMCodeModelSmall
#define ELF_RELOCS_DEFAULT 0
#elif defined __linux__ && defined ARCH_X86_64
#define JIT_CODE_MODEL LLVMCodeModelLarge
#define ELF_RELOCS_DEFAULT 1
#else
#define JIT_CODE_MODEL LLVMCodeModelJITDefault
#define ELF_RELOCS_DEFAULT 0
#endif

#ifndef USE_ELF_RELOCS
// Build with -DUSE_ELF_RELOCS=0 to test the relocation table used on
// other platforms
#define USE_ELF_RELOCS ELF_RELOCS_DEFAULT
#endif

#if ENABLE_DWARF
#define DWARF_ONLY(x) x
#else
#define DWARF_ONLY(x)
#endif

typedef struct _llvm_obj {
   LLVMModuleRef         module;
   LLVMContextRef        context;
   LLVMTargetMachineRef  target;
   LLVMBuilderRef        builder;
#if ENABLE_DWARF
   LLVMDIBuilderRef      debuginfo;
   LLVMMetadataRef       debugcu;
#endif
   LLVMTargetDataRef     data_ref;
   LLVMTypeRef           types[LLVM_LAST_TYPE];
   LLVMValueRef          fns[LLVM_LAST_FN];
   LLVMTypeRef           fntypes[LLVM_LAST_FN];
   LLVMMetadataRef       invariant_md;
   unsigned              invariant_kind;
   unsigned              opt_hint;
} llvm_obj_t;

typedef struct _cgen_block {
   LLVMBasicBlockRef  bbref;
   LLVMBasicBlockRef  exitbb;
   LLVMValueRef       inflags;
   LLVMValueRef       outflags;
   LLVMValueRef      *inregs;
   LLVMValueRef      *outregs;
   jit_block_t       *source;
   cgen_func_t       *func;
} cgen_block_t;

typedef struct _cgen_func {
   LLVMValueRef     llvmfn;
   LLVMValueRef     args;
   LLVMValueRef     argcache[ARGCACHE_SIZE];
   LLVMValueRef     irpos;
   LLVMValueRef     tlab;
   LLVMValueRef     anchor;
   LLVMValueRef     cpool;
   LLVMValueRef     relocs;
   LLVMTypeRef      cpool_type;
   LLVMValueRef     descr;
   LLVMTypeRef      descr_type;
   LLVMTypeRef      reloc_type;
   LLVMMetadataRef  debugmd;
   cgen_block_t    *blocks;
   jit_func_t      *source;
   jit_cfg_t       *cfg;
   const char      *name;
   const uint32_t  *slot_map;
   LLVMValueRef    *reloc_syms;
   unsigned         nrelocs;
   unsigned         nslots;
   unsigned         reloc_cursor;
   bool             uses_cpool;
   bool             use_relocs;
   bool             use_elf_relocs;
   loc_t            last_loc;
} cgen_func_t;

typedef enum {
   FUNC_ATTR_NOUNWIND,
   FUNC_ATTR_NORETURN,
   FUNC_ATTR_READONLY,
   FUNC_ATTR_NOCAPTURE,
   FUNC_ATTR_BYVAL,
   FUNC_ATTR_UWTABLE,
   FUNC_ATTR_NOINLINE,
   FUNC_ATTR_WRITEONLY,
   FUNC_ATTR_NONNULL,
   FUNC_ATTR_COLD,
   FUNC_ATTR_OPTNONE,
   FUNC_ATTR_NOALIAS,
   FUNC_ATTR_INLINE,

   // Attributes requiring special handling
   FUNC_ATTR_PRESERVE_FP,
   FUNC_ATTR_DLLEXPORT,
} func_attr_t;

#define LLVM_CHECK(op, ...) do {                        \
      LLVMErrorRef error = op(__VA_ARGS__);             \
      if (unlikely(error != LLVMErrorSuccess)) {        \
         char *msg = LLVMGetErrorMessage(error);        \
         fatal(#op " failed: %s", msg);                 \
      }                                                 \
   } while (0)

#ifdef LLVM_HAS_OPAQUE_POINTERS
#define PTR(x) x
#else
#define PTR(x) \
   LLVMBuildPointerCast(obj->builder, (x), obj->types[LLVM_PTR], "")
#endif

////////////////////////////////////////////////////////////////////////////////
// LLVM wrappers

static LLVMValueRef llvm_int1(llvm_obj_t *obj, bool b)
{
   return LLVMConstInt(obj->types[LLVM_INT1], b, false);
}

static LLVMValueRef llvm_int8(llvm_obj_t *obj, int8_t i)
{
   return LLVMConstInt(obj->types[LLVM_INT8], i, false);
}

static LLVMValueRef llvm_int32(llvm_obj_t *obj, int32_t i)
{
   return LLVMConstInt(obj->types[LLVM_INT32], i, false);
}

static LLVMValueRef llvm_int64(llvm_obj_t *obj, int64_t i)
{
   return LLVMConstInt(obj->types[LLVM_INT64], i, false);
}

static LLVMValueRef llvm_intptr(llvm_obj_t *obj, intptr_t i)
{
   return LLVMConstInt(obj->types[LLVM_INTPTR], i, false);
}

static LLVMValueRef llvm_ptr(llvm_obj_t *obj, void *ptr)
{
   return LLVMConstIntToPtr(llvm_intptr(obj, (intptr_t)ptr),
                            obj->types[LLVM_PTR]);
}

static LLVMValueRef llvm_load_ptr(llvm_obj_t *obj, LLVMValueRef ptr,
                                  const char *name)
{
#ifndef LLVM_HAS_OPAQUE_POINTERS
   LLVMTypeRef ptr_type = LLVMPointerType(obj->types[LLVM_PTR], 0);
   ptr = LLVMBuildPointerCast(obj->builder, ptr, ptr_type, "");
#endif

   return LLVMBuildLoad2(obj->builder, obj->types[LLVM_PTR], ptr, name);
}

static void llvm_mark_invariant(llvm_obj_t *obj, LLVMValueRef load)
{
   if (obj->invariant_md == NULL)
      obj->invariant_md = LLVMMDNodeInContext2(obj->context, NULL, 0);
   if (obj->invariant_kind == 0)
      obj->invariant_kind =
         LLVMGetMDKindIDInContext(obj->context, "invariant.load", 14);

   LLVMSetMetadata(load, obj->invariant_kind,
                   LLVMMetadataAsValue(obj->context, obj->invariant_md));
}

static LLVMValueRef llvm_real(llvm_obj_t *obj, double r)
{
   return LLVMConstReal(obj->types[LLVM_DOUBLE], r);
}

static void llvm_add_func_attr(llvm_obj_t *obj, LLVMValueRef fn,
                               func_attr_t attr, int param)
{
   LLVMAttributeRef ref;
   if (attr == FUNC_ATTR_DLLEXPORT) {
#ifdef IMPLIB_REQUIRED
      LLVMSetDLLStorageClass(fn, LLVMDLLExportStorageClass);
#endif
      return;
   }
   else if (attr == FUNC_ATTR_PRESERVE_FP) {
      ref = LLVMCreateStringAttribute(obj->context, "frame-pointer",
                                      13, "all", 3);
   }
#ifdef LLVM_HAS_CAPTURES
   else if (attr == FUNC_ATTR_NOCAPTURE) {
      const unsigned kind =
         LLVMGetEnumAttributeKindForName("captures", 8);
      if (kind == 0)
         fatal_trace("Cannot get LLVM captures attribute");

      ref = LLVMCreateEnumAttribute(obj->context, kind, 0);
   }
#endif
   else {
      const char *names[] = {
         "nounwind", "noreturn", "readonly", "nocapture", "byval",
         "uwtable", "noinline", "writeonly", "nonnull", "cold", "optnone",
         "noalias", "inlinehint",
      };
      assert(attr < ARRAY_LEN(names));

      const unsigned kind =
         LLVMGetEnumAttributeKindForName(names[attr], strlen(names[attr]));
      if (kind == 0)
         fatal_trace("Cannot get LLVM attribute for %s", names[attr]);

#ifdef LLVM_UWTABLE_HAS_ARGUMENT
      if (attr == FUNC_ATTR_UWTABLE)
         ref = LLVMCreateEnumAttribute(obj->context, kind, 2);
      else
#endif
         ref = LLVMCreateEnumAttribute(obj->context, kind, 0);
   }

   LLVMAddAttributeAtIndex(fn, param, ref);
}

static void llvm_register_types(llvm_obj_t *obj)
{
   obj->types[LLVM_VOID]   = LLVMVoidTypeInContext(obj->context);
   obj->types[LLVM_INT1]   = LLVMInt1TypeInContext(obj->context);
   obj->types[LLVM_INT8]   = LLVMInt8TypeInContext(obj->context);
   obj->types[LLVM_INT16]  = LLVMInt16TypeInContext(obj->context);
   obj->types[LLVM_INT32]  = LLVMInt32TypeInContext(obj->context);
   obj->types[LLVM_INT64]  = LLVMInt64TypeInContext(obj->context);
   obj->types[LLVM_DOUBLE] = LLVMDoubleTypeInContext(obj->context);

   obj->types[LLVM_INTPTR] = LLVMIntPtrTypeInContext(obj->context,
                                                     obj->data_ref);

#ifdef LLVM_HAS_OPAQUE_POINTERS
   obj->types[LLVM_PTR] = LLVMPointerTypeInContext(obj->context, 0);
#else
   obj->types[LLVM_PTR] = LLVMPointerType(obj->types[LLVM_INT8], 0);
#endif

   obj->types[LLVM_STRTAB] = LLVMArrayType(obj->types[LLVM_INT8], 0);

   {
      LLVMTypeRef fields[] = {
         obj->types[LLVM_PTR],                     // Mspace object
         obj->types[LLVM_INT32],                   // Allocation pointer
         obj->types[LLVM_INT32],                   // Limit pointer
         obj->types[LLVM_INT64],                   // Memory dirty flag
         obj->types[LLVM_INT64],                   // Alignment padding for data
         LLVMArrayType(obj->types[LLVM_INT8], 0),  // Data
      };
      obj->types[LLVM_TLAB] = LLVMStructTypeInContext(obj->context, fields,
                                                      ARRAY_LEN(fields), false);
   }

   {
      LLVMTypeRef atypes[] = {
         obj->types[LLVM_PTR],    // Function
         obj->types[LLVM_PTR],    // Anchor
#ifdef LLVM_HAS_OPAQUE_POINTERS
         obj->types[LLVM_PTR],    // Arguments
#else
         LLVMPointerType(obj->types[LLVM_INT64], 0),
#endif
#ifdef LLVM_HAS_OPAQUE_POINTERS
         obj->types[LLVM_PTR]     // TLAB pointer
#else
         LLVMPointerType(obj->types[LLVM_TLAB], 0)
#endif
      };
      obj->types[LLVM_ENTRY_FN] = LLVMFunctionType(obj->types[LLVM_VOID],
                                                   atypes, ARRAY_LEN(atypes),
                                                   false);
   }

   {
      LLVMTypeRef fields[] = {
         obj->types[LLVM_PTR],    // Caller
         obj->types[LLVM_PTR],    // Function
         obj->types[LLVM_INT32],  // IR position
         obj->types[LLVM_INT32]   // TLAB watermark
      };
      obj->types[LLVM_ANCHOR] = LLVMStructTypeInContext(obj->context, fields,
                                                        ARRAY_LEN(fields),
                                                        false);
   }

   for (jit_size_t sz = JIT_SZ_8; sz <= JIT_SZ_64; sz++) {
      LLVMTypeRef fields[] = {
         obj->types[LLVM_INT8 + sz],
         obj->types[LLVM_INT1]
      };
      llvm_fn_t which = LLVM_PAIR_I8_I1 + sz;
      obj->types[which] = LLVMStructTypeInContext(obj->context, fields,
                                                  ARRAY_LEN(fields), false);
   }
}

static void llvm_dump_module(LLVMModuleRef module, ident_t unit_name,
                             const char *tag)
{
   const char *name = istr(unit_name);

   if (!opt_get_verbose(OPT_LLVM_VERBOSE, name))
      return;

   LOCAL_TEXT_BUF tb = tb_new();
   tb_printf(tb, "%s.%s.ll", name, tag);

#ifdef NAME_MAX
   if (tb_len(tb) > NAME_MAX)
      tb_trim(tb, NAME_MAX);
#endif

   tb_replace(tb, '/', '_');

   char *error;
   if (LLVMPrintModuleToFile(module, tb_get(tb), &error))
      fatal("Failed to write LLVM IR file: %s: %s", tb_get(tb), error);

   debugf("wrote LLVM IR for %s to %s", name, tb_get(tb));
}

static void llvm_verify_module(LLVMModuleRef module)
{
#ifdef DEBUG
   if (LLVMVerifyModule(module, LLVMPrintMessageAction, NULL)) {
      size_t len;
      const char *name = LLVMGetModuleIdentifier(module, &len);
      fatal("LLVM verification failed for %s", name);
   }
#endif
}

static void llvm_optimise(LLVMModuleRef module, LLVMTargetMachineRef target,
                          llvm_opt_level_t olevel, bool tier2_vec,
                          bool unroll)
{
   assert(olevel >= LLVM_O0 && olevel <= LLVM_O3);

#if LLVM_HAS_PASS_BUILDER
   LLVMPassBuilderOptionsRef options = LLVMCreatePassBuilderOptions();
   LLVMPassBuilderOptionsSetDebugLogging(options, false);
   LLVMPassBuilderOptionsSetLoopVectorization(options, false);
   LLVMPassBuilderOptionsSetLoopInterleaving(options, false);
   LLVMPassBuilderOptionsSetSLPVectorization(options, tier2_vec);
   LLVMPassBuilderOptionsSetLoopUnrolling(options, tier2_vec || unroll);
   LLVMPassBuilderOptionsSetCallGraphProfile(options, false);

   const char *passes[] = {
      "default<O0>,function(early-cse)",
      "default<O1>", "default<O2>", "default<O3>"
   };

   LLVM_CHECK(LLVMRunPasses, module, passes[olevel], target, options);

   LLVMDisposePassBuilderOptions(options);
#else
   LLVMPassManagerRef fpm = LLVMCreateFunctionPassManagerForModule(module);
   LLVMPassManagerRef mpm = LLVMCreatePassManager();

   LLVMInitializeFunctionPassManager(fpm);

   for (LLVMValueRef fn = LLVMGetFirstFunction(module);
        fn != NULL; fn = LLVMGetNextFunction(fn))
      LLVMRunFunctionPassManager(fpm, fn);

   LLVMFinalizeFunctionPassManager(fpm);
   LLVMDisposePassManager(fpm);

   LLVMPassManagerBuilderRef builder = LLVMPassManagerBuilderCreate();
   LLVMPassManagerBuilderSetOptLevel(builder, olevel);
   LLVMPassManagerBuilderSetSizeLevel(builder, 0);

   if (olevel >= 2)
      LLVMPassManagerBuilderUseInlinerWithThreshold(builder, 50);

   LLVMPassManagerBuilderPopulateModulePassManager(builder, mpm);
   LLVMPassManagerBuilderDispose(builder);

   LLVMRunPassManager(mpm, module);
   LLVMDisposePassManager(mpm);
#endif
}

typedef struct {
   code_cache_t *code;
   jit_cache_t  *cache;
   char         *host_cpu;
   char         *host_features;
} llvm_jit_state_t;

static LLVMTargetMachineRef llvm_target_machine(const llvm_jit_state_t *state,
                                                LLVMRelocMode reloc,
                                                LLVMCodeModel model,
                                                LLVMCodeGenOptLevel opt_level)
{
   char *def_triple = LLVMGetDefaultTargetTriple();
   char *error;
   LLVMTargetRef target_ref;
   if (LLVMGetTargetFromTriple(def_triple, &target_ref, &error))
      fatal("failed to get LLVM target for %s: %s", def_triple, error);

   const char *cpu = (state != NULL && state->host_cpu != NULL)
      ? state->host_cpu : "";
   const char *features = (state != NULL && state->host_features != NULL)
      ? state->host_features : "";

   LLVMTargetMachineRef tm = LLVMCreateTargetMachine(target_ref, def_triple,
                                                     cpu, features,
                                                     opt_level,
                                                     reloc, model);
   LLVMDisposeMessage(def_triple);

   return tm;
}

static LLVMBasicBlockRef llvm_append_block(llvm_obj_t *obj, LLVMValueRef fn,
                                           const char *name)
{
   return LLVMAppendBasicBlockInContext(obj->context, fn, name);
}

static LLVMValueRef llvm_add_fn(llvm_obj_t *obj, const char *name,
                                LLVMTypeRef type)
{
   LLVMValueRef fn = LLVMGetNamedFunction(obj->module, name);
   if (fn == NULL)
      fn = LLVMAddFunction(obj->module, name, type);

   return fn;
}

static LLVMValueRef llvm_get_fn(llvm_obj_t *obj, llvm_fn_t which)
{
   if (obj->fns[which] != NULL)
      return obj->fns[which];

   LLVMValueRef fn = NULL;
   switch (which) {
   case LLVM_ADD_OVERFLOW_S8:
   case LLVM_ADD_OVERFLOW_S16:
   case LLVM_ADD_OVERFLOW_S32:
   case LLVM_ADD_OVERFLOW_S64:
      {
         jit_size_t sz = which - LLVM_ADD_OVERFLOW_S8;
         LLVMTypeRef int_type = obj->types[LLVM_INT8 + sz];
         LLVMTypeRef pair_type = obj->types[LLVM_PAIR_I8_I1 + sz];
         LLVMTypeRef args[] = { int_type, int_type };
         obj->fntypes[which] = LLVMFunctionType(pair_type, args,
                                                ARRAY_LEN(args), false);

         static const char *names[] = {
            "llvm.sadd.with.overflow.i8",
            "llvm.sadd.with.overflow.i16",
            "llvm.sadd.with.overflow.i32",
            "llvm.sadd.with.overflow.i64"
         };
         fn = llvm_add_fn(obj, names[sz], obj->fntypes[which]);
      }
      break;

   case LLVM_ADD_OVERFLOW_U8:
   case LLVM_ADD_OVERFLOW_U16:
   case LLVM_ADD_OVERFLOW_U32:
   case LLVM_ADD_OVERFLOW_U64:
      {
         jit_size_t sz = which - LLVM_ADD_OVERFLOW_U8;
         LLVMTypeRef int_type = obj->types[LLVM_INT8 + sz];
         LLVMTypeRef pair_type = obj->types[LLVM_PAIR_I8_I1 + sz];
         LLVMTypeRef args[] = { int_type, int_type };
         obj->fntypes[which] = LLVMFunctionType(pair_type, args,
                                                ARRAY_LEN(args), false);

         static const char *names[] = {
            "llvm.uadd.with.overflow.i8",
            "llvm.uadd.with.overflow.i16",
            "llvm.uadd.with.overflow.i32",
            "llvm.uadd.with.overflow.i64"
         };
         fn = llvm_add_fn(obj, names[sz], obj->fntypes[which]);
      }
      break;

   case LLVM_SUB_OVERFLOW_S8:
   case LLVM_SUB_OVERFLOW_S16:
   case LLVM_SUB_OVERFLOW_S32:
   case LLVM_SUB_OVERFLOW_S64:
      {
         jit_size_t sz = which - LLVM_SUB_OVERFLOW_S8;
         LLVMTypeRef int_type = obj->types[LLVM_INT8 + sz];
         LLVMTypeRef pair_type = obj->types[LLVM_PAIR_I8_I1 + sz];
         LLVMTypeRef args[] = { int_type, int_type };
         obj->fntypes[which] = LLVMFunctionType(pair_type, args,
                                                ARRAY_LEN(args), false);

         static const char *names[] = {
            "llvm.ssub.with.overflow.i8",
            "llvm.ssub.with.overflow.i16",
            "llvm.ssub.with.overflow.i32",
            "llvm.ssub.with.overflow.i64"
         };
         fn = llvm_add_fn(obj, names[sz], obj->fntypes[which]);
      }
      break;

   case LLVM_SUB_OVERFLOW_U8:
   case LLVM_SUB_OVERFLOW_U16:
   case LLVM_SUB_OVERFLOW_U32:
   case LLVM_SUB_OVERFLOW_U64:
      {
         jit_size_t sz = which - LLVM_SUB_OVERFLOW_U8;
         LLVMTypeRef int_type = obj->types[LLVM_INT8 + sz];
         LLVMTypeRef pair_type = obj->types[LLVM_PAIR_I8_I1 + sz];
         LLVMTypeRef args[] = { int_type, int_type };
         obj->fntypes[which] = LLVMFunctionType(pair_type, args,
                                                ARRAY_LEN(args), false);

         static const char *names[] = {
            "llvm.usub.with.overflow.i8",
            "llvm.usub.with.overflow.i16",
            "llvm.usub.with.overflow.i32",
            "llvm.usub.with.overflow.i64"
         };
         fn = llvm_add_fn(obj, names[sz], obj->fntypes[which]);
      }
      break;

   case LLVM_MUL_OVERFLOW_S8:
   case LLVM_MUL_OVERFLOW_S16:
   case LLVM_MUL_OVERFLOW_S32:
   case LLVM_MUL_OVERFLOW_S64:
      {
         jit_size_t sz = which - LLVM_MUL_OVERFLOW_S8;
         LLVMTypeRef int_type = obj->types[LLVM_INT8 + sz];
         LLVMTypeRef pair_type = obj->types[LLVM_PAIR_I8_I1 + sz];
         LLVMTypeRef args[] = { int_type, int_type };
         obj->fntypes[which] = LLVMFunctionType(pair_type, args,
                                                ARRAY_LEN(args), false);

         static const char *names[] = {
            "llvm.smul.with.overflow.i8",
            "llvm.smul.with.overflow.i16",
            "llvm.smul.with.overflow.i32",
            "llvm.smul.with.overflow.i64"
         };
         fn = llvm_add_fn(obj, names[sz], obj->fntypes[which]);
      }
      break;

   case LLVM_MUL_OVERFLOW_U8:
   case LLVM_MUL_OVERFLOW_U16:
   case LLVM_MUL_OVERFLOW_U32:
   case LLVM_MUL_OVERFLOW_U64:
      {
         jit_size_t sz = which - LLVM_MUL_OVERFLOW_U8;
         LLVMTypeRef int_type = obj->types[LLVM_INT8 + sz];
         LLVMTypeRef pair_type = obj->types[LLVM_PAIR_I8_I1 + sz];
         LLVMTypeRef args[] = { int_type, int_type };
         obj->fntypes[which] = LLVMFunctionType(pair_type, args,
                                                ARRAY_LEN(args), false);

         static const char *names[] = {
            "llvm.umul.with.overflow.i8",
            "llvm.umul.with.overflow.i16",
            "llvm.umul.with.overflow.i32",
            "llvm.umul.with.overflow.i64"
         };
         fn = llvm_add_fn(obj, names[sz], obj->fntypes[which]);
      }
      break;

   case LLVM_EXP_OVERFLOW_S8:
   case LLVM_EXP_OVERFLOW_S16:
   case LLVM_EXP_OVERFLOW_S32:
   case LLVM_EXP_OVERFLOW_S64:
      {
         jit_size_t sz = which - LLVM_EXP_OVERFLOW_S8;
         LLVMTypeRef int_type = obj->types[LLVM_INT8 + sz];
         LLVMTypeRef pair_type = obj->types[LLVM_PAIR_I8_I1 + sz];
         LLVMTypeRef args[] = { int_type, int_type };
         obj->fntypes[which] = LLVMFunctionType(pair_type, args,
                                                ARRAY_LEN(args), false);

         static const char *names[] = {
            "nvc.sexp.with.overflow.i8",
            "nvc.sexp.with.overflow.i16",
            "nvc.sexp.with.overflow.i32",
            "nvc.sexp.with.overflow.i64"
         };
         fn = llvm_add_fn(obj, names[sz], obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_EXP_OVERFLOW_U8:
   case LLVM_EXP_OVERFLOW_U16:
   case LLVM_EXP_OVERFLOW_U32:
   case LLVM_EXP_OVERFLOW_U64:
      {
         jit_size_t sz = which - LLVM_EXP_OVERFLOW_U8;
         LLVMTypeRef int_type = obj->types[LLVM_INT8 + sz];
         LLVMTypeRef pair_type = obj->types[LLVM_PAIR_I8_I1 + sz];
         LLVMTypeRef args[] = { int_type, int_type };
         obj->fntypes[which] = LLVMFunctionType(pair_type, args,
                                                ARRAY_LEN(args), false);

         static const char *names[] = {
            "nvc.uexp.with.overflow.i8",
            "nvc.uexp.with.overflow.i16",
            "nvc.uexp.with.overflow.i32",
            "nvc.uexp.with.overflow.i64"
         };
         fn = llvm_add_fn(obj, names[sz], obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_ADD_SAT_U8:
   case LLVM_ADD_SAT_U16:
   case LLVM_ADD_SAT_U32:
   case LLVM_ADD_SAT_U64:
      {
         jit_size_t sz = which - LLVM_ADD_SAT_U8;
         LLVMTypeRef int_type = obj->types[LLVM_INT8 + sz];
         LLVMTypeRef args[] = { int_type, int_type };
         obj->fntypes[which] = LLVMFunctionType(int_type, args,
                                                ARRAY_LEN(args), false);

         static const char *names[] = {
            "llvm.uadd.sat.i8",
            "llvm.uadd.sat.i16",
            "llvm.uadd.sat.i32",
            "llvm.uadd.sat.i64"
         };
         fn = llvm_add_fn(obj, names[sz], obj->fntypes[which]);
      }
      break;

   case LLVM_MEMSET_U8:
   case LLVM_MEMSET_U16:
   case LLVM_MEMSET_U32:
   case LLVM_MEMSET_U64:
      {
         jit_size_t sz = which - LLVM_MEMSET_U8;
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT8 + sz],
            obj->types[LLVM_INT64]
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         static const char *names[] = {
            NULL,   // Use regular memset instead
            "nvc.memset.i16",
            "nvc.memset.i32",
            "nvc.memset.i64"
         };
         fn = llvm_add_fn(obj, names[sz], obj->fntypes[which]);
      }
      break;

   case LLVM_POW_F64:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_DOUBLE],
            obj->types[LLVM_DOUBLE]
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_DOUBLE],
                                                args, ARRAY_LEN(args), false);

         fn = llvm_add_fn(obj, "llvm.pow.f64", obj->fntypes[which]);
      }
      break;

   case LLVM_COPYSIGN_F64:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_DOUBLE],
            obj->types[LLVM_DOUBLE]
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_DOUBLE],
                                                args, ARRAY_LEN(args), false);

         fn = llvm_add_fn(obj, "llvm.copysign.f64", obj->fntypes[which]);
      }
      break;

   case LLVM_MEMSET_INLINE:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT8],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT1],
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID],
                                                args, ARRAY_LEN(args), false);

         fn = llvm_add_fn(obj, "llvm.memset.inline.p0.i64",
                          obj->fntypes[which]);
      }
      break;

   case LLVM_MEMCPY_INLINE:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT1],
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID],
                                                args, ARRAY_LEN(args), false);

         fn = llvm_add_fn(obj, "llvm.memcpy.inline.p0.p0.i64",
                          obj->fntypes[which]);
      }
      break;

   case LLVM_DO_EXIT:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_INT32],
            obj->types[LLVM_PTR],
#ifdef LLVM_HAS_OPAQUE_POINTERS
            obj->types[LLVM_PTR],
#else
            LLVMPointerType(obj->types[LLVM_INT64], 0),
#endif
#ifdef LLVM_HAS_OPAQUE_POINTERS
            obj->types[LLVM_PTR],
#else
            LLVMPointerType(obj->types[LLVM_TLAB], 0),
#endif
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         fn = llvm_add_fn(obj, "nvc.do_exit", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_READONLY, 2);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOCAPTURE, 2);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOCAPTURE, 3);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOCAPTURE, 4);
      }
      break;

   case LLVM_SCHED_WAVEFORM:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT32],
            obj->types[LLVM_INT32],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT1],
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         fn = llvm_add_fn(obj, "nvc.sched_waveform", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_SCHED_WAVEFORM_S0:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT32],
            obj->types[LLVM_INT64],
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         fn = llvm_add_fn(obj, "nvc.sched_waveform_s0", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_SCHED_WAVEFORM_0:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT32],
            obj->types[LLVM_INT32],
            obj->types[LLVM_INT64],
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         fn = llvm_add_fn(obj, "nvc.sched_waveform_0", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_DRIVE_SIGNAL:
   case LLVM_SCHED_EVENT:
   case LLVM_SCHED_ACTIVE:
   case LLVM_CLEAR_EVENT:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT32],
            obj->types[LLVM_INT32],
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         const char *sym = NULL;
         switch (which) {
         case LLVM_DRIVE_SIGNAL: sym = "nvc.drive_signal"; break;
         case LLVM_SCHED_EVENT:  sym = "nvc.sched_event";  break;
         case LLVM_SCHED_ACTIVE: sym = "nvc.sched_active"; break;
         case LLVM_CLEAR_EVENT:  sym = "nvc.clear_event";  break;
         default: should_not_reach_here();
         }

         fn = llvm_add_fn(obj, sym, obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_ENABLE_TRIGGER:
   case LLVM_DISABLE_TRIGGER:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         const char *sym = which == LLVM_ENABLE_TRIGGER
            ? "nvc.enable_trigger" : "nvc.disable_trigger";

         fn = llvm_add_fn(obj, sym, obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_DEPOSIT_SIGNAL:
   case LLVM_PUT_DRIVER:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT32],
            obj->types[LLVM_INT32],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT1],
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         const char *sym = which == LLVM_DEPOSIT_SIGNAL
            ? "nvc.deposit_signal" : "nvc.put_driver";

         fn = llvm_add_fn(obj, sym, obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_SCHED_DEPOSIT:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT32],
            obj->types[LLVM_INT32],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT1],
            obj->types[LLVM_INT64],
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         fn = llvm_add_fn(obj, "nvc.sched_deposit", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_DEPOSIT_PACKED:
   case LLVM_PUT_DRIVER_PACKED:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT32],
            obj->types[LLVM_INT32],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT32],
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         const char *sym = which == LLVM_DEPOSIT_PACKED
            ? "nvc.deposit_packed" : "nvc.put_driver_packed";

         fn = llvm_add_fn(obj, sym, obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_SCHED_DEPOSIT_PACKED:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT32],
            obj->types[LLVM_INT32],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT32],
            obj->types[LLVM_INT64],
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         fn = llvm_add_fn(obj, "nvc.sched_deposit_packed", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_SCHED_INACTIVE:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         fn = llvm_add_fn(obj, "nvc.sched_inactive", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_LENGTH_FAIL:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT32],
            obj->types[LLVM_PTR],
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         fn = llvm_add_fn(obj, "nvc.length_fail", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NORETURN, -1);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_COLD, -1);
      }
      break;

   case LLVM_INDEX_FAIL:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT8],
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         fn = llvm_add_fn(obj, "nvc.index_fail", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NORETURN, -1);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_COLD, -1);
      }
      break;

   case LLVM_SCHED_PROCESS:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT64],
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         fn = llvm_add_fn(obj, "nvc.sched_process", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_TEST_EVENT:
   case LLVM_LAST_EVENT:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
#ifdef LLVM_HAS_OPAQUE_POINTERS
            obj->types[LLVM_PTR],
#else
            LLVMPointerType(obj->types[LLVM_INT64], 0),
#endif
#ifdef LLVM_HAS_OPAQUE_POINTERS
            obj->types[LLVM_PTR],
#else
            LLVMPointerType(obj->types[LLVM_TLAB], 0),
#endif
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         const char *sym = NULL;
         switch (which) {
         case LLVM_TEST_EVENT: sym = "nvc.test_event"; break;
         case LLVM_LAST_EVENT: sym = "nvc.last_event"; break;
         default: break;
         }

         fn = llvm_add_fn(obj, sym, obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_READONLY, 1);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOCAPTURE, 1);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOCAPTURE, 2);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOCAPTURE, 3);
      }
      break;

   case LLVM_SVSIM_MARK:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT32]
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         fn = llvm_add_fn(obj, "nvc.svsim_mark", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_COLD, -1);
      }
      break;

   case LLVM_SVSIM_MARK_FAST:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT32]
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         fn = llvm_add_fn(obj, "nvc.svsim_mark_fast", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOINLINE, -1);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NONNULL, 1);
      }
      break;

   case LLVM_PUTPRIV:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_INT32],
            obj->types[LLVM_PTR]
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         fn = llvm_add_fn(obj, "nvc.putpriv", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_PACK:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT32],
#ifdef LLVM_HAS_OPAQUE_POINTERS
            obj->types[LLVM_PTR],
#else
            LLVMPointerType(obj->types[LLVM_INT64], 0),
#endif
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         fn = llvm_add_fn(obj, "nvc.pack", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_BYTE_VEC_EQ:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT64],
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT64],
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_INT8], args,
                                                ARRAY_LEN(args), false);
         fn = llvm_add_fn(obj, "nvc.byte_vec_eq", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_IEEE_TO_INT:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT32],
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_INT64], args,
                                                ARRAY_LEN(args), false);
         fn = llvm_add_fn(obj, "nvc.ieee_to_int", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_IEEE_CMP_VEC:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT64],
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT32],
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_INT8], args,
                                                ARRAY_LEN(args), false);
         fn = llvm_add_fn(obj, "nvc.ieee_cmp_vec", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_IEEE_ADDSUB:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT64],
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT32],
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);
         fn = llvm_add_fn(obj, "nvc.ieee_addsub", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_IEEE_TO_VEC:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT32],
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);
         fn = llvm_add_fn(obj, "nvc.ieee_to_vec", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_IEEE_RESIZE:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_PTR],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT32],
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);
         fn = llvm_add_fn(obj, "nvc.ieee_resize", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_UNPACK:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_INT64],
            obj->types[LLVM_INT64],
#ifdef LLVM_HAS_OPAQUE_POINTERS
            obj->types[LLVM_PTR],
#else
            LLVMPointerType(obj->types[LLVM_INT64], 0),
#endif
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         fn = llvm_add_fn(obj, "nvc.unpack", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_VEC4OP:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_INT32],
#ifdef LLVM_HAS_OPAQUE_POINTERS
            obj->types[LLVM_PTR],
#else
            LLVMPointerType(obj->types[LLVM_ANCHOR], 0),
#endif
#ifdef LLVM_HAS_OPAQUE_POINTERS
            obj->types[LLVM_PTR],
#else
            LLVMPointerType(obj->types[LLVM_INT64], 0),
#endif
            obj->types[LLVM_INT32],
#ifdef LLVM_HAS_OPAQUE_POINTERS
            obj->types[LLVM_PTR],
#else
            LLVMPointerType(obj->types[LLVM_TLAB], 0),
#endif
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_VOID], args,
                                                ARRAY_LEN(args), false);

         fn = llvm_add_fn(obj, "nvc.vec4op", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_NOUNWIND, -1);
      }
      break;

   case LLVM_MSPACE_ALLOC:
      {
         LLVMTypeRef args[] = {
            obj->types[LLVM_INTPTR],
#ifdef LLVM_HAS_OPAQUE_POINTERS
            obj->types[LLVM_PTR],
#else
            LLVMPointerType(obj->types[LLVM_ANCHOR], 0),
#endif
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_PTR], args,
                                                ARRAY_LEN(args), false);

         fn = llvm_add_fn(obj, "nvc.mspace_alloc", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_UWTABLE, -1);
      }
      break;

   case LLVM_TLAB_ALLOC:
      {
         LLVMTypeRef args[] = {
#ifdef LLVM_HAS_OPAQUE_POINTERS
            obj->types[LLVM_PTR],
#else
            LLVMPointerType(obj->types[LLVM_TLAB], 0),
#endif
            obj->types[LLVM_INTPTR],
#ifdef LLVM_HAS_OPAQUE_POINTERS
            obj->types[LLVM_PTR],
#else
            LLVMPointerType(obj->types[LLVM_ANCHOR], 0),
#endif
         };
         obj->fntypes[which] = LLVMFunctionType(obj->types[LLVM_PTR], args,
                                                ARRAY_LEN(args), false);
         fn = llvm_add_fn(obj, "tlab_alloc", obj->fntypes[which]);
         llvm_add_func_attr(obj, fn, FUNC_ATTR_UWTABLE, -1);
      }
      break;

   default:
      fatal_trace("cannot generate prototype for function %d", which);
   }

   return (obj->fns[which] = fn);
}

static LLVMValueRef llvm_call_fn(llvm_obj_t *obj, llvm_fn_t which,
                                 LLVMValueRef *args, unsigned count)
{
   LLVMValueRef fn = llvm_get_fn(obj, which);
   return LLVMBuildCall2(obj->builder, obj->fntypes[which], fn,
                         args, count, "");
}

#if ENABLE_DWARF
static void llvm_add_module_flag(llvm_obj_t *obj, const char *key, int value)
{
   LLVMAddModuleFlag(obj->module, LLVMModuleFlagBehaviorWarning,
                     key, strlen(key),
                     LLVMValueAsMetadata(llvm_int32(obj, value)));
}
#endif

static bool llvm_is_ptr(LLVMValueRef value)
{
   return LLVMGetTypeKind(LLVMTypeOf(value)) == LLVMPointerTypeKind;
}

#ifdef DEBUG
static void llvm_set_value_name(LLVMValueRef value, const char *name)
{
   size_t curlen;
   LLVMGetValueName2(value, &curlen);
   if (curlen == 0)
      LLVMSetValueName(value, name);
}

__attribute__((unused))
static void llvm_dump_value(const char *tag, LLVMValueRef value)
{
   fprintf(stderr, "%s: ", tag);
   fflush(stderr);
   LLVMDumpValue(value);
   fprintf(stderr, "\n");
}
#endif

void jit_llvm_native_setup(void)
{
   static nvc_lock_t init_lock = 0;
   static bool initialised = false;

   if (likely(load_acquire(&initialised)))
      return;

   SCOPED_LOCK(init_lock);
   if (!initialised) {
      LLVMInitializeNativeTarget();
      LLVMInitializeNativeAsmPrinter();

      if (!LLVMIsMultithreaded())
         fatal("LLVM was built without multithreaded support");

#if LLVM_HAS_PASS_BUILDER && LLVM_VERSION_MAJOR >= 18
      // LLVMPassBuilderOptionsSetSLPVectorization(false) does not stop the
      // default<O2> pipeline running the SLP vectorizer (seen with LLVM 18
      // and 22), which makes up most of the compile time of a large island
      // function, so also turn it off with its command line flag
      static const char *args[] = { "nvc", "-vectorize-slp=false" };
      LLVMParseCommandLineOptions(ARRAY_LEN(args), args, NULL);
#endif

      store_release(&initialised, true);
   }
}

static inline void llvm_native_setup(void)
{
   jit_llvm_native_setup();
}

////////////////////////////////////////////////////////////////////////////////
// JIT IR to LLVM lowering

static void cgen_function(llvm_obj_t *obj, cgen_func_t *func);

static const char *cgen_reg_name(jit_reg_t reg)
{
#ifdef DEBUG
   static volatile int uniq = 0;
   static __thread char buf[32];
   checked_sprintf(buf, sizeof(buf), "R%d.%d", reg, relaxed_add(&uniq, 1));
   return buf;
#else
   return "";
#endif
}

static const char *cgen_arg_name(int nth)
{
#ifdef DEBUG
   static volatile int uniq = 0;
   static __thread char buf[32];
   checked_sprintf(buf, sizeof(buf), "A%d.%d", nth, relaxed_add(&uniq, 1));
   return buf;
#else
   return "";
#endif
}

__attribute__((noreturn))
static void cgen_abort(cgen_block_t *cgb, jit_ir_t *ir, const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);

   char *text LOCAL = xvasprintf(fmt, ap);
   jit_dump_with_mark(cgb->func->source, ir - cgb->func->source->irbuf);
   fatal_trace("%s", text);

   va_end(ap);
}

static LLVMRealPredicate cgen_real_pred(cgen_block_t *cgb, jit_ir_t *ir)
{
   switch (ir->cc) {
   case JIT_CC_EQ: return LLVMRealOEQ;
   case JIT_CC_NE: return LLVMRealONE;
   case JIT_CC_GT: return LLVMRealOGT;
   case JIT_CC_LT: return LLVMRealOLT;
   case JIT_CC_LE: return LLVMRealOLE;
   case JIT_CC_GE: return LLVMRealOGE;
   default:
      cgen_abort(cgb, ir, "unhandled fcmp condition code");
   }
}

static LLVMIntPredicate cgen_int_pred(cgen_block_t *cgb, jit_ir_t *ir)
{
   switch (ir->cc) {
   case JIT_CC_EQ: return LLVMIntEQ;
   case JIT_CC_NE: return LLVMIntNE;
   case JIT_CC_GT: return LLVMIntSGT;
   case JIT_CC_LT: return LLVMIntSLT;
   case JIT_CC_LE: return LLVMIntSLE;
   case JIT_CC_GE: return LLVMIntSGE;
   case JIT_CC_O:  return LLVMIntUGT;
   case JIT_CC_NO: return LLVMIntULE;
   case JIT_CC_C:  return LLVMIntULT;
   case JIT_CC_NC: return LLVMIntUGE;
   default:
      cgen_abort(cgb, ir, "unhandled cmp condition code");
   }
}

static LLVMValueRef cgen_load_reloc(llvm_obj_t *obj, cgen_func_t *func,
                                    const char *name)
{
   const unsigned use = func->reloc_cursor++;
   assert(use < func->nslots);
   assert(func->slot_map != NULL);
   const unsigned slot = func->slot_map[use];
   assert(slot < func->nrelocs);

   if (func->use_elf_relocs) {
      assert(func->reloc_syms != NULL);
      if (func->reloc_syms[slot] == NULL) {
         char sym[32];
         checked_sprintf(sym, sizeof(sym), "__nvc.r%u", slot);
         LLVMValueRef gv = LLVMGetNamedGlobal(obj->module, sym);
         if (gv == NULL) {
            gv = LLVMAddGlobal(obj->module, obj->types[LLVM_INT8], sym);
            LLVMSetLinkage(gv, LLVMExternalLinkage);
         }
         func->reloc_syms[slot] = gv;
      }
      return func->reloc_syms[slot];
   }

   assert(func->relocs != NULL);

   LLVMValueRef base = func->relocs;
#ifndef LLVM_HAS_OPAQUE_POINTERS
   LLVMTypeRef ptr_type = LLVMPointerType(obj->types[LLVM_PTR], 0);
   base = LLVMBuildPointerCast(obj->builder, base, ptr_type, "");
#endif

   LLVMValueRef indexes[] = { llvm_intptr(obj, slot) };
   LLVMValueRef slot_ptr = LLVMBuildInBoundsGEP2(obj->builder,
                                                 obj->types[LLVM_PTR],
                                                 base, indexes, 1, "");
   LLVMValueRef val = llvm_load_ptr(obj, slot_ptr, name);
   LLVMSetAlignment(val, sizeof(void *));
   llvm_mark_invariant(obj, val);
   return val;
}

static LLVMValueRef cgen_get_value(llvm_obj_t *obj, cgen_block_t *cgb,
                                   jit_value_t value)
{
   switch (value.kind) {
   case JIT_VALUE_REG:
      assert(value.reg < cgb->func->source->nregs);
      assert(cgb->outregs[value.reg] != NULL);
      return cgb->outregs[value.reg];
   case JIT_VALUE_INT64:
      return llvm_int64(obj, value.int64);
   case JIT_VALUE_DOUBLE:
      return llvm_real(obj, value.dval);
   case JIT_ADDR_CPOOL:
      assert(value.int64 >= 0 && value.int64 <= cgb->func->source->cpoolsz);
      if (!cgb->func->use_relocs)
         return llvm_ptr(obj, cgb->func->source->cpool + value.int64);
      assert(cgb->func->cpool != NULL);
      if (value.int64 == 0)
         return cgb->func->cpool;
      else {
         LLVMValueRef indexes[] = { llvm_intptr(obj, value.int64) };
         return LLVMBuildInBoundsGEP2(obj->builder,
                                      obj->types[LLVM_INT8],
                                      cgb->func->cpool, indexes, 1, "");
      }
   case JIT_ADDR_REG:
      {
         assert(value.reg < cgb->func->source->nregs);
         LLVMValueRef ptr = cgb->outregs[value.reg];

         if (value.disp == 0)
            return ptr;
         else if (llvm_is_ptr(ptr)) {
            LLVMValueRef indexes[] = { llvm_intptr(obj, value.disp) };
            return LLVMBuildGEP2(obj->builder,
                                 obj->types[LLVM_INT8],
                                 ptr, indexes, 1, "");
         }
         else {
            LLVMValueRef disp = llvm_int64(obj, value.disp);
            return LLVMBuildAdd(obj->builder, ptr, disp, "");
         }
      }
   case JIT_VALUE_EXIT:
      return llvm_int32(obj, value.exit);
   case JIT_VALUE_HANDLE:
      if (!cgb->func->use_relocs)
         return llvm_int32(obj, value.handle);
      {
         LLVMValueRef raw = cgen_load_reloc(obj, cgb->func, "handle");
         return LLVMBuildPtrToInt(obj->builder, raw, obj->types[LLVM_INT32], "");
      }
   case JIT_ADDR_ABS:
      if (value.int64 == 0)
         return LLVMConstNull(obj->types[LLVM_PTR]);
      else if (!cgb->func->use_relocs)
         return llvm_ptr(obj, (void *)(intptr_t)value.int64);
      else
         return cgen_load_reloc(obj, cgb->func, "abs");
   case JIT_VALUE_LOCUS:
      if (!cgb->func->use_relocs)
         return llvm_ptr(obj, value.locus);
      return cgen_load_reloc(obj, cgb->func, "locus");
   default:
      fatal_trace("cannot handle value kind %d", value.kind);
   }
}

static LLVMValueRef cgen_coerce_value(llvm_obj_t *obj, cgen_block_t *cgb,
                                      jit_value_t value, llvm_type_t type)
{
   LLVMValueRef raw = cgen_get_value(obj, cgb, value);
   LLVMTypeRef lltype = LLVMTypeOf(raw);

   switch (type) {
   case LLVM_PTR:
      if (LLVMGetTypeKind(lltype) == LLVMIntegerTypeKind)
         return LLVMBuildIntToPtr(obj->builder, raw, obj->types[LLVM_PTR], "");
      else
         return raw;

   case LLVM_INTPTR:
   case LLVM_INT64:
   case LLVM_INT32:
   case LLVM_INT16:
   case LLVM_INT8:
   case LLVM_INT1:
      switch (LLVMGetTypeKind(lltype)) {
      case LLVMPointerTypeKind:
         if (type == LLVM_INT1)
            return LLVMBuildIsNotNull(obj->builder, raw, "");
         return LLVMBuildPtrToInt(obj->builder, raw, obj->types[type], "");
      case LLVMIntegerTypeKind:
         {
            const int bits1 = LLVMGetIntTypeWidth(lltype);
            const int bits2 = LLVMGetIntTypeWidth(obj->types[type]);

            if (bits2 == 1) {
               LLVMValueRef zero = LLVMConstInt(lltype, 0, false);
               return LLVMBuildICmp(obj->builder, LLVMIntNE, raw, zero, "");
            }
            else if (bits1 < bits2)
               return LLVMBuildSExt(obj->builder, raw, obj->types[type], "");
            else if (bits1 == bits2)
               return raw;
            else
               return LLVMBuildTrunc(obj->builder, raw, obj->types[type], "");
         }
      case LLVMDoubleTypeKind:
         return LLVMBuildBitCast(obj->builder, raw, obj->types[type], "");
      default:
         LLVMDumpType(lltype);
         fatal_trace("cannot coerce type to integer");
      }
      break;

   case LLVM_DOUBLE:
      if (LLVMGetTypeKind(lltype) == LLVMPointerTypeKind)
         raw = LLVMBuildPtrToInt(obj->builder, raw, obj->types[LLVM_INT64], "");
      return LLVMBuildBitCast(obj->builder, raw, obj->types[type], "");

   default:
      return raw;
   }
}

static void cgen_pointer_result(llvm_obj_t *obj, cgen_block_t *cgb,
                                jit_ir_t *ir, LLVMValueRef value)
{
   assert(llvm_is_ptr(value));

   LLVMValueRef ptr = PTR(value);
   DEBUG_ONLY(llvm_set_value_name(ptr, cgen_reg_name(ir->result)));
   cgb->outregs[ir->result] = ptr;
}

static void cgen_sext_result(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir,
                             LLVMValueRef value)
{
   LLVMTypeRef type = LLVMTypeOf(value);
   switch (LLVMGetTypeKind(type)) {
   case LLVMIntegerTypeKind:
      if (LLVMGetIntTypeWidth(type) == 64) {
         DEBUG_ONLY(llvm_set_value_name(value, cgen_reg_name(ir->result)));
         cgb->outregs[ir->result] = value;
      }
      else
         cgb->outregs[ir->result] = LLVMBuildSExt(obj->builder, value,
                                                  obj->types[LLVM_INT64],
                                                  cgen_reg_name(ir->result));
      break;

   case LLVMDoubleTypeKind:
      cgb->outregs[ir->result] = LLVMBuildBitCast(obj->builder, value,
                                                  obj->types[LLVM_INT64],
                                                  cgen_reg_name(ir->result));
      break;

   case LLVMPointerTypeKind:
      cgen_pointer_result(obj, cgb, ir, value);
      break;

   default:
      LLVMDumpType(type);
      fatal_trace("unhandled LLVM type kind in cgen_sext_result");
   }
}

static void cgen_zext_result(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir,
                             LLVMValueRef value)
{
   LLVMTypeRef type = LLVMTypeOf(value);
   switch (LLVMGetTypeKind(type)) {
   case LLVMIntegerTypeKind:
      if (LLVMGetIntTypeWidth(type) == 64) {
         DEBUG_ONLY(llvm_set_value_name(value, cgen_reg_name(ir->result)));
         cgb->outregs[ir->result] = value;
      }
      else
         cgb->outregs[ir->result] = LLVMBuildZExt(obj->builder, value,
                                                  obj->types[LLVM_INT64],
                                                  cgen_reg_name(ir->result));
      break;

   default:
      LLVMDumpType(type);
      fatal_trace("unhandled LLVM type kind in cgen_sext_result");
   }
}

static void cgen_sync_irpos(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   const unsigned irpos = ir - cgb->func->source->irbuf;
   LLVMBuildStore(obj->builder, llvm_int32(obj, irpos), cgb->func->irpos);
}

#if ENABLE_DWARF
static void cgen_debug_loc(llvm_obj_t *obj, cgen_func_t *func, const loc_t *loc)
{
   if (loc_eq(loc, &(func->last_loc)))
      return;

   LLVMMetadataRef dloc = LLVMDIBuilderCreateDebugLocation(
      obj->context, loc->first_line, loc->first_column,
      func->debugmd, NULL);

#ifdef LLVM_HAVE_SET_CURRENT_DEBUG_LOCATION_2
   LLVMSetCurrentDebugLocation2(obj->builder, dloc);
#else
   LLVMValueRef md = LLVMMetadataAsValue(obj->context, dloc);
   LLVMSetCurrentDebugLocation(obj->builder, md);
#endif
}
#endif

static LLVMValueRef cgen_maybe_inline(llvm_obj_t *obj, jit_func_t *callee)
{
   if (INLINE_LIMIT == 0)
      return NULL;

   if (load_acquire(&callee->state) != JIT_FUNC_READY)
      return NULL;

   if (callee->nirs > INLINE_LIMIT)
      return NULL;

   LOCAL_TEXT_BUF tb = tb_new();
   tb_istr(tb, callee->name);
   tb_cat(tb, "!inline");

   LLVMValueRef exist = LLVMGetNamedFunction(obj->module, tb_get(tb));
   if (exist != NULL)
      return exist;

   cgen_func_t func = {
      .name   = tb_get(tb),
      .source = callee,
   };

   LLVMBasicBlockRef old_bb = LLVMGetInsertBlock(obj->builder);
   LLVMClearInsertionPosition(obj->builder);

   cgen_function(obj, &func);

   LLVMSetLinkage(func.llvmfn, LLVMInternalLinkage);

   LLVMPositionBuilderAtEnd(obj->builder, old_bb);

   obj->opt_hint++;
   return func.llvmfn;
}

static void cgen_op_recv(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   assert(ir->arg1.kind == JIT_VALUE_INT64);
   const int nth = ir->arg1.int64;

   LLVMValueRef ptr;
   if (nth < ARGCACHE_SIZE)
      ptr = cgb->func->argcache[nth];
   else {
      assert(nth < JIT_MAX_ARGS);
      LLVMValueRef indexes[] = { llvm_intptr(obj, nth) };
      ptr = LLVMBuildInBoundsGEP2(obj->builder, obj->types[LLVM_INT64],
                                  cgb->func->args, indexes, ARRAY_LEN(indexes),
                                  cgen_arg_name(nth));
   }

   llvm_type_t type = LLVM_INT64;

#ifdef LLVM_HAS_OPAQUE_POINTERS
   LLVMValueRef cast = ptr;
#else
   LLVMTypeRef ptr_type = LLVMPointerType(obj->types[type], 0);
   LLVMValueRef cast =
      LLVMBuildPointerCast(obj->builder, ptr, ptr_type, "");
#endif

   cgb->outregs[ir->result] = LLVMBuildLoad2(obj->builder, obj->types[type],
                                             cast, cgen_reg_name(ir->result));
   LLVMSetAlignment(cgb->outregs[ir->result], sizeof(int64_t));
}

static void cgen_op_send(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   assert(ir->arg1.kind == JIT_VALUE_INT64);
   const int nth = ir->arg1.int64;

   LLVMValueRef value = cgen_get_value(obj, cgb, ir->arg2);
   if (ir->arg2.kind == JIT_VALUE_HANDLE)
      value = LLVMBuildZExt(obj->builder, value, obj->types[LLVM_INT64], "");

   LLVMValueRef ptr;
   if (nth < ARGCACHE_SIZE)
      ptr = cgb->func->argcache[nth];
   else {
      assert(nth < JIT_MAX_ARGS);
      LLVMValueRef indexes[] = { llvm_int32(obj, nth) };
      LLVMTypeRef int64_type = obj->types[LLVM_INT64];
#ifdef LLVM_HAS_OPAQUE_POINTERS
      LLVMValueRef args_cast = cgb->func->args;
#else
      LLVMTypeRef args_ptr_type = LLVMPointerType(int64_type, 0);
      LLVMValueRef args_cast =
         LLVMBuildPointerCast(obj->builder, cgb->func->args, args_ptr_type, "");
#endif
      ptr = LLVMBuildInBoundsGEP2(obj->builder, int64_type,
                                  args_cast, indexes, ARRAY_LEN(indexes),
                                  cgen_arg_name(nth));
   }

#ifdef LLVM_HAS_OPAQUE_POINTERS
   LLVMValueRef store = LLVMBuildStore(obj->builder, value, ptr);
#else
   LLVMTypeRef ptr_type = LLVMPointerType(LLVMTypeOf(value), 0);
   LLVMValueRef cast = LLVMBuildPointerCast(obj->builder, ptr, ptr_type, "");
   LLVMValueRef store = LLVMBuildStore(obj->builder, value, cast);
#endif

   LLVMSetAlignment(store, sizeof(int64_t));
}

static void cgen_op_store(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   llvm_type_t type   = LLVM_INT8 + ir->size;
   LLVMValueRef value = cgen_coerce_value(obj, cgb, ir->arg1, type);
   LLVMValueRef ptr   = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_PTR);

#ifdef LLVM_HAS_OPAQUE_POINTERS
   LLVMValueRef store = LLVMBuildStore(obj->builder, value, ptr);
#else
   LLVMTypeRef ptr_type = LLVMPointerType(LLVMTypeOf(value), 0);
   LLVMValueRef cast = LLVMBuildPointerCast(obj->builder, ptr, ptr_type, "");
   LLVMValueRef store = LLVMBuildStore(obj->builder, value, cast);
#endif

   LLVMSetAlignment(store, 1 << ir->size);
}

static void cgen_op_load(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef ptr = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_PTR);

   llvm_type_t type = LLVM_INT8 + ir->size;

#ifndef LLVM_HAS_OPAQUE_POINTERS
   LLVMTypeRef ptr_type = LLVMPointerType(obj->types[type], 0);
   ptr = LLVMBuildPointerCast(obj->builder, ptr, ptr_type, "");
#endif

   if (type == LLVM_INT64) {
      LLVMValueRef value = LLVMBuildLoad2(obj->builder, obj->types[type],
                                          ptr, cgen_reg_name(ir->result));
      LLVMSetAlignment(value, 1 << ir->size);
      cgb->outregs[ir->result] = value;
   }
   else {
      LLVMValueRef tmp =
         LLVMBuildLoad2(obj->builder, obj->types[type], ptr, "");
      LLVMSetAlignment(tmp, 1 << ir->size);
      if (ir->op == J_ULOAD)
         cgen_zext_result(obj, cgb, ir, tmp);
      else
         cgen_sext_result(obj, cgb, ir, tmp);
   }
}

static void cgen_op_add(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   llvm_fn_t fn = LLVM_LAST_FN;
   if (ir->cc == JIT_CC_O)
      fn = LLVM_ADD_OVERFLOW_S8 + ir->size;
   else if (ir->cc == JIT_CC_C)
      fn = LLVM_ADD_OVERFLOW_U8 + ir->size;

   if (fn != LLVM_LAST_FN) {
      llvm_type_t type = LLVM_INT8 + ir->size;
      LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, type);
      LLVMValueRef arg2 = cgen_coerce_value(obj, cgb, ir->arg2, type);

      LLVMValueRef args[] = { arg1, arg2 };
      LLVMValueRef pair = llvm_call_fn(obj, fn, args, 2);

      LLVMValueRef result = LLVMBuildExtractValue(obj->builder, pair, 0, "");
      cgb->outflags = LLVMBuildExtractValue(obj->builder, pair, 1, "FLAGS");

      if (ir->cc == JIT_CC_C)
         cgen_zext_result(obj, cgb, ir, result);
      else
         cgen_sext_result(obj, cgb, ir, result);
   }
   else {
      LLVMValueRef arg1 = cgen_get_value(obj, cgb, ir->arg1);
      LLVMValueRef arg2 = cgen_get_value(obj, cgb, ir->arg2);
      const bool p1 = llvm_is_ptr(arg1);
      const bool p2 = llvm_is_ptr(arg2);

      if (p1 && !p2) {
         LLVMValueRef indexes[] = { arg2 };
         LLVMValueRef ptr = LLVMBuildGEP2(obj->builder, obj->types[LLVM_INT8],
                                          arg1, indexes, 1, "");
         cgen_pointer_result(obj, cgb, ir, ptr);
      }
      else if (!p1 && p2) {
         LLVMValueRef indexes[] = { arg1 };
         LLVMValueRef ptr = LLVMBuildGEP2(obj->builder, obj->types[LLVM_INT8],
                                          arg2, indexes, 1, "");
         cgen_pointer_result(obj, cgb, ir, ptr);
      }
      else {
         if (p1)
            arg1 = LLVMBuildPtrToInt(obj->builder, arg1,
                                     obj->types[LLVM_INT64], "");
         if (p2)
            arg2 = LLVMBuildPtrToInt(obj->builder, arg2,
                                     obj->types[LLVM_INT64], "");
         cgb->outregs[ir->result] = LLVMBuildAdd(obj->builder, arg1, arg2,
                                                 cgen_reg_name(ir->result));
      }
   }
}

static void cgen_op_sub(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   llvm_fn_t fn = LLVM_LAST_FN;
   if (ir->cc == JIT_CC_O)
      fn = LLVM_SUB_OVERFLOW_S8 + ir->size;
   else if (ir->cc == JIT_CC_C)
      fn = LLVM_SUB_OVERFLOW_U8 + ir->size;

   if (fn != LLVM_LAST_FN) {
      llvm_type_t type = LLVM_INT8 + ir->size;
      LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, type);
      LLVMValueRef arg2 = cgen_coerce_value(obj, cgb, ir->arg2, type);

      LLVMValueRef args[] = { arg1, arg2 };
      LLVMValueRef pair = llvm_call_fn(obj, fn, args, 2);

      LLVMValueRef result = LLVMBuildExtractValue(obj->builder, pair, 0, "");
      cgb->outflags = LLVMBuildExtractValue(obj->builder, pair, 1, "FLAGS");

      if (ir->cc == JIT_CC_C)
         cgen_zext_result(obj, cgb, ir, result);
      else
         cgen_sext_result(obj, cgb, ir, result);
   }
   else {
      LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_INT64);
      LLVMValueRef arg2 = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_INT64);
      cgb->outregs[ir->result] = LLVMBuildSub(obj->builder, arg1, arg2,
                                              cgen_reg_name(ir->result));
   }
}

static void cgen_op_mul(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   llvm_fn_t fn = LLVM_LAST_FN;
   if (ir->cc == JIT_CC_O)
      fn = LLVM_MUL_OVERFLOW_S8 + ir->size;
   else if (ir->cc == JIT_CC_C)
      fn = LLVM_MUL_OVERFLOW_U8 + ir->size;

   if (fn != LLVM_LAST_FN) {
      llvm_type_t type = LLVM_INT8 + ir->size;
      LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, type);
      LLVMValueRef arg2 = cgen_coerce_value(obj, cgb, ir->arg2, type);

      LLVMValueRef args[] = { arg1, arg2 };
      LLVMValueRef pair = llvm_call_fn(obj, fn, args, 2);

      LLVMValueRef result = LLVMBuildExtractValue(obj->builder, pair, 0, "");
      cgb->outflags = LLVMBuildExtractValue(obj->builder, pair, 1, "FLAGS");

      if (ir->cc == JIT_CC_C)
         cgen_zext_result(obj, cgb, ir, result);
      else
         cgen_sext_result(obj, cgb, ir, result);
   }
   else {
      LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_INT64);
      LLVMValueRef arg2 = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_INT64);
      cgb->outregs[ir->result] = LLVMBuildMul(obj->builder, arg1, arg2,
                                              cgen_reg_name(ir->result));
   }
}

static void cgen_op_div(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_INT64);
   LLVMValueRef arg2 = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_INT64);

   cgb->outregs[ir->result] = LLVMBuildSDiv(obj->builder, arg1, arg2,
                                            cgen_reg_name(ir->result));
}

static void cgen_op_rem(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_INT64);
   LLVMValueRef arg2 = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_INT64);

   cgb->outregs[ir->result] = LLVMBuildSRem(obj->builder, arg1, arg2,
                                            cgen_reg_name(ir->result));
}

static void cgen_op_shl(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_INT64);
   LLVMValueRef arg2 = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_INT64);

   LLVMValueRef shift = LLVMBuildShl(obj->builder, arg1, arg2,
                                     cgen_reg_name(ir->result));

   if (ir->arg2.kind == JIT_VALUE_INT64 && (uint64_t)ir->arg2.int64 < 64)
      cgb->outregs[ir->result] = shift;
   else {
      LLVMValueRef inrange = LLVMBuildICmp(obj->builder, LLVMIntULT, arg2,
                                           llvm_int64(obj, 64), "");
      cgb->outregs[ir->result] = LLVMBuildSelect(obj->builder, inrange, shift,
                                                 llvm_int64(obj, 0), "");
   }
}

static void cgen_op_shr(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_INT64);
   LLVMValueRef arg2 = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_INT64);

   LLVMValueRef shift = LLVMBuildLShr(obj->builder, arg1, arg2,
                                      cgen_reg_name(ir->result));

   if (ir->arg2.kind == JIT_VALUE_INT64 && (uint64_t)ir->arg2.int64 < 64)
      cgb->outregs[ir->result] = shift;
   else {
      LLVMValueRef inrange = LLVMBuildICmp(obj->builder, LLVMIntULT, arg2,
                                           llvm_int64(obj, 64), "");
      cgb->outregs[ir->result] = LLVMBuildSelect(obj->builder, inrange, shift,
                                                 llvm_int64(obj, 0), "");
   }
}

static void cgen_op_asr(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_INT64);
   LLVMValueRef arg2 = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_INT64);

   LLVMValueRef shift = LLVMBuildAShr(obj->builder, arg1, arg2,
                                      cgen_reg_name(ir->result));

   if (ir->arg2.kind == JIT_VALUE_INT64 && (uint64_t)ir->arg2.int64 < 64)
      cgb->outregs[ir->result] = shift;
   else {
      // A shift by 64 or more fills with the sign bit, as in the
      // interpreter (the LLVM shift is poison there)
      LLVMValueRef inrange = LLVMBuildICmp(obj->builder, LLVMIntULT, arg2,
                                           llvm_int64(obj, 64), "");
      LLVMValueRef fill = LLVMBuildAShr(obj->builder, arg1,
                                        llvm_int64(obj, 63), "");
      cgb->outregs[ir->result] = LLVMBuildSelect(obj->builder, inrange, shift,
                                                 fill, "");
   }
}

static void cgen_op_fadd(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_DOUBLE);
   LLVMValueRef arg2 = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_DOUBLE);

   LLVMValueRef real = LLVMBuildFAdd(obj->builder, arg1, arg2, "");
   cgen_sext_result(obj, cgb, ir, real);
}

static void cgen_op_fsub(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_DOUBLE);
   LLVMValueRef arg2 = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_DOUBLE);

   LLVMValueRef real = LLVMBuildFSub(obj->builder, arg1, arg2, "");
   cgen_sext_result(obj, cgb, ir, real);
}

static void cgen_op_fmul(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_DOUBLE);
   LLVMValueRef arg2 = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_DOUBLE);

   LLVMValueRef real = LLVMBuildFMul(obj->builder, arg1, arg2, "");
   cgen_sext_result(obj, cgb, ir, real);
}

static void cgen_op_fdiv(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_DOUBLE);
   LLVMValueRef arg2 = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_DOUBLE);

   LLVMValueRef real = LLVMBuildFDiv(obj->builder, arg1, arg2, "");
   cgen_sext_result(obj, cgb, ir, real);
}

static void cgen_op_fneg(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_DOUBLE);

   LLVMValueRef real = LLVMBuildFNeg(obj->builder, arg1, "");
   cgen_sext_result(obj, cgb, ir, real);
}

static void cgen_op_fcvtns(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_DOUBLE);

   LLVMValueRef args[] = { llvm_real(obj, 0.5), arg1 };
   LLVMValueRef half = llvm_call_fn(obj, LLVM_COPYSIGN_F64, args, 2);
   LLVMValueRef rounded = LLVMBuildFAdd(obj->builder, arg1, half, "");

   cgb->outregs[ir->result] = LLVMBuildFPToSI(obj->builder, rounded,
                                              obj->types[LLVM_INT64],
                                              cgen_reg_name(ir->result));
}

static void cgen_op_scvtf(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_INT64);

   LLVMValueRef real = LLVMBuildSIToFP(obj->builder, arg1,
                                       obj->types[LLVM_DOUBLE], "");
   cgen_sext_result(obj, cgb, ir, real);
}

static void cgen_op_not(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_INT1);
   LLVMValueRef logical = LLVMBuildNot(obj->builder, arg1, "");
   cgen_zext_result(obj, cgb, ir, logical);
}

static void cgen_op_and(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_INT64);
   LLVMValueRef arg2 = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_INT64);

   LLVMValueRef logical = LLVMBuildAnd(obj->builder, arg1, arg2, "");
   cgen_zext_result(obj, cgb, ir, logical);
}

static void cgen_op_or(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_INT64);
   LLVMValueRef arg2 = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_INT64);

   LLVMValueRef logical = LLVMBuildOr(obj->builder, arg1, arg2, "");
   cgen_zext_result(obj, cgb, ir, logical);
}

static void cgen_op_xor(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_INT64);
   LLVMValueRef arg2 = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_INT64);

   LLVMValueRef logical = LLVMBuildXor(obj->builder, arg1, arg2, "");
   cgen_zext_result(obj, cgb, ir, logical);
}

static void cgen_op_ret(llvm_obj_t *obj, jit_ir_t *ir)
{
   LLVMBuildRetVoid(obj->builder);
}

static void cgen_op_jump(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   if (ir->cc == JIT_CC_NONE) {
      assert(cgb->source->out.count == 1);
      LLVMBasicBlockRef dest =
         cgb->func->blocks[jit_get_edge(&(cgb->source->out), 0)].bbref;
      LLVMBuildBr(obj->builder, dest);
   }
   else if (ir->cc == JIT_CC_T) {
      assert(cgb->source->out.count == 2);
      LLVMBasicBlockRef dest_t =
         cgb->func->blocks[jit_get_edge(&(cgb->source->out), 1)].bbref;
      LLVMBasicBlockRef dest_f = (cgb + 1)->bbref;
      LLVMBuildCondBr(obj->builder, cgb->outflags, dest_t, dest_f);
   }
   else if (ir->cc == JIT_CC_F) {
      assert(cgb->source->out.count == 2);
      LLVMBasicBlockRef dest_t =
         cgb->func->blocks[jit_get_edge(&(cgb->source->out), 1)].bbref;
      LLVMBasicBlockRef dest_f = (cgb + 1)->bbref;
      LLVMBuildCondBr(obj->builder, cgb->outflags, dest_f, dest_t);
   }
   else
      cgen_abort(cgb, ir, "unhandled jump condition code");
}

static void cgen_op_cmp(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_get_value(obj, cgb, ir->arg1);
   LLVMValueRef arg2 = cgen_get_value(obj, cgb, ir->arg2);

   const bool arg1_ptr = llvm_is_ptr(arg1);
   const bool arg2_ptr = llvm_is_ptr(arg2);

   if (arg1_ptr && !arg2_ptr)
      arg2 = LLVMBuildIntToPtr(obj->builder, arg2, obj->types[LLVM_PTR], "");
   else if (!arg1_ptr && arg2_ptr)
      arg1 = LLVMBuildIntToPtr(obj->builder, arg1, obj->types[LLVM_PTR], "");

   LLVMIntPredicate pred = cgen_int_pred(cgb, ir);
   cgb->outflags = LLVMBuildICmp(obj->builder, pred, arg1, arg2, "FLAGS");
}

static void cgen_op_ccmp(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_get_value(obj, cgb, ir->arg1);
   LLVMValueRef arg2 = cgen_get_value(obj, cgb, ir->arg2);

   const bool arg1_ptr = llvm_is_ptr(arg1);
   const bool arg2_ptr = llvm_is_ptr(arg2);

   if (arg1_ptr && !arg2_ptr)
      arg2 = LLVMBuildIntToPtr(obj->builder, arg2, obj->types[LLVM_PTR], "");
   else if (!arg1_ptr && arg2_ptr)
      arg1 = LLVMBuildIntToPtr(obj->builder, arg1, obj->types[LLVM_PTR], "");

   LLVMIntPredicate pred = cgen_int_pred(cgb, ir);
   LLVMValueRef cmp = LLVMBuildICmp(obj->builder, pred, arg1, arg2, "");

   cgb->outflags = LLVMBuildAnd(obj->builder, cgb->outflags, cmp, "FLAGS");
}

static void cgen_op_fcmp(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_DOUBLE);
   LLVMValueRef arg2 = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_DOUBLE);

   LLVMRealPredicate pred = cgen_real_pred(cgb, ir);
   cgb->outflags = LLVMBuildFCmp(obj->builder, pred, arg1, arg2, "FLAGS");
}

static void cgen_op_fccmp(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_DOUBLE);
   LLVMValueRef arg2 = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_DOUBLE);

   LLVMRealPredicate pred = cgen_real_pred(cgb, ir);
   LLVMValueRef cmp = LLVMBuildFCmp(obj->builder, pred, arg1, arg2, "");

   cgb->outflags = LLVMBuildAnd(obj->builder, cgb->outflags, cmp, "FLAGS");
}

static void cgen_op_cset(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   cgen_zext_result(obj, cgb, ir, cgb->outflags);
}

static void cgen_op_csel(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_get_value(obj, cgb, ir->arg1);
   LLVMValueRef arg2 = cgen_get_value(obj, cgb, ir->arg2);

   LLVMTypeRef type1 = LLVMTypeOf(arg1), type2 = LLVMTypeOf(arg2);
   if (type1 != type2) {
      LLVMTypeKind kind1 = LLVMGetTypeKind(type1);
      LLVMTypeKind kind2 = LLVMGetTypeKind(type2);

      if (kind1 == LLVMDoubleTypeKind || kind2 == LLVMDoubleTypeKind) {
         arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_DOUBLE);
         arg2 = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_DOUBLE);
      }
      else if (kind1 == LLVMPointerTypeKind)
         arg2 = LLVMBuildIntToPtr(obj->builder, arg2, obj->types[LLVM_PTR], "");
      else if (kind2 == LLVMPointerTypeKind)
         arg1 = LLVMBuildIntToPtr(obj->builder, arg1, obj->types[LLVM_PTR], "");
   }

   LLVMValueRef result =
      LLVMBuildSelect(obj->builder, cgb->outflags, arg1, arg2, "");

   cgen_sext_result(obj, cgb, ir, result);
}

static bool cgen_is_svsim_mark(cgen_block_t *cgb, jit_ir_t *ir)
{
   if (ir->op != J_CALL)
      return false;

   static ident_t svsim_mark_i = NULL;
   if (svsim_mark_i == NULL)
      svsim_mark_i = ident_new("__svsim_mark");

   jit_func_t *callee = jit_get_func(cgb->func->source->jit, ir->arg1.handle);
   return callee->name == svsim_mark_i;
}

#ifdef LLVM_HAS_OPAQUE_POINTERS
// The mark exit of --sv-engine=fast generated code is called for most
// stores that change a net: call the runtime function directly instead
// of through the entry of the intrinsic (which cannot fail or unwind)
static void cgen_svsim_mark_call(llvm_obj_t *obj, cgen_block_t *cgb,
                                 LLVMValueRef ctx, LLVMValueRef local)
{
   // The relocation slot of the callee is still allocated in the order of
   // the calls (jit_cache_prepare_slots)
   if (cgb->func->use_relocs)
      cgb->func->reloc_cursor++;

   LLVMValueRef args[] = { ctx, local };
   llvm_call_fn(obj, LLVM_SVSIM_MARK_FAST, args, ARRAY_LEN(args));
}
#endif

static bool cgen_direct_call(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
#ifndef LLVM_HAS_OPAQUE_POINTERS
   return false;
#else
   if (!cgen_is_svsim_mark(cgb, ir))
      return false;

   LLVMTypeRef int64_type = obj->types[LLVM_INT64];
   LLVMValueRef ctx = LLVMBuildLoad2(obj->builder, int64_type,
                                     cgb->func->argcache[0], "");
   LLVMValueRef local = LLVMBuildLoad2(obj->builder, int64_type,
                                       cgb->func->argcache[1], "");
   cgen_svsim_mark_call(
      obj, cgb,
      LLVMBuildIntToPtr(obj->builder, ctx, obj->types[LLVM_PTR], ""),
      LLVMBuildTrunc(obj->builder, local, obj->types[LLVM_INT32], ""));

   // The intrinsic's result
   LLVMBuildStore(obj->builder, llvm_int64(obj, 0), cgb->func->argcache[0]);
   return true;
#endif
}

static void cgen_op_call(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   if (cgen_direct_call(obj, cgb, ir))
      return;

   cgen_sync_irpos(obj, cgb, ir);

   LLVMValueRef fptr;
   if (cgb->func->use_relocs)
      fptr = cgen_load_reloc(obj, cgb->func, "callee");
   else
      fptr = llvm_ptr(obj, jit_get_func(cgb->func->source->jit, ir->arg1.handle));

   LLVMValueRef entry = NULL;
   if (INLINE_LIMIT > 0) {
      jit_func_t *callee = jit_get_func(cgb->func->source->jit, ir->arg1.handle);
      entry = cgen_maybe_inline(obj, callee);
   }
   if (entry == NULL) {
      // Must have acquire semantics to synchronise with installing new code
      entry = llvm_load_ptr(obj, fptr, "entry");
      LLVMSetAlignment(entry, sizeof(void *));
      LLVMSetOrdering(entry, LLVMAtomicOrderingAcquire);

#ifndef LLVM_HAS_OPAQUE_POINTERS
      LLVMTypeRef ptr_type = LLVMPointerType(obj->types[LLVM_ENTRY_FN], 0);
      entry = LLVMBuildPointerCast(obj->builder, entry, ptr_type, "");
#endif
   }

   LLVMValueRef args[] = {
      fptr,
      PTR(cgb->func->anchor),
      cgb->func->args,
      cgb->func->tlab,
   };
   LLVMBuildCall2(obj->builder, obj->types[LLVM_ENTRY_FN], entry,
                  args, ARRAY_LEN(args), "");
}

static void cgen_op_lea(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef ptr = cgen_get_value(obj, cgb, ir->arg1);

   if (llvm_is_ptr(ptr))
      cgen_pointer_result(obj, cgb, ir, ptr);
   else
      cgen_zext_result(obj, cgb, ir, ptr);
}

static void cgen_op_mov(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef value = cgen_get_value(obj, cgb, ir->arg1);
   cgen_sext_result(obj, cgb, ir, value);
}

static void cgen_op_neg(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_INT64);
   LLVMValueRef neg =
      LLVMBuildNeg(obj->builder, arg1, cgen_reg_name(ir->result));

   cgb->outregs[ir->result] = neg;
}

static void cgen_op_clamp(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_INT64);
   LLVMValueRef zero = llvm_int64(obj, 0);
   LLVMValueRef isneg = LLVMBuildICmp(obj->builder, LLVMIntSLT, arg1, zero, "");
   LLVMValueRef clamp = LLVMBuildSelect(obj->builder, isneg, zero, arg1, "");

   cgb->outregs[ir->result] = clamp;
}

static void cgen_macro_exp(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   const jit_size_t sz = (ir->size <= JIT_SZ_64) ? ir->size : JIT_SZ_64;
   llvm_fn_t fn = LLVM_EXP_OVERFLOW_S64;
   if (ir->cc == JIT_CC_O)
      fn = LLVM_EXP_OVERFLOW_S8 + sz;
   else if (ir->cc == JIT_CC_C)
      fn = LLVM_EXP_OVERFLOW_U8 + sz;

   llvm_type_t type = LLVM_INT8 + sz;
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, type);
   LLVMValueRef arg2 = cgen_coerce_value(obj, cgb, ir->arg2, type);

   LLVMValueRef args[] = { arg1, arg2 };
   LLVMValueRef pair = llvm_call_fn(obj, fn, args, 2);

   LLVMValueRef result = LLVMBuildExtractValue(obj->builder, pair, 0, "");
   cgb->outflags = LLVMBuildExtractValue(obj->builder, pair, 1, "FLAGS");

   if (ir->cc == JIT_CC_C)
      cgen_zext_result(obj, cgb, ir, result);
   else
      cgen_sext_result(obj, cgb, ir, result);
}

static void cgen_macro_fexp(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef arg1 = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_DOUBLE);
   LLVMValueRef arg2 = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_DOUBLE);

   LLVMValueRef args[] = { arg1, arg2 };
   LLVMValueRef real = llvm_call_fn(obj, LLVM_POW_F64, args, 2);

   cgen_sext_result(obj, cgb, ir, real);
}

static void cgen_macro_copy(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef count = cgb->outregs[ir->result];
   if (llvm_is_ptr(count))
      count = LLVMBuildPtrToInt(obj->builder, count, obj->types[LLVM_INT64], "");
   LLVMValueRef dest  = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_PTR);
   LLVMValueRef src   = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_PTR);

#ifdef LLVM_HAS_OPAQUE_POINTERS
   if (LLVMIsAConstantInt(count) && LLVMConstIntGetZExtValue(count) <= 64) {
      LLVMValueRef args[] = {
         dest,
         src,
         count,
         llvm_int1(obj, 0),
      };
      llvm_call_fn(obj, LLVM_MEMCPY_INLINE, args, ARRAY_LEN(args));
   }
   else
#endif
      LLVMBuildMemCpy(obj->builder, dest, 0, src, 0, count);
}

static void cgen_macro_move(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef count = cgb->outregs[ir->result];
   if (llvm_is_ptr(count))
      count = LLVMBuildPtrToInt(obj->builder, count, obj->types[LLVM_INT64], "");
   LLVMValueRef dest  = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_PTR);
   LLVMValueRef src   = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_PTR);

   LLVMBuildMemMove(obj->builder, dest, 0, src, 0, count);
}

static void cgen_macro_bzero(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef count = cgb->outregs[ir->result];
   if (llvm_is_ptr(count))
      count = LLVMBuildPtrToInt(obj->builder, count, obj->types[LLVM_INT64], "");
   LLVMValueRef dest  = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_PTR);

#ifdef LLVM_HAS_OPAQUE_POINTERS
   if (LLVMIsAConstantInt(count) && LLVMConstIntGetZExtValue(count) <= 64) {
      LLVMValueRef args[] = {
         dest,
         llvm_int8(obj, 0),
         count,
         llvm_int1(obj, 0),
      };
      llvm_call_fn(obj, LLVM_MEMSET_INLINE, args, ARRAY_LEN(args));
   }
   else
#endif
      LLVMBuildMemSet(obj->builder, PTR(dest), llvm_int8(obj, 0), count, 0);
}

static void cgen_macro_memset(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef count = cgb->outregs[ir->result];
   if (llvm_is_ptr(count))
      count = LLVMBuildPtrToInt(obj->builder, count, obj->types[LLVM_INT64], "");
   LLVMValueRef dest  = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_PTR);
   LLVMValueRef value = cgen_coerce_value(obj, cgb, ir->arg2,
                                          LLVM_INT8 + ir->size);

   if (ir->size == JIT_SZ_8) {
#ifdef LLVM_HAS_OPAQUE_POINTERSS
      if (LLVMIsAConstantInt(count) && LLVMConstIntGetZExtValue(count) <= 64) {
         LLVMValueRef args[] = {
            dest,
            value,
            count,
            llvm_int1(obj, 0),
         };
         llvm_call_fn(obj, LLVM_MEMSET_INLINE, args, ARRAY_LEN(args));
      }
      else
#endif
         LLVMBuildMemSet(obj->builder, PTR(dest), value, count, 0);
   }
   else {
      LLVMValueRef args[] = { dest, value, count, };
      llvm_call_fn(obj, LLVM_MEMSET_U8 + ir->size, args, ARRAY_LEN(args));
   }
}

static void cgen_macro_exit(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   cgen_sync_irpos(obj, cgb, ir);

   switch (ir->arg1.exit) {
   case JIT_EXIT_TEST_EVENT:
      {
         LLVMValueRef args[] = {
            PTR(cgb->func->anchor),
            cgb->func->args,
            cgb->func->tlab,
         };
         llvm_call_fn(obj, LLVM_TEST_EVENT, args, ARRAY_LEN(args));
      }
      break;

   case JIT_EXIT_LAST_EVENT:
      {
         LLVMValueRef args[] = {
            PTR(cgb->func->anchor),
            cgb->func->args,
            cgb->func->tlab,
         };
         llvm_call_fn(obj, LLVM_LAST_EVENT, args, ARRAY_LEN(args));
      }
      break;

   case JIT_EXIT_SCHED_INACTIVE:
      {
         LLVMValueRef args[] = {
            PTR(cgb->func->anchor),
         };
         llvm_call_fn(obj, LLVM_SCHED_INACTIVE, args, ARRAY_LEN(args));
      }
      break;

   default:
      {
         LLVMValueRef which = cgen_get_value(obj, cgb, ir->arg1);

         LLVMValueRef args[] = {
            which,
            PTR(cgb->func->anchor),
            cgb->func->args,
            cgb->func->tlab,
         };
         llvm_call_fn(obj, LLVM_DO_EXIT, args, ARRAY_LEN(args));
      }
      break;
   }
}

static void cgen_macro_galloc(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   cgen_sync_irpos(obj, cgb, ir);

   LLVMValueRef size = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_INTPTR);

   LLVMValueRef args[] = {
      size,
      cgb->func->anchor
   };
   LLVMValueRef ptr = llvm_call_fn(obj, LLVM_MSPACE_ALLOC, args,
                                   ARRAY_LEN(args));

   cgen_pointer_result(obj, cgb, ir, ptr);
}

static void cgen_macro_lalloc(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   cgen_sync_irpos(obj, cgb, ir);

   LLVMValueRef size = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_INTPTR);

   LLVMValueRef args[] = {
      cgb->func->tlab,
      size,
      cgb->func->anchor
   };
   LLVMValueRef ptr = llvm_call_fn(obj, LLVM_TLAB_ALLOC, args,
                                   ARRAY_LEN(args));

   cgen_pointer_result(obj, cgb, ir, ptr);
}

static void cgen_macro_salloc(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMBasicBlockRef old_bb = LLVMGetInsertBlock(obj->builder);
   LLVMBasicBlockRef first_bb = LLVMGetFirstBasicBlock(cgb->func->llvmfn);
   LLVMValueRef first_inst = LLVMGetFirstInstruction(first_bb);
   if (first_inst != NULL)
      LLVMPositionBuilderBefore(obj->builder, first_inst);
   else
      LLVMPositionBuilderAtEnd(obj->builder, first_bb);

   assert(ir->arg2.kind == JIT_VALUE_INT64);
   assert(ir->arg2.int64 >= 0 && ir->arg2.int64 <= UINT_MAX);

   LLVMValueRef ptr;
   if (ir->arg2.int64 <= 8)
      ptr = LLVMBuildAlloca(obj->builder, obj->types[LLVM_INT64], "");
   else
      ptr = LLVMBuildAlloca(obj->builder,
                            LLVMArrayType(obj->types[LLVM_INT8],
                                          (unsigned)ir->arg2.int64),
                            "");
   LLVMSetAlignment(ptr, 8);

   LLVMPositionBuilderAtEnd(obj->builder, old_bb);

   cgen_pointer_result(obj, cgb, ir, ptr);
}

static void cgen_macro_getpriv(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef ptrptr;
   if (cgb->func->use_relocs)
      ptrptr = cgen_load_reloc(obj, cgb->func, "privptr");
   else {
      jit_func_t *f = jit_get_func(cgb->func->source->jit, ir->arg1.handle);
      ptrptr = llvm_ptr(obj, jit_get_privdata_ptr(f->jit, f));
   }

   LLVMValueRef ptr = llvm_load_ptr(obj, ptrptr, "p2");
   LLVMSetAlignment(ptr, sizeof(void *));
   LLVMSetOrdering(ptr, LLVMAtomicOrderingAcquire);

   cgen_pointer_result(obj, cgb, ir, ptr);
}

static void cgen_macro_putpriv(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef handle = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_INT32);
   LLVMValueRef value = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_PTR);

   LLVMValueRef args[] = {
      handle,
      value,
   };
   llvm_call_fn(obj, LLVM_PUTPRIV, args, ARRAY_LEN(args));
}

static void cgen_macro_pack(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef args[] = {
      cgen_coerce_value(obj, cgb, ir->arg1, LLVM_PTR),
      cgen_coerce_value(obj, cgb, ir->arg2, LLVM_INT32),
      cgb->func->args,
   };
   llvm_call_fn(obj, LLVM_PACK, args, ARRAY_LEN(args));
}

static void cgen_macro_unpack(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef args[] = {
      cgen_coerce_value(obj, cgb, ir->arg1, LLVM_INT64),
      cgen_coerce_value(obj, cgb, ir->arg2, LLVM_INT64),
      cgb->func->args,
   };
   llvm_call_fn(obj, LLVM_UNPACK, args, ARRAY_LEN(args));
}

static void cgen_macro_vec4op(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   cgen_sync_irpos(obj, cgb, ir);

   LLVMValueRef op = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_INT32);
   LLVMValueRef size = cgen_coerce_value(obj, cgb, ir->arg2, LLVM_INT32);

   LLVMValueRef args[] = {
      op,
      cgb->func->anchor,
      cgb->func->args,
      size,
      cgb->func->tlab,
   };
   llvm_call_fn(obj, LLVM_VEC4OP, args, ARRAY_LEN(args));
}

static void cgen_macro_case(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   jit_ir_t *first = cgb->func->source->irbuf + cgb->source->first;
   if (ir > first && (ir - 1)->op == MACRO_CASE)
      return;    // Combined into previous $CASE

   LLVMBasicBlockRef elsebb = (cgb + 1)->bbref;

   LLVMValueRef test = cgb->outregs[ir->result];
   assert(test != NULL);
   if (llvm_is_ptr(test))
      test = LLVMBuildPtrToInt(obj->builder, test, obj->types[LLVM_INT64], "");

   jit_ir_t *last = cgb->func->source->irbuf + cgb->source->last;

   const int numcases = last - ir + 1;
   assert(cgb->source->out.count == numcases + 1);

   LLVMValueRef stmt = LLVMBuildSwitch(obj->builder, test, elsebb, numcases);

   for (int nth = 0; nth < numcases; ir++, nth++) {
      assert(ir->op == MACRO_CASE);

      LLVMValueRef onval = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_INT64);
      LLVMBasicBlockRef dest =
         cgb->func->blocks[jit_get_edge(&(cgb->source->out), nth + 1)].bbref;

      LLVMAddCase(stmt, onval, dest);
   }
}

static void cgen_macro_trim(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   if (ir->result != JIT_REG_INVALID) {
      LLVMValueRef watermark_ptr;
      if (ir->arg1.kind != JIT_VALUE_INVALID)
         watermark_ptr = LLVMBuildStructGEP2(obj->builder,
                                             obj->types[LLVM_TLAB],
                                             cgb->func->tlab, 1, "");
      else
         watermark_ptr = LLVMBuildStructGEP2(obj->builder,
                                             obj->types[LLVM_ANCHOR],
                                             cgb->func->anchor, 3, "");
      LLVMValueRef watermark = LLVMBuildLoad2(obj->builder,
                                              obj->types[LLVM_INT32],
                                              watermark_ptr, "");
      cgb->outregs[ir->result] = LLVMBuildZExt(obj->builder, watermark,
                                               obj->types[LLVM_INT64], "");
      return;
   }

   LLVMValueRef watermark;
   if (ir->arg1.kind != JIT_VALUE_INVALID)
      watermark = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_INT32);
   else {
      LLVMValueRef watermark_ptr = LLVMBuildStructGEP2(obj->builder,
                                                       obj->types[LLVM_ANCHOR],
                                                       cgb->func->anchor, 3, "");
      watermark = LLVMBuildLoad2(obj->builder,
                                 obj->types[LLVM_INT32],
                                 watermark_ptr, "");
   }
   LLVMValueRef alloc_ptr = LLVMBuildStructGEP2(obj->builder,
                                                obj->types[LLVM_TLAB],
                                                cgb->func->tlab, 1, "");
   if (ir->arg1.kind != JIT_VALUE_INVALID) {
      LLVMValueRef cur = LLVMBuildLoad2(obj->builder, obj->types[LLVM_INT32],
                                        alloc_ptr, "");
      LLVMValueRef lt = LLVMBuildICmp(obj->builder, LLVMIntULT, watermark, cur, "");
      watermark = LLVMBuildSelect(obj->builder, lt, watermark, cur, "");
   }
   LLVMBuildStore(obj->builder, watermark, alloc_ptr);
}

static void cgen_macro_mem_dirty(llvm_obj_t *obj, cgen_block_t *cgb,
                                 jit_ir_t *ir)
{
   LLVMValueRef dirty_ptr = LLVMBuildStructGEP2(obj->builder,
                                                obj->types[LLVM_TLAB],
                                                cgb->func->tlab, 3, "");
   LLVMBuildStore(obj->builder, llvm_int64(obj, 1), dirty_ptr);
}

static void cgen_macro_reexec(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef fptr = LLVMGetParam(cgb->func->llvmfn, 0);

   // Must have acquire semantics to synchronise with installing new code
   LLVMValueRef entry = llvm_load_ptr(obj, fptr, "entry");
   LLVMSetAlignment(entry, sizeof(void *));
   LLVMSetOrdering(entry, LLVMAtomicOrderingAcquire);

#ifndef LLVM_HAS_OPAQUE_POINTERS
   LLVMTypeRef ptr_type = LLVMPointerType(obj->types[LLVM_ENTRY_FN], 0);
   entry = LLVMBuildPointerCast(obj->builder, entry, ptr_type, "");
#endif

   LLVMValueRef args[] = {
      fptr,
      LLVMGetParam(cgb->func->llvmfn, 1),
      cgb->func->args,
      cgb->func->tlab,
   };
   LLVMValueRef call = LLVMBuildCall2(obj->builder, obj->types[LLVM_ENTRY_FN],
                                      entry, args, ARRAY_LEN(args), "");
   LLVMSetTailCall(call, true);

   LLVMBuildRetVoid(obj->builder);
}

static void cgen_macro_sadd(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   LLVMValueRef ptr = cgen_coerce_value(obj, cgb, ir->arg1, LLVM_PTR);
   llvm_type_t type = LLVM_INT8 + ir->size;

#ifndef LLVM_HAS_OPAQUE_POINTERS
   LLVMTypeRef ptr_type = LLVMPointerType(obj->types[type], 0);
   ptr = LLVMBuildPointerCast(obj->builder, ptr, ptr_type, "");
#endif

   LLVMValueRef cur = LLVMBuildLoad2(obj->builder, obj->types[type], ptr, "");
   LLVMValueRef addend = cgen_coerce_value(obj, cgb, ir->arg2, type);

   LLVMValueRef args[] = { cur, addend };
   LLVMValueRef sat = llvm_call_fn(obj, LLVM_ADD_SAT_U8 + ir->size, args, 2);

   LLVMBuildStore(obj->builder, sat, ptr);
}

static void cgen_ir(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   switch (ir->op) {
   case J_RECV:
      cgen_op_recv(obj, cgb, ir);
      break;
   case J_SEND:
      cgen_op_send(obj, cgb, ir);
      break;
   case J_STORE:
      cgen_op_store(obj, cgb, ir);
      break;
   case J_LOAD:
   case J_ULOAD:
      cgen_op_load(obj, cgb, ir);
      break;
   case J_ADD:
      cgen_op_add(obj, cgb, ir);
      break;
   case J_SUB:
      cgen_op_sub(obj, cgb, ir);
      break;
   case J_MUL:
      cgen_op_mul(obj, cgb, ir);
      break;
   case J_DIV:
      cgen_op_div(obj, cgb, ir);
      break;
   case J_REM:
      cgen_op_rem(obj, cgb, ir);
      break;
   case J_SHL:
      cgen_op_shl(obj, cgb, ir);
      break;
   case J_SHR:
      cgen_op_shr(obj, cgb, ir);
      break;
   case J_ASR:
      cgen_op_asr(obj, cgb, ir);
      break;
   case J_FADD:
      cgen_op_fadd(obj, cgb, ir);
      break;
   case J_FSUB:
      cgen_op_fsub(obj, cgb, ir);
      break;
   case J_FMUL:
      cgen_op_fmul(obj, cgb, ir);
      break;
   case J_FDIV:
      cgen_op_fdiv(obj, cgb, ir);
      break;
   case J_FNEG:
      cgen_op_fneg(obj, cgb, ir);
      break;
   case J_FCVTNS:
      cgen_op_fcvtns(obj, cgb, ir);
      break;
   case J_SCVTF:
      cgen_op_scvtf(obj, cgb, ir);
      break;
   case J_NOT:
      cgen_op_not(obj, cgb, ir);
      break;
   case J_AND:
      cgen_op_and(obj, cgb, ir);
      break;
   case J_OR:
      cgen_op_or(obj, cgb, ir);
      break;
   case J_XOR:
      cgen_op_xor(obj, cgb, ir);
      break;
   case J_RET:
      cgen_op_ret(obj, ir);
      break;
   case J_JUMP:
      cgen_op_jump(obj, cgb, ir);
      break;
   case J_CMP:
      cgen_op_cmp(obj, cgb, ir);
      break;
   case J_CCMP:
      cgen_op_ccmp(obj, cgb, ir);
      break;
   case J_FCMP:
      cgen_op_fcmp(obj, cgb, ir);
      break;
   case J_FCCMP:
      cgen_op_fccmp(obj, cgb, ir);
      break;
   case J_CSET:
      cgen_op_cset(obj, cgb, ir);
      break;
   case J_CSEL:
      cgen_op_csel(obj, cgb, ir);
      break;
   case J_CALL:
      cgen_op_call(obj, cgb, ir);
      break;
   case J_LEA:
      cgen_op_lea(obj, cgb, ir);
      break;
   case J_MOV:
      cgen_op_mov(obj, cgb, ir);
      break;
   case J_NEG:
      cgen_op_neg(obj, cgb, ir);
      break;
   case J_CLAMP:
      cgen_op_clamp(obj, cgb, ir);
      break;
   case J_DEBUG:
      DWARF_ONLY(cgen_debug_loc(obj, cgb->func, &(ir->arg1.loc)));
      break;
   case J_TRAP:
   case J_NOP:
      break;
   case MACRO_EXP:
      cgen_macro_exp(obj, cgb, ir);
      break;
   case MACRO_FEXP:
      cgen_macro_fexp(obj, cgb, ir);
      break;
   case MACRO_COPY:
      cgen_macro_copy(obj, cgb, ir);
      break;
   case MACRO_MOVE:
      cgen_macro_move(obj, cgb, ir);
      break;
   case MACRO_BZERO:
      cgen_macro_bzero(obj, cgb, ir);
      break;
   case MACRO_MEMSET:
      cgen_macro_memset(obj, cgb, ir);
      break;
   case MACRO_EXIT:
      cgen_macro_exit(obj, cgb, ir);
      break;
   case MACRO_GALLOC:
      cgen_macro_galloc(obj, cgb, ir);
      break;
   case MACRO_LALLOC:
      cgen_macro_lalloc(obj, cgb, ir);
      break;
   case MACRO_SALLOC:
      cgen_macro_salloc(obj, cgb, ir);
      break;
   case MACRO_GETPRIV:
      cgen_macro_getpriv(obj, cgb, ir);
      break;
   case MACRO_PUTPRIV:
      cgen_macro_putpriv(obj, cgb, ir);
      break;
   case MACRO_PACK:
      cgen_macro_pack(obj, cgb, ir);
      break;
   case MACRO_UNPACK:
      cgen_macro_unpack(obj, cgb, ir);
      break;
   case MACRO_VEC4OP:
      cgen_macro_vec4op(obj, cgb, ir);
      break;
   case MACRO_CASE:
      cgen_macro_case(obj, cgb, ir);
      break;
   case MACRO_TRIM:
      cgen_macro_trim(obj, cgb, ir);
      break;
   case MACRO_MEM_DIRTY:
      cgen_macro_mem_dirty(obj, cgb, ir);
      break;
   case MACRO_REEXEC:
      cgen_macro_reexec(obj, cgb, ir);
      break;
   case MACRO_SADD:
      cgen_macro_sadd(obj, cgb, ir);
      break;
   default:
      cgen_abort(cgb, ir, "cannot generate LLVM for %s", jit_op_name(ir->op));
   }
}


static LLVMValueRef cgen_quiet_ptr(llvm_obj_t *obj, LLVMValueRef base,
                                   int offset, LLVMTypeRef type)
{
   LLVMValueRef idx[] = { llvm_intptr(obj, offset) };
   LLVMValueRef ptr = LLVMBuildInBoundsGEP2(obj->builder,
                                            obj->types[LLVM_INT8],
                                            base, idx, 1, "");
#ifndef LLVM_HAS_OPAQUE_POINTERS
   ptr = LLVMBuildPointerCast(obj->builder, ptr, LLVMPointerType(type, 0), "");
#endif
   return ptr;
}

static LLVMValueRef cgen_quiet_load(llvm_obj_t *obj, LLVMValueRef base,
                                    int offset, LLVMTypeRef type,
                                    unsigned align, const char *name)
{
   LLVMValueRef ptr = cgen_quiet_ptr(obj, base, offset, type);
   LLVMValueRef load = LLVMBuildLoad2(obj->builder, type, ptr, name);
   LLVMSetAlignment(load, align);
   return load;
}

static void cgen_quiet_store(llvm_obj_t *obj, LLVMValueRef value,
                             LLVMValueRef base, int offset, unsigned align)
{
   LLVMValueRef ptr = cgen_quiet_ptr(obj, base, offset, LLVMTypeOf(value));
   LLVMValueRef store = LLVMBuildStore(obj->builder, value, ptr);
   LLVMSetAlignment(store, align);
}

#define QUIET_MAX_BYTES 128

static bool cgen_quiet_waveform(llvm_obj_t *obj, cgen_block_t *cgb,
                                jit_ir_t *ir, LLVMValueRef shared, LLVMValueRef offset,
                                LLVMValueRef value, LLVMBasicBlockRef *slow,
                                LLVMBasicBlockRef *done)
{
   // Inline test for a zero-delay transaction that does not change the
   // value of a fast driver of the whole first nexus: does the same as
   // sched_waveform_quiet and branches to the slow block for the full
   // path through the exit in every other case

   if (RT_MULTITHREADED)
      return false;
   else if (ir[1].arg2.kind == JIT_VALUE_INT64 && ir[1].arg2.int64 != 0)
      return false;   // Never the start of the first nexus
   else if (ir[2].arg2.kind != JIT_VALUE_INT64)
      return false;   // Size not known
   else if (ir[5].arg2.kind != JIT_VALUE_INT64 || ir[5].arg2.int64 <= 0)
      return false;   // Element size not known

   const bool scalar =
      ir[4].arg2.kind == JIT_VALUE_INT64 && ir[4].arg2.int64 == 1;
   const int64_t count = ir[2].arg2.int64;
   const int64_t scale = ir[5].arg2.int64;
   const int64_t bytes = count * scale;

   if (count < 1 || scale > UINT8_MAX || bytes > QUIET_MAX_BYTES)
      return false;
   else if (scalar && (count != 1 || bytes > sizeof(uint64_t)))
      return false;

   LLVMValueRef fn = cgb->func->llvmfn;
   LLVMBasicBlockRef check_bb = llvm_append_block(obj, fn, "quiet_check");
   LLVMBasicBlockRef update_bb = llvm_append_block(obj, fn, "quiet_update");
   *slow = llvm_append_block(obj, fn, "quiet_slow");
   *done = llvm_append_block(obj, fn, "quiet_done");

   LLVMTypeRef i16_type = obj->types[LLVM_INT16];
   LLVMTypeRef i32_type = obj->types[LLVM_INT32];
   LLVMTypeRef i64_type = obj->types[LLVM_INT64];
   LLVMTypeRef data_type = LLVMIntTypeInContext(obj->context, bytes * 8);

   // Model state from the TLAB, NULL outside processes
   LLVMValueRef qptr = LLVMBuildStructGEP2(obj->builder,
                                           obj->types[LLVM_TLAB],
                                           cgb->func->tlab, 4, "");
   LLVMValueRef quiet = llvm_load_ptr(obj, qptr, "quiet");
   LLVMValueRef cond = LLVMBuildIsNotNull(obj->builder, quiet, "");

   // One fast driver, no effective value, the transaction covers the
   // whole first nexus and the element size is as expected
   const uint64_t nexus_mask = UINT64_C(0xffffffff)
      | ((uint64_t)(NET_F_FAST_DRIVER | NET_F_EFFECTIVE) << 32)
      | (UINT64_C(0xff) << 40);
   const uint64_t nexus_want = (uint64_t)count
      | ((uint64_t)NET_F_FAST_DRIVER << 32)
      | ((uint64_t)scale << 40);
   LLVMValueRef nword = cgen_quiet_load(obj, shared, QUIET_WIDTH_OFFSET,
                                        i64_type, 4, "nword");
   LLVMValueRef nmasked = LLVMBuildAnd(obj->builder, nword,
                                       llvm_int64(obj, nexus_mask), "");
   cond = LLVMBuildAnd(obj->builder, cond,
                       LLVMBuildICmp(obj->builder, LLVMIntEQ, nmasked,
                                     llvm_int64(obj, nexus_want), ""), "");

   // Not a packed signal
   LLVMValueRef sflags = cgen_quiet_load(obj, shared,
                                         offsetof(sig_shared_t, flags),
                                         i32_type, 4, "sflags");
   LLVMValueRef packed = LLVMBuildAnd(obj->builder, sflags,
                                      llvm_int32(obj, SIG_F_PACKED), "");
   cond = LLVMBuildAnd(obj->builder, cond,
                       LLVMBuildICmp(obj->builder, LLVMIntEQ, packed,
                                     llvm_int32(obj, 0), ""), "");

   // No update of this driver or of all drivers already scheduled
   LLVMValueRef dflags = cgen_quiet_load(obj, shared, QUIET_SFLAGS_OFFSET,
                                         i32_type, 4, "dflags");
   LLVMValueRef busy =
      LLVMBuildAnd(obj->builder, dflags,
                   llvm_int32(obj, quiet_source_mask(QUIET_FLAG_BUSY)), "");
   cond = LLVMBuildAnd(obj->builder, cond,
                       LLVMBuildICmp(obj->builder, LLVMIntEQ, busy,
                                     llvm_int32(obj, 0), ""), "");

   if (ir[1].arg2.kind != JIT_VALUE_INT64) {
      LLVMValueRef zero = LLVMBuildICmp(obj->builder, LLVMIntEQ, offset,
                                        llvm_int32(obj, 0), "");
      cond = LLVMBuildAnd(obj->builder, cond, zero, "");
   }

   LLVMBuildCondBr(obj->builder, cond, check_bb, *slow);

   LLVMPositionBuilderAtEnd(obj->builder, check_bb);

   // Delta cycles can be created, no tracing, and not the turn of the
   // full path which checks for interrupts
   LLVMValueRef enabled = cgen_quiet_load(obj, quiet,
                                          offsetof(rt_quiet_t, enabled),
                                          obj->types[LLVM_INT8], 1, "");
   LLVMValueRef budget = cgen_quiet_load(obj, quiet,
                                         offsetof(rt_quiet_t, budget),
                                         i16_type, 2, "budget");
   LLVMValueRef next_budget = LLVMBuildAdd(obj->builder, budget,
                                           LLVMConstInt(i16_type, 1, false),
                                           "");
   LLVMValueRef cond2 =
      LLVMBuildAnd(obj->builder,
                   LLVMBuildICmp(obj->builder, LLVMIntNE, enabled,
                                 llvm_int8(obj, 0), ""),
                   LLVMBuildICmp(obj->builder, LLVMIntNE, next_budget,
                                 LLVMConstInt(i16_type, 0, false), ""), "");

   // The new value equals the value of the driver
   LLVMValueRef dval;
   if (bytes <= sizeof(rt_value_t))
      dval = cgen_quiet_load(obj, shared, QUIET_VALUE_OFFSET, data_type,
                             1, "dval");
   else {
      LLVMValueRef vptr = cgen_quiet_ptr(obj, shared, QUIET_VALUE_OFFSET,
                                         obj->types[LLVM_PTR]);
      LLVMValueRef ext = llvm_load_ptr(obj, vptr, "ext");
#ifndef LLVM_HAS_OPAQUE_POINTERS
      ext = LLVMBuildPointerCast(obj->builder, ext,
                                 LLVMPointerType(data_type, 0), "");
#endif
      dval = LLVMBuildLoad2(obj->builder, data_type, ext, "dval");
      LLVMSetAlignment(dval, 1);
   }

   LLVMValueRef nval;
   if (scalar)
      nval = LLVMBuildTrunc(obj->builder, value, data_type, "");
   else {
      LLVMValueRef ptr = LLVMBuildIntToPtr(obj->builder, value,
                                           LLVMPointerType(data_type, 0), "");
      nval = LLVMBuildLoad2(obj->builder, data_type, ptr, "nval");
      LLVMSetAlignment(nval, 1);
   }

   cond2 = LLVMBuildAnd(obj->builder, cond2,
                        LLVMBuildICmp(obj->builder, LLVMIntEQ, dval, nval, ""),
                        "");
   LLVMBuildCondBr(obj->builder, cond2, update_bb, *slow);

   LLVMPositionBuilderAtEnd(obj->builder, update_bb);

   // Same as quiet_transaction: the driver is active in the next delta
   // cycle and the next cycle is a delta cycle
   cgen_quiet_store(obj, next_budget, quiet, offsetof(rt_quiet_t, budget), 2);

   LLVMValueRef now = cgen_quiet_load(obj, quiet, offsetof(rt_quiet_t, now),
                                      i64_type, 8, "now");
   cgen_quiet_store(obj, now, shared, QUIET_WHEN_OFFSET, 8);

   LLVMValueRef iteration = cgen_quiet_load(obj, quiet,
                                            offsetof(rt_quiet_t, iteration),
                                            i32_type, 4, "iteration");
   LLVMValueRef active = cgen_quiet_load(obj, shared, QUIET_ACTIVE_OFFSET,
                                         i16_type, 2, "active");
   LLVMValueRef was_active =
      LLVMBuildICmp(obj->builder, LLVMIntEQ,
                    LLVMBuildZExt(obj->builder, active, i32_type, ""),
                    iteration, "");
   const uint32_t was_mask = quiet_source_mask(QUIET_FLAG_WAS_ACTIVE);
   LLVMValueRef dflags2 =
      LLVMBuildOr(obj->builder,
                  LLVMBuildAnd(obj->builder, dflags,
                               llvm_int32(obj, ~was_mask), ""),
                  LLVMBuildSelect(obj->builder, was_active,
                                  llvm_int32(obj, was_mask),
                                  llvm_int32(obj, 0), ""), "");
   cgen_quiet_store(obj, dflags2, shared, QUIET_SFLAGS_OFFSET, 4);

   LLVMValueRef next_iter =
      LLVMBuildAdd(obj->builder, iteration, llvm_int32(obj, 1), "");
   cgen_quiet_store(obj, LLVMBuildTrunc(obj->builder, next_iter, i16_type, ""),
                    shared, QUIET_ACTIVE_OFFSET, 2);

   cgen_quiet_store(obj, llvm_int8(obj, 1), quiet,
                    offsetof(rt_quiet_t, next_is_delta), 1);

   LLVMBuildBr(obj->builder, *done);

   LLVMPositionBuilderAtEnd(obj->builder, *slow);
   return true;
}

static int cgen_fuse_ir(llvm_obj_t *obj, cgen_block_t *cgb, jit_ir_t *ir)
{
   if (ir->op != J_SEND)
      return 0;

   int nsend = 0;
   jit_ir_t *exit = ir;
   jit_ir_t *blk_end = &(cgb->func->source->irbuf[cgb->source->last]);
   for (; exit <= blk_end && exit->op == J_SEND; nsend++, exit++) {
      if (nsend > 0 && exit->target)
         return 0;
      if (exit->arg1.int64 != nsend)
         return 0;   // Arguments out of order
   }
   if (exit > blk_end || exit->target)
      return 0;

#ifdef LLVM_HAS_OPAQUE_POINTERS
   if (nsend == 2 && cgen_is_svsim_mark(cgb, exit)) {
      // A mark exit takes its arguments in registers: no store of them to
      // the argument array and of the unused result (the one that a
      // following recv reads is kept)
      LLVMValueRef ctx = cgen_coerce_value(obj, cgb, ir[0].arg2, LLVM_PTR);
      LLVMValueRef local = cgen_coerce_value(obj, cgb, ir[1].arg2, LLVM_INT32);
      cgen_svsim_mark_call(obj, cgb, ctx, local);

      if (exit < blk_end && !exit[1].target && exit[1].op == J_RECV)
         LLVMBuildStore(obj->builder, llvm_int64(obj, 0),
                        cgb->func->argcache[0]);
      return nsend;
   }

   if (exit->op == J_CALL) {
      jit_func_t *callee = jit_get_func(cgb->func->source->jit,
                                        exit->arg1.handle);
      const jit_direct_kind_t dkind =
         jit_classify_direct_intrinsic(callee->name);
      if (dkind != JIT_DIRECT_NONE) {
         const bool fuse_recv0 = (exit < blk_end && !exit[1].target
                                  && exit[1].op == J_RECV
                                  && exit[1].arg1.int64 == 0);

         switch (dkind) {
         case JIT_DIRECT_BYTE_VEC_EQ:
         case JIT_DIRECT_BYTE_VEC_NEQ:
            if (nsend == 6) {
               if (cgb->func->use_relocs)
                  cgb->func->reloc_cursor++;
               LLVMValueRef args[] = {
                  cgen_coerce_value(obj, cgb, ir[0].arg2, LLVM_PTR),
                  cgen_coerce_value(obj, cgb, ir[2].arg2, LLVM_INT64),
                  cgen_coerce_value(obj, cgb, ir[3].arg2, LLVM_PTR),
                  cgen_coerce_value(obj, cgb, ir[5].arg2, LLVM_INT64),
               };
               LLVMValueRef eq = llvm_call_fn(obj, LLVM_BYTE_VEC_EQ,
                                              args, ARRAY_LEN(args));
               if (dkind == JIT_DIRECT_BYTE_VEC_NEQ)
                  eq = LLVMBuildXor(obj->builder, eq, llvm_int8(obj, 1), "");
               LLVMValueRef res = LLVMBuildZExt(obj->builder, eq,
                                                obj->types[LLVM_INT64], "");
               // Mirror into argcache[0] so jit_lvn_send slot-0 elision holds
               LLVMBuildStore(obj->builder, res, cgb->func->argcache[0]);
               if (fuse_recv0) {
                  cgb->outregs[exit[1].result] = res;
                  return nsend + 1;
               }
               return nsend;
            }
            break;

         case JIT_DIRECT_STD_TO_X01:
            if (nsend == 2) {
               if (cgb->func->use_relocs)
                  cgb->func->reloc_cursor++;
               LLVMValueRef v = cgen_coerce_value(obj, cgb, ir[1].arg2,
                                                  LLVM_INT64);
               // _0 (2) and _L (6) -> _0 (2); _1 (3) and _H (7) -> _1 (3); else _X (1)
               LLVMValueRef masked = LLVMBuildAnd(obj->builder, v,
                                                  llvm_int64(obj, ~UINT64_C(4)),
                                                  "");
               LLVMValueRef is0 = LLVMBuildICmp(obj->builder, LLVMIntEQ,
                                                masked, llvm_int64(obj, 2), "");
               LLVMValueRef is1 = LLVMBuildICmp(obj->builder, LLVMIntEQ,
                                                masked, llvm_int64(obj, 3), "");
               LLVMValueRef r1 = LLVMBuildSelect(obj->builder, is1,
                                                 llvm_int64(obj, 3),
                                                 llvm_int64(obj, 1), "");
               LLVMValueRef res = LLVMBuildSelect(obj->builder, is0,
                                                  llvm_int64(obj, 2), r1, "");
               LLVMBuildStore(obj->builder, res, cgb->func->argcache[0]);
               if (fuse_recv0) {
                  cgb->outregs[exit[1].result] = res;
                  return nsend + 1;
               }
               return nsend;
            }
            break;

         case JIT_DIRECT_IEEE_TO_INT_U:
         case JIT_DIRECT_IEEE_TO_INT_S:
            if (nsend == 4) {
               cgen_sync_irpos(obj, cgb, exit);
               LLVMValueRef fptr = cgb->func->use_relocs
                  ? cgen_load_reloc(obj, cgb->func, "callee")
                  : llvm_ptr(obj, callee);
               LLVMValueRef args[] = {
                  fptr,
                  PTR(cgb->func->anchor),
                  cgb->func->tlab,
                  cgen_coerce_value(obj, cgb, ir[0].arg2, LLVM_PTR),
                  cgen_coerce_value(obj, cgb, ir[1].arg2, LLVM_PTR),
                  cgen_coerce_value(obj, cgb, ir[2].arg2, LLVM_INT64),
                  cgen_coerce_value(obj, cgb, ir[3].arg2, LLVM_INT64),
                  llvm_int32(obj, dkind == JIT_DIRECT_IEEE_TO_INT_S ? 1 : 0),
               };
               LLVMValueRef res = llvm_call_fn(obj, LLVM_IEEE_TO_INT,
                                               args, ARRAY_LEN(args));
               LLVMBuildStore(obj->builder, res, cgb->func->argcache[0]);
               if (fuse_recv0) {
                  cgb->outregs[exit[1].result] = res;
                  return nsend + 1;
               }
               return nsend;
            }
            break;

         case JIT_DIRECT_IEEE_CMP_U_EQ ... JIT_DIRECT_IEEE_CMP_S_GEQ:
            if (nsend == 7) {
               cgen_sync_irpos(obj, cgb, exit);
               LLVMValueRef fptr = cgb->func->use_relocs
                  ? cgen_load_reloc(obj, cgb->func, "callee")
                  : llvm_ptr(obj, callee);
               const int is_s = (dkind >= JIT_DIRECT_IEEE_CMP_S_EQ) ? 1 : 0;
               const int cop = is_s
                  ? (dkind - JIT_DIRECT_IEEE_CMP_S_EQ)
                  : (dkind - JIT_DIRECT_IEEE_CMP_U_EQ);
               LLVMValueRef args[] = {
                  fptr,
                  PTR(cgb->func->anchor),
                  cgb->func->tlab,
                  cgen_coerce_value(obj, cgb, ir[1].arg2, LLVM_PTR),
                  cgen_coerce_value(obj, cgb, ir[3].arg2, LLVM_INT64),
                  cgen_coerce_value(obj, cgb, ir[4].arg2, LLVM_PTR),
                  cgen_coerce_value(obj, cgb, ir[6].arg2, LLVM_INT64),
                  llvm_int32(obj, (cop << 1) | is_s),
               };
               LLVMValueRef b = llvm_call_fn(obj, LLVM_IEEE_CMP_VEC,
                                             args, ARRAY_LEN(args));
               LLVMValueRef res = LLVMBuildZExt(obj->builder, b,
                                                obj->types[LLVM_INT64], "");
               LLVMBuildStore(obj->builder, res, cgb->func->argcache[0]);
               if (fuse_recv0) {
                  cgb->outregs[exit[1].result] = res;
                  return nsend + 1;
               }
               return nsend;
            }
            break;

         case JIT_DIRECT_IEEE_PLUS_U:
         case JIT_DIRECT_IEEE_PLUS_S:
         case JIT_DIRECT_IEEE_MINUS_U:
         case JIT_DIRECT_IEEE_MINUS_S:
            if (nsend == 7) {
               if (cgb->func->use_relocs)
                  cgb->func->reloc_cursor++;
               const int mode =
                  ((dkind == JIT_DIRECT_IEEE_PLUS_S
                    || dkind == JIT_DIRECT_IEEE_MINUS_S) ? 1 : 0)
                  | ((dkind == JIT_DIRECT_IEEE_MINUS_U
                      || dkind == JIT_DIRECT_IEEE_MINUS_S) ? 2 : 0);
               LLVMValueRef args[] = {
                  cgb->func->args,
                  cgb->func->tlab,
                  cgen_coerce_value(obj, cgb, ir[1].arg2, LLVM_PTR),
                  cgen_coerce_value(obj, cgb, ir[3].arg2, LLVM_INT64),
                  cgen_coerce_value(obj, cgb, ir[4].arg2, LLVM_PTR),
                  cgen_coerce_value(obj, cgb, ir[6].arg2, LLVM_INT64),
                  llvm_int32(obj, mode),
               };
               llvm_call_fn(obj, LLVM_IEEE_ADDSUB, args, ARRAY_LEN(args));
               return nsend;
            }
            break;

         case JIT_DIRECT_IEEE_TO_UNSIGNED:
         case JIT_DIRECT_IEEE_TO_SIGNED:
            if (nsend == 3) {
               cgen_sync_irpos(obj, cgb, exit);
               LLVMValueRef fptr = cgb->func->use_relocs
                  ? cgen_load_reloc(obj, cgb->func, "callee")
                  : llvm_ptr(obj, callee);
               LLVMValueRef args[] = {
                  fptr,
                  PTR(cgb->func->anchor),
                  cgb->func->args,
                  cgb->func->tlab,
                  cgen_coerce_value(obj, cgb, ir[1].arg2, LLVM_INT64),
                  cgen_coerce_value(obj, cgb, ir[2].arg2, LLVM_INT64),
                  llvm_int32(obj, dkind == JIT_DIRECT_IEEE_TO_SIGNED ? 1 : 0),
               };
               llvm_call_fn(obj, LLVM_IEEE_TO_VEC, args, ARRAY_LEN(args));
               return nsend;
            }
            break;

         case JIT_DIRECT_IEEE_RESIZE_U:
         case JIT_DIRECT_IEEE_RESIZE_S:
            if (nsend == 5) {
               if (cgb->func->use_relocs)
                  cgb->func->reloc_cursor++;
               LLVMValueRef args[] = {
                  cgb->func->args,
                  cgb->func->tlab,
                  cgen_coerce_value(obj, cgb, ir[1].arg2, LLVM_PTR),
                  cgen_coerce_value(obj, cgb, ir[3].arg2, LLVM_INT64),
                  cgen_coerce_value(obj, cgb, ir[4].arg2, LLVM_INT64),
                  llvm_int32(obj, dkind == JIT_DIRECT_IEEE_RESIZE_S ? 1 : 0),
               };
               llvm_call_fn(obj, LLVM_IEEE_RESIZE, args, ARRAY_LEN(args));
               return nsend;
            }
            break;

         default:
            break;
         }
      }
   }
#endif

   if (exit->op != MACRO_EXIT)
      return 0;

   if (exit->arg1.exit == JIT_EXIT_SCHED_WAVEFORM && nsend == 7) {
      LLVMValueRef shared = cgen_coerce_value(obj, cgb, ir[0].arg2, LLVM_PTR);
      LLVMValueRef offset = cgen_coerce_value(obj, cgb, ir[1].arg2, LLVM_INT32);
      LLVMValueRef count  = cgen_coerce_value(obj, cgb, ir[2].arg2, LLVM_INT32);
      LLVMValueRef value  = cgen_coerce_value(obj, cgb, ir[3].arg2, LLVM_INT64);
      LLVMValueRef after  = cgen_coerce_value(obj, cgb, ir[4].arg2, LLVM_INT64);
      LLVMValueRef reject = cgen_coerce_value(obj, cgb, ir[5].arg2, LLVM_INT64);
      LLVMValueRef scalar = cgen_coerce_value(obj, cgb, ir[6].arg2, LLVM_INT1);

      cgen_sync_irpos(obj, cgb, exit);

      LLVMValueRef args[] = {
         PTR(cgb->func->anchor),
         shared, offset, count, value, after, reject, scalar,
      };
      llvm_call_fn(obj, LLVM_SCHED_WAVEFORM, args, ARRAY_LEN(args));

      return nsend;
   }
   else if (exit->arg1.exit == JIT_EXIT_SCHED_ZERO && nsend == 6) {
      LLVMValueRef shared = cgen_coerce_value(obj, cgb, ir[0].arg2, LLVM_PTR);
      LLVMValueRef offset = cgen_coerce_value(obj, cgb, ir[1].arg2, LLVM_INT32);
      LLVMValueRef count  = cgen_coerce_value(obj, cgb, ir[2].arg2, LLVM_INT32);
      LLVMValueRef value  = cgen_coerce_value(obj, cgb, ir[3].arg2, LLVM_INT64);

      LLVMBasicBlockRef slow_bb = NULL, done_bb = NULL;
      cgen_quiet_waveform(obj, cgb, ir, shared, offset, value,
                          &slow_bb, &done_bb);

      cgen_sync_irpos(obj, cgb, exit);

      if (ir[4].arg2.kind == JIT_VALUE_INT64 && ir[4].arg2.int64 == 1) {
         LLVMValueRef args[] = {
            PTR(cgb->func->anchor),
            shared, offset, value,
         };
         llvm_call_fn(obj, LLVM_SCHED_WAVEFORM_S0, args, ARRAY_LEN(args));
      }
      else {
         LLVMValueRef args[] = {
            PTR(cgb->func->anchor),
            shared, offset, count, value,
         };
         llvm_call_fn(obj, LLVM_SCHED_WAVEFORM_0, args, ARRAY_LEN(args));
      }

      if (done_bb != NULL) {
         LLVMBuildBr(obj->builder, done_bb);
         LLVMPositionBuilderAtEnd(obj->builder, done_bb);
         cgb->exitbb = done_bb;
      }

      return nsend;
   }
   else if (exit->arg1.exit == JIT_EXIT_DRIVE_SIGNAL && nsend == 3) {
      LLVMValueRef shared = cgen_coerce_value(obj, cgb, ir[0].arg2, LLVM_PTR);
      LLVMValueRef offset = cgen_coerce_value(obj, cgb, ir[1].arg2, LLVM_INT32);
      LLVMValueRef count  = cgen_coerce_value(obj, cgb, ir[2].arg2, LLVM_INT32);

      cgen_sync_irpos(obj, cgb, exit);

      LLVMValueRef args[] = {
         PTR(cgb->func->anchor),
         shared, offset, count,
      };
      llvm_call_fn(obj, LLVM_DRIVE_SIGNAL, args, ARRAY_LEN(args));

      return nsend;
   }
   else if (exit->arg1.exit == JIT_EXIT_SCHED_EVENT && nsend == 3) {
      LLVMValueRef shared = cgen_coerce_value(obj, cgb, ir[0].arg2, LLVM_PTR);
      LLVMValueRef offset = cgen_coerce_value(obj, cgb, ir[1].arg2, LLVM_INT32);
      LLVMValueRef count  = cgen_coerce_value(obj, cgb, ir[2].arg2, LLVM_INT32);

      cgen_sync_irpos(obj, cgb, exit);

      LLVMValueRef args[] = {
         PTR(cgb->func->anchor),
         shared, offset, count,
      };
      llvm_call_fn(obj, LLVM_SCHED_EVENT, args, ARRAY_LEN(args));

      return nsend;
   }
   else if (exit->arg1.exit == JIT_EXIT_LENGTH_FAIL && nsend == 4) {
      LLVMValueRef left  = cgen_coerce_value(obj, cgb, ir[0].arg2, LLVM_INT64);
      LLVMValueRef right = cgen_coerce_value(obj, cgb, ir[1].arg2, LLVM_INT64);
      LLVMValueRef dim   = cgen_coerce_value(obj, cgb, ir[2].arg2, LLVM_INT32);
      LLVMValueRef where = cgen_coerce_value(obj, cgb, ir[3].arg2, LLVM_PTR);

      cgen_sync_irpos(obj, cgb, exit);

      LLVMValueRef args[] = {
         PTR(cgb->func->anchor),
         left, right, dim, where,
      };
      llvm_call_fn(obj, LLVM_LENGTH_FAIL, args, ARRAY_LEN(args));

      return nsend;
   }
   else if (exit->arg1.exit == JIT_EXIT_INDEX_FAIL && nsend == 6) {
      LLVMValueRef value = cgen_coerce_value(obj, cgb, ir[0].arg2, LLVM_INT64);
      LLVMValueRef left  = cgen_coerce_value(obj, cgb, ir[1].arg2, LLVM_INT64);
      LLVMValueRef right = cgen_coerce_value(obj, cgb, ir[2].arg2, LLVM_INT64);
      LLVMValueRef dir   = cgen_coerce_value(obj, cgb, ir[3].arg2, LLVM_INT8);
      LLVMValueRef where = cgen_coerce_value(obj, cgb, ir[4].arg2, LLVM_PTR);
      LLVMValueRef hint  = cgen_coerce_value(obj, cgb, ir[5].arg2, LLVM_PTR);

      cgen_sync_irpos(obj, cgb, exit);

      LLVMValueRef args[] = {
         PTR(cgb->func->anchor),
         value, left, right, dir, where, hint,
      };
      llvm_call_fn(obj, LLVM_INDEX_FAIL, args, ARRAY_LEN(args));

      return nsend;
   }
   else if (exit->arg1.exit == JIT_EXIT_SCHED_PROCESS && nsend == 1) {
      LLVMValueRef after = cgen_coerce_value(obj, cgb, ir[0].arg2, LLVM_INT64);

      cgen_sync_irpos(obj, cgb, exit);

      LLVMValueRef args[] = {
         PTR(cgb->func->anchor),
         after,
      };
      llvm_call_fn(obj, LLVM_SCHED_PROCESS, args, ARRAY_LEN(args));

      return nsend;
   }
   else if ((exit->arg1.exit == JIT_EXIT_ENABLE_TRIGGER
             || exit->arg1.exit == JIT_EXIT_DISABLE_TRIGGER)
            && nsend == 1) {
      LLVMValueRef trigger = cgen_coerce_value(obj, cgb, ir[0].arg2, LLVM_PTR);

      cgen_sync_irpos(obj, cgb, exit);

      LLVMValueRef args[] = {
         PTR(cgb->func->anchor),
         trigger,
      };
      const llvm_fn_t fn = exit->arg1.exit == JIT_EXIT_ENABLE_TRIGGER
         ? LLVM_ENABLE_TRIGGER : LLVM_DISABLE_TRIGGER;
      llvm_call_fn(obj, fn, args, ARRAY_LEN(args));

      return nsend;
   }
   else if ((exit->arg1.exit == JIT_EXIT_SCHED_ACTIVE
             || exit->arg1.exit == JIT_EXIT_CLEAR_EVENT)
            && nsend == 3) {
      LLVMValueRef shared = cgen_coerce_value(obj, cgb, ir[0].arg2, LLVM_PTR);
      LLVMValueRef offset = cgen_coerce_value(obj, cgb, ir[1].arg2, LLVM_INT32);
      LLVMValueRef count  = cgen_coerce_value(obj, cgb, ir[2].arg2, LLVM_INT32);

      cgen_sync_irpos(obj, cgb, exit);

      LLVMValueRef args[] = {
         PTR(cgb->func->anchor),
         shared, offset, count,
      };
      const llvm_fn_t fn = exit->arg1.exit == JIT_EXIT_SCHED_ACTIVE
         ? LLVM_SCHED_ACTIVE : LLVM_CLEAR_EVENT;
      llvm_call_fn(obj, fn, args, ARRAY_LEN(args));

      return nsend;
   }
   else if ((exit->arg1.exit == JIT_EXIT_DEPOSIT_SIGNAL
             || exit->arg1.exit == JIT_EXIT_PUT_DRIVER)
            && nsend == 5) {
      LLVMValueRef shared = cgen_coerce_value(obj, cgb, ir[0].arg2, LLVM_PTR);
      LLVMValueRef offset = cgen_coerce_value(obj, cgb, ir[1].arg2, LLVM_INT32);
      LLVMValueRef count  = cgen_coerce_value(obj, cgb, ir[2].arg2, LLVM_INT32);
      LLVMValueRef value  = cgen_coerce_value(obj, cgb, ir[3].arg2, LLVM_INT64);
      LLVMValueRef scalar = cgen_coerce_value(obj, cgb, ir[4].arg2, LLVM_INT1);

      cgen_sync_irpos(obj, cgb, exit);

      LLVMValueRef args[] = {
         PTR(cgb->func->anchor),
         shared, offset, count, value, scalar,
      };
      const llvm_fn_t fn = exit->arg1.exit == JIT_EXIT_DEPOSIT_SIGNAL
         ? LLVM_DEPOSIT_SIGNAL : LLVM_PUT_DRIVER;
      llvm_call_fn(obj, fn, args, ARRAY_LEN(args));

      return nsend;
   }
   else if (exit->arg1.exit == JIT_EXIT_SCHED_DEPOSIT && nsend == 6) {
      LLVMValueRef shared = cgen_coerce_value(obj, cgb, ir[0].arg2, LLVM_PTR);
      LLVMValueRef offset = cgen_coerce_value(obj, cgb, ir[1].arg2, LLVM_INT32);
      LLVMValueRef count  = cgen_coerce_value(obj, cgb, ir[2].arg2, LLVM_INT32);
      LLVMValueRef value  = cgen_coerce_value(obj, cgb, ir[3].arg2, LLVM_INT64);
      LLVMValueRef scalar = cgen_coerce_value(obj, cgb, ir[4].arg2, LLVM_INT1);
      LLVMValueRef after  = cgen_coerce_value(obj, cgb, ir[5].arg2, LLVM_INT64);

      cgen_sync_irpos(obj, cgb, exit);

      LLVMValueRef args[] = {
         PTR(cgb->func->anchor),
         shared, offset, count, value, scalar, after,
      };
      llvm_call_fn(obj, LLVM_SCHED_DEPOSIT, args, ARRAY_LEN(args));

      return nsend;
   }
   else if (exit->arg1.exit == JIT_EXIT_DEPOSIT_PACKED && nsend == 6) {
      LLVMValueRef shared    = cgen_coerce_value(obj, cgb, ir[0].arg2, LLVM_PTR);
      LLVMValueRef offset    = cgen_coerce_value(obj, cgb, ir[1].arg2, LLVM_INT32);
      LLVMValueRef count     = cgen_coerce_value(obj, cgb, ir[2].arg2, LLVM_INT32);
      LLVMValueRef abits     = cgen_coerce_value(obj, cgb, ir[3].arg2, LLVM_INT64);
      LLVMValueRef bbits     = cgen_coerce_value(obj, cgb, ir[4].arg2, LLVM_INT64);
      LLVMValueRef src_flags = cgen_coerce_value(obj, cgb, ir[5].arg2, LLVM_INT32);

      const uint32_t sf = ir[5].arg2.kind == JIT_VALUE_INT64
         ? (uint32_t)ir[5].arg2.int64 : 0;
      const uint32_t sig_w = (sf & PACK_SRC_WIDTH_MSK) >> PACK_SRC_WIDTH_SH;
      if (ir[1].arg2.kind == JIT_VALUE_INT64 && ir[1].arg2.int64 == 0
          && (sf & PACK_SRC_SCALAR) && (sf & PACK_SRC_WHOLE)
          && sig_w >= 1 && sig_w <= 64
          && ir[2].arg2.kind == JIT_VALUE_INT64
          && ir[2].arg2.int64 == sig_w) {
         const uint64_t top_mask = sig_w == 64
            ? ~UINT64_C(0) : ((UINT64_C(1) << sig_w) - 1);
         const bool sig_is4 = !!(sf & PACK_SRC_DST4);
         const bool src_is2 = !!(sf & PACK_SRC_VEC2);

         LLVMValueRef na = top_mask == ~UINT64_C(0)
            ? abits : LLVMBuildAnd(obj->builder, abits,
                                   llvm_int64(obj, top_mask), "na");
         LLVMValueRef nb = NULL;
         if (sig_is4) {
            if (src_is2)
               nb = llvm_int64(obj, 0);
            else if (top_mask == ~UINT64_C(0))
               nb = bbits;
            else
               nb = LLVMBuildAnd(obj->builder, bbits,
                                 llvm_int64(obj, top_mask), "nb");
         }

         LLVMBasicBlockRef noop_bb =
            llvm_append_block(obj, cgb->func->llvmfn, "dp_noop");
         LLVMBasicBlockRef changed_bb =
            llvm_append_block(obj, cgb->func->llvmfn, "dp_chg");
         LLVMBasicBlockRef direct_bb =
            llvm_append_block(obj, cgb->func->llvmfn, "dp_dir");
         LLVMBasicBlockRef slow_bb =
            llvm_append_block(obj, cgb->func->llvmfn, "dp_slow");
         LLVMBasicBlockRef done_bb =
            llvm_append_block(obj, cgb->func->llvmfn, "dp_done");

         LLVMValueRef fidx[] = { llvm_intptr(obj, 4) };
         LLVMValueRef fptr = LLVMBuildInBoundsGEP2(
            obj->builder, obj->types[LLVM_INT8], shared, fidx, 1, "");
#ifndef LLVM_HAS_OPAQUE_POINTERS
         fptr = LLVMBuildPointerCast(
            obj->builder, fptr, LLVMPointerType(obj->types[LLVM_INT32], 0), "");
#endif
         LLVMValueRef flags = LLVMBuildLoad2(
            obj->builder, obj->types[LLVM_INT32], fptr, "sflags");
         LLVMValueRef has_noop = LLVMBuildICmp(
            obj->builder, LLVMIntNE,
            LLVMBuildAnd(obj->builder, flags,
                         llvm_int32(obj, SIG_F_FAST_NOOP), ""),
            llvm_int32(obj, 0), "");
         LLVMBuildCondBr(obj->builder, has_noop, noop_bb, slow_bb);

         LLVMPositionBuilderAtEnd(obj->builder, noop_bb);
         LLVMValueRef ea_idx[] = { llvm_intptr(obj, 8) };
         LLVMValueRef ea_ptr = LLVMBuildInBoundsGEP2(
            obj->builder, obj->types[LLVM_INT8], shared, ea_idx, 1, "");
#ifndef LLVM_HAS_OPAQUE_POINTERS
         ea_ptr = LLVMBuildPointerCast(
            obj->builder, ea_ptr,
            LLVMPointerType(obj->types[LLVM_INT64], 0), "");
#endif
         LLVMValueRef cur_a = LLVMBuildLoad2(
            obj->builder, obj->types[LLVM_INT64], ea_ptr, "cura");
         LLVMValueRef eq = LLVMBuildICmp(obj->builder, LLVMIntEQ, cur_a, na, "");

         LLVMValueRef eb_ptr = NULL, cur_b = NULL;
         if (sig_is4) {
            LLVMValueRef eb_idx[] = { llvm_intptr(obj, 16) };
            eb_ptr = LLVMBuildInBoundsGEP2(
               obj->builder, obj->types[LLVM_INT8], shared, eb_idx, 1, "");
#ifndef LLVM_HAS_OPAQUE_POINTERS
            eb_ptr = LLVMBuildPointerCast(
               obj->builder, eb_ptr,
               LLVMPointerType(obj->types[LLVM_INT64], 0), "");
#endif
            cur_b = LLVMBuildLoad2(
               obj->builder, obj->types[LLVM_INT64], eb_ptr, "curb");
            LLVMValueRef eq_b = LLVMBuildICmp(
               obj->builder, LLVMIntEQ, cur_b, nb, "");
            eq = LLVMBuildAnd(obj->builder, eq, eq_b, "");
         }
         LLVMBuildCondBr(obj->builder, eq, done_bb, changed_bb);

         LLVMPositionBuilderAtEnd(obj->builder, changed_bb);
         LLVMValueRef has_dir = LLVMBuildICmp(
            obj->builder, LLVMIntNE,
            LLVMBuildAnd(obj->builder, flags,
                         llvm_int32(obj, SIG_F_FAST_DIRECT), ""),
            llvm_int32(obj, 0), "");
         LLVMBuildCondBr(obj->builder, has_dir, direct_bb, slow_bb);

         LLVMPositionBuilderAtEnd(obj->builder, direct_bb);
         LLVMValueRef la_idx[] = { llvm_intptr(obj, sig_is4 ? 24 : 16) };
         LLVMValueRef la_ptr = LLVMBuildInBoundsGEP2(
            obj->builder, obj->types[LLVM_INT8], shared, la_idx, 1, "");
#ifndef LLVM_HAS_OPAQUE_POINTERS
         la_ptr = LLVMBuildPointerCast(
            obj->builder, la_ptr,
            LLVMPointerType(obj->types[LLVM_INT64], 0), "");
#endif
         LLVMBuildStore(obj->builder, cur_a, la_ptr);
         LLVMBuildStore(obj->builder, na, ea_ptr);
         if (sig_is4) {
            LLVMValueRef lb_idx[] = { llvm_intptr(obj, 32) };
            LLVMValueRef lb_ptr = LLVMBuildInBoundsGEP2(
               obj->builder, obj->types[LLVM_INT8], shared, lb_idx, 1, "");
#ifndef LLVM_HAS_OPAQUE_POINTERS
            lb_ptr = LLVMBuildPointerCast(
               obj->builder, lb_ptr,
               LLVMPointerType(obj->types[LLVM_INT64], 0), "");
#endif
            LLVMBuildStore(obj->builder, cur_b, lb_ptr);
            LLVMBuildStore(obj->builder, nb, eb_ptr);
         }
         LLVMBuildBr(obj->builder, done_bb);

         LLVMPositionBuilderAtEnd(obj->builder, slow_bb);
         cgen_sync_irpos(obj, cgb, exit);
         LLVMValueRef args[] = {
            PTR(cgb->func->anchor),
            shared, offset, count, abits, bbits, src_flags,
         };
         llvm_call_fn(obj, LLVM_DEPOSIT_PACKED, args, ARRAY_LEN(args));
         LLVMBuildBr(obj->builder, done_bb);

         LLVMPositionBuilderAtEnd(obj->builder, done_bb);
         cgb->exitbb = done_bb;
         return nsend;
      }

      cgen_sync_irpos(obj, cgb, exit);

      LLVMValueRef args[] = {
         PTR(cgb->func->anchor),
         shared, offset, count, abits, bbits, src_flags,
      };
      llvm_call_fn(obj, LLVM_DEPOSIT_PACKED, args, ARRAY_LEN(args));

      return nsend;
   }
   else if (exit->arg1.exit == JIT_EXIT_PUT_DRIVER_PACKED && nsend == 6) {
      LLVMValueRef shared    = cgen_coerce_value(obj, cgb, ir[0].arg2, LLVM_PTR);
      LLVMValueRef offset    = cgen_coerce_value(obj, cgb, ir[1].arg2, LLVM_INT32);
      LLVMValueRef count     = cgen_coerce_value(obj, cgb, ir[2].arg2, LLVM_INT32);
      LLVMValueRef abits     = cgen_coerce_value(obj, cgb, ir[3].arg2, LLVM_INT64);
      LLVMValueRef bbits     = cgen_coerce_value(obj, cgb, ir[4].arg2, LLVM_INT64);
      LLVMValueRef src_flags = cgen_coerce_value(obj, cgb, ir[5].arg2, LLVM_INT32);

      cgen_sync_irpos(obj, cgb, exit);

      LLVMValueRef args[] = {
         PTR(cgb->func->anchor),
         shared, offset, count, abits, bbits, src_flags,
      };
      llvm_call_fn(obj, LLVM_PUT_DRIVER_PACKED, args, ARRAY_LEN(args));

      return nsend;
   }
   else if (exit->arg1.exit == JIT_EXIT_SCHED_DEPOSIT_PACKED && nsend == 7) {
      LLVMValueRef shared    = cgen_coerce_value(obj, cgb, ir[0].arg2, LLVM_PTR);
      LLVMValueRef offset    = cgen_coerce_value(obj, cgb, ir[1].arg2, LLVM_INT32);
      LLVMValueRef count     = cgen_coerce_value(obj, cgb, ir[2].arg2, LLVM_INT32);
      LLVMValueRef abits     = cgen_coerce_value(obj, cgb, ir[3].arg2, LLVM_INT64);
      LLVMValueRef bbits     = cgen_coerce_value(obj, cgb, ir[4].arg2, LLVM_INT64);
      LLVMValueRef src_flags = cgen_coerce_value(obj, cgb, ir[5].arg2, LLVM_INT32);
      LLVMValueRef after     = cgen_coerce_value(obj, cgb, ir[6].arg2, LLVM_INT64);

      cgen_sync_irpos(obj, cgb, exit);

      LLVMValueRef args[] = {
         PTR(cgb->func->anchor),
         shared, offset, count, abits, bbits, src_flags, after,
      };
      llvm_call_fn(obj, LLVM_SCHED_DEPOSIT_PACKED, args, ARRAY_LEN(args));

      return nsend;
   }

   return 0;
}

static void cgen_basic_blocks(llvm_obj_t *obj, cgen_func_t *func,
                              jit_cfg_t *cfg)
{
   func->blocks = xcalloc_array(cfg->nblocks, sizeof(cgen_block_t));

   for (int i = 0; i < cfg->nblocks; i++) {
#ifdef DEBUG
      char name[32];
      checked_sprintf(name, sizeof(name), "BB%d", i);
#else
      const char *name = "";
#endif

      cgen_block_t *cgb = &(func->blocks[i]);
      cgb->bbref  = llvm_append_block(obj, func->llvmfn, name);
      cgb->exitbb = cgb->bbref;
      cgb->source = &(cfg->blocks[i]);
      cgb->func   = func;

      cgb->inregs  = xcalloc_array(func->source->nregs, sizeof(LLVMValueRef));
      cgb->outregs = xcalloc_array(func->source->nregs, sizeof(LLVMValueRef));
   }
}

static void cgen_frame_anchor(llvm_obj_t *obj, cgen_func_t *func)
{
   LLVMTypeRef type = obj->types[LLVM_ANCHOR];
   func->anchor = LLVMBuildAlloca(obj->builder, type, "anchor");

   LLVMValueRef func_arg = LLVMGetParam(func->llvmfn, 0);
   LLVMSetValueName(func_arg, "func");

   LLVMValueRef caller_arg = LLVMGetParam(func->llvmfn, 1);
   LLVMSetValueName(caller_arg, "caller");

   LLVMValueRef caller_ptr = LLVMBuildStructGEP2(obj->builder, type,
                                                 func->anchor, 0, "");
   LLVMBuildStore(obj->builder, caller_arg, caller_ptr);

   LLVMValueRef func_ptr = LLVMBuildStructGEP2(obj->builder, type,
                                               func->anchor, 1, "");
   LLVMBuildStore(obj->builder, func_arg, func_ptr);

   LLVMValueRef irpos_ptr = LLVMBuildStructGEP2(obj->builder, type,
                                                func->anchor, 2, "");
   LLVMBuildStore(obj->builder, llvm_int32(obj, 0), irpos_ptr);

   LLVMValueRef watermark_ptr = LLVMBuildStructGEP2(obj->builder, type,
                                                    func->anchor, 3, "");
   LLVMValueRef alloc_ptr = LLVMBuildStructGEP2(obj->builder,
                                                obj->types[LLVM_TLAB],
                                                func->tlab, 1, "");
   LLVMValueRef alloc = LLVMBuildLoad2(obj->builder, obj->types[LLVM_INT32],
                                       alloc_ptr, "");
   LLVMBuildStore(obj->builder, alloc, watermark_ptr);
}

#if ENABLE_DWARF
static LLVMMetadataRef cgen_debug_file(llvm_obj_t *obj, const loc_t *loc)
{
   const char *file_path = loc_file_str(loc) ?: "";

   char *basec LOCAL = xstrdup(file_path);
   char *dirc LOCAL = xstrdup(file_path);

   const char *file = basename(basec);
   const size_t file_len = strlen(file);

   const char *dir = dirname(dirc);
   const size_t dir_len = strlen(dir);

   return LLVMDIBuilderCreateFile(obj->debuginfo, file, file_len, dir, dir_len);
}
#endif

static void cgen_cache_args(llvm_obj_t *obj, cgen_func_t *func)
{
   // Attempt to limit the number of getelementptr instructions
   // generated for the argument array

   for (int i = 0; i < ARGCACHE_SIZE; i++) {
      LLVMValueRef indexes[] = { llvm_int32(obj, i) };
      func->argcache[i] = LLVMBuildInBoundsGEP2(obj->builder,
                                                obj->types[LLVM_INT64],
                                                func->args, indexes,
                                                ARRAY_LEN(indexes),
                                                cgen_arg_name(i));
   }

   // Also cache the IR position pointer in the anchor
   func->irpos = LLVMBuildStructGEP2(obj->builder,
                                     obj->types[LLVM_ANCHOR],
                                     func->anchor, 2, "irpos");
}

static void cgen_reexecute_guard(llvm_obj_t *obj, cgen_func_t *func,
                                 jit_cfg_t *cfg)
{
   // Jump to the real entry if it may be modified at runtime
   // (e.g. bound to a foreign function)

   bool has_reexec = false;
   for (int i = 0; i < cfg->nblocks; i++) {
      jit_block_t *bb = &(cfg->blocks[i]);
      if (func->source->irbuf[bb->last].op == MACRO_REEXEC) {
         has_reexec = true;
         break;
      }
   }

   if (!has_reexec)
      return;

   LLVMValueRef fptr = LLVMGetParam(func->llvmfn, 0);

   // Must have acquire semantics to synchronise with installing new code
   LLVMValueRef entry = llvm_load_ptr(obj, fptr, "entry");
   LLVMSetAlignment(entry, sizeof(void *));
   LLVMSetOrdering(entry, LLVMAtomicOrderingAcquire);

   LLVMBasicBlockRef reexec_bb = llvm_append_block(obj, func->llvmfn, "reexec");
   LLVMBasicBlockRef cont_bb = llvm_append_block(obj, func->llvmfn, "cont");

   LLVMValueRef changed = LLVMBuildICmp(obj->builder, LLVMIntNE, entry,
                                        PTR(func->llvmfn), "changed");
   LLVMBuildCondBr(obj->builder, changed, reexec_bb, cont_bb);

   LLVMPositionBuilderAtEnd(obj->builder, reexec_bb);

#ifndef LLVM_HAS_OPAQUE_POINTERS
   LLVMTypeRef ptr_type = LLVMPointerType(obj->types[LLVM_ENTRY_FN], 0);
   entry = LLVMBuildPointerCast(obj->builder, entry, ptr_type, "");
#endif

   LLVMValueRef anchor = LLVMGetParam(func->llvmfn, 1);

   LLVMValueRef args[] = {
      fptr,
      anchor,
      func->args,
      func->tlab,
   };
   LLVMValueRef call = LLVMBuildCall2(obj->builder, obj->types[LLVM_ENTRY_FN],
                                      entry, args, ARRAY_LEN(args), "");
   LLVMSetTailCall(call, true);

   LLVMBuildRetVoid(obj->builder);

   LLVMPositionBuilderAtEnd(obj->builder, cont_bb);
}

enum {
   REG_UNKNOWN = 0,
   REG_PTR     = 1,
   REG_INT     = 2,
   REG_MIXED   = 3,
};

static inline bool cgen_writes_result(const jit_ir_t *ir)
{
   if (ir->result == JIT_REG_INVALID)
      return false;

   switch (ir->op) {
   case J_STORE:
   case J_JUMP:
   case J_CALL:
   case J_SEND:
   case J_RET:
   case J_TRAP:
   case J_CMP:
   case J_CCMP:
   case J_FCMP:
   case J_FCCMP:
   case J_DEBUG:
   case J_NOP:
   case MACRO_COPY:
   case MACRO_MOVE:
   case MACRO_BZERO:
   case MACRO_MEMSET:
   case MACRO_CASE:
   case MACRO_EXIT:
   case MACRO_PUTPRIV:
   case MACRO_PACK:
   case MACRO_UNPACK:
   case MACRO_VEC2OP:
   case MACRO_VEC4OP:
   case MACRO_MEM_DIRTY:
   case MACRO_REEXEC:
   case MACRO_SADD:
      return false;
   default:
      return true;
   }
}

static inline uint8_t cgen_val_kind(jit_value_t val, const uint8_t *reg_kind)
{
   switch (val.kind) {
   case JIT_ADDR_CPOOL:
   case JIT_ADDR_ABS:
   case JIT_VALUE_LOCUS:
      return REG_PTR;
   case JIT_VALUE_REG:
   case JIT_ADDR_REG:
      return reg_kind[val.reg];
   default:
      return REG_INT;
   }
}

static void cgen_function(llvm_obj_t *obj, cgen_func_t *func)
{
   func->llvmfn = llvm_add_fn(obj, func->name, obj->types[LLVM_ENTRY_FN]);
   llvm_add_func_attr(obj, func->llvmfn, FUNC_ATTR_NOUNWIND, -1);
   llvm_add_func_attr(obj, func->llvmfn, FUNC_ATTR_UWTABLE, -1);
   llvm_add_func_attr(obj, func->llvmfn, FUNC_ATTR_DLLEXPORT, -1);
   llvm_add_func_attr(obj, func->llvmfn, FUNC_ATTR_READONLY, 1);
   llvm_add_func_attr(obj, func->llvmfn, FUNC_ATTR_NONNULL, 1);
   llvm_add_func_attr(obj, func->llvmfn, FUNC_ATTR_READONLY, 2);
   llvm_add_func_attr(obj, func->llvmfn, FUNC_ATTR_NOALIAS, 3);
   llvm_add_func_attr(obj, func->llvmfn, FUNC_ATTR_NONNULL, 3);
   llvm_add_func_attr(obj, func->llvmfn, FUNC_ATTR_NOALIAS, 4);

#ifdef PRESERVE_FRAME_POINTER
   llvm_add_func_attr(obj, func->llvmfn, FUNC_ATTR_PRESERVE_FP, -1);
#endif

#if ENABLE_DWARF
   LLVMMetadataRef file_ref =
      cgen_debug_file(obj, &(func->source->object->loc));

   if (obj->debugcu == NULL) {
      obj->debugcu = LLVMDIBuilderCreateCompileUnit(
         obj->debuginfo, LLVMDWARFSourceLanguageAda83,
         file_ref, PACKAGE, sizeof(PACKAGE) - 1,
         opt_get_int(OPT_OPTIMISE), "", 0,
         0, "", 0,
         LLVMDWARFEmissionFull, 0, false, false
#if LLVM_CREATE_CU_HAS_SYSROOT
         , "/", 1, "", 0
#endif
      );
   }

   LLVMMetadataRef dtype = LLVMDIBuilderCreateSubroutineType(
      obj->debuginfo, file_ref, NULL, 0, 0);
   const size_t namelen = strlen(func->name);

   func->debugmd = LLVMDIBuilderCreateFunction(
      obj->debuginfo, obj->debugcu, func->name, namelen,
      func->name, namelen, file_ref,
      func->source->object->loc.first_line, dtype, true, true,
      1, 0, opt_get_int(OPT_OPTIMISE));

   LLVMSetSubprogram(func->llvmfn, func->debugmd);

   cgen_debug_loc(obj, func, &(func->source->object->loc));
#endif  // ENABLE_DWARF

   LLVMBasicBlockRef entry_bb = llvm_append_block(obj, func->llvmfn, "entry");
   LLVMPositionBuilderAtEnd(obj->builder, entry_bb);

   func->args = LLVMGetParam(func->llvmfn, 2);
   LLVMSetValueName(func->args, "args");

   func->tlab = LLVMGetParam(func->llvmfn, 3);
   LLVMSetValueName(func->tlab, "tlab");

   cgen_frame_anchor(obj, func);
   cgen_cache_args(obj, func);

   jit_cfg_t *cfg = func->cfg = jit_get_cfg(func->source);
   cgen_reexecute_guard(obj, func, cfg);

   if (func->use_relocs && func->uses_cpool) {
      if (func->use_elf_relocs) {
         LLVMValueRef gv = LLVMGetNamedGlobal(obj->module, "__nvc.cpool");
         if (gv == NULL) {
            gv = LLVMAddGlobal(obj->module, obj->types[LLVM_INT8],
                               "__nvc.cpool");
            LLVMSetLinkage(gv, LLVMExternalLinkage);
         }
         func->cpool = gv;
      }
      else {
         LLVMValueRef fptr = LLVMGetParam(func->llvmfn, 0);
         LLVMValueRef idx[] = { llvm_intptr(obj, offsetof(jit_func_t, cpool)) };
         LLVMValueRef field = LLVMBuildInBoundsGEP2(
            obj->builder, obj->types[LLVM_INT8], fptr, idx, 1, "");
         func->cpool = llvm_load_ptr(obj, field, "cpool");
         LLVMSetAlignment(func->cpool, sizeof(void *));
         llvm_mark_invariant(obj, func->cpool);
      }
   }

   if (func->use_relocs && !func->use_elf_relocs && func->nrelocs > 0) {
      LLVMValueRef fptr = LLVMGetParam(func->llvmfn, 0);
      LLVMValueRef idx[] = { llvm_intptr(obj, offsetof(jit_func_t, relocs)) };
      LLVMValueRef field = LLVMBuildInBoundsGEP2(
         obj->builder, obj->types[LLVM_INT8], fptr, idx, 1, "");
      func->relocs = llvm_load_ptr(obj, field, "relocs");
      LLVMSetAlignment(func->relocs, sizeof(void *));
      llvm_mark_invariant(obj, func->relocs);
   }

   cgen_basic_blocks(obj, func, cfg);

   const int nregs = func->source->nregs;
   const int nirs = func->source->nirs;
   uint8_t *reg_kind LOCAL = xcalloc_array(nregs, sizeof(uint8_t));
   uint8_t *def_count LOCAL = xcalloc_array(nregs, sizeof(uint8_t));
   bool *single_def_bb0 LOCAL = xcalloc_array(nregs, sizeof(bool));

   if (nregs > 0 && cfg->nblocks > 0) {
      const int bb0_last = cfg->blocks[0].last;
      for (int i = 0; i < nirs; i++) {
         const jit_ir_t *ir = &(func->source->irbuf[i]);
         if (!cgen_writes_result(ir))
            continue;
         const jit_reg_t r = ir->result;
         if (def_count[r] < 2)
            def_count[r]++;
         if (i <= bb0_last)
            single_def_bb0[r] = true;
      }
      for (int r = 0; r < nregs; r++) {
         if (def_count[r] != 1 || mask_test(&cfg->blocks[0].livein, r))
            single_def_bb0[r] = false;
      }

      bool changed;
      do {
         changed = false;
         for (int i = 0; i < nirs; i++) {
            const jit_ir_t *ir = &(func->source->irbuf[i]);
            if (!cgen_writes_result(ir))
               continue;

            const jit_reg_t r = ir->result;
            uint8_t add = REG_UNKNOWN;

            switch (ir->op) {
            case MACRO_SALLOC:
            case MACRO_LALLOC:
            case MACRO_GALLOC:
            case MACRO_GETPRIV:
               add = REG_PTR;
               break;

            case J_LEA:
            case J_MOV:
               add = cgen_val_kind(ir->arg1, reg_kind);
               break;

            case J_ADD:
               if (ir->cc != JIT_CC_NONE)
                  add = REG_INT;
               else {
                  const uint8_t k1 = cgen_val_kind(ir->arg1, reg_kind);
                  const uint8_t k2 = cgen_val_kind(ir->arg2, reg_kind);
                  if (k1 == REG_UNKNOWN || k2 == REG_UNKNOWN)
                     add = REG_UNKNOWN;
                  else if ((k1 == REG_PTR && k2 == REG_INT)
                           || (k1 == REG_INT && k2 == REG_PTR))
                     add = REG_PTR;
                  else if (k1 == REG_MIXED || k2 == REG_MIXED)
                     add = REG_MIXED;
                  else
                     add = REG_INT;
               }
               break;

            case J_CSEL:
               {
                  const uint8_t k1 = cgen_val_kind(ir->arg1, reg_kind);
                  const uint8_t k2 = cgen_val_kind(ir->arg2, reg_kind);
                  const bool z1 = (ir->arg1.kind == JIT_VALUE_INT64
                                   && ir->arg1.int64 == 0);
                  const bool z2 = (ir->arg2.kind == JIT_VALUE_INT64
                                   && ir->arg2.int64 == 0);
                  if (k1 == REG_UNKNOWN || k2 == REG_UNKNOWN)
                     add = REG_UNKNOWN;
                  else if ((k1 == REG_PTR && (k2 == REG_PTR || z2))
                           || (k2 == REG_PTR && z1))
                     add = REG_PTR;
                  else
                     add = k1 | k2;
               }
               break;

            default:
               add = REG_INT;
               break;
            }

            const uint8_t next = reg_kind[r] | add;
            if (next != reg_kind[r]) {
               reg_kind[r] = next;
               changed = true;
            }
         }
      } while (changed);
   }

   entry_bb = LLVMGetInsertBlock(obj->builder);

   cgen_block_t *cgb = func->blocks;

   LLVMValueRef zero_flag = llvm_int1(obj, false);

   int maxin = 0;
   for (int i = 0; i < func->source->nirs; i++) {
      if (i == cgb->source->first) {
         LLVMPositionBuilderAtEnd(obj->builder, cgb->bbref);

         int ndom = 0;
         cgen_block_t *dom[4];
         if (cgb->source->in.count <= ARRAY_LEN(dom)) {
            ndom = cgb->source->in.count;
            for (int j = 0; j < ndom; j++) {
               dom[j] = &(func->blocks[jit_get_edge(&cgb->source->in, j)]);
               if (dom[j] >= cgb) {
                  ndom = 0;   // Not processed this block
                  break;
               }
            }
         }

         cgb->inflags = zero_flag;

         if (mask_test(&cgb->source->livein, func->source->nregs)) {
             if (ndom == 1) {
                // Skip generating a phi instruction if there is just
                // one dominating block
                assert(dom[0]->outflags != NULL);
                cgb->inflags = dom[0]->outflags;
             }
             else if (cgb->source->in.count > 0) {
                LLVMTypeRef int1_type = obj->types[LLVM_INT1];
                cgb->inflags = LLVMBuildPhi(obj->builder, int1_type, "FLAGS");
             }
         }

         cgb->outflags = cgb->inflags;

         for (int j = 0; j < func->source->nregs; j++) {
            if (mask_test(&cgb->source->livein, j)) {
               if (cgb > func->blocks && cgb->source->in.count > 0
                   && single_def_bb0[j]
                   && func->blocks[0].outregs[j] != NULL) {
                  cgb->inregs[j] = cgb->outregs[j] = func->blocks[0].outregs[j];
                  continue;
               }

               LLVMValueRef dom_in = NULL;
               for (int k = 0; k < ndom; k++) {
                  assert(dom[k]->outregs[j] != NULL);
                  if (dom_in == NULL)
                     dom_in = dom[k]->outregs[j];
                  else if (dom[k]->outregs[j] != dom_in) {
                     // Need a phi
                     dom_in = NULL;
                     break;
                  }
               }

               if (dom_in != NULL) {
                  cgb->inregs[j] = cgb->outregs[j] = dom_in;
                  continue;
               }

               llvm_type_t type = (reg_kind[j] == REG_PTR)
                  ? LLVM_PTR : LLVM_INT64;
               if (type != LLVM_PTR && ndom > 0) {
                  bool all_ptr = true;
                  for (int k = 0; k < ndom; k++) {
                     if (!llvm_is_ptr(dom[k]->outregs[j])) {
                        all_ptr = false;
                        break;
                     }
                  }
                  if (all_ptr)
                     type = LLVM_PTR;
               }

               const char *name = cgen_reg_name(j);
               LLVMValueRef init = cgb->source->in.count == 0
                  ? LLVMConstNull(obj->types[type])
                  : LLVMBuildPhi(obj->builder, obj->types[type], name);
               cgb->inregs[j] = cgb->outregs[j] = init;
            }
         }

         maxin = MAX(maxin, cgb->source->in.count);
      }

      assert(i >= cgb->source->first && i <= cgb->source->last);

      const int skip = cgen_fuse_ir(obj, cgb, &(func->source->irbuf[i]));
      if (skip == 0)
         cgen_ir(obj, cgb, &(func->source->irbuf[i]));
      else
         i += skip;

      if (i == cgb->source->last) {
         if (LLVMGetBasicBlockTerminator(cgb->exitbb) == NULL) {
            if (cgb->source->aborts)
               LLVMBuildUnreachable(obj->builder);
            else {
               // Fall through to next block
               assert(!cgb->source->returns);
               assert(cgb + 1 < func->blocks + cfg->nblocks);
               LLVMBuildBr(obj->builder, (cgb + 1)->bbref);
            }
         }

         cgb++;
      }
   }

   LLVMValueRef *phi_in LOCAL = xmalloc_array(maxin, sizeof(LLVMValueRef));
   LLVMBasicBlockRef *phi_bb LOCAL =
      xmalloc_array(maxin, sizeof(LLVMBasicBlockRef));

   for (int i = 0; i < cfg->nblocks; i++) {
      jit_block_t *bb = &(cfg->blocks[i]);
      cgen_block_t *cgb = &(func->blocks[i]);

      if (bb->in.count == 0)
         continue;

      // Flags
      if (mask_test(&cgb->source->livein, func->source->nregs)
          && LLVMIsAPHINode(cgb->inflags)
          && LLVMGetInstructionParent(cgb->inflags) == cgb->bbref) {

         for (int j = 0; j < bb->in.count; j++) {
            const int edge = jit_get_edge(&bb->in, j);
            phi_in[j] = func->blocks[edge].outflags;
            phi_bb[j] = func->blocks[edge].exitbb;
         }
         LLVMAddIncoming(cgb->inflags, phi_in, phi_bb, bb->in.count);
      }

      // Live-in registers
      for (int j = 0; j < func->source->nregs; j++) {
         if (cgb->inregs[j] != NULL && LLVMIsAPHINode(cgb->inregs[j])
             && LLVMGetInstructionParent(cgb->inregs[j]) == cgb->bbref) {

            const bool phi_is_ptr = llvm_is_ptr(cgb->inregs[j]);

            for (int k = 0; k < bb->in.count; k++) {
               const int edge = jit_get_edge(&bb->in, k);
               assert(func->blocks[edge].outregs[j] != NULL);
               LLVMBasicBlockRef pred_bb = func->blocks[edge].exitbb;
               LLVMValueRef val = func->blocks[edge].outregs[j];

               bool dup = false;
               for (int m = 0; m < k; m++) {
                  if (phi_bb[m] == pred_bb) {
                     val = phi_in[m];
                     dup = true;
                     break;
                  }
               }

               if (!dup && llvm_is_ptr(val) != phi_is_ptr) {
                  LLVMValueRef term = LLVMGetBasicBlockTerminator(pred_bb);
                  assert(term != NULL);
                  LLVMPositionBuilderBefore(obj->builder, term);
                  if (phi_is_ptr)
                     val = LLVMBuildIntToPtr(obj->builder, val,
                                             obj->types[LLVM_PTR], "");
                  else
                     val = LLVMBuildPtrToInt(obj->builder, val,
                                             obj->types[LLVM_INT64], "");
               }

               phi_in[k] = val;
               phi_bb[k] = pred_bb;
            }
            LLVMAddIncoming(cgb->inregs[j], phi_in, phi_bb, bb->in.count);
         }
      }
   }

   for (int i = 0; i < cfg->nblocks; i++) {
      cgen_block_t *cgb = &(func->blocks[i]);
      free(cgb->inregs);
      free(cgb->outregs);
      cgb->inregs = cgb->outregs = NULL;
   }

   LLVMPositionBuilderAtEnd(obj->builder, entry_bb);
   LLVMBuildBr(obj->builder, func->blocks[0].bbref);

   jit_free_cfg(cfg);

   assert(!func->use_relocs || func->reloc_cursor == func->nslots);

   free(func->blocks);
   func->blocks = NULL;
}

static void cgen_tlab_alloc_body(llvm_obj_t *obj)
{
   LLVMValueRef fn = obj->fns[LLVM_TLAB_ALLOC];
   LLVMSetLinkage(fn, LLVMPrivateLinkage);

#ifdef PRESERVE_FRAME_POINTER
   llvm_add_func_attr(obj, fn, FUNC_ATTR_PRESERVE_FP, -1);
#endif

   LLVMBasicBlockRef entry = llvm_append_block(obj, fn, "");

   LLVMPositionBuilderAtEnd(obj->builder, entry);

   LLVMValueRef tlab = LLVMGetParam(fn, 0);
   LLVMSetValueName(tlab, "tlab");

   LLVMValueRef bytes = LLVMGetParam(fn, 1);
   LLVMSetValueName(bytes, "bytes");

   LLVMValueRef anchor = LLVMGetParam(fn, 2);
   LLVMSetValueName(anchor, "anchor");

   LLVMBasicBlockRef fit_bb  = llvm_append_block(obj, fn, "");
   LLVMBasicBlockRef fast_bb = llvm_append_block(obj, fn, "");
   LLVMBasicBlockRef slow_bb = llvm_append_block(obj, fn, "");

   LLVMValueRef alloc_ptr =
      LLVMBuildStructGEP2(obj->builder, obj->types[LLVM_TLAB], tlab, 1, "");
   LLVMValueRef limit_ptr =
      LLVMBuildStructGEP2(obj->builder, obj->types[LLVM_TLAB], tlab, 2, "");

   LLVMValueRef alloc =
      LLVMBuildLoad2(obj->builder, obj->types[LLVM_INT32], alloc_ptr, "");
   LLVMValueRef limit =
      LLVMBuildLoad2(obj->builder, obj->types[LLVM_INT32], limit_ptr, "");

   // Compare in 64-bit before rounding so requests >= 4 GiB cannot wrap
   LLVMValueRef limit64 = LLVMBuildZExt(obj->builder, limit,
                                        obj->types[LLVM_INT64], "");
   LLVMValueRef bytes64 = LLVMBuildZExtOrBitCast(obj->builder, bytes,
                                                 obj->types[LLVM_INT64], "");
   LLVMValueRef too_big = LLVMBuildICmp(obj->builder, LLVMIntUGT,
                                        bytes64, limit64, "");
   LLVMBuildCondBr(obj->builder, too_big, slow_bb, fit_bb);

   LLVMPositionBuilderAtEnd(obj->builder, fit_bb);

   LLVMValueRef alloc64 = LLVMBuildZExt(obj->builder, alloc,
                                        obj->types[LLVM_INT64], "");
   LLVMValueRef align_mask = llvm_int64(obj, RT_ALIGN_MASK);
   LLVMValueRef align_up =
      LLVMBuildAnd(obj->builder,
                   LLVMBuildAdd(obj->builder, bytes64, align_mask, ""),
                   LLVMConstNot(align_mask), "");

   LLVMValueRef next64 = LLVMBuildAdd(obj->builder, alloc64, align_up, "");

   LLVMValueRef over = LLVMBuildICmp(obj->builder, LLVMIntUGT,
                                     next64, limit64, "");
   LLVMBuildCondBr(obj->builder, over, slow_bb, fast_bb);

   LLVMPositionBuilderAtEnd(obj->builder, fast_bb);

   LLVMValueRef next = LLVMBuildTrunc(obj->builder, next64,
                                      obj->types[LLVM_INT32], "");
   LLVMBuildStore(obj->builder, next, alloc_ptr);

   LLVMValueRef base =
      LLVMBuildStructGEP2(obj->builder, obj->types[LLVM_TLAB], tlab, 5, "");

   LLVMValueRef indexes[] = { alloc };
   LLVMValueRef fast_ptr = LLVMBuildInBoundsGEP2(obj->builder,
                                                 obj->types[LLVM_INT8],
                                                 PTR(base), indexes,
                                                 ARRAY_LEN(indexes), "");

   LLVMBuildRet(obj->builder, fast_ptr);

   LLVMPositionBuilderAtEnd(obj->builder, slow_bb);

   LLVMValueRef args[] = { bytes, anchor };
   LLVMValueRef slow_ptr = llvm_call_fn(obj, LLVM_MSPACE_ALLOC, args,
                                        ARRAY_LEN(args));

   LLVMBuildRet(obj->builder, slow_ptr);
}

#ifdef LLVM_HAS_OPAQUE_POINTERS
static void cgen_svsim_mark_fast_body(llvm_obj_t *obj)
{
   _Static_assert(sizeof(((svsim_inst_ctx_t *)0)->marks) == sizeof(void *),
                  "svsim_inst_ctx_t.marks must be pointer-sized");
   _Static_assert(sizeof(((svsim_inst_ctx_t *)0)->dirty_rel) == sizeof(intptr_t),
                  "svsim_inst_ctx_t.dirty_rel must be intptr_t");
   _Static_assert(sizeof(((svsim_l0_hdr_t *)0)->s) == sizeof(void *),
                  "svsim_l0_hdr_t.s must be pointer-sized");
   _Static_assert(sizeof(((svsim_l0_hdr_t *)0)->lo) == sizeof(uint32_t),
                  "svsim_l0_hdr_t.lo must be uint32_t");
   _Static_assert(sizeof(((svsim_l0_hdr_t *)0)->mark_slow) == sizeof(uint32_t),
                  "svsim_l0_hdr_t.mark_slow must be uint32_t");
   _Static_assert(sizeof(((svsim_mtab_t *)0)->mask) == sizeof(uint64_t),
                  "svsim_mtab_t.mask must be uint64_t");
   _Static_assert(sizeof(((svsim_mtab_t *)0)->w) == sizeof(uint32_t),
                  "svsim_mtab_t.w must be uint32_t");
   _Static_assert(sizeof(((svsim_mtab_t *)0)->kind) == sizeof(uint32_t),
                  "svsim_mtab_t.kind must be uint32_t");

   LLVMTypeRef i8_ty   = obj->types[LLVM_INT8];
   LLVMTypeRef i32_ty  = obj->types[LLVM_INT32];
   LLVMTypeRef i64_ty  = obj->types[LLVM_INT64];
   LLVMTypeRef iptr_ty = obj->types[LLVM_INTPTR];
   LLVMTypeRef ptr_ty  = obj->types[LLVM_PTR];

   LLVMValueRef fn = obj->fns[LLVM_SVSIM_MARK_FAST];
   LLVMSetLinkage(fn, LLVMPrivateLinkage);

#ifdef PRESERVE_FRAME_POINTER
   llvm_add_func_attr(obj, fn, FUNC_ATTR_PRESERVE_FP, -1);
#endif

   LLVMBasicBlockRef entry   = llvm_append_block(obj, fn, "entry");
   LLVMBasicBlockRef fast_bb = llvm_append_block(obj, fn, "fast");
   LLVMBasicBlockRef slow_bb = llvm_append_block(obj, fn, "fallback");

   LLVMPositionBuilderAtEnd(obj->builder, entry);

   LLVMValueRef ctx = LLVMGetParam(fn, 0);
   LLVMSetValueName(ctx, "ctx");

   LLVMValueRef local = LLVMGetParam(fn, 1);
   LLVMSetValueName(local, "local");

   LLVMValueRef marks_off = LLVMConstInt(iptr_ty,
                                         offsetof(svsim_inst_ctx_t, marks),
                                         false);
   LLVMValueRef marks_p = LLVMBuildInBoundsGEP2(obj->builder, i8_ty, ctx,
                                                &marks_off, 1, "");
   LLVMValueRef marks = LLVMBuildLoad2(obj->builder, ptr_ty, marks_p, "marks");

   LLVMValueRef drel_off = LLVMConstInt(iptr_ty,
                                        offsetof(svsim_inst_ctx_t, dirty_rel),
                                        false);
   LLVMValueRef drel_p = LLVMBuildInBoundsGEP2(obj->builder, i8_ty, ctx,
                                               &drel_off, 1, "");
   LLVMValueRef drel = LLVMBuildLoad2(obj->builder, iptr_ty, drel_p, "drel");

   // Non-inbounds GEP: ctx and l0.w may live in separate allocations
   LLVMValueRef dirty_w = LLVMBuildGEP2(obj->builder, i8_ty, ctx,
                                        &drel, 1, "dirty_w");

   LLVMValueRef hdr_off = LLVMConstInt(iptr_ty,
                                       (uint64_t)(-(int64_t)SVSIM_L0_HDR_OFF),
                                       true);
   LLVMValueRef hdr = LLVMBuildInBoundsGEP2(obj->builder, i8_ty, dirty_w,
                                            &hdr_off, 1, "hdr");

   LLVMValueRef mslow_off = LLVMConstInt(iptr_ty,
                                         offsetof(svsim_l0_hdr_t, mark_slow),
                                         false);
   LLVMValueRef mslow_p = LLVMBuildInBoundsGEP2(obj->builder, i8_ty, hdr,
                                                &mslow_off, 1, "");
   LLVMValueRef mslow = LLVMBuildLoad2(obj->builder, i32_ty, mslow_p, "mslow");

   LLVMValueRef local_ext = LLVMBuildZExtOrBitCast(obj->builder, local,
                                                   iptr_ty, "");
   LLVMValueRef ent_off = LLVMBuildMul(
      obj->builder, local_ext,
      LLVMConstInt(iptr_ty, sizeof(svsim_mtab_t), false), "");
   LLVMValueRef ent = LLVMBuildInBoundsGEP2(obj->builder, i8_ty, marks,
                                            &ent_off, 1, "ent");

   LLVMValueRef kind_off = LLVMConstInt(iptr_ty, offsetof(svsim_mtab_t, kind),
                                        false);
   LLVMValueRef kind_p = LLVMBuildInBoundsGEP2(obj->builder, i8_ty, ent,
                                               &kind_off, 1, "");
   LLVMValueRef kind = LLVMBuildLoad2(obj->builder, i32_ty, kind_p, "kind");

   LLVMValueRef slow = LLVMBuildOr(obj->builder, mslow, kind, "slow");
   LLVMValueRef is_fast = LLVMBuildICmp(obj->builder, LLVMIntEQ, slow,
                                        llvm_int32(obj, 0), "is_fast");
   LLVMBuildCondBr(obj->builder, is_fast, fast_bb, slow_bb);

   LLVMPositionBuilderAtEnd(obj->builder, fast_bb);

   LLVMValueRef w_off = LLVMConstInt(iptr_ty, offsetof(svsim_mtab_t, w), false);
   LLVMValueRef w_p = LLVMBuildInBoundsGEP2(obj->builder, i8_ty, ent,
                                            &w_off, 1, "");
   LLVMValueRef w32 = LLVMBuildLoad2(obj->builder, i32_ty, w_p, "w");
   LLVMValueRef w64 = LLVMBuildZExt(obj->builder, w32, i64_ty, "w64");
   LLVMValueRef widx = LLVMBuildZExtOrBitCast(obj->builder, w32, iptr_ty, "");

   LLVMValueRef mask_off = LLVMConstInt(iptr_ty, offsetof(svsim_mtab_t, mask),
                                        false);
   LLVMValueRef mask_p = LLVMBuildInBoundsGEP2(obj->builder, i8_ty, ent,
                                               &mask_off, 1, "");
   LLVMValueRef mask = LLVMBuildLoad2(obj->builder, i64_ty, mask_p, "mask");

   LLVMValueRef wp = LLVMBuildInBoundsGEP2(obj->builder, i64_ty, dirty_w,
                                           &widx, 1, "wp");
   LLVMValueRef oldw = LLVMBuildLoad2(obj->builder, i64_ty, wp, "");
   LLVMValueRef neww = LLVMBuildOr(obj->builder, oldw, mask, "");
   LLVMBuildStore(obj->builder, neww, wp);

   LLVMValueRef s_off = LLVMConstInt(iptr_ty, offsetof(svsim_l0_hdr_t, s),
                                     false);
   LLVMValueRef s_p = LLVMBuildInBoundsGEP2(obj->builder, i8_ty, hdr,
                                            &s_off, 1, "");
   LLVMValueRef sptr = LLVMBuildLoad2(obj->builder, ptr_ty, s_p, "sptr");

   LLVMValueRef sw = LLVMBuildLShr(obj->builder, w64, llvm_int64(obj, 6), "sw");
   LLVMValueRef swi = LLVMBuildTruncOrBitCast(obj->builder, sw, iptr_ty, "");
   LLVMValueRef sb = LLVMBuildAnd(obj->builder, w64, llvm_int64(obj, 63), "sb");
   LLVMValueRef sbit = LLVMBuildShl(obj->builder, llvm_int64(obj, 1),
                                    sb, "sbit");
   LLVMValueRef sp = LLVMBuildInBoundsGEP2(obj->builder, i64_ty, sptr,
                                           &swi, 1, "sp");
   LLVMValueRef olds = LLVMBuildLoad2(obj->builder, i64_ty, sp, "");
   LLVMValueRef news = LLVMBuildOr(obj->builder, olds, sbit, "");
   LLVMBuildStore(obj->builder, news, sp);

   LLVMValueRef lo_off = LLVMConstInt(iptr_ty, offsetof(svsim_l0_hdr_t, lo),
                                      false);
   LLVMValueRef lo_p = LLVMBuildInBoundsGEP2(obj->builder, i8_ty, hdr,
                                             &lo_off, 1, "lop");
   LLVMValueRef curlo = LLVMBuildLoad2(obj->builder, i32_ty, lo_p, "curlo");
   LLVMValueRef lt = LLVMBuildICmp(obj->builder, LLVMIntULT, w32, curlo, "");
   LLVMValueRef minlo = LLVMBuildSelect(obj->builder, lt, w32, curlo, "minlo");
   LLVMBuildStore(obj->builder, minlo, lo_p);

   LLVMBuildRetVoid(obj->builder);

   LLVMPositionBuilderAtEnd(obj->builder, slow_bb);

   LLVMValueRef args[] = { ctx, local };
   LLVMValueRef call = llvm_call_fn(obj, LLVM_SVSIM_MARK, args,
                                    ARRAY_LEN(args));
   LLVMSetTailCall(call, true);
   LLVMBuildRetVoid(obj->builder);
}
#endif

static void cgen_exp_overflow_body(llvm_obj_t *obj, llvm_fn_t which,
                                   jit_size_t sz, llvm_fn_t mulbase)
{
   LLVMValueRef fn = obj->fns[which];
   LLVMSetLinkage(fn, LLVMPrivateLinkage);

#ifdef PRESERVE_FRAME_POINTER
   llvm_add_func_attr(obj, fn, FUNC_ATTR_PRESERVE_FP, -1);
#endif

   LLVMBasicBlockRef entry = llvm_append_block(obj, fn, "entry");

   LLVMPositionBuilderAtEnd(obj->builder, entry);

   LLVMValueRef x0 = LLVMGetParam(fn, 0);
   LLVMSetValueName(x0, "x0");

   LLVMValueRef y0 = LLVMGetParam(fn, 1);
   LLVMSetValueName(y0, "y0");

   LLVMTypeRef int_type = obj->types[LLVM_INT8 + sz];
   LLVMTypeRef pair_type = obj->types[LLVM_PAIR_I8_I1 + sz];

   LLVMValueRef mulfn = llvm_get_fn(obj, mulbase + sz);
   LLVMTypeRef multype = obj->fntypes[mulbase + sz];

   LLVMValueRef zero = LLVMConstInt(int_type, 0, false);
   LLVMValueRef one = LLVMConstInt(int_type, 1, false);

   LLVMValueRef r0 = one;
   LLVMValueRef o0 = llvm_int1(obj, false);
   LLVMValueRef xo0 = llvm_int1(obj, false);

   LLVMBasicBlockRef header = llvm_append_block(obj, fn, "header");
   LLVMBasicBlockRef body = llvm_append_block(obj, fn, "body");
   LLVMBasicBlockRef accum = llvm_append_block(obj, fn, "accum");
   LLVMBasicBlockRef tail = llvm_append_block(obj, fn, "tail");
   LLVMBasicBlockRef exit = llvm_append_block(obj, fn, "exit");

   LLVMBuildBr(obj->builder, header);

   LLVMPositionBuilderAtEnd(obj->builder, header);

   LLVMValueRef x1 = LLVMBuildPhi(obj->builder, int_type, "x1");
   LLVMValueRef y1 = LLVMBuildPhi(obj->builder, int_type, "y1");
   LLVMValueRef r1 = LLVMBuildPhi(obj->builder, int_type, "r1");
   LLVMValueRef o1 = LLVMBuildPhi(obj->builder, obj->types[LLVM_INT1], "o1");
   LLVMValueRef xo1 = LLVMBuildPhi(obj->builder, obj->types[LLVM_INT1], "xo1");

   LLVMValueRef test1 = LLVMBuildICmp(obj->builder, LLVMIntEQ, y1, zero, "");
   LLVMBuildCondBr(obj->builder, test1, exit, body);

   LLVMPositionBuilderAtEnd(obj->builder, body);

   LLVMValueRef lsb = LLVMBuildAnd(obj->builder, y1, one, "");
   LLVMValueRef test2 = LLVMBuildICmp(obj->builder, LLVMIntEQ, lsb, zero, "");
   LLVMBuildCondBr(obj->builder, test2, tail, accum);

   LLVMPositionBuilderAtEnd(obj->builder, accum);

   LLVMValueRef r2_args[] = { r1, x1 };
   LLVMValueRef r2_pair = LLVMBuildCall2(obj->builder, multype, mulfn, r2_args,
                                         ARRAY_LEN(r2_args), "");
   LLVMValueRef r2 = LLVMBuildExtractValue(obj->builder, r2_pair, 0, "r2");
   LLVMValueRef r2_ovf = LLVMBuildExtractValue(obj->builder, r2_pair, 1, "");
   LLVMValueRef tmp = LLVMBuildOr(obj->builder, o1, xo1, "");
   LLVMValueRef o2 = LLVMBuildOr(obj->builder, tmp, r2_ovf, "o2");

   LLVMBuildBr(obj->builder, tail);

   LLVMPositionBuilderAtEnd(obj->builder, tail);

   LLVMValueRef r3 = LLVMBuildPhi(obj->builder, int_type, "r3");

   LLVMValueRef r3_in[] = { r1, r2 };
   LLVMBasicBlockRef r3_bb[] = { body, accum };
   LLVMAddIncoming(r3, r3_in, r3_bb, 2);

   LLVMValueRef o3 = LLVMBuildPhi(obj->builder, obj->types[LLVM_INT1], "o3");

   LLVMValueRef o3_in[] = { o1, o2 };
   LLVMBasicBlockRef o3_bb[] = { body, accum };
   LLVMAddIncoming(o3, o3_in, o3_bb, 2);

   LLVMValueRef r1_in[] = { r0, r3 };
   LLVMBasicBlockRef r1_bb[] = { entry, tail };
   LLVMAddIncoming(r1, r1_in, r1_bb, 2);

   LLVMValueRef y2 = LLVMBuildLShr(obj->builder, y1, one, "y2");

   LLVMValueRef x2_args[] = { x1, x1 };
   LLVMValueRef x2_pair = LLVMBuildCall2(obj->builder, multype, mulfn, x2_args,
                                         ARRAY_LEN(x2_args), "");
   LLVMValueRef x2 = LLVMBuildExtractValue(obj->builder, x2_pair, 0, "x2");
   LLVMValueRef xo2_raw = LLVMBuildExtractValue(obj->builder, x2_pair, 1, "");
   LLVMValueRef xo2 = LLVMBuildOr(obj->builder, xo1, xo2_raw, "xo2");

   LLVMValueRef x1_in[] = { x0, x2 };
   LLVMBasicBlockRef x1_bb[] = { entry, tail };
   LLVMAddIncoming(x1, x1_in, x1_bb, 2);

   LLVMValueRef y1_in[] = { y0, y2 };
   LLVMBasicBlockRef y1_bb[] = { entry, tail };
   LLVMAddIncoming(y1, y1_in, y1_bb, 2);

   LLVMValueRef o1_in[] = { o0, o3 };
   LLVMBasicBlockRef o1_bb[] = { entry, tail };
   LLVMAddIncoming(o1, o1_in, o1_bb, 2);

   LLVMValueRef xo1_in[] = { xo0, xo2 };
   LLVMBasicBlockRef xo1_bb[] = { entry, tail };
   LLVMAddIncoming(xo1, xo1_in, xo1_bb, 2);

   LLVMBuildBr(obj->builder, header);

   LLVMPositionBuilderAtEnd(obj->builder, exit);

   LLVMValueRef pair = LLVMConstNull(pair_type);
   pair = LLVMBuildInsertValue(obj->builder, pair, r1, 0, "");
   pair = LLVMBuildInsertValue(obj->builder, pair, o1, 1, "");

   LLVMBuildRet(obj->builder, pair);
}

static void cgen_memset_body(llvm_obj_t *obj, llvm_fn_t which,
                             jit_size_t sz, llvm_fn_t mulbase)
{
   LLVMValueRef fn = obj->fns[which];
   LLVMSetLinkage(fn, LLVMPrivateLinkage);

#ifdef PRESERVE_FRAME_POINTER
   llvm_add_func_attr(obj, fn, FUNC_ATTR_PRESERVE_FP, -1);
#endif

   LLVMBasicBlockRef entry = llvm_append_block(obj, fn, "entry");

   LLVMPositionBuilderAtEnd(obj->builder, entry);

   LLVMValueRef dest = LLVMGetParam(fn, 0);
   LLVMSetValueName(dest, "dest");

   LLVMValueRef value = LLVMGetParam(fn, 1);
   LLVMSetValueName(value, "value");

   LLVMValueRef bytes = LLVMGetParam(fn, 2);
   LLVMSetValueName(bytes, "bytes");

   LLVMValueRef indexes1[] = { bytes };
   LLVMValueRef eptr = LLVMBuildGEP2(obj->builder, obj->types[LLVM_INT8],
                                     dest, indexes1, 1, "eptr");

   LLVMBasicBlockRef body = llvm_append_block(obj, fn, "body");
   LLVMBasicBlockRef exit = llvm_append_block(obj, fn, "exit");

   LLVMTypeRef type = obj->types[LLVM_INT8 + sz];

   LLVMValueRef zero = LLVMBuildIsNull(obj->builder, bytes, "");
   LLVMBuildCondBr(obj->builder, zero, exit, body);

   LLVMPositionBuilderAtEnd(obj->builder, body);

   LLVMValueRef ptr = LLVMBuildPhi(obj->builder, obj->types[LLVM_PTR], "ptr");

#ifndef LLVM_HAS_OPAQUE_POINTERS
   LLVMTypeRef ptr_type = LLVMPointerType(type, 0);
   LLVMValueRef cast = LLVMBuildPointerCast(obj->builder, ptr, ptr_type, "");
#else
   LLVMValueRef cast = ptr;
#endif

   LLVMBuildStore(obj->builder, value, cast);

   LLVMValueRef indexes2[] = { llvm_intptr(obj, 1) };
   LLVMValueRef next = LLVMBuildGEP2(obj->builder, type, cast, indexes2, 1, "");

   LLVMValueRef ptr_in[] = { dest, PTR(next) };
   LLVMBasicBlockRef ptr_bb[] = { entry, body };
   LLVMAddIncoming(ptr, ptr_in, ptr_bb, 2);

   LLVMValueRef cont =
      LLVMBuildICmp(obj->builder, LLVMIntULT, PTR(next), eptr, "");
   LLVMBuildCondBr(obj->builder, cont, body, exit);

   LLVMPositionBuilderAtEnd(obj->builder, exit);

   LLVMBuildRetVoid(obj->builder);
}

////////////////////////////////////////////////////////////////////////////////
// JIT plugin interface

static void *jit_llvm_init(jit_t *jit)
{
   llvm_native_setup();

   char *triple = LLVMGetDefaultTargetTriple();
   char *cpu = LLVMGetHostCPUName();
   char *features = LLVMGetHostCPUFeatures();
   const bool use_host_cpu = opt_get_int(OPT_JIT_HOST_CPU) != 0;

   const jit_cache_cfg_t cfg = {
      .code_model   = (uint32_t)JIT_CODE_MODEL,
      .reloc_mode   = (uint32_t)LLVMRelocStatic,
#ifdef PRESERVE_FRAME_POINTER
      .preserve_fp  = 1,
#endif
#ifdef DEBUG
      .debug_build  = 1,
#endif
      .enable_dwarf = ENABLE_DWARF,
#ifdef LLVM_HAS_OPAQUE_POINTERS
      .opaque_ptrs  = 1,
#endif
      .elf_relocs   = USE_ELF_RELOCS,
      .host_cpu     = use_host_cpu ? 1 : 0,
      .inline_limit = INLINE_LIMIT,
   };

   char *build_fp LOCAL = xasprintf(
      PACKAGE_VERSION ":" NVC_SV_VERSION ":" LLVM_VERSION
#if HAVE_GIT_SHA
      ":" GIT_SHA
#endif
      ":%s", jit_cache_binary_id());

   llvm_jit_state_t *state = xcalloc(sizeof(llvm_jit_state_t));
   state->code          = code_cache_new();
   state->host_cpu      = xstrdup(use_host_cpu && cpu != NULL ? cpu : "");
   state->host_features = xstrdup(use_host_cpu && features != NULL ? features : "");
   state->cache         = jit_cache_new(triple, cpu, features, build_fp, &cfg);

   LLVMDisposeMessage(triple);
   LLVMDisposeMessage(cpu);
   LLVMDisposeMessage(features);

   return state;
}

static bool jit_is_island_func(const jit_func_t *f)
{
   if (f->name == NULL)
      return false;

   const char *name = istr(f->name);
   return strstr(name, ".$island_") != NULL
      || strstr(name, ".$vhdl_island_") != NULL
      || strstr(name, ".$svsim_") != NULL;
}

// Functions with more JIT IR instructions than this are first compiled
// without optimisation
#define JIT_HUGE_IRS 32768

static bool jit_is_tier2_mega_func(const jit_func_t *f)
{
   if (f == NULL || f->name == NULL)
      return false;

   const char *name = istr(f->name);
   return strstr(name, ".$svsim_core_mega_") != NULL
      || strstr(name, ".$svsim_core_sb_") != NULL;
}

static llvm_opt_level_t jit_llvm_base_olevel(const jit_func_t *f, bool *huge)
{
   // Huge generated processes (e.g. large register decoders) trigger
   // superlinear register allocation / scheduling at LLVMCodeGenLevelDefault,
   // blocking the background JIT worker queue for tens of seconds.  An
   // island function compiled like that is compiled again with optimisation
   // once it turns out hot: see jit_llvm_reopt_stub
   *huge = f->nirs > JIT_HUGE_IRS;
   if (opt_get_int(OPT_FAST_COMPILE))
      return LLVM_O0;
   return (!*huge && jit_is_island_func(f)) ? LLVM_O2 : LLVM_O0;
}

static void jit_llvm_cgen(jit_t *j, jit_handle_t handle, void *context);

static unsigned jit_longest_block(const jit_func_t *f)
{
   // Number of JIT IR instructions in the longest straight-line block
   unsigned longest = 0;
   for (unsigned i = 0, first = 0; i < f->nirs; i++) {
      const jit_ir_t *ir = &(f->irbuf[i]);
      if (ir->target)
         first = i;

      longest = MAX(longest, i - first + 1);

      if (ir->op == J_JUMP || ir->op == J_RET || ir->op == MACRO_CASE
          || ir->op == MACRO_REEXEC)
         first = i + 1;
   }

   return longest;
}

// Optimised code generation time grows faster than linearly with the
// length of a basic block (instruction selection, scheduling and the
// two-address pass work on whole blocks): an island function of 135k JIT
// IR instructions with a 120k block takes 12 s at O2 where one of 86k with
// short blocks takes 1.9 s.  The compile cannot be interrupted, so a
// simulation that ends while it runs would wait for it at exit
#define JIT_REOPT_MAX_BLOCK 65536
#define JIT_BEHAV_MIN_IRS   16
#define JIT_BEHAV_MAX_IRS   8192

static int jit_llvm_behav_opt_level(void)
{
   if (opt_get_int(OPT_FAST_COMPILE) || opt_get_int(OPT_JIT_BEHAV_REOPT) <= 0)
      return 0;

   const int opt = opt_get_int(OPT_JIT_BEHAV_OPT);
   if (opt <= 0)
      return 0;
   return opt >= 2 ? 2 : 1;
}

static void jit_llvm_behav_key(const jit_cache_key_t *key, int behav_opt,
                               jit_cache_key_t *out)
{
   jit_cache_derive_key(key, behav_opt >= 2 ? "behav:O2" : "behav:O1", out);
}

static bool jit_llvm_is_behav_eligible(const jit_func_t *f,
                                       unsigned longest_block)
{
   if (jit_is_island_func(f) || f->is_svcore || f->cold_tier || f->c_entry
       || f->ir_released || f->name == NULL || f->object == NULL)
      return false;

   if (f->nirs < JIT_BEHAV_MIN_IRS || f->nirs > JIT_BEHAV_MAX_IRS
       || longest_block > JIT_BEHAV_MAX_IRS)
      return false;

   // Exclude NVC.VERILOG.* runtime helpers (wire resolution, net encode/decode,
   // VHDL<->SV converters): small support functions that can cross the call
   // threshold late in a run and stall exit with an uncached O2 compile.
   if (strncmp(istr(f->name), "NVC.VERILOG.", 12) == 0)
      return false;

   tree_t t = tree_from_object(f->object);
   if (t != NULL) {
      switch (tree_kind(t)) {
      case T_BLOCK:
      case T_ENTITY:
      case T_ARCH:
      case T_ELAB:
      case T_PACKAGE:
      case T_PACK_BODY:
      case T_PACK_INST:
      case T_PROT_BODY:
      case T_PARAM:
      case T_ASSOC:
         return false;
      default:
         return true;
      }
   }

   vlog_node_t v = vlog_from_object(f->object);
   if (v != NULL) {
      switch (vlog_kind(v)) {
      case V_INITIAL:
      case V_FINAL:
      case V_INST_BODY:
      case V_MODULE:
      case V_PACKAGE:
      case V_NAMESPACE:
      case V_VAR_DECL:
      case V_PORT_DECL:
      case V_PORT_MAP:
      case V_ASSIGN:
      case V_GATE_INST:
      case V_NET_DECL:
      case V_TCHECK:
         return false;
      default:
         return true;
      }
   }

   return true;
}

static bool jit_llvm_can_reopt(const jit_func_t *f)
{
   // Island functions run for the whole simulation: worth optimising when
   // hot even when huge (O2 costs about 15-30 times as much compile time
   // as O0 here, so only after the unoptimised code has run for a while)
   return f->nirs > JIT_HUGE_IRS && jit_is_island_func(f)
      && opt_get_int(OPT_JIT_REOPT_THRESHOLD) > 0
      && jit_longest_block(f) <= JIT_REOPT_MAX_BLOCK;
}

// Calls of the unoptimised code of a cold function before it is compiled
// the usual way: the threshold at which an interpreted unit of the core
// engine counts as hot
#define JIT_COLD_REOPT_CALLS 10

static void jit_llvm_reopt_stub(jit_func_t *f, jit_anchor_t *caller,
                                jit_scalar_t *args, tlab_t *tlab)
{
   // Entry point of the unoptimised code of a huge island function, a hot
   // behavioral function, or a cold function: counts calls and requests the
   // optimised compile, which replaces this entry point when it is ready
   if (unlikely(relaxed_add(&f->reopt_left, -1) == 0)
       && atomic_cas(&f->reopt, 0, 1)) {
      const bool was_cold = f->cold_tier != 0;
      if (was_cold)
         f->cold_tier = 0;
      if (opt_get_int(OPT_JIT_LOG)) {
         if (!was_cold && !jit_is_island_func(f)) {
            const int bopt = jit_llvm_behav_opt_level();
            debugf("%s is hot: behavioral tier-up to O%d [%u irs]",
                   istr(f->name), bopt >= 2 ? 2 : 1, f->nirs);
         }
         else
            debugf("%s is hot: recompiling with optimisation", istr(f->name));
      }
      jit_tier_recompile(f, jit_llvm_cgen);
   }

   (*f->reopt_entry)(f, caller, args, tlab);
}

static void jit_llvm_arm_reopt(jit_func_t *f, unsigned threshold)
{
   if (load_acquire(&f->reopt_entry) == NULL || relaxed_load(&f->reopt))
      return;

   if (f->cold_tier) {
      // The interpreted calls so far count: the same calls turn the
      // function hot in this run and in one that starts with this code
      const unsigned left = f->hotness;
      f->reopt_left = left > 0 && left < JIT_COLD_REOPT_CALLS
         ? left : JIT_COLD_REOPT_CALLS;
   }
   else {
      assert(threshold > 0);
      f->reopt_left = threshold;
   }
   store_release(&f->reopt_stub, jit_llvm_reopt_stub);
   store_release(&f->entry, jit_llvm_reopt_stub);
}

// Give the function the relocation table for code about to be loaded for
// it; takes ownership of the table
static void jit_llvm_set_relocs(jit_func_t *f, void **relocs,
                                unsigned nrelocs)
{
   if (f->relocs != NULL) {
      // Code loaded earlier for this function, i.e. the unoptimised code
      // of a huge island function being replaced by optimised code, may
      // be running on another thread and reads the table through f: the
      // table depends only on the JIT IR so keep it rather than replace
      // and leak it under that code
      assert(nrelocs == f->nrelocs);
      assert(memcmp(relocs, f->relocs, nrelocs * sizeof(void *)) == 0);
      free(relocs);
   }
   else {
      f->nrelocs = nrelocs;
      store_release(&f->relocs, relocs);
   }
}

// Load an object from the code cache and install it as the function's entry
// point; borrows `obj` and takes ownership of `relocs`
static void jit_llvm_install_obj(llvm_jit_state_t *state, jit_func_t *f,
                                 const void *obj, size_t size, void **relocs,
                                 unsigned nrelocs, uint64_t start_us,
                                 const char *note, bool arm_reopt,
                                 unsigned reopt_threshold)
{
   if (jit_is_shutdown(f->jit)) {
      free(relocs);
      return;
   }

   size_t hint = size + MAX(8192, size / 4);
   const void *entry_addr = NULL;
   size_t loaded = 0;
   bool relocs_set = false;
   bool installed = false;

   for (unsigned tries = 0; tries < 4; tries++, hint *= 2) {
      code_blob_t *blob = code_blob_new(state->code, f->name, hint);
      if (blob == NULL)
         break;

      if (!relocs_set) {
         jit_llvm_set_relocs(f, relocs, nrelocs);
         relocs_set = true;
      }
      blob->func = f;

      const uint8_t *base = blob->wptr;
      entry_addr = blob->wptr;

      code_load_object(blob, obj, size);
      if (blob->overflow) {
         jit_entry_fn_t discarded = NULL;
         code_blob_finalise(blob, &discarded);
         continue;
      }

      if (USE_ELF_RELOCS) {
         // Resolved into the code while loading it
         free(f->relocs);
         f->relocs  = NULL;
         f->nrelocs = 0;
      }

      loaded = blob->wptr - base;
      if (arm_reopt) {
         code_blob_finalise(blob, &(f->reopt_entry));
         jit_llvm_arm_reopt(f, reopt_threshold);
      }
      else
         code_blob_finalise(blob, &(f->entry));

      installed = true;
      break;
   }

   if (!relocs_set)
      free(relocs);

   if (installed && opt_get_int(OPT_JIT_LOG)) {
      const uint64_t end_us = get_timestamp_us();
      debugf("%s at %p [%zu bytes in %"PRIi64" us] [%u irs%s] %s",
             f->name ? istr(f->name) : "(anon)",
             entry_addr, loaded, end_us - start_us, f->nirs,
             f->nirs > JIT_HUGE_IRS && !f->reopt ? " O0" : "", note);
   }
}

// Legacy helper taking ownership of both `obj` and `relocs`
static void jit_llvm_install_cached(llvm_jit_state_t *state, jit_func_t *f,
                                    void *obj, size_t size, void **relocs,
                                    unsigned nrelocs, uint64_t start_us,
                                    const char *note, bool arm_reopt,
                                    unsigned reopt_threshold)
{
   jit_llvm_install_obj(state, f, obj, size, relocs, nrelocs, start_us,
                        note, arm_reopt, reopt_threshold);
   free(obj);
}

static bool read_sym_ident(const uint8_t *buf, size_t len, size_t *off,
                           ident_t *out)
{
   if (*off + sizeof(uint32_t) > len)
      return false;

   uint32_t slen = 0;
   memcpy(&slen, buf + *off, sizeof(slen));
   *off += sizeof(slen);

   if (slen == 0 || slen > len - *off)
      return false;

   char stack[256];
   char *tmp = (slen < sizeof(stack)) ? stack : xmalloc(slen + 1);
   memcpy(tmp, buf + *off, slen);
   tmp[slen] = '\0';
   *off += slen;

   *out = ident_new(tmp);
   if (tmp != stack)
      free(tmp);
   return *out != NULL;
}

static bool resolve_sym_relocs(jit_func_t *f, const uint8_t *sym_bytes,
                               size_t reloc_bytes, unsigned nrelocs,
                               bool has_loci, void ***relocs_out)
{
   *relocs_out = NULL;
   if (nrelocs == 0)
      return reloc_bytes == 0;

   void **relocs = xcalloc_array(nrelocs, sizeof(void *));
   size_t off = 0;

   for (unsigned i = 0; i < nrelocs; i++) {
      if (off >= reloc_bytes)
         goto fail;

      const sym_reloc_kind_t kind = (sym_reloc_kind_t)sym_bytes[off++];
      switch (kind) {
      case SYM_RELOC_CALL_NAME:
         {
            ident_t name = NULL;
            if (!read_sym_ident(sym_bytes, reloc_bytes, &off, &name))
               goto fail;
            const jit_handle_t h = jit_lazy_compile(f->jit, name);
            if (h == JIT_HANDLE_INVALID)
               goto fail;
            relocs[i] = jit_get_func(f->jit, h);
         }
         break;

      case SYM_RELOC_PRIV_NAME:
         {
            ident_t name = NULL;
            if (!read_sym_ident(sym_bytes, reloc_bytes, &off, &name))
               goto fail;
            const jit_handle_t h = jit_lazy_compile(f->jit, name);
            if (h == JIT_HANDLE_INVALID)
               goto fail;
            jit_func_t *target = jit_get_func(f->jit, h);
            relocs[i] = jit_get_privdata_ptr(target->jit, target);
         }
         break;

      case SYM_RELOC_SELF_PRIV:
         relocs[i] = jit_get_privdata_ptr(f->jit, f);
         break;

      case SYM_RELOC_HANDLE_NAME:
         {
            ident_t name = NULL;
            if (!read_sym_ident(sym_bytes, reloc_bytes, &off, &name))
               goto fail;
            const jit_handle_t h = jit_lazy_compile(f->jit, name);
            if (h == JIT_HANDLE_INVALID)
               goto fail;
            relocs[i] = (void *)(uintptr_t)h;
         }
         break;

      case SYM_RELOC_SELF_HANDLE:
         if (f->handle == JIT_HANDLE_INVALID)
            goto fail;
         relocs[i] = (void *)(uintptr_t)f->handle;
         break;

      case SYM_RELOC_STMT_SITE:
         {
            if (off + sizeof(uint32_t) > reloc_bytes)
               goto fail;
            uint32_t site = 0;
            memcpy(&site, sym_bytes + off, sizeof(site));
            off += sizeof(site);
            if (site >= JIT_STMT_SITES)
               goto fail;
            relocs[i] = (void *)&(jit_stmt_armed[site]);
         }
         break;

      case SYM_RELOC_MIR_LOCUS:
         {
            if (!has_loci || off + sizeof(uint32_t) > reloc_bytes)
               goto fail;
            uint32_t node_id = 0;
            memcpy(&node_id, sym_bytes + off, sizeof(node_id));
            off += sizeof(node_id);
            object_t *locus = NULL;
            if (!jit_func_lookup_locus(f, node_id, &locus))
               goto fail;
            relocs[i] = locus;
         }
         break;

      default:
         goto fail;
      }
   }

   if (off != reloc_bytes)
      goto fail;

   *relocs_out = relocs;
   return true;

 fail:
   free(relocs);
   return false;
}

static bool unpack_and_install_mir(llvm_jit_state_t *state, jit_func_t *f,
                                   void *buf, size_t sz, uint64_t start_us,
                                   const char *note, bool is_reopt)
{
   jit_cache_mir_hdr_t hdr;
   const uint8_t *spec_bytes = NULL, *cpool_bytes = NULL, *sym_bytes = NULL;
   const void *elf = NULL;

   if (!jit_cache_unpack_mir(buf, sz, &hdr, &spec_bytes, &cpool_bytes,
                             &sym_bytes, &elf)) {
      free(buf);
      return false;
   }

   void **relocs = NULL;
   if (!resolve_sym_relocs(f, sym_bytes, hdr.reloc_bytes, hdr.nrelocs,
                           (hdr.flags & JIT_MIR_F_HAS_LOCI) != 0, &relocs)) {
      free(buf);
      return false;
   }

   uint8_t *cpool_copy = NULL;
   if (hdr.cpool_size > 0) {
      cpool_copy = xmalloc(hdr.cpool_size);
      memcpy(cpool_copy, cpool_bytes, hdr.cpool_size);
   }

   ffi_spec_t new_spec = {};
   uint8_t *new_spec_ext = NULL;
   if (hdr.spec_len > 0) {
      if (hdr.spec_len <= 7)
         new_spec = ffi_spec_new((const ffi_type_t *)spec_bytes, hdr.spec_len);
      else {
         new_spec_ext = xmalloc(hdr.spec_len + 1);
         memcpy(new_spec_ext, spec_bytes, hdr.spec_len);
         new_spec_ext[hdr.spec_len] = '\0';
         new_spec.ext = (const ffi_type_t *)new_spec_ext;
      }
   }

   const bool island_arm = !is_reopt && !f->cold_tier
      && (hdr.flags & JIT_MIR_F_ARM_REOPT) != 0
      && opt_get_int(OPT_JIT_REOPT_THRESHOLD) > 0
      && jit_is_island_func(f) && hdr.nirs > JIT_HUGE_IRS;
   const bool behav_arm = !is_reopt && !f->cold_tier
      && (hdr.flags & JIT_MIR_F_BEHAV_REOPT) != 0
      && jit_llvm_behav_opt_level() > 0
      && !jit_is_island_func(f) && !f->is_svcore && !f->ir_released
      && hdr.nirs >= JIT_BEHAV_MIN_IRS && hdr.nirs <= JIT_BEHAV_MAX_IRS;
   const bool arm_reopt = !is_reopt && (f->cold_tier || island_arm || behav_arm);
   const unsigned reopt_threshold = behav_arm
      ? (unsigned)opt_get_int(OPT_JIT_BEHAV_REOPT)
      : (unsigned)opt_get_int(OPT_JIT_REOPT_THRESHOLD);

   bool ok = false;
   if (jit_func_claim_for_cache(f)) {
      if (jit_is_shutdown(f->jit)) {
         free(cpool_copy);
         free(new_spec_ext);
         free(relocs);
         jit_func_finish_cache(f, false);
         free(buf);
         return false;
      }

      if (!ffi_spec_valid(f->spec)) {
         f->spec = new_spec;
         f->spec_owned = (new_spec_ext != NULL);
      }
      else
         free(new_spec_ext);

      if (f->cpool == NULL && cpool_copy != NULL) {
         f->cpool = cpool_copy;
         f->cpoolsz = hdr.cpool_size;
      }
      else
         free(cpool_copy);

      f->nirs = hdr.nirs;
      f->signal_only = (hdr.flags & JIT_MIR_F_SIGNAL_ONLY) ? 1 : 0;
      if (is_reopt)
         store_release(&f->reopt, 1);

      jit_llvm_install_obj(state, f, elf, hdr.elf_size, relocs, hdr.nrelocs,
                           start_us, note, arm_reopt, reopt_threshold);
      ok = (load_acquire(&f->entry) != jit_interp);
      jit_func_finish_cache(f, ok);
   }
   else if (load_acquire(&f->state) == JIT_FUNC_READY) {
      free(cpool_copy);
      free(new_spec_ext);
      if (load_acquire(&f->entry) != jit_interp) {
         free(relocs);
         ok = true;
      }
      else {
         if (is_reopt)
            store_release(&f->reopt, 1);
         jit_llvm_install_obj(state, f, elf, hdr.elf_size, relocs, hdr.nrelocs,
                              start_us, note, arm_reopt, reopt_threshold);
         ok = (load_acquire(&f->entry) != jit_interp);
      }
   }
   else {
      free(cpool_copy);
      free(new_spec_ext);
      free(relocs);
   }

   free(buf);
   return ok;
}

// Key of the optimised code of a huge island function, derived from the key
// of its unoptimised code
static void jit_llvm_reopt_key(const jit_cache_key_t *key,
                               jit_cache_key_t *out)
{
   jit_cache_derive_key(key, "reopt:O2", out);
}

// Unoptimised code of a function that an earlier run interpreted without
// finding it hot (jit_pool_enqueue_cold)
static void jit_llvm_cold_key(const jit_cache_key_t *key,
                              jit_cache_key_t *out)
{
   jit_cache_derive_key(key, "cold:O0", out);
}

static const char *jit_llvm_behav_hit_note(bool was_hot, bool use_mir,
                                           int behav_opt)
{
   if (was_hot) {
      if (use_mir)
         return behav_opt >= 2 ? "[cache hit] [was hot] [mir] [behav O2]"
                               : "[cache hit] [was hot] [mir] [behav O1]";
      else
         return behav_opt >= 2 ? "[cache hit] [was hot] [behav O2]"
                               : "[cache hit] [was hot] [behav O1]";
   }
   else {
      if (use_mir)
         return behav_opt >= 2 ? "[cache hit] [mir] [behav O2]"
                               : "[cache hit] [mir] [behav O1]";
      else
         return behav_opt >= 2 ? "[cache hit] [behav O2]"
                               : "[cache hit] [behav O1]";
   }
}

static bool jit_llvm_cached_mir(llvm_jit_state_t *state, jit_func_t *f,
                                uint64_t start_us)
{
   if (ENABLE_DWARF || f->mir_cache_missed)
      return false;

   if (!jit_func_mir_hash(f))
      return false;

   const bool is_island = jit_is_island_func(f);
   const char *note = f->was_hot ? "[cache hit] [was hot] [mir]"
                                 : "[cache hit] [mir]";

   jit_cache_key_t mkey;
   jit_cache_mir_key(state->cache, is_island, f->mir_digest, &mkey);

   // The optimised code is looked up first also for a cold function: an
   // earlier run may have found it hot
   const bool fast_compile = opt_get_int(OPT_FAST_COMPILE) != 0;
   const bool cold = f->cold_tier;
   f->cold_tier = 0;

   void *obj = NULL;
   size_t sz = 0;
   if (jit_cache_lookup(state->cache, &mkey, &obj, &sz)) {
      if (is_island && opt_get_int(OPT_JIT_REOPT_THRESHOLD) > 0) {
         jit_cache_mir_hdr_t mhdr;
         if (jit_cache_unpack_mir(obj, sz, &mhdr, NULL, NULL, NULL, NULL)
             && (mhdr.flags & JIT_MIR_F_ARM_REOPT)) {
            jit_cache_key_t rkey;
            jit_llvm_reopt_key(&mkey, &rkey);
            void *robj = NULL;
            size_t rsz = 0;
            if (jit_cache_lookup(state->cache, &rkey, &robj, &rsz)) {
               if (unpack_and_install_mir(state, f, robj, rsz, start_us,
                                          note, true)) {
                  free(obj);
                  return true;
               }
            }
         }
      }
      else if (!is_island && !cold && !fast_compile) {
         const int behav_opt = jit_llvm_behav_opt_level();
         if (behav_opt > 0) {
            jit_cache_mir_hdr_t mhdr;
            if (jit_cache_unpack_mir(obj, sz, &mhdr, NULL, NULL, NULL, NULL)
                && (mhdr.flags & JIT_MIR_F_BEHAV_REOPT)
                && mhdr.nirs >= JIT_BEHAV_MIN_IRS
                && mhdr.nirs <= JIT_BEHAV_MAX_IRS) {
               jit_cache_key_t bkey;
               jit_llvm_behav_key(&mkey, behav_opt, &bkey);
               void *bobj = NULL;
               size_t bsz = 0;
               if (jit_cache_lookup(state->cache, &bkey, &bobj, &bsz)) {
                  const char *bnote = jit_llvm_behav_hit_note(
                     f->was_hot, true, behav_opt);
                  if (unpack_and_install_mir(state, f, bobj, bsz, start_us,
                                             bnote, true)) {
                     free(obj);
                     return true;
                  }
               }
            }
         }
      }
      if (unpack_and_install_mir(state, f, obj, sz, start_us, note, false))
         return true;
   }
   else if (is_island && opt_get_int(OPT_JIT_REOPT_THRESHOLD) > 0) {
      jit_cache_key_t rkey;
      jit_llvm_reopt_key(&mkey, &rkey);

      void *robj = NULL;
      size_t rsz = 0;
      if (jit_cache_lookup(state->cache, &rkey, &robj, &rsz)
          && unpack_and_install_mir(state, f, robj, rsz, start_us,
                                    note, true))
         return true;
   }

   if (cold || fast_compile) {
      if (cold)
         f->cold_tier = 1;

      jit_cache_key_t ckey;
      jit_llvm_cold_key(&mkey, &ckey);

      void *cobj = NULL;
      size_t csz = 0;
      if (jit_cache_lookup(state->cache, &ckey, &cobj, &csz)
          && unpack_and_install_mir(state, f, cobj, csz, start_us,
                                    cold ? "[cache hit] [cold] [mir]"
                                         : "[cache hit] [fast] [mir]",
                                    false))
         return true;

      // Not a miss of the optimised code as far as a later hot lookup
      // with generated IR is concerned, but that goes by the same key
   }

   f->mir_cache_missed = 1;
   return false;
}

// Install a derived optimised object from the legacy IR code cache when
// an earlier run recompiled it
static bool jit_llvm_cached_derived(llvm_jit_state_t *state, jit_func_t *f,
                                    const jit_cache_key_t *dkey, void **relocs,
                                    unsigned nrelocs, uint64_t start_us,
                                    const char *note)
{
   void *obj = NULL;
   size_t size = 0;
   if (!jit_cache_lookup(state->cache, dkey, &obj, &size))
      return false;

   store_release(&f->reopt, 1);
   jit_llvm_install_cached(state, f, obj, size, relocs, nrelocs, start_us,
                           note, false, 0);
   return true;
}

// Install the optimised code of a huge island function from the code
// cache when an earlier run recompiled it
static bool jit_llvm_cached_reopt(llvm_jit_state_t *state, jit_func_t *f,
                                  const jit_cache_key_t *key, void **relocs,
                                  unsigned nrelocs, uint64_t start_us,
                                  const char *note)
{
   jit_cache_key_t rkey;
   jit_llvm_reopt_key(key, &rkey);
   return jit_llvm_cached_derived(state, f, &rkey, relocs, nrelocs, start_us,
                                  note);
}

// Install the function from the code cache if it is there, without compiling
static bool jit_llvm_cached(jit_t *j, jit_handle_t handle, void *context)
{
   llvm_jit_state_t *state = context;

   if (jit_is_shutdown(j) || !jit_cache_enabled(state->cache))
      return false;

   jit_func_t *f = jit_get_func(j, handle);

   const uint64_t start_us = get_timestamp_us();

   if (jit_llvm_cached_mir(state, f, start_us))
      return true;

   if (f->irbuf == NULL || f->cold_tier)
      return false;

   bool huge;
   const llvm_opt_level_t base_olevel = jit_llvm_base_olevel(f, &huge);

   jit_cache_key_t key;
   void **relocs = NULL;
   unsigned nrelocs = 0;
   jit_cache_prepare(state->cache, f, huge, (uint8_t)base_olevel, &key,
                     &relocs, &nrelocs, NULL);

   const char *note = f->was_hot ? "[cache hit] [was hot]" : "[cache hit]";

   const bool can_island = huge && jit_llvm_can_reopt(f);
   if (can_island
       && jit_llvm_cached_reopt(state, f, &key, relocs, nrelocs, start_us,
                                note))
      return load_acquire(&f->entry) != jit_interp;

   const int behav_opt = jit_llvm_behav_opt_level();
   bool can_behav = false;
   if (!can_island && behav_opt > 0 && !jit_is_island_func(f)
       && !f->is_svcore && !f->cold_tier && !f->c_entry && !f->ir_released
       && f->nirs >= JIT_BEHAV_MIN_IRS && f->nirs <= JIT_BEHAV_MAX_IRS) {
      can_behav = jit_llvm_is_behav_eligible(f, jit_longest_block(f));
   }

   if (can_behav) {
      jit_cache_key_t bkey;
      jit_llvm_behav_key(&key, behav_opt, &bkey);
      const char *bnote = jit_llvm_behav_hit_note(
         f->was_hot, false, behav_opt);
      if (jit_llvm_cached_derived(state, f, &bkey, relocs, nrelocs, start_us,
                                  bnote))
         return load_acquire(&f->entry) != jit_interp;
   }

   void *obj = NULL;
   size_t size = 0;
   if (!jit_cache_lookup(state->cache, &key, &obj, &size)) {
      free(relocs);
      return false;
   }

   const bool arm_reopt = can_island || can_behav;
   const unsigned reopt_threshold = can_behav
      ? (unsigned)opt_get_int(OPT_JIT_BEHAV_REOPT)
      : (unsigned)opt_get_int(OPT_JIT_REOPT_THRESHOLD);
   jit_llvm_install_cached(state, f, obj, size, relocs, nrelocs, start_us,
                           note, arm_reopt, reopt_threshold);
   return load_acquire(&f->entry) != jit_interp;
}

static bool jit_llvm_cached_exists(jit_t *j, jit_handle_t handle,
                                   void *context)
{
   llvm_jit_state_t *state = context;
   if (ENABLE_DWARF || jit_is_shutdown(j) || !jit_cache_enabled(state->cache))
      return false;

   jit_func_t *f = jit_get_func(j, handle);
   if (!jit_func_mir_hash(f))
      return false;

   const bool is_island = jit_is_island_func(f);
   jit_cache_key_t mkey;
   jit_cache_mir_key(state->cache, is_island, f->mir_digest, &mkey);
   if (jit_cache_exists(state->cache, &mkey))
      return true;

   if (is_island) {
      jit_cache_key_t rkey;
      jit_llvm_reopt_key(&mkey, &rkey);
      if (jit_cache_exists(state->cache, &rkey))
         return true;
   }

   return false;
}

static bool jit_llvm_was_hot(jit_t *j, jit_handle_t handle, void *context)
{
   llvm_jit_state_t *state = context;
   return jit_cache_was_hot(state->cache, jit_get_func(j, handle));
}

static void jit_llvm_mark_hot(jit_t *j, jit_handle_t handle, void *context)
{
   llvm_jit_state_t *state = context;
   jit_cache_mark_hot(state->cache, jit_get_func(j, handle));
}

static void jit_llvm_cgen(jit_t *j, jit_handle_t handle, void *context)
{
   if (jit_is_shutdown(j))
      return;

   llvm_jit_state_t *state = context;

   jit_func_t *f = jit_get_func(j, handle);

#ifdef DEBUG
   const char *only = getenv("NVC_JIT_ONLY");
   if (only != NULL && !icmp(f->name, only))
      return;
#endif

   const uint64_t start_us = get_timestamp_us();

   bool huge;
   const llvm_opt_level_t base_olevel = jit_llvm_base_olevel(f, &huge);
   const bool is_island = jit_is_island_func(f);

   const bool fast_compile = opt_get_int(OPT_FAST_COMPILE) != 0;
   const bool cache_on = jit_cache_enabled(state->cache);
   if (cache_on && !ENABLE_DWARF && f->mir_hash_state == 0)
      (void)jit_func_mir_hash(f);

   if (jit_is_shutdown(j))
      return;

   // Recompiling a hot huge island or behavioral function with optimisation
   const int behav_opt = jit_llvm_behav_opt_level();
   const int behav_thresh = opt_get_int(OPT_JIT_BEHAV_REOPT);
   const bool need_longest = (huge && is_island)
      || ((!is_island && !f->is_svcore && !f->cold_tier && !f->c_entry
           && !f->ir_released && f->nirs >= JIT_BEHAV_MIN_IRS
           && f->nirs <= JIT_BEHAV_MAX_IRS)
          && (cache_on || behav_opt > 0));
   const unsigned longest_block = need_longest ? jit_longest_block(f) : 0;
   const bool behav_eligible = jit_llvm_is_behav_eligible(f, longest_block);
   const bool can_behav_reopt = behav_opt > 0 && behav_thresh > 0
      && behav_eligible;
   const bool can_island_mir_reopt = huge && is_island
      && longest_block <= JIT_REOPT_MAX_BLOCK;
   const bool can_island_reopt = can_island_mir_reopt
      && opt_get_int(OPT_JIT_REOPT_THRESHOLD) > 0;
   const bool reoptable = can_island_reopt || can_behav_reopt;
   const bool reopt = reoptable && relaxed_load(&f->reopt);
   const unsigned reopt_threshold = can_behav_reopt
      ? (unsigned)behav_thresh
      : (unsigned)opt_get_int(OPT_JIT_REOPT_THRESHOLD);

   jit_cache_key_t key;
   void **relocs = NULL;
   unsigned nrelocs = 0;
   uint32_t *slot_map = NULL;
   unsigned nslots = 0;
   bool uses_cpool = false;
   void *sym_relocs = NULL;
   size_t sym_bytes = 0;
   bool sym_ok = false;
   bool use_mir = false;
   bool claimed = false;
   bool cold = false;
   if (cache_on) {
      const bool want_sym = !ENABLE_DWARF && (f->mir_hash_state == 1);
      jit_cache_prepare_slots_sym(state->cache, f, huge, (uint8_t)base_olevel,
                                  &key, &relocs, &nrelocs, &slot_map, &nslots,
                                  &uses_cpool, &sym_relocs, &sym_bytes,
                                  want_sym ? &sym_ok : NULL);

      use_mir = want_sym && sym_ok;
      if (use_mir)
         jit_cache_mir_key(state->cache, is_island, f->mir_digest, &key);

      // Cold and --fast-compile code must never share the -O2 MIR key
      cold = f->cold_tier && !huge && use_mir;
      if (cold || (fast_compile && use_mir)) {
         jit_cache_key_t ckey;
         jit_llvm_cold_key(&key, &ckey);
         key = ckey;
      }
      if (!cold)
         f->cold_tier = 0;

      if (jit_is_shutdown(f->jit)) {
         free(sym_relocs);
         free(relocs);
         free(slot_map);
         return;
      }

      if (reopt) {
         jit_cache_key_t rkey;
         if (can_behav_reopt)
            jit_llvm_behav_key(&key, behav_opt, &rkey);
         else
            jit_llvm_reopt_key(&key, &rkey);
         key = rkey;
      }
      else if (reoptable) {
         if (can_behav_reopt) {
            jit_cache_key_t bkey;
            jit_llvm_behav_key(&key, behav_opt, &bkey);
            const char *bnote = jit_llvm_behav_hit_note(
               f->was_hot, use_mir, behav_opt);
            if (use_mir) {
               void *bobj = NULL;
               size_t bsz = 0;
               jit_cache_mir_hdr_t bhdr;
               const void *belf = NULL;
               if (jit_cache_lookup(state->cache, &bkey, &bobj, &bsz)) {
                  if (jit_cache_unpack_mir(bobj, bsz, &bhdr, NULL, NULL, NULL,
                                           &belf)) {
                     store_release(&f->reopt, 1);
                     jit_llvm_install_obj(state, f, belf, bhdr.elf_size, relocs,
                                          nrelocs, start_us, bnote, false, 0);
                     free(bobj);
                     free(sym_relocs);
                     free(slot_map);
                     return;
                  }
                  free(bobj);
               }
            }
            else if (jit_llvm_cached_derived(state, f, &bkey, relocs, nrelocs,
                                             start_us, bnote)) {
               free(sym_relocs);
               free(slot_map);
               return;
            }
         }
         else if (use_mir) {
            jit_cache_key_t rkey;
            jit_llvm_reopt_key(&key, &rkey);
            void *robj = NULL;
            size_t rsz = 0;
            jit_cache_mir_hdr_t rhdr;
            const void *relf = NULL;
            if (jit_cache_lookup(state->cache, &rkey, &robj, &rsz)) {
               if (jit_cache_unpack_mir(robj, rsz, &rhdr, NULL, NULL, NULL,
                                        &relf)) {
                  store_release(&f->reopt, 1);
                  jit_llvm_install_obj(state, f, relf, rhdr.elf_size, relocs,
                                       nrelocs, start_us, "[cache hit] [mir]",
                                       false, 0);
                  free(robj);
                  free(sym_relocs);
                  free(slot_map);
                  return;
               }
               free(robj);
            }
         }
         else if (jit_llvm_cached_reopt(state, f, &key, relocs, nrelocs,
                                        start_us, "[cache hit]")) {
            free(sym_relocs);
            free(slot_map);
            return;
         }
      }

      void *cached_obj = NULL;
      size_t cached_sz = 0;
      if (jit_cache_lookup_or_claim(state->cache, &key, f->jit, &cached_obj,
                                    &cached_sz, &claimed)) {
         const bool arm = (reoptable && !reopt) || cold;
         const char *hit_note;
         if (reopt && can_behav_reopt)
            hit_note = jit_llvm_behav_hit_note(f->was_hot, use_mir, behav_opt);
         else
            hit_note = use_mir ? "[cache hit] [mir]" : "[cache hit]";

         if (use_mir) {
            jit_cache_mir_hdr_t chdr;
            const void *celf = NULL;
            if (jit_cache_unpack_mir(cached_obj, cached_sz, &chdr, NULL, NULL,
                                     NULL, &celf)) {
               jit_llvm_install_obj(state, f, celf, chdr.elf_size, relocs,
                                    nrelocs, start_us, hit_note, arm,
                                    reopt_threshold);
               free(cached_obj);
               free(sym_relocs);
               free(slot_map);
               return;
            }
            free(cached_obj);
         }
         else {
            free(sym_relocs);
            free(slot_map);
            jit_llvm_install_cached(state, f, cached_obj, cached_sz, relocs,
                                    nrelocs, start_us, hit_note,
                                    reoptable && !reopt, reopt_threshold);
            return;
         }
      }

      if (jit_is_shutdown(f->jit)) {
         if (claimed)
            jit_cache_release_claim(state->cache, &key);
         free(sym_relocs);
         free(relocs);
         free(slot_map);
         return;
      }
   }

   // Without the cache nobody would find cold code again
   if (!cache_on)
      f->cold_tier = 0;

   const bool unopt = (huge && !reopt) || cold || fast_compile;
   LLVMTargetMachineRef tm = llvm_target_machine(
      state, LLVMRelocStatic, JIT_CODE_MODEL,
      unopt ? LLVMCodeGenLevelNone : LLVMCodeGenLevelDefault);

   llvm_obj_t obj = {
      .context = LLVMContextCreate(),
      .target  = tm,
   };

   obj.module   = LLVMModuleCreateWithNameInContext("__nvc_module", obj.context);
   obj.builder  = LLVMCreateBuilderInContext(obj.context);
   obj.data_ref = LLVMCreateTargetDataLayout(tm);

#if ENABLE_DWARF
   obj.debuginfo = LLVMCreateDIBuilderDisallowUnresolved(obj.module);
#endif

   llvm_register_types(&obj);

   LLVMValueRef *reloc_syms = (cache_on && USE_ELF_RELOCS && nrelocs > 0)
      ? xcalloc_array(nrelocs, sizeof(LLVMValueRef)) : NULL;

   cgen_func_t func = {
      .name           = "__nvc_entry",
      .source         = f,
      .slot_map       = slot_map,
      .reloc_syms     = reloc_syms,
      .nrelocs        = nrelocs,
      .nslots         = nslots,
      .uses_cpool     = uses_cpool,
      .use_relocs     = cache_on,
      .use_elf_relocs = cache_on && USE_ELF_RELOCS,
   };

   cgen_function(&obj, &func);
   free(slot_map);
   free(reloc_syms);
   func.slot_map = NULL;
   func.reloc_syms = NULL;

   if (obj.fns[LLVM_TLAB_ALLOC] != NULL)
      cgen_tlab_alloc_body(&obj);

#ifdef LLVM_HAS_OPAQUE_POINTERS
   if (obj.fns[LLVM_SVSIM_MARK_FAST] != NULL)
      cgen_svsim_mark_fast_body(&obj);
#endif

   for (jit_size_t sz = JIT_SZ_8; sz <= JIT_SZ_64; sz++) {
      if (obj.fns[LLVM_EXP_OVERFLOW_S8 + sz] != NULL)
         cgen_exp_overflow_body(&obj, LLVM_EXP_OVERFLOW_S8 + sz, sz,
                                LLVM_MUL_OVERFLOW_S8);
      if (obj.fns[LLVM_EXP_OVERFLOW_U8 + sz] != NULL)
         cgen_exp_overflow_body(&obj, LLVM_EXP_OVERFLOW_U8 + sz, sz,
                                LLVM_MUL_OVERFLOW_U8);
      if (obj.fns[LLVM_MEMSET_U8 + sz] != NULL)
         cgen_memset_body(&obj, LLVM_MEMSET_U8 + sz, sz,
                          LLVM_MUL_OVERFLOW_U8);
   }

   DWARF_ONLY(LLVMDIBuilderFinalize(obj.debuginfo));

   if (jit_is_shutdown(f->jit)) {
      free(sym_relocs);
      free(relocs);
      goto skip_emit;
   }

   llvm_dump_module(obj.module, f->name, "initial");
   llvm_verify_module(obj.module);
   const bool tier2_vec = !unopt && !fast_compile && jit_is_tier2_mega_func(f);
   const llvm_opt_level_t olevel = (unopt || fast_compile) ? LLVM_O0
      : (reopt && can_behav_reopt) ? (behav_opt >= 2 ? LLVM_O2 : LLVM_O1)
      : (is_island ? LLVM_O2 : (obj.opt_hint > 0 ? LLVM_O1 : LLVM_O0));
   const bool behav_unroll = !unopt && !fast_compile && reopt && can_behav_reopt
      && olevel >= LLVM_O2;
   llvm_optimise(obj.module, obj.target, olevel, tier2_vec, behav_unroll);
   llvm_dump_module(obj.module, f->name, "final");

   if (jit_is_shutdown(f->jit)) {
      free(sym_relocs);
      free(relocs);
      goto skip_emit;
   }

   LLVMMemoryBufferRef buf;
   char *error;
   if (LLVMTargetMachineEmitToMemoryBuffer(tm, obj.module, LLVMObjectFile,
                                           &error, &buf))
     fatal("failed to generate native code: %s", error);

   if (jit_is_shutdown(f->jit)) {
      free(sym_relocs);
      free(relocs);
      goto skip_load;
   }

   const void *objdata = LLVMGetBufferStart(buf);
   const size_t objsz = LLVMGetBufferSize(buf);

   if (cache_on && !jit_is_shutdown(f->jit)) {
      if (use_mir) {
         uint32_t mir_flags = 0;
         if (can_island_mir_reopt && !reopt && !fast_compile)
            mir_flags |= JIT_MIR_F_ARM_REOPT;
         if (behav_eligible && !reopt && !cold && !fast_compile)
            mir_flags |= JIT_MIR_F_BEHAV_REOPT;

         size_t packed_sz = 0;
         void *packed = jit_cache_pack_mir(f, mir_flags,
                                           sym_relocs, sym_bytes, nrelocs,
                                           objdata, objsz, &packed_sz);
         if (!jit_is_shutdown(f->jit))
            jit_cache_store(state->cache, &key, packed, packed_sz, f->jit);
         free(packed);
      }
      else
         jit_cache_store(state->cache, &key, objdata, objsz, f->jit);
   }
   free(sym_relocs);
   sym_relocs = NULL;

   if (claimed) {
      jit_cache_release_claim(state->cache, &key);
      claimed = false;
   }

   if (jit_is_shutdown(f->jit)) {
      free(relocs);
      goto skip_load;
   }

   size_t hint = objsz + MAX(8192, objsz / 4);
   const void *entry_addr = NULL;
   size_t size = 0;
   bool relocs_set = false;
   bool installed = false;

   for (unsigned tries = 0; tries < 4; tries++, hint *= 2) {
      code_blob_t *blob = code_blob_new(state->code, f->name, hint);
      if (blob == NULL)
         break;

      if (!relocs_set) {
         jit_llvm_set_relocs(f, relocs, nrelocs);
         relocs_set = true;
      }
      blob->func = f;

      const uint8_t *base = blob->wptr;
      entry_addr = blob->wptr;

      code_load_object(blob, objdata, objsz);
      if (blob->overflow) {
         jit_entry_fn_t discarded = NULL;
         code_blob_finalise(blob, &discarded);
         continue;
      }

      if (USE_ELF_RELOCS) {
         // Resolved into the code while loading it
         free(f->relocs);
         f->relocs  = NULL;
         f->nrelocs = 0;
      }

      size = blob->wptr - base;
      if ((reoptable && !reopt) || cold) {
         code_blob_finalise(blob, &(f->reopt_entry));
         jit_llvm_arm_reopt(f, reopt_threshold);
      }
      else
         code_blob_finalise(blob, &(f->entry));

      installed = true;
      break;
   }

   if (!relocs_set)
      free(relocs);

   if (installed && opt_get_int(OPT_JIT_LOG)) {
      const uint64_t end_us = get_timestamp_us();
      const char *tier_tag = "";
      if (unopt)
         tier_tag = cold ? " O0 cold" : reoptable ? " O0" : " O0 only";
      else if (reopt && can_behav_reopt)
         tier_tag = (olevel == LLVM_O2) ? " behav O2" : " behav O1";
      debugf("%s at %p [%zu bytes in %"PRIi64" us] [%u irs%s]%s",
             f->name ? istr(f->name) : "(anon)",
             entry_addr, size, end_us - start_us, f->nirs,
             tier_tag,
             cache_on ? " [cache miss]" : "");
   }

 skip_load:
   LLVMDisposeMemoryBuffer(buf);

 skip_emit:
   if (claimed)
      jit_cache_release_claim(state->cache, &key);
   LLVMDisposeTargetData(obj.data_ref);
   LLVMDisposeTargetMachine(tm);
   LLVMDisposeBuilder(obj.builder);
   DWARF_ONLY(LLVMDisposeDIBuilder(obj.debuginfo));
   LLVMContextDispose(obj.context);
}

static void jit_llvm_cleanup(void *context)
{
   llvm_jit_state_t *state = context;
   code_cache_free(state->code);
   jit_cache_free(state->cache);
   free(state->host_cpu);
   free(state->host_features);
   free(state);
}

static const jit_plugin_t jit_llvm = {
   .init     = jit_llvm_init,
   .cgen     = jit_llvm_cgen,
   .cleanup  = jit_llvm_cleanup,
   .cached        = jit_llvm_cached,
   .cached_exists = jit_llvm_cached_exists,
   .was_hot       = jit_llvm_was_hot,
   .mark_hot = jit_llvm_mark_hot,
};

void jit_register_llvm_plugin(jit_t *j)
{
   const int threshold = opt_get_int(OPT_JIT_THRESHOLD);
   if (threshold > 0)
      jit_add_tier(j, threshold, &jit_llvm);
   else if (threshold < 0)
      warnf("invalid NVC_JIT_THRESOLD setting %d", threshold);
}

code_cache_t *jit_get_code_cache(jit_t *j)
{
   llvm_jit_state_t *st = jit_find_tier_context(j, jit_llvm_cgen);
   return st != NULL ? st->code : NULL;
}

jit_cache_t *jit_get_jit_cache(jit_t *j)
{
   llvm_jit_state_t *st = jit_find_tier_context(j, jit_llvm_cgen);
   return st != NULL ? st->cache : NULL;
}

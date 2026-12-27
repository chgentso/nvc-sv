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

#ifndef _JIT_CODE_H
#define _JIT_CODE_H

// Minimal public interface to the JIT executable code cache for standalone
// backends (such as svcore/core-emit-llvm.c) with no mir-unit.h dependency.

#include "ident.h"

#include <stddef.h>
#include <stdint.h>

typedef struct _code_cache code_cache_t;
typedef struct _code_span code_span_t;
typedef struct _patch_list patch_list_t;
typedef struct _jit_func jit_func_t;
typedef struct _jit_cache jit_cache_t;
typedef struct _jit jit_t;

typedef struct _code_blob_hdr code_blob_t;

code_cache_t *code_cache_new(void);
void code_cache_free(code_cache_t *code);

code_blob_t *code_blob_new(code_cache_t *code, ident_t name, size_t hint);
void code_load_object(code_blob_t *blob, const void *data, size_t size);
void code_blob_finalise_raw(code_blob_t *blob, void **entry);

#ifdef ENABLE_LLVM
void jit_llvm_native_setup(void);
code_cache_t *jit_get_code_cache(jit_t *j);
jit_cache_t *jit_get_jit_cache(jit_t *j);
#else
static inline void jit_llvm_native_setup(void) {}
static inline code_cache_t *jit_get_code_cache(jit_t *j)
{
   (void)j;
   return NULL;
}
static inline jit_cache_t *jit_get_jit_cache(jit_t *j)
{
   (void)j;
   return NULL;
}
#endif

#endif  // _JIT_CODE_H

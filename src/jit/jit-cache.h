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

#ifndef _JIT_CACHE_H
#define _JIT_CACHE_H

#include "prim.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NVC_JIT_CACHE_ABI 7

#define JIT_CACHE_MIR_MAGIC UINT32_C(0x4e564335)   // "NVC5"

typedef enum {
   SYM_RELOC_CALL_NAME   = 1,
   SYM_RELOC_PRIV_NAME   = 2,
   SYM_RELOC_SELF_PRIV   = 3,
   SYM_RELOC_HANDLE_NAME = 4,
   SYM_RELOC_SELF_HANDLE = 5,
   SYM_RELOC_STMT_SITE   = 6,
   SYM_RELOC_MIR_LOCUS   = 7,
} sym_reloc_kind_t;

enum {
   JIT_MIR_F_ARM_REOPT      = (1u << 0),
   JIT_MIR_F_SIGNAL_ONLY    = (1u << 1),
   JIT_MIR_F_HAS_MIR_RELOCS = (1u << 2),
   JIT_MIR_F_HAS_LOCI       = (1u << 3),
   JIT_MIR_F_BEHAV_REOPT    = (1u << 4),
};

typedef struct {
   uint32_t magic;
   uint32_t flags;
   uint32_t nirs;
   uint32_t cpool_size;
   uint32_t nrelocs;
   uint32_t spec_len;
   uint32_t reloc_bytes;
   uint32_t elf_size;
} jit_cache_mir_hdr_t;

STATIC_ASSERT(sizeof(jit_cache_mir_hdr_t) == 32);

typedef struct _jit jit_t;
typedef struct _jit_cache jit_cache_t;
typedef struct _jit_func jit_func_t;

typedef struct {
   uint8_t bytes[32];
} jit_cache_key_t;

typedef struct {
   uint32_t code_model;
   uint32_t reloc_mode;
   uint8_t  preserve_fp;
   uint8_t  debug_build;
   uint8_t  enable_dwarf;
   uint8_t  opaque_ptrs;
   uint8_t  elf_relocs;
   uint8_t  host_cpu;
   uint32_t inline_limit;
} jit_cache_cfg_t;

jit_cache_t *jit_cache_new(const char *triple, const char *cpu,
                           const char *features, const char *build_fp,
                           const jit_cache_cfg_t *cfg);
void jit_cache_free(jit_cache_t *cache);

bool jit_cache_enabled(jit_cache_t *cache);
const char *jit_cache_dir(jit_cache_t *cache);

void jit_cache_prepare(jit_cache_t *cache, jit_func_t *f, bool huge,
                       uint8_t opt_level, jit_cache_key_t *key_out,
                       void ***relocs_out, unsigned *nrelocs_out,
                       bool *uses_cpool_out);

void jit_cache_prepare_slots(jit_cache_t *cache, jit_func_t *f, bool huge,
                             uint8_t opt_level, jit_cache_key_t *key_out,
                             void ***relocs_out, unsigned *nrelocs_out,
                             uint32_t **slot_map_out, unsigned *nslots_out,
                             bool *uses_cpool_out);

void jit_cache_prepare_slots_sym(jit_cache_t *cache, jit_func_t *f, bool huge,
                                 uint8_t opt_level, jit_cache_key_t *key_out,
                                 void ***relocs_out, unsigned *nrelocs_out,
                                 uint32_t **slot_map_out, unsigned *nslots_out,
                                 bool *uses_cpool_out, void **sym_relocs_out,
                                 size_t *sym_bytes_out, bool *sym_ok_out);

void jit_cache_mir_key(jit_cache_t *cache, bool is_island,
                       const uint8_t mir_digest[32], jit_cache_key_t *key_out);

void jit_cache_target_info(const jit_cache_t *cache, const char **triple_out,
                           const char **cpu_out, const char **features_out);

void jit_cache_svcore_key(jit_cache_t *cache, uint32_t abi_ver,
                          uint32_t code_model, uint32_t reloc_mode,
                          uint8_t preserve_fp, const char *pipeline,
                          uint8_t spec_byte, uint8_t kind,
                          const uint8_t digest[32], jit_cache_key_t *key_out);

void jit_cache_svcore_sb_key(jit_cache_t *cache, uint32_t abi_ver,
                             uint32_t code_model, uint32_t reloc_mode,
                             uint8_t preserve_fp, const char *pipeline,
                             const uint8_t desc_digest[32],
                             jit_cache_key_t *key_out);

void *jit_cache_pack_mir(const jit_func_t *f, uint32_t extra_flags,
                         const void *sym_relocs, size_t sym_bytes,
                         unsigned nrelocs, const void *elf, size_t elf_size,
                         size_t *out_size);

bool jit_cache_unpack_mir(const void *buf, size_t len,
                          jit_cache_mir_hdr_t *hdr_out,
                          const uint8_t **spec_out, const uint8_t **cpool_out,
                          const uint8_t **sym_relocs_out, const void **elf_out);

void jit_cache_derive_key(const jit_cache_key_t *base, const char *tag,
                          jit_cache_key_t *key_out);

bool jit_cache_lookup(jit_cache_t *cache, const jit_cache_key_t *key,
                      void **data_out, size_t *size_out);
bool jit_cache_exists(jit_cache_t *cache, const jit_cache_key_t *key);

bool jit_cache_lookup_or_claim(jit_cache_t *cache, const jit_cache_key_t *key,
                               jit_t *jit, void **data_out, size_t *size_out,
                               bool *claimed_out);

void jit_cache_release_claim(jit_cache_t *cache, const jit_cache_key_t *key);

void jit_cache_store(jit_cache_t *cache, const jit_cache_key_t *key,
                     const void *data, size_t size, jit_t *jit);

void jit_cache_clear(void);

bool jit_cache_was_hot(jit_cache_t *cache, const jit_func_t *f);
void jit_cache_mark_hot(jit_cache_t *cache, const jit_func_t *f);
bool jit_cache_was_hot_hash(jit_cache_t *cache, uint64_t h);
void jit_cache_mark_hot_hash(jit_cache_t *cache, uint64_t h);
void jit_cache_save_hints(jit_cache_t *cache);

void jit_cache_hex(const jit_cache_key_t *key, char out[65]);
void jit_cache_sha256(const void *data, size_t len, uint8_t out[32]);

const char *jit_cache_binary_id(void);
char *jit_cache_file_id(const char *path);

#endif  // _JIT_CACHE_H

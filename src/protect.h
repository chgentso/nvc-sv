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

#ifndef _PROTECT_H
#define _PROTECT_H

#include "diag.h"
#include "prim.h"

#include <stddef.h>
#include <stdint.h>

// IEEE 1735 v1 & v2 protected envelope support.  Decryption needs a build with
// mbedTLS 3.x (configure --with-mbedtls); without it the functions below
// still exist so callers can report a clean "sorry" diagnostic.

typedef enum {
   PROT_R_DECRYPT         = (1u << 0),  // Allowed to decrypt for simulation
   PROT_R_ERROR_DELEGATED = (1u << 1),  // error_handling = "delegated"
   PROT_R_VIS_WAVES       = (1u << 2),  // Internal signals visible in waves
   PROT_R_VIS_VPI         = (1u << 3),  // VPI / VHPI / UVM-HDL access
   PROT_R_VIS_DEBUG       = (1u << 4),  // DAP / breakpoints / stack / locals
   PROT_R_VIS_COVER       = (1u << 5),  // Coverage collection
   PROT_R_CHILD_VISIBLE   = (1u << 6),  // Child scopes not forced black-box
} protect_rights_flags_t;

typedef enum {
   PROT_VIS_WAVES,
   PROT_VIS_VPI,
   PROT_VIS_DEBUG,
   PROT_VIS_COVER,
} protect_vis_t;

typedef enum {
   PROTECT_OK = 0,
   PROTECT_ERR_NO_CRYPTO,      // Built without mbedTLS
   PROTECT_ERR_UNSUPPORTED,    // Unsupported cipher / digest / encoding / license
   PROTECT_ERR_SYNTAX,         // Malformed envelope
   PROTECT_ERR_NO_KEY,         // No key matched any key_block
   PROTECT_ERR_DECRYPT,        // Generic decryption / padding failure
   PROTECT_ERR_DIGEST,         // Digest mismatch
   PROTECT_ERR_RIGHTS_DENIED,  // control decryption = false for simulation
} protect_status_t;

typedef struct {
   char *object;
   char *access;   // e.g. "read", "write", "readwrite", "all"
} protect_viewport_t;

typedef struct {
   uint32_t            flags;       // Bitmask of protect_rights_flags_t
   bool                has_rights;  // Explicit rights/common/tool block seen
   protect_viewport_t *viewports;
   unsigned            nviewports;
} protect_rights_t;

typedef struct {
   char             *plaintext;
   size_t            plaintext_len;
   protect_rights_t  rights;
   protect_status_t  status;
   char             *error;         // Human-readable error when status != OK
} protect_result_t;

// True when this build can decrypt IEEE 1735 envelopes
bool protect_available(void);

// Crypto library version for diagnostics, or NULL when not available
const char *protect_version_str(void);

// Register a key file or key directory to search for decryption keys
void protect_add_key_path(const char *path);

// Load key paths from NVC_PROTECT_KEYS environment variable (idempotent)
void protect_load_env(void);

// Number of registered key paths and the path at index N
unsigned protect_key_path_count(void);
const char *protect_key_path(unsigned n);

// Decrypt an IEEE 1735 v1/v2 envelope captured from VHDL (`protect ...) or
// Verilog/SystemVerilog (`pragma protect ... / `protect ...).
// Returns PROTECT_OK on success with out->plaintext NUL-terminated.
// On failure, returns non-OK and sets out->error (caller frees via
// protect_free_result).  Also emits diagnostics at env_loc when emit_diag is
// true.
protect_status_t protect_decrypt_envelope(const char *env_text, size_t len,
                                          bool is_vhdl, loc_t env_loc,
                                          bool emit_diag,
                                          protect_result_t *out);

// Check whether a member inside a protected scope is visible for channel VIS.
// Ports should be checked by the caller before calling this helper.
bool protect_rights_allows(const protect_rights_t *rights, protect_vis_t vis,
                           const char *member);

// Deep-copy / free rights structure
void protect_rights_copy(protect_rights_t *dst, const protect_rights_t *src);
void protect_rights_free(protect_rights_t *rights);

// Zeroize plaintext and free all resources in a protect_result_t
void protect_free_result(protect_result_t *res);

// Wipe a buffer containing decrypted plaintext or key material
void protect_wipe(void *buf, size_t len);

// Forget all key paths and wipe any key material held in memory
void protect_cleanup(void);

// Parse a plain-text IEEE 1735 rights block (exposed for unit testing)
protect_status_t protect_eval_rights(const char *text, size_t len,
                                     protect_rights_t *rights, char **err_out);

// Encoding helpers (exposed for unit testing)
unsigned char *protect_decode_data(const char *enctype, const char *src,
                                   size_t src_len, size_t expected_bytes,
                                   size_t *out_len, char **err_out);

// Interned rights table (1-based ID; 0 = unprotected)
uint32_t protect_intern_rights(const protect_rights_t *rights);
const protect_rights_t *protect_get_rights(uint32_t id);

// Active parser protection stack (0 = unprotected)
void protect_push_active(uint32_t rights_id);
void protect_pop_active(void);
uint32_t protect_active_rights(void);

#endif  // _PROTECT_H

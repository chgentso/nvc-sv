//
//  Copyright (C) 2011-2025  Nick Gasson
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

#ifndef _LIB_H
#define _LIB_H

#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>

#include "fbuf.h"
#include "prim.h"

typedef struct {
   char    *cover_file;
   bool     no_collapse;
   bool     debug_stmts;   // Elaborated with --debug-stmts
   bool     black_boxes;   // Contains black boxes for missing units
   uint8_t  rtl_islands;   // Elaborated with --rtl-islands=...
   uint8_t  two_state;     // Elaborated with --2state=...
   bool     island_spec;   // Elaborated with NVC_ISLAND_SPEC=1
   bool     two_state_time0;   // Elaborated with --2state-time0
   bool     sv_auto;       // Elaborated with --sv-engine=auto
   bool     sv_auto_kept;  // ... and its choice is kept in the design
   bool     no_specify;    // Elaborated with --no-specify
   bool     no_timing_checks;   // Elaborated with --no-timing-checks
   uint8_t  delay_select;  // Elaborated with --delay=min (1) or max (2)
   bool     sv_core;       // Elaborated with --sv-engine=core
   uint8_t  vhdl_engine;   // vhdl_engine_mode_t used at elaboration
} unit_meta_t;

lib_t lib_find(ident_t name);
lib_t lib_require(ident_t name) RETURNS_NONNULL;
lib_t lib_new(const char *spec);
lib_t lib_tmp(const char *name);

// Support for scanning files without any libraries present: unknown
// libraries are empty placeholders and requested units are recorded
void lib_set_scan_mode(bool on);
bool lib_scan_active(void);
lib_t lib_new_memory(const char *spec);
void lib_scan_note(ident_t qual);
const ident_t *lib_scan_refs(unsigned *count);
void lib_scan_clear(void);
void lib_supersede_file(const char *file);
void lib_free(lib_t lib);
FILE *lib_fopen(lib_t lib, const char *name, const char *mode);
fbuf_t *lib_fbuf_open(lib_t lib, const char *name,
                      fbuf_mode_t mode, fbuf_cs_t csum);
const char *lib_path(lib_t lib);
void lib_realpath(lib_t lib, const char *name, char *buf, size_t buflen);
bool lib_mir_path(lib_t lib, ident_t elab_ident, text_buf_t *tb);

// The lowerings kept for runs with other options than the elaboration are
// files named after the persisted MIR file with this suffix and a hash
#define MIR_VARIANT_SUFFIX ".v"

// Remove the oldest of them until at most KEEP are left
void lib_remove_mir_variants(const char *mir_path, unsigned keep);
void lib_destroy(lib_t lib);
ident_t lib_name(lib_t lib);
void lib_save(lib_t lib);
void lib_add_search_path(const char *path);
void lib_add_map(const char *name, const char *path);
void lib_print_search_paths(text_buf_t *tb);
void lib_search_paths_to_diag(diag_t *d);

typedef bool (*lib_walk_fn_t)(lib_t, void *);
void lib_for_all(lib_walk_fn_t fn, void *ctx);

lib_t lib_work(void);
void lib_set_work(lib_t lib);

void lib_put(lib_t lib, tree_t unit);
void lib_put_error(lib_t lib, tree_t unit);
void lib_put_vlog(lib_t lib, vlog_node_t module);
void lib_put_meta(lib_t lib, tree_t unit, const unit_meta_t *meta);
object_t *lib_get_generic(lib_t lib, ident_t ident, const unit_meta_t **meta);
typedef bool (*lib_accept_fn_t)(object_t *obj);
object_t *lib_search_generic(ident_t unit, lib_accept_fn_t accept,
                             lib_t *where);
tree_t lib_get(lib_t lib, ident_t ident);
tree_t lib_get_allow_error(lib_t lib, ident_t ident, bool *error);
tree_t lib_get_qualified(ident_t qual);
timestamp_t lib_get_mtime(lib_t lib, ident_t ident);
object_t *lib_load_handler(ident_t qual);
bool lib_had_errors(lib_t lib, ident_t ident);
unsigned lib_index_size(lib_t lib);

typedef void (*lib_index_fn_t)(lib_t lib, ident_t ident, int kind, void *ctx);
void lib_walk_index(lib_t lib, lib_index_fn_t fn, void *context);

#endif // _LIB_H

//
//  Copyright (C) 2011-2023  Nick Gasson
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

#ifndef _PHASE_H
#define _PHASE_H

#include "prim.h"

#include <stdbool.h>
#include <stdio.h>

// Annotate types and perform other semantics checks on a tree.
// Returns false on error.
bool sem_check(tree_t t, nametab_t *tab);
void sem_defer_pack_body(tree_t t, nametab_t *tab);

// Rewrite to simpler forms folding locally static expressions
void simplify_local(tree_t top, jit_t *jit, unit_registry_t *ur,
                    mir_context_t *mc);

// Rewrite to simpler forms folding globally static expressions
void simplify_global(tree_t top, hash_t *generics, jit_t *jit,
                     unit_registry_t *ur, mir_context_t *mc);

// Perform static bounds checking
void bounds_check(tree_t top);
void bounds_check_case_stmt(tree_t t);

// Elaborate top level design units
tree_t elab(object_t **top, int ntop, jit_t *jit, unit_registry_t *ur,
            mir_context_t *mc, cover_data_t *cover, sdf_annot_t *sdf,
            rt_model_t *m);

// The number of black boxes made for missing units by the last elaboration
// with --black-box-missing
unsigned elab_black_boxes(void);

// Set the value of a top-level generic
void elab_set_generic(const char *name, const char *value);

// Reinitialise elaborated design
bool reheat_sv_auto(tree_t top, bool keep);
void reheat_lower_at_elab(tree_t top, unit_registry_t *ur, mir_context_t *mc,
                          cover_data_t *cover, rt_model_t *m);

// Lower the whole design for the options of this run so that the result
// can be kept for later runs with the same options
void reheat_lower_run_variant(tree_t top, unit_registry_t *ur,
                              mir_context_t *mc, cover_data_t *cover,
                              rt_model_t *m);
void reheat_set_skip_elab_lower(bool skip);
bool reheat_skip_elab_lower(void);
void reheat_mark_elab_deferred(bool deferred);
bool reheat_take_elab_deferred(void);
void reheat(tree_t top, unit_registry_t *ur, mir_context_t *mc,
            cover_data_t *cover, rt_model_t *m);

// Whether the last VHDL-top elaboration contains Verilog/genvar scopes
bool elab_vhdl_top_has_vlog(void);
bool elab_vhdl_top_uses_core(void);

// Dump out a VHDL representation of the given unit
void dump(tree_t top);

// Dump VHDL node with indentation no trailing newline
void vhdl_dump(tree_t t, int indent);

// Generate a makefile for the given units
void make(object_t **targets, int count, FILE *out);

// Read the next unit from the input file
tree_t parse(void);

#endif  // _PHASE_H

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

#ifndef _VHDL_CORE_LOWER_H
#define _VHDL_CORE_LOWER_H

#include "prim.h"
#include "cov/cov-api.h"
#include "ident.h"
#include "mir/mir-unit.h"
#include "svcore/core-ir.h"
#include "tree.h"

#include <stdbool.h>

#define VHDL_CORE_AUTO_MIN_PROCS 64u

bool vhdl_core_is_enabled(cover_data_t *cover);
bool vhdl_core_has_eligible_subtree(tree_t top);
void vhdl_core_build_regions(tree_t top, core_design_t **design_io);
void vhdl_core_build_regions_ex(tree_t top, core_design_t **design_io,
                                hset_t *absorbed_blocks);
bool vhdl_core_can_fuse_into_sv(tree_t b_vhdl);
bool vhdl_core_flatten_into_region(core_region_t *r, tree_t b_shim,
                                   tree_t b_vhdl,
                                   const int32_t *shim_port_nids,
                                   unsigned n_shim_ports,
                                   hset_t *absorbed_blocks);
ident_t vhdl_core_reg_helper_sym(ident_t root_name);
ident_t vhdl_core_find_helper_sym(ident_t root_name);
void vhdl_core_emit_reg_helper(core_region_t *r, mir_context_t *mc);
bool vhdl_core_block_is_cutout(tree_t block);
bool vhdl_core_block_is_dirty_cutout(tree_t block);
bool vhdl_core_proc_is_observer(tree_t proc);
void vhdl_core_reset_cache(void);

#endif  // _VHDL_CORE_LOWER_H

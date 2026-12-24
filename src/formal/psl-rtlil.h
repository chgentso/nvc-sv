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

#ifndef _FORMAL_PSL_RTLIL_H
#define _FORMAL_PSL_RTLIL_H

#include "prim.h"
#include "synth/expr-synth.h"
#include "synth/rtlil.h"

// Returns true if the architecture contains PSL directives.
bool formal_psl_present(tree_t arch);

// Emit PSL formal monitors for all directives in the architecture into M.
// Returns the number of directives emitted.
int formal_psl_emit(rtlil_mod_t *m, synth_ctx_t *ctx, tree_t arch);

#endif  // _FORMAL_PSL_RTLIL_H

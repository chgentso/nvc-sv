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

#ifndef _SVSIM_PLAN_H
#define _SVSIM_PLAN_H

#include "prim.h"
#include "access.h"

#include <stdio.h>

// Whole-design plan built once from the elaborated tree before the
// simulation starts.  Step 1: the visibility of every Verilog net and
// variable (see access.h), from what is known before time zero.  The
// tree is never changed.

typedef struct _svsim_plan svsim_plan_t;

svsim_plan_t *svsim_plan_build(tree_t top);
void svsim_plan_free(svsim_plan_t *p);

// The plan the run-time access checks use (NULL: everything visible)
void svsim_plan_set_current(svsim_plan_t *p);
svsim_plan_t *svsim_plan_current(void);

// Whether the design may call run-time HDL backdoor routines (uvm_hdl_*)
// during simulation and therefore needs the plan to stay alive after reset
bool svsim_plan_needs_runtime(const svsim_plan_t *p);

// Whether the design actually declares, imports, or calls a uvm_hdl_* DPI
// routine (distinguishes real UVM backdoors from plain SV testbench classes)
bool svsim_plan_has_uvm_hdl(const svsim_plan_t *p);

// Visibility of DECL (a Verilog net, variable or port declaration) in
// the instance BLOCK, with the reason; ACCESS_RW for an object the plan
// does not know
access_level_t svsim_plan_level(svsim_plan_t *p, tree_t block,
                                vlog_node_t decl, text_buf_t *why);

// Whether DECL in BLOCK has a planned procedural hierarchical assignment
// (OBS_HIER_WRITE), which will bind and write its storage from outside
bool svsim_plan_has_hier_write(svsim_plan_t *p, tree_t block,
                               vlog_node_t decl);

// External/tool visibility of DECL in BLOCK (uvm_hdl_*, --access /
// --access-file, $deposit, force/release, and optionally --wave / $dumpvars),
// excluding internal procedural / port / resolved-net observers.
access_level_t svsim_plan_ext_level(svsim_plan_t *p, tree_t block,
                                    vlog_node_t decl, bool include_wave);

// Whether a run-time tool may read (or with WRITE also write) DECL in
// BLOCK; if not MSG is set to the diagnostic text, which names NAME, or
// with NAME NULL the path of the signal in the plan
bool svsim_plan_check(tree_t block, vlog_node_t decl, const char *name,
                      bool write, char **msg);

// Visibility check of a Verilog signal that a run-time tool names by a
// path below the instance or generate scope BLOCK ('/', '.' or ':'
// between the names, the last one the signal), when no other model of the
// tool knows the signal (Tcl, VHPI): false with MSG if the plan hides it;
// MSG names the signal by its path in the plan
bool svsim_plan_check_path(tree_t block, const char *path, bool write,
                           char **msg);

// Whether every instance of BODY hides DECL by the observers known before
// the lowering, that is without the kernel processes of the body
bool svsim_plan_body_hidden(svsim_plan_t *p, vlog_node_t body,
                            vlog_node_t decl);

// Whether DECL may be written from outside the cones of BODY (a force or
// release by hierarchical name, a VPI put, an --access rw specification) in
// some instance; true for a NULL plan, full access or an unknown decl
bool svsim_plan_body_writable(svsim_plan_t *p, vlog_node_t body,
                              vlog_node_t decl);

// What svsim found when it lowered BODY: the nets of its cones
// (MODELLED) and those of them that kernel processes of the body read or
// write (KERNEL).  For those nets the kernel processes take the place of
// the procedural code the plan finds from the tree.
void svsim_plan_set_kernel(svsim_plan_t *p, vlog_node_t body,
                           vlog_node_t *modelled, unsigned nmodelled,
                           vlog_node_t *kernel, unsigned nkernel);

// Classification of a Verilog inout port across the elaborated hierarchy:
//   BIDIR       : multiple drivers or unknown (must keep full wire resolution)
//   READ_ONLY   : never driven inside the body (safe to treat as input)
//   SOLE_DRIVER : single plain continuous assign inside the body and no
//                 external drivers on any instance (safe to treat as output)
typedef enum {
   SVSIM_INOUT_BIDIR       = 0,
   SVSIM_INOUT_READ_ONLY   = 1,
   SVSIM_INOUT_SOLE_DRIVER = 2,
} svsim_inout_mode_t;

svsim_inout_mode_t svsim_plan_inout_mode(const svsim_plan_t *p,
                                         vlog_node_t body,
                                         vlog_node_t port_decl);

typedef struct {
   vlog_node_t  body;
   vlog_node_t *modelled;
   unsigned     nmodelled;
   vlog_node_t *kernel;
   unsigned     nkernel;
} svsim_plan_kernel_rec_t;

unsigned svsim_plan_export_kernels(svsim_plan_t *p,
                                   const svsim_plan_kernel_rec_t **recs);
void svsim_plan_replay_kernels(svsim_plan_t *p,
                               const svsim_plan_kernel_rec_t *recs,
                               unsigned nrecs);

// After the lowering: observers which depend on the levels of other
// signals (ports of child instances)
void svsim_plan_finalise(svsim_plan_t *p);

// --access-report: one line per signal with its level and the reason,
// then a summary
void svsim_plan_report(svsim_plan_t *p, FILE *f);

#endif  // _SVSIM_PLAN_H

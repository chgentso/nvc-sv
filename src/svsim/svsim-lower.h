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

#ifndef _SVSIM_LOWER_H
#define _SVSIM_LOWER_H

// Lowering side of --sv-engine=fast, called from vlog_lower_instance in
// place of the vlog_island_lower_* functions.  A body for which
// vlog_svsim_prepare returns NULL is lowered into RTL islands as before.

#include "prim.h"
#include "hash.h"
#include "mir/mir-node.h"
#include "mir/mir-unit.h"

// Why a design or a body is not run by svsim
typedef enum {
   SVSIM_FB_NONE,
   // Whole design (the engine is off for every body)
   SVSIM_FB_ENGINE_OFF,     // --sv-engine=fast not given
   SVSIM_FB_ISLANDS_MODE,   // --rtl-islands=off or module
   SVSIM_FB_DEBUG_STMTS,    // --debug-stmts
   SVSIM_FB_COVER,          // Statement or branch coverage
   SVSIM_FB_THREADS,        // Simulation threads > 1
   SVSIM_FB_RUN_OPTION,     // --no-island-fast
   // One body
   SVSIM_FB_MIXED,          // Mixed-language shim or VHDL-bound body
   SVSIM_FB_GEN_BODY,       // Generate scope body (shared lowering)
   SVSIM_FB_NOT_IMPLEMENTED,
   SVSIM_FB_INTERFACE,      // Interface body
   SVSIM_FB_NO_CONES,       // No process can be a cone
   SVSIM_FB_COMB_CYCLE,     // Combinational cycle inside the body
   SVSIM_FB_EXCLUDED,       // Body named in NVC_SVSIM_EXCLUDE
   SVSIM_FB_AUTO,           // --sv-engine=auto chose the islands
   SVSIM_FB_LAST = SVSIM_FB_AUTO
} svsim_fallback_t;

// Why one process of an svsim body is not a cone (it runs in the kernel)
typedef enum {
   SVSIM_EJ_NONE,
   SVSIM_EJ_ISLAND,         // Island analysis (reason in the plan)
   SVSIM_EJ_GENERATE,       // Generate statement another expansion of
                            // which runs in the kernel
   SVSIM_EJ_LOWERING,       // Not supported by the island storage lowering
   SVSIM_EJ_SHARED_WRITE,   // Writes a net another process drives
   SVSIM_EJ_FORCED,         // Writes a net that is forced or released
   SVSIM_EJ_GLITCH,         // Overwritten NBA with a kernel reader
   SVSIM_EJ_WAKE_CYCLE,     // Combinational processes waking each other
   SVSIM_EJ_EVENT_SELECT,   // Event expression with a non-constant select
   SVSIM_EJ_REPORT,         // Clocked report/immediate-assert process (R-cone)
   SVSIM_EJ_LAST = SVSIM_EJ_REPORT
} svsim_eject_t;

typedef struct _svsim_model svsim_model_t;

typedef struct {
   hset_t        *owned_stmts;       // Processes and assigns lowered as cones
   hset_t        *report_stmts;      // Owned R-cone report processes (kernel stays)
   hset_t        *ccone_stmts;       // Owned C-cone SVA processes (kernel action tail stays)
   hset_t        *ccone_helper_stmts;// Owned replaceable SVA helper processes
   svsim_model_t *model;             // Cones, nets and the descriptor
   void          *desc;              // Module descriptor blob
   size_t         desc_size;
   bool           takeover;          // Cones replace the island lowering
} vlog_svsim_ctx_t;

// Design-level decision for the current lowering run
svsim_fallback_t vlog_svsim_design_fallback(bool cover_counts);
bool vlog_svsim_link_enabled(void);
void vlog_svsim_set_run_fallback(bool fallback);
const char *vlog_svsim_fallback_str(svsim_fallback_t why);
bool vlog_svsim_body_selected(vlog_node_t body);

// HIDE: declarations the access plan hides in every instance of the
// body, whose kernel signals the lowering has not made yet; those that
// only cones need stay without (vlog_svsim_hidden)
vlog_svsim_ctx_t *vlog_svsim_prepare(vlog_node_t body, ident_t qual,
                                     bool is_mixed, mir_unit_t *inst_mu,
                                     bool cover_counts, bool assert_cover,
                                     hset_t *hide);
void vlog_svsim_emit_init(vlog_svsim_ctx_t *ctx, mir_unit_t *inst_mu,
                          mir_value_t self);
void vlog_svsim_emit_gen_binds(mir_context_t *mc, mir_unit_t *mu,
                               vlog_node_t body, ident_t qual);
void vlog_svsim_emit_funcs(vlog_svsim_ctx_t *ctx, mir_context_t *mc,
                           vlog_node_t body, ident_t qual);
void vlog_svsim_free(vlog_svsim_ctx_t *ctx);

// Whether DECL of the HIDE set of vlog_svsim_prepare has no kernel signal
bool vlog_svsim_hidden(const vlog_svsim_ctx_t *ctx, vlog_node_t decl);

// Calls FN for each net of the body svsim knows with whether a kernel
// process reads or writes it
void vlog_svsim_kernel_refs(const vlog_svsim_ctx_t *ctx,
                            void (*fn)(vlog_node_t, bool, void *), void *arg);

// Whether the island lowering must still run for this body
static inline bool vlog_svsim_islands_needed(const vlog_svsim_ctx_t *ctx)
{
   return ctx == NULL || !ctx->takeover;
}

static inline bool vlog_svsim_owns(const vlog_svsim_ctx_t *ctx, void *stmt)
{
   return ctx != NULL && ctx->owned_stmts != NULL
      && hset_contains(ctx->owned_stmts, stmt);
}

static inline bool vlog_svsim_owns_report(const vlog_svsim_ctx_t *ctx,
                                          void *stmt)
{
   return ctx != NULL && ctx->report_stmts != NULL
      && hset_contains(ctx->report_stmts, stmt);
}

static inline bool vlog_svsim_owns_ccone(const vlog_svsim_ctx_t *ctx,
                                         void *stmt)
{
   return ctx != NULL && ctx->ccone_stmts != NULL
      && hset_contains(ctx->ccone_stmts, stmt);
}

static inline bool vlog_svsim_owns_ccone_helper(const vlog_svsim_ctx_t *ctx,
                                                void *stmt)
{
   return ctx != NULL && ctx->ccone_helper_stmts != NULL
      && hset_contains(ctx->ccone_helper_stmts, stmt);
}

#endif  // _SVSIM_LOWER_H

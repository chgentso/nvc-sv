//
//  Copyright (C) 2026  Nick Gasson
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
#include "ident.h"
#include "option.h"
#include "svsim/svsim-lower.h"
#include "vlog/vlog-node.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static bool svsim_run_fallback = false;

static bool svsim_stats_on(void)
{
   static int on = -1;
   if (on < 0) {
      const char *env = getenv("NVC_SVSIM_STATS");
      on = env != NULL && *env != '\0' && *env != '0';
   }
   return on;
}

const char *vlog_svsim_fallback_str(svsim_fallback_t why)
{
   static const char *map[] = {
      "none", "engine off", "islands mode", "debug statements", "coverage",
      "threads", "run option", "mixed language", "generate body",
      "not implemented",
   };
   assert(why <= SVSIM_FB_LAST);
   return map[why];
}

void vlog_svsim_set_run_fallback(bool fallback)
{
   svsim_run_fallback = fallback;
}

svsim_fallback_t vlog_svsim_design_fallback(bool cover_counts)
{
   if (opt_get_int(OPT_SV_ENGINE) != SV_ENGINE_FAST)
      return SVSIM_FB_ENGINE_OFF;
   else if (opt_get_int(OPT_RTL_ISLANDS) != RTL_ISLANDS_HIER)
      return SVSIM_FB_ISLANDS_MODE;
   else if (opt_get_int(OPT_DEBUG_STMTS))
      return SVSIM_FB_DEBUG_STMTS;
   else if (cover_counts)
      return SVSIM_FB_COVER;
   else if (opt_get_int(OPT_SIM_THREADS) > 1)
      return SVSIM_FB_THREADS;
   else if (svsim_run_fallback)
      return SVSIM_FB_RUN_OPTION;
   else
      return SVSIM_FB_NONE;
}

vlog_svsim_ctx_t *vlog_svsim_prepare(vlog_node_t body, ident_t qual,
                                     bool is_mixed, mir_unit_t *inst_mu,
                                     bool cover_counts)
{
   (void)inst_mu;

   svsim_fallback_t why = vlog_svsim_design_fallback(cover_counts);
   if (why == SVSIM_FB_ENGINE_OFF)
      return NULL;   // Silent: the normal case
   else if (why == SVSIM_FB_NONE) {
      if (is_mixed)
         why = SVSIM_FB_MIXED;
      else if (vlog_flags(body) & VLOG_F_GEN_BODY)
         why = SVSIM_FB_GEN_BODY;
      else
         why = SVSIM_FB_NOT_IMPLEMENTED;   // Cone extraction: chunk L1
   }

   if (svsim_stats_on())
      printf("SVSIM: %s islands (%s)\n", istr(qual),
             vlog_svsim_fallback_str(why));

   return NULL;
}

void vlog_svsim_emit_init(vlog_svsim_ctx_t *ctx, mir_unit_t *inst_mu,
                          mir_value_t self)
{
   (void)inst_mu;
   (void)self;
   assert(ctx == NULL);
}

void vlog_svsim_emit_funcs(vlog_svsim_ctx_t *ctx, mir_context_t *mc,
                           vlog_node_t body, ident_t qual)
{
   (void)mc;
   (void)body;
   (void)qual;
   assert(ctx == NULL);
}

void vlog_svsim_free(vlog_svsim_ctx_t *ctx)
{
   if (ctx == NULL)
      return;

   if (ctx->owned_stmts != NULL)
      hset_free(ctx->owned_stmts);
   free(ctx);
}

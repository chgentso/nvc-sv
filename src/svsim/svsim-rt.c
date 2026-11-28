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
#include "svsim/svsim-rt.h"

#include <assert.h>
#include <stdlib.h>

// Skeleton: the manager is never created yet, so the kernel hooks see a
// NULL manager and do nothing.  The functions that can only be reached
// with a manager or an svsim-owned signal stop with an internal error
// rather than silently doing the wrong thing.

struct _rt_svsim_mgr {
   rt_model_t *model;
};

void rt_svsim_mgr_free(rt_svsim_mgr_t *mgr)
{
   free(mgr);
}

void rt_svsim_reset(rt_model_t *m, rt_svsim_mgr_t *mgr)
{
   (void)m;
   (void)mgr;
}

bool rt_svsim_eval_reset(rt_model_t *m, rt_svsim_mgr_t *mgr, bool first,
                         bool *progress)
{
   (void)m;
   (void)mgr;
   (void)first;
   (void)progress;
   return true;
}

void rt_svsim_mark_reset_edges(rt_svsim_mgr_t *mgr)
{
   (void)mgr;
}

bool rt_svsim_eval(rt_model_t *m, rt_svsim_mgr_t *mgr, svsim_slot_t slot)
{
   (void)m;
   (void)mgr;
   (void)slot;
   return true;
}

bool rt_svsim_has_dirty(rt_svsim_mgr_t *mgr)
{
   (void)mgr;
   return false;
}

bool rt_svsim_has_commits(rt_svsim_mgr_t *mgr)
{
   (void)mgr;
   return false;
}

void rt_svsim_commit(rt_model_t *m, rt_svsim_mgr_t *mgr)
{
   (void)m;
   (void)mgr;
}

static void svsim_not_owned(const char *what, rt_signal_t *sig)
{
   fatal_trace("%s: signal %p is not owned by svsim in this build",
               what, sig);
}

void rt_svsim_sync_to_signal(rt_model_t *m, rt_signal_t *sig)
{
   (void)m;
   svsim_not_owned(__func__, sig);
}

void rt_svsim_sync_if_unobserved(rt_model_t *m, rt_signal_t *sig)
{
   (void)m;
   svsim_not_owned(__func__, sig);
}

void rt_svsim_sync_slice_to_signal(rt_model_t *m, rt_signal_t *sig,
                                   uint32_t offset, uint32_t count)
{
   (void)m;
   (void)offset;
   (void)count;
   svsim_not_owned(__func__, sig);
}

void rt_svsim_on_ext_deposit(rt_model_t *m, rt_signal_t *sig)
{
   (void)m;
   svsim_not_owned(__func__, sig);
}

void rt_svsim_on_observer_attached(rt_model_t *m, rt_signal_t *sig)
{
   (void)m;
   svsim_not_owned(__func__, sig);
}

bool rt_svsim_put_bytes(rt_model_t *m, rt_signal_t *sig,
                        const uint8_t *bytes, uint32_t offset, uint32_t count,
                        bool is_force)
{
   (void)m;
   (void)bytes;
   (void)offset;
   (void)count;
   (void)is_force;
   svsim_not_owned(__func__, sig);
   return false;
}

bool rt_svsim_put_packed(rt_model_t *m, rt_signal_t *sig, uint32_t msb_off,
                         uint32_t count, uint64_t a_val, uint64_t b_val,
                         uint32_t src_flags, bool is_force)
{
   (void)m;
   (void)msb_off;
   (void)count;
   (void)a_val;
   (void)b_val;
   (void)src_flags;
   (void)is_force;
   svsim_not_owned(__func__, sig);
   return false;
}

bool rt_svsim_vpi_release_slice(rt_model_t *m, rt_signal_t *sig,
                                uint32_t offset, uint32_t count)
{
   (void)m;
   (void)offset;
   (void)count;
   svsim_not_owned(__func__, sig);
   return false;
}

void *x_svsim_module(const void *desc, size_t size)
{
   svsim_desc_t d;
   const char *why;
   if (!svsim_desc_parse(desc, size, &d, &why))
      fatal_trace("invalid svsim module descriptor: %s", why);

   fatal_trace("svsim module registration is not implemented yet");
}

void x_svsim_instance(void *module, svsim_inst_ctx_t *ctx,
                      sig_shared_t **sigs, const int32_t *sig_offsets,
                      uint64_t **port_slots)
{
   (void)module;
   (void)ctx;
   (void)sigs;
   (void)sig_offsets;
   (void)port_slots;
   fatal_trace("svsim instance registration is not implemented yet");
}

void x_svsim_finish(void)
{
}

void x_svsim_mark(svsim_inst_ctx_t *ctx, uint32_t local)
{
   (void)ctx;
   (void)local;
   fatal_trace("svsim mark exit is not implemented yet");
}

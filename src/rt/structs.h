//
//  Copyright (C) 2011-2026  Nick Gasson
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

#ifndef _RT_STRUCTS_H
#define _RT_STRUCTS_H

#include "prim.h"
#include "array.h"
#include "mask.h"
#include "jit/jit.h"
#include "jit/jit-ffi.h"
#include "rt/defs.h"
#include "rt/mspace.h"
#include "thread.h"

#include <stddef.h>
#include <string.h>

typedef void *(*value_fn_t)(rt_nexus_t *);

typedef A(rt_scope_t *) scope_list_t;
typedef A(rt_prop_t *) prop_list_t;
typedef A(rt_signal_t *) signal_list_t;
typedef A(rt_proc_t *) proc_list_t;
typedef A(rt_alias_t *) alias_list_t;

typedef enum {
   W_PROC, W_WATCH, W_PROPERTY, W_TRANSFER, W_TRIGGER,
} wakeable_kind_t;

typedef enum {
   FUNC_TRIGGER, OR_TRIGGER, CMP_TRIGGER, LEVEL_TRIGGER,
   STD_RISING_TRIGGER, STD_FALLING_TRIGGER
} trigger_kind_t;

typedef struct {
   wakeable_kind_t kind : 8;
   unsigned        pending : 1;
   unsigned        postponed : 1;
   unsigned        latepost : 1;
   unsigned        reschedule : 1;
   unsigned        observed : 1;
   unsigned        reactive : 1;
   unsigned        delayed : 1;
   unsigned        zombie : 1;
   unsigned        forked : 1;
   unsigned        sampler : 1;
   unsigned        interrupted : 1;
   rt_trigger_t   *trigger;
} rt_wakeable_t;

typedef struct _rt_trigger {
   rt_wakeable_t   wakeable;
   jit_handle_t    handle;
   unsigned        nargs;
   uint64_t        epoch;
   void           *pending;
   rt_trigger_t   *chain;
   uint64_t        hash;
   trigger_kind_t  kind;
   bool            level_only;
   jit_scalar_t    result;
   jit_scalar_t    args[];
} rt_trigger_t;

typedef struct _rt_proc {
   rt_wakeable_t  wakeable;
   tree_t         where;
   ident_t        name;
   tlab_t        *tlab;
   rt_scope_t    *scope;
   mptr_t         privdata;
   uint64_t       wake_at;
   uint64_t       wait_seq;
   uint32_t       create_seq;
   uint32_t       wake_iter;
   uint32_t       scope_idx;   // Index in scope->procs of a forked process
   unsigned       poll_wake : 1;   // Queued by the poll at the end of a cycle
   unsigned       vhdl_skip_queued : 1; // In the model's muted-skip list
   unsigned       vhdl_clk_known : 1;   // vhdl_is_clk cached
   unsigned       vhdl_is_clk : 1;      // Clocked VHDL T_PROCESS
   unsigned       verilog : 1;
   unsigned       comb : 1;    // always_comb or always_latch
   unsigned       ended : 1;   // Returned without waiting for anything
   unsigned       signal_only : 1;
   unsigned       signal_only_known : 1;
   unsigned       regs : 16;   // Places that hold a pointer to this process
   struct _sv_watch *watch;   // Memory a polled condition depends on
   struct _sv_task *task;
   uint8_t       *vhdl_core_mute; // Non-NULL while a VHDL core region owns it
   ffi_closure_t  closure;   // Has a flexible member
} rt_proc_t;

STATIC_ASSERT(sizeof(rt_proc_t) <= 128);

typedef struct _rt_prop {
   rt_wakeable_t  wakeable;
   psl_node_t     where;
   ident_t        name;
   jit_handle_t   handle;
   rt_scope_t    *scope;
   bit_mask_t     state;
   bit_mask_t     newstate;
   mptr_t         privdata;
   bool           strong;
   bool           covered;
   bool           failed;
   bool           sig_searched;
   ident_t        label;
   rt_signal_t   *sig;
} rt_prop_t;

typedef union {
   uint8_t   bytes[8];
   uint64_t  qword;
   void     *ext;
} rt_value_t;

STATIC_ASSERT(sizeof(rt_value_t) == 8);

struct waveform {
   uint64_t    when;
   waveform_t *next;
   rt_value_t  value;
};

STATIC_ASSERT(sizeof(waveform_t) <= 24);

typedef struct {
   unsigned       count;
   unsigned       max;
   unsigned       first_free;    // Every slot below this is in use
   unsigned       index_size;    // Zero until the list is long
   unsigned       index_used;    // Entries and tombstones in the index
   unsigned       n_vlog_proc;   // Number of Verilog W_PROC entries in wake[]
   uint32_t      *index;         // Hash of wakeable to slot + 1
   rt_wakeable_t *wake[];
} rt_pending_t;

typedef enum {
   SOURCE_DRIVER,
   SOURCE_PORT,
   SOURCE_FORCING,
   SOURCE_DEPOSIT,
   SOURCE_ACTIVE,
} source_kind_t;

typedef struct {
   rt_proc_t  *proc;
   rt_nexus_t *nexus;
   waveform_t  waveforms;
} rt_driver_t;

typedef struct {
   rt_nexus_t *output;
   rt_nexus_t *input;
} rt_port_t;

typedef struct {
   rt_nexus_t *nexus;
   waveform_t  waveforms;
} rt_pseudo_t;

typedef struct _rt_source {
   rt_source_t    *chain_input;
   rt_source_t    *chain_output;
   source_kind_t   tag;
   unsigned        disconnected : 1;
   unsigned        fastqueued : 1;
   unsigned        sigqueued : 1;
   unsigned        was_active : 1;
   unsigned        internal_pub : 1;
   union {
      rt_port_t      port;
      rt_driver_t    driver;
      rt_pseudo_t    pseudo;
      rt_wakeable_t *wakeable;
   } u;
} rt_source_t;

STATIC_ASSERT(sizeof(rt_source_t) <= 64);

typedef struct {
   ffi_closure_t closure;
   res_flags_t   flags;
   int32_t       blobsz;   // Elements in each value for R_BLOB
   int8_t        tab2[16][16];
   int8_t        tab1[16];
} res_memo_t;

typedef struct _rt_nexus {
   rt_nexus_t    *chain;
   rt_signal_t   *signal;
   uint32_t       offset;
   delta_cycle_t  active_delta;
   delta_cycle_t  event_delta;
   uint32_t       width;
   net_flags_t    flags;
   uint8_t        size;
   uint8_t        n_sources;
   uint8_t        rank;
   uint64_t       last_event;
   void          *pending;
   rt_source_t   *outputs;
   void          *free_value;
   rt_source_t    sources;
} rt_nexus_t;

STATIC_ASSERT(sizeof(rt_nexus_t) <= 128);

// The code generator knows the layout of this struct
typedef struct _sig_shared {
   uint32_t    size;
   sig_flags_t flags;
   uint8_t     data[];
} sig_shared_t;

typedef struct {
   int         how;
   unsigned    count;
   uint64_t   *bits;
   uint64_t   *summary;
   rt_nexus_t *nexus[];
} rt_index_t;

typedef struct _rt_signal {
   tree_t        where;
   rt_scope_t   *parent;
   rt_index_t   *index;
   res_memo_t   *resolution;
   nvc_lock_t    lock;
   uint32_t      offset;
   uint32_t      n_nexus;
   union {
      uint32_t   bit_width;
      uint32_t   last_event_seq;
   };
   rt_nexus_t    nexus;
   sig_shared_t  shared;
} rt_signal_t;

STATIC_ASSERT(sizeof(rt_signal_t) + 8 <= 192);

// Generated code tests whether a zero-delay transaction leaves the value
// of a fast driver unchanged and then makes the same updates as the short
// path in sched_waveform_quiet without leaving generated code.  It finds
// the model state through the TLAB and everything else from the
// sig_shared_t pointer with the offsets below.  The code generator knows
// the layout of this struct.
typedef struct {
   uint64_t now;
   int32_t  iteration;
   uint16_t budget;          // Full path when this wraps to zero
   uint8_t  enabled;         // Delta cycles can be created and no tracing
   uint8_t  next_is_delta;   // Same as next_is_delta in the model
} rt_quiet_t;

#define QUIET_NEXUS_OFFSET \
   ((int)offsetof(rt_signal_t, nexus) - (int)offsetof(rt_signal_t, shared))
#define QUIET_SOURCE_OFFSET \
   (QUIET_NEXUS_OFFSET + (int)offsetof(rt_nexus_t, sources))
#define QUIET_WIDTH_OFFSET \
   (QUIET_NEXUS_OFFSET + (int)offsetof(rt_nexus_t, width))
#define QUIET_ACTIVE_OFFSET \
   (QUIET_NEXUS_OFFSET + (int)offsetof(rt_nexus_t, active_delta))
#define QUIET_SFLAGS_OFFSET \
   (QUIET_SOURCE_OFFSET + (int)offsetof(rt_source_t, tag) \
    + (int)sizeof(source_kind_t))
#define QUIET_WHEN_OFFSET \
   (QUIET_SOURCE_OFFSET + (int)offsetof(rt_source_t, u.driver.waveforms.when))
#define QUIET_VALUE_OFFSET \
   (QUIET_SOURCE_OFFSET + (int)offsetof(rt_source_t, u.driver.waveforms.value))

// The width, flags and size of a nexus are tested with one 64-bit load
STATIC_ASSERT(offsetof(rt_nexus_t, flags) == offsetof(rt_nexus_t, width) + 4);
STATIC_ASSERT(offsetof(rt_nexus_t, size) == offsetof(rt_nexus_t, width) + 5);
STATIC_ASSERT(sizeof(delta_cycle_t) == 2);

// The source flag bit-fields share one 32-bit word after the tag whose
// layout is up to the compiler, so the masks are found at run time
STATIC_ASSERT(offsetof(rt_source_t, u)
              >= offsetof(rt_source_t, tag) + sizeof(source_kind_t) + 4);

typedef enum {
   QUIET_FLAG_BUSY,         // fastqueued or sigqueued
   QUIET_FLAG_WAS_ACTIVE,   // was_active
} quiet_flag_t;

static inline uint32_t quiet_source_mask(quiet_flag_t which)
{
   rt_source_t probe;
   memset(&probe, '\0', sizeof(probe));
   if (which == QUIET_FLAG_BUSY)
      probe.fastqueued = probe.sigqueued = 1;
   else
      probe.was_active = 1;

   uint32_t word;
   memcpy(&word, (char *)&probe + QUIET_SFLAGS_OFFSET - QUIET_SOURCE_OFFSET,
          sizeof(word));
   return word;
}

typedef struct {
   rt_wakeable_t  wakeable;
   rt_proc_t     *proc;
   rt_nexus_t    *target;
   rt_nexus_t    *source;
   int64_t        after;
   int64_t        reject;
   unsigned       count;
} rt_transfer_t;

typedef struct _rt_alias {
   tree_t       where;
   rt_signal_t *signal;
   uint32_t     offset;
} rt_alias_t;

typedef enum {
   SCOPE_F_RESOLVED      = (1 << 0),
   SCOPE_F_PROTECTED     = (1 << 1),
   SCOPE_F_VIS_WAVES     = (1 << 2),
   SCOPE_F_VIS_VPI       = (1 << 3),
   SCOPE_F_VIS_DEBUG     = (1 << 4),
   SCOPE_F_VIS_COVER     = (1 << 5),
   SCOPE_F_CHILD_VISIBLE = (1 << 6),
} rt_scope_flags_t;

typedef struct _rt_scope {
   signal_list_t    signals;
   proc_list_t      procs;
   alias_list_t     aliases;
   prop_list_t      properties;
   rt_scope_kind_t  kind;
   rt_scope_flags_t flags;
   uint32_t         protect_rights_id;
   unsigned         size;   // For signal scopes
   unsigned         offset;
   ident_t          name;
   tree_t           where;
   mptr_t           privdata;
   jit_handle_t     body_handle;
   rt_scope_t      *parent;
   scope_list_t     children;
   sv_sparse_t     *sparse;
   uint8_t         *vhdl_core_mute;   // Mute flag for processes in a VHDL core region
   hset_t          *vhdl_obs_procs;   // Read-only observers excluded from muting
} rt_scope_t;

typedef struct _rt_watch {
   rt_wakeable_t   wakeable;
   sig_event_fn_t  fn;
   rt_watch_t     *chain_all;
   rt_watch_t    **prev_all;
   void           *user_data;
   unsigned        num_slots;
   unsigned        next_slot;
   bool            inline_island_input;
   bool            inline_edge;
   bool            edge_seen;
   bool            inline_svsim_input;
   bool            inline_svcore_input;
   bool            owns_user;     // user_data is released with the watch
   bool            track_range;   // Record the nexuses which had events
   uint8_t         edge_filter;   // 1=posedge-only, 2=negedge-only (unpacked 1b, off=0)
   union {
      struct {
         uint32_t range_lo;       // First element of those nexuses
         uint32_t range_hi;       // One past the last
      };
      uint64_t inline_stamp_now;  // Last inline tcheck ref stamp time (when !track_range)
   };
   rt_signal_t    *signals[];
} rt_watch_t;

#endif  // _RT_STRUCTS_H

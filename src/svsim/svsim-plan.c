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

#include "util.h"
#include "access.h"
#include "array.h"
#include "common.h"
#include "diag.h"
#include "hash.h"
#include "ident.h"
#include "svsim/svsim-plan.h"
#include "thread.h"
#include "tree.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-number.h"
#include "vlog/vlog-sparse.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <ctype.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

// The observers of section 1 of the visibility plan: what makes a signal
// visible without any option.  Everything here is known from the
// elaborated tree.  A missed observer gives a "not visible" error, never
// a wrong value, so the rules lean towards visible.

typedef enum {
   OBS_NONE,
   OBS_TOP_PORT,
   OBS_MIXED,
   OBS_INOUT,
   OBS_RESOLVED,
   OBS_MULTI_DRIVER,
   OBS_KERNEL_TYPE,
   OBS_INTERFACE,
   OBS_HIER_REF,
   OBS_HIER_WRITE,
   OBS_FORCE,
   OBS_DEPOSIT,
   OBS_PROCEDURAL,
   OBS_DUMPVARS,
   OBS_HDL_PATH,
   OBS_KERNEL,
   OBS_CHILD_PORT,
   OBS_OPTION,
   OBS_UNKNOWN,
   OBS_LAST = OBS_UNKNOWN
} obs_kind_t;

static const char *obs_str[] = {
   [OBS_NONE]         = "not needed before time zero",
   [OBS_TOP_PORT]     = "port of a top-level unit",
   [OBS_MIXED]        = "mixed-language boundary",
   [OBS_INOUT]        = "inout port",
   [OBS_RESOLVED]     = "resolved net",
   [OBS_MULTI_DRIVER] = "several continuous drivers",
   [OBS_KERNEL_TYPE]  = "real, string, class or dynamic type",
   [OBS_INTERFACE]    = "interface signal",
   [OBS_HIER_REF]     = "hierarchical reference",
   [OBS_HIER_WRITE]   = "hierarchical assignment",
   [OBS_FORCE]        = "force or procedural assign",
   [OBS_DEPOSIT]      = "$readmem or $deposit target",
   [OBS_PROCEDURAL]   = "read or written by procedural code",
   [OBS_DUMPVARS]     = "$dumpvars",
   [OBS_HDL_PATH]     = "uvm_hdl_* path",
   [OBS_KERNEL]       = "read or written by a kernel process",
   [OBS_CHILD_PORT]   = "connected to a visible port",
   [OBS_OPTION]       = "access option",
   [OBS_UNKNOWN]      = "not in the plan",
};

typedef struct {
   access_level_t level;
   obs_kind_t     kind;
   bool           ext_write;
   loc_t          loc;
} obs_t;

typedef struct _plan_block {
   tree_t       block;
   vlog_node_t  body;
   char        *path;      // Normalised
   bool         top;
   bool         mixed;     // Ports connected to VHDL
   bool         shim;      // Generated shim for a VHDL entity
   bool         iface;
   hash_t      *marks;     // Declaration -> obs_t for this instance
   hash_t      *drivers;   // Declaration -> continuous drivers (module root)
   struct _plan_block *next_same_body;
   struct _plan_block *parent;   // Enclosing Verilog instance or scope
} plan_block_t;

typedef struct {
   char *suffix;            // Normalised name of the scope
   int   levels;            // 0 for every level below
   bool  cond;              // Inside a conditional branch (needs --wave)
} dumpscope_t;

typedef struct {
   char          *path;     // Normalised path from the root
   access_level_t level;
   loc_t          loc;
} hdl_path_t;

// What svsim found for the nets of a body it runs (svsim_plan_set_kernel):
// the nets of its cones, and those that kernel processes read or write
typedef struct {
   hset_t *modelled;
   hset_t *kernel;
} kernel_refs_t;

typedef struct {
   vlog_node_t    decl;
   char          *suffix;   // Instance path of the prefix, or NULL
   access_level_t level;
   obs_kind_t     kind;
   loc_t          loc;
} href_t;

struct _svsim_plan {
   A(plan_block_t *) blocks;   // In tree order
   hash_t           *block_map;
   hash_t           *obs;      // Declaration -> obs_t
   hash_t           *proc;     // Declaration -> obs_t (procedural code)
   hash_t           *kernel;   // Body -> kernel_refs_t
   hash_t           *inout_modes; // body -> (V_PORT_DECL -> svsim_inout_mode_t)
   A(svsim_plan_kernel_rec_t) kernel_recs;
   A(obs_t *)        obs_pool;
   hset_t           *bodies;   // Bodies scanned
   hset_t           *port_nets;
   hash_t           *body_first;   // Body -> first plan_block_t
   A(href_t)         hrefs;
   bool              dumpvars;      // Unconditional $dumpvars (every signal)
   bool              dumpvars_cond; // Conditional $dumpvars (needs --wave)
   bool              dumpvars_seen;
   loc_t             dumpvars_loc;
   loc_t             dumpvars_cond_loc;
   hset_t           *cond_dv;       // Conditional $dumpvars V_SYS_TCALL nodes
   A(dumpscope_t)    dumpscopes;
   A(hdl_path_t)     hdl_paths;
   hset_t           *hdl_seen;     // Packages / external subrs checked for uvm_hdl_*
   bool              has_runtime_hdl;
   bool              has_uvm_hdl;
   nvc_lock_t        inout_lock;
   uint8_t           inout_modes_ready;
   bool              finalised;
};

typedef struct {
   svsim_plan_t  *plan;
   vlog_node_t    top;
   const loc_t   *loc;
   bool           procedural;
   hash_t        *marks;
   access_level_t level;
} mark_ctx_t;

static svsim_plan_t *current_plan = NULL;

static vlog_node_t plan_decl(vlog_node_t d)
{
   if (d != NULL && vlog_kind(d) == V_PORT_DECL && vlog_has_ref(d))
      d = vlog_ref(d);

   if (d == NULL)
      return NULL;

   switch (vlog_kind(d)) {
   case V_NET_DECL:
   case V_VAR_DECL:
      return d;
   default:
      return NULL;
   }
}

static void mark_in(svsim_plan_t *p, hash_t *h, vlog_node_t decl,
                    access_level_t level, obs_kind_t kind, const loc_t *loc)
{
   if ((decl = plan_decl(decl)) == NULL)
      return;

   obs_t *o = hash_get(h, decl);
   const bool is_new = (o == NULL);
   if (is_new) {
      o = xcalloc(sizeof(obs_t));
      APUSH(p->obs_pool, o);
      hash_put(h, decl, o);
   }
   if (kind == OBS_FORCE || kind == OBS_DEPOSIT || kind == OBS_HIER_WRITE
       || (kind == OBS_HDL_PATH && level == ACCESS_RW))
      o->ext_write = true;
   if (!is_new && o->level >= level)
      return;

   o->level = level;
   o->kind = kind;
   o->loc = loc != NULL ? *loc : LOC_INVALID;
}

static void mark(svsim_plan_t *p, vlog_node_t decl, access_level_t level,
                 obs_kind_t kind, const loc_t *loc)
{
   mark_in(p, p->obs, decl, level, kind, loc);
}

static bool href_path(vlog_node_t mr, text_buf_t *tb)
{
   if (vlog_kind(mr) != V_MOD_REF)
      return false;
   else if (vlog_has_value(mr) && !href_path(vlog_value(mr), tb))
      return false;

   if (tb_len(tb) > 0)
      tb_append(tb, '.');
   access_normalise(istr(vlog_ident(mr)), tb);

   const int nparams = vlog_params(mr);
   for (int i = 0; i < nparams; i++) {
      int64_t index;
      if (!vlog_get_const(vlog_param(mr, i), &index))
         return false;
      tb_printf(tb, "[%"PRIi64"]", index);
   }

   return true;
}

static void add_href(svsim_plan_t *p, vlog_node_t href, access_level_t level,
                     obs_kind_t kind, const loc_t *loc)
{
   // Resolved to the instances it names once all are known

   vlog_node_t decl = plan_decl(vlog_ref(href));
   if (decl == NULL)
      return;

   LOCAL_TEXT_BUF tb = tb_new();
   href_t h = {
      .decl  = decl,
      .level = level,
      .kind  = kind,
      .loc   = *loc,
   };
   if (vlog_has_value(href) && href_path(vlog_value(href), tb)
       && tb_len(tb) > 0)
      h.suffix = tb_claim(tb);

   APUSH(p->hrefs, h);
}

static vlog_node_t target_root(vlog_node_t v)
{
   for (;;) {
      switch (vlog_kind(v)) {
      case V_BIT_SELECT:
      case V_PART_SELECT:
         v = vlog_value(v);
         break;
      default:
         return v;
      }
   }
}

static void mark_target(mark_ctx_t *mc, vlog_node_t v, obs_kind_t kind)
{
   if (vlog_kind(v) == V_CONCAT) {
      const int nparams = vlog_params(v);
      for (int i = 0; i < nparams; i++)
         mark_target(mc, vlog_param(v, i), kind);
      return;
   }

   vlog_node_t root = target_root(v);
   switch (vlog_kind(root)) {
   case V_REF:
      if (kind != OBS_HIER_WRITE && vlog_has_ref(root))
         mark(mc->plan, vlog_ref(root), ACCESS_RW, kind, vlog_loc(v));
      break;
   case V_HIER_REF:
      if (vlog_has_ref(root))
         add_href(mc->plan, root, ACCESS_RW, kind, vlog_loc(v));
      break;
   default:
      break;
   }
}

static void mark_dumpvars(mark_ctx_t *mc, vlog_node_t v)
{
   // $dumpvars with no scope reads every signal, else the signals of the
   // scopes it names down to the given number of levels (0 for all) and
   // the variables it names; a name relative to the calling module
   // matches every instance whose path ends with it

   svsim_plan_t *p = mc->plan;
   const bool cond = (p->cond_dv != NULL && hset_contains(p->cond_dv, v));
   if (!cond && p->dumpvars)
      return;
   if (cond && (p->dumpvars || p->dumpvars_cond))
      return;

   const int nparams = vlog_params(v);
   int64_t levels = 0;
   if (nparams > 0 && !vlog_get_const(vlog_param(v, 0), &levels))
      levels = 0;

   bool all = nparams < 2;
   for (int i = 1; i < nparams && !all; i++) {
      vlog_node_t a = vlog_param(v, i);
      LOCAL_TEXT_BUF tb = tb_new();
      switch (vlog_kind(a)) {
      case V_REF:
         if (vlog_has_ref(a) && plan_decl(vlog_ref(a)) != NULL) {
            mark(p, vlog_ref(a), ACCESS_READ, OBS_DUMPVARS, vlog_loc(v));
            continue;
         }
         access_normalise(istr(vlog_ident(a)), tb);
         break;
      case V_HIER_REF:
         if (vlog_has_ref(a) && plan_decl(vlog_ref(a)) != NULL) {
            add_href(p, a, ACCESS_READ, OBS_DUMPVARS, vlog_loc(v));
            continue;
         }
         else if (vlog_has_value(a) && !href_path(vlog_value(a), tb)) {
            all = true;
            continue;
         }
         if (vlog_ident(a) != ident_new("$self")) {
            if (tb_len(tb) > 0)
               tb_append(tb, '.');
            access_normalise(istr(vlog_ident(a)), tb);
         }
         break;
      default:
         all = true;
         continue;
      }

      if (tb_len(tb) == 0)
         all = true;
      else {
         dumpscope_t ds = {
            .suffix = tb_claim(tb),
            .levels = levels < 0 ? 0 : levels,
            .cond   = cond,
         };
         APUSH(p->dumpscopes, ds);
      }
   }

   if (all) {
      if (cond) {
         p->dumpvars_cond = true;
         p->dumpvars_cond_loc = *vlog_loc(v);
      }
      else {
         p->dumpvars = true;
         p->dumpvars_loc = *vlog_loc(v);
      }
   }
   else if (!p->dumpvars_seen)
      p->dumpvars_loc = *vlog_loc(v);

   p->dumpvars_seen = true;
}

static bool is_uvm_hdl_dpi(vlog_node_t subr)
{
   switch (vlog_kind(subr)) {
   case V_FUNC_DECL:
   case V_TASK_DECL:
      break;
   default:
      return false;
   }

   if (!(vlog_flags(subr) & VLOG_F_DPI))
      return false;

   const char *cname = istr(vlog_has_ident3(subr) ? vlog_ident3(subr)
                            : vlog_ident(subr));
   return strncmp(cname, "uvm_hdl_", 8) == 0;
}

static bool hdl_mark_seen(svsim_plan_t *p, vlog_node_t v)
{
   if (p->hdl_seen == NULL)
      p->hdl_seen = hset_new(32);
   if (hset_contains(p->hdl_seen, v))
      return false;
   hset_insert(p->hdl_seen, v);
   return true;
}

static void scan_pkg_for_hdl(svsim_plan_t *p, vlog_node_t pkg)
{
   if (pkg == NULL || p->has_uvm_hdl || !hdl_mark_seen(p, pkg))
      return;

   const int ndecls = vlog_decls(pkg);
   for (int i = 0; i < ndecls && !p->has_uvm_hdl; i++) {
      vlog_node_t d = vlog_decl(pkg, i);
      switch (vlog_kind(d)) {
      case V_FUNC_DECL:
      case V_TASK_DECL:
         if (is_uvm_hdl_dpi(d)) {
            p->has_runtime_hdl = true;
            p->has_uvm_hdl = true;
         }
         break;
      case V_IMPORT_DECL:
         if (vlog_has_ref(d) && vlog_kind(vlog_ref(d)) == V_PACKAGE)
            scan_pkg_for_hdl(p, vlog_ref(d));
         break;
      default:
         break;
      }
   }
}

static void scan_subr_for_hdl(svsim_plan_t *p, vlog_node_t subr);

static void hdl_subr_cb(vlog_node_t v, void *arg)
{
   svsim_plan_t *p = arg;
   if (p->has_uvm_hdl)
      return;

   if ((vlog_kind(v) == V_USER_FCALL || vlog_kind(v) == V_USER_TCALL)
       && vlog_has_ref(v)) {
      vlog_node_t subr = vlog_ref(v);
      if (is_uvm_hdl_dpi(subr)) {
         p->has_runtime_hdl = true;
         p->has_uvm_hdl = true;
      }
      else if (vlog_kind(subr) == V_FUNC_DECL || vlog_kind(subr) == V_TASK_DECL)
         scan_subr_for_hdl(p, subr);
   }
}

static void scan_subr_for_hdl(svsim_plan_t *p, vlog_node_t subr)
{
   if (subr == NULL || p->has_uvm_hdl || !hdl_mark_seen(p, subr))
      return;

   if (is_uvm_hdl_dpi(subr)) {
      p->has_runtime_hdl = true;
      p->has_uvm_hdl = true;
      return;
   }

   vlog_visit(subr, hdl_subr_cb, p);
}

static void mark_hdl_path(mark_ctx_t *mc, vlog_node_t v)
{
   // A call of a UVM register backdoor routine (uvm_hdl_read and the
   // others of the UVM DPI library) with a constant path reads, or
   // writes, the signal it names; a path built at run time is checked
   // when the call is made (hdl_check_access in vpi-model.c)

   if (!vlog_has_ref(v))
      return;

   vlog_node_t subr = vlog_ref(v);
   if (!is_uvm_hdl_dpi(subr)) {
      if (vlog_kind(subr) == V_FUNC_DECL || vlog_kind(subr) == V_TASK_DECL)
         scan_subr_for_hdl(mc->plan, subr);
      return;
   }

   mc->plan->has_runtime_hdl = true;
   mc->plan->has_uvm_hdl = true;

   if (vlog_params(v) == 0)
      return;

   vlog_node_t arg = vlog_param(v, 0);
   if (vlog_kind(arg) != V_STRING)
      return;

   LOCAL_TEXT_BUF raw = tb_new();
   number_t n = vlog_number(arg);
   for (int i = number_width(n) / 8 - 1; i >= 0; i--) {
      const uint8_t byte = number_byte(n, i);
      if (byte != 0 && !isspace(byte))
         tb_append(raw, byte);
   }

   const char *path = tb_get(raw);
   if (strncmp(path, "$root.", 6) == 0)
      path += 6;

   LOCAL_TEXT_BUF tb = tb_new();
   access_normalise(path, tb);
   if (tb_len(tb) == 0)
      return;

   const char *cname = istr(vlog_has_ident3(subr) ? vlog_ident3(subr)
                            : vlog_ident(subr));
   const bool read = strcmp(cname, "uvm_hdl_read") == 0
      || strcmp(cname, "uvm_hdl_check_path") == 0;

   hdl_path_t hp = {
      .path  = tb_claim(tb),
      .level = read ? ACCESS_READ : ACCESS_RW,
      .loc   = *vlog_loc(v),
   };
   APUSH(mc->plan->hdl_paths, hp);
}

static void mark_cb(vlog_node_t v, void *arg)
{
   mark_ctx_t *mc = arg;

   switch (vlog_kind(v)) {
   case V_REF:
      if (mc->procedural && vlog_has_ref(v))
         mark_in(mc->plan, mc->plan->proc, vlog_ref(v), ACCESS_READ,
                 OBS_PROCEDURAL, mc->loc);
      break;
   case V_HIER_REF:
      if (vlog_has_ref(v))
         add_href(mc->plan, v, ACCESS_READ, OBS_HIER_REF, vlog_loc(v));
      break;
   case V_FORCE:
   case V_RELEASE:
   case V_DEASSIGN:
      mark_target(mc, vlog_target(v), OBS_FORCE);
      break;
   case V_ASSIGN:
      if (v != mc->top)   // Procedural continuous assignment
         mark_target(mc, vlog_target(v), OBS_FORCE);
      else
         mark_target(mc, vlog_target(v), OBS_HIER_WRITE);
      break;
   case V_BASSIGN:
   case V_NBASSIGN:
      mark_target(mc, vlog_target(v), OBS_HIER_WRITE);
      break;
   case V_USER_FCALL:
   case V_USER_TCALL:
      mark_hdl_path(mc, v);
      break;
   case V_SYS_TCALL:
      {
         const char *name = istr(vlog_ident(v));
         const int nparams = vlog_params(v);
         if ((strcmp(name, "$readmemh") == 0
              || strcmp(name, "$readmemb") == 0) && nparams >= 2)
            mark_target(mc, vlog_param(v, 1), OBS_DEPOSIT);
         else if (strcmp(name, "$deposit") == 0 && nparams >= 1)
            mark_target(mc, vlog_param(v, 0), OBS_DEPOSIT);
         else if (strcmp(name, "$dumpvars") == 0)
            mark_dumpvars(mc, v);
      }
      break;
   default:
      break;
   }
}

static void has_dumpvars_cb(vlog_node_t v, void *arg)
{
   bool *found = arg;
   if (!*found && vlog_kind(v) == V_SYS_TCALL && vlog_has_ident(v)
       && strcmp(istr(vlog_ident(v)), "$dumpvars") == 0)
      *found = true;
}

static void mark_cond_dv_cb(vlog_node_t v, void *arg)
{
   hset_t *s = arg;
   if (vlog_kind(v) == V_SYS_TCALL && vlog_has_ident(v)
       && strcmp(istr(vlog_ident(v)), "$dumpvars") == 0)
      hset_insert(s, v);
}

static void collect_cond_dv_cb(vlog_node_t v, void *arg)
{
   hset_t *s = arg;
   switch (vlog_kind(v)) {
   case V_IF:
   case V_CASE:
      vlog_visit_only(v, mark_cond_dv_cb, s, V_SYS_TCALL);
      break;
   default:
      break;
   }
}

static void scan_mark(mark_ctx_t *mc, vlog_node_t v)
{
   if (v == NULL)
      return;

   switch (vlog_kind(v)) {
   case V_IF:
      for (unsigned i = 0; i < vlog_conds(v); i++) {
         vlog_node_t c = vlog_cond(v, i);
         if (vlog_has_value(c)) {
            vlog_visit(vlog_value(c), mark_cb, mc);
            bool ct = false;
            if (vlog_eval_const_truth(vlog_value(c), &ct)) {
               if (!ct)
                  continue;
               for (unsigned j = 0; j < vlog_stmts(c); j++)
                  scan_mark(mc, vlog_stmt(c, j));
               break;
            }
            for (unsigned j = 0; j < vlog_stmts(c); j++)
               scan_mark(mc, vlog_stmt(c, j));
         }
         else {
            for (unsigned j = 0; j < vlog_stmts(c); j++)
               scan_mark(mc, vlog_stmt(c, j));
            break;
         }
      }
      break;
   case V_INITIAL:
   case V_ALWAYS:
   case V_FINAL:
   case V_SEQ_BLOCK:
   case V_FOREVER:
      for (unsigned i = 0; i < vlog_stmts(v); i++)
         scan_mark(mc, vlog_stmt(v, i));
      break;
   case V_TIMING:
   case V_FOR_LOOP:
   case V_WHILE:
   case V_REPEAT:
      if (vlog_has_value(v))
         vlog_visit(vlog_value(v), mark_cb, mc);
      if (vlog_kind(v) == V_FOR_LOOP) {
         if (vlog_has_left(v))
            vlog_visit(vlog_left(v), mark_cb, mc);
         if (vlog_has_right(v))
            vlog_visit(vlog_right(v), mark_cb, mc);
      }
      for (unsigned i = 0; i < vlog_stmts(v); i++)
         scan_mark(mc, vlog_stmt(v, i));
      break;
   default:
      vlog_visit(v, mark_cb, mc);
      break;
   }
}

static void scan_tree(svsim_plan_t *p, vlog_node_t top, vlog_node_t v,
                      bool procedural)
{
   if (procedural) {
      bool has_dv = false;
      vlog_visit_only(v, has_dumpvars_cb, &has_dv, V_SYS_TCALL);
      if (has_dv) {
         if (p->cond_dv == NULL)
            p->cond_dv = hset_new(32);
         vlog_visit(v, collect_cond_dv_cb, p->cond_dv);
      }
   }
   mark_ctx_t mc = {
      .plan       = p,
      .top        = top,
      .loc        = vlog_loc(v),
      .procedural = procedural,
   };
   scan_mark(&mc, v);
}

////////////////////////////////////////////////////////////////////////////
// Which statements of a body run as procedural code that reads or writes
// signals from outside the logic (testbench code, $display, assertions,
// tasks): everything except continuous assignments without a delay and
// always blocks with a single event control at the top and no timing,
// system tasks or other side effects inside

typedef struct {
   bool procedural;
} classify_t;

static bool pure_sys_fcall(ident_t id)
{
   // Functions that lower to a call of a VPI system function ($clog2,
   // $countones, $onehot, ...) read their arguments by name, so a
   // statement that calls one is procedural
   static const char *pure[] = {
      "$signed", "$unsigned", "$bits", "$isunknown", "$size", "$left",
      "$right", "$low", "$high", "$increment", "$dimensions",
      "$unpacked_dimensions", "$itor", "$rtoi", "$bitstoreal", "$realtobits",
   };

   const char *name = istr(id);
   for (size_t i = 0; i < ARRAY_LEN(pure); i++) {
      if (strcmp(name, pure[i]) == 0)
         return true;
   }

   return false;
}

static void classify_cb(vlog_node_t v, void *arg)
{
   classify_t *c = arg;

   switch (vlog_kind(v)) {
   case V_TIMING:
   case V_EVENT_CONTROL:
   case V_DELAY_CONTROL:
   case V_WAIT:
   case V_FORK:
   case V_FORK_CTRL:
   case V_FOREVER:
   case V_SYS_TCALL:
   case V_USER_TCALL:
   case V_VOID_CALL:
   case V_METHOD_CALL:
   case V_CLASS_NEW:
   case V_DYNAMIC_NEW:
   case V_SUPER_CALL:
   case V_FORCE:
   case V_RELEASE:
   case V_DEASSIGN:
   case V_ASSIGN:
   case V_ASSERT:
   case V_ASSUME:
   case V_COVER:
   case V_EXPECT:
   case V_EVENT_TRIGGER:
   case V_DISABLE:
   case V_HIER_REF:
   case V_STD_RANDOMIZE:
   case V_RANDCASE:
      c->procedural = true;
      break;
   case V_SYS_FCALL:
      if (!pure_sys_fcall(vlog_ident(v)))
         c->procedural = true;
      break;
   case V_USER_FCALL:
      if (!vlog_has_ref(v))
         c->procedural = true;
      else {
         vlog_node_t f = vlog_ref(v);
         if (vlog_kind(f) != V_FUNC_DECL || (vlog_flags(f) & VLOG_F_DPI))
            c->procedural = true;
      }
      break;
   default:
      break;
   }
}

static bool always_is_procedural(vlog_node_t s)
{
   if (vlog_stmts(s) != 1)
      return true;

   vlog_node_t s0 = vlog_stmt(s, 0);
   classify_t c = {};

   if (vlog_kind(s0) == V_TIMING) {
      if (vlog_kind(vlog_value(s0)) != V_EVENT_CONTROL)
         return true;

      const int nstmts = vlog_stmts(s0);
      for (int i = 0; i < nstmts; i++)
         vlog_visit(vlog_stmt(s0, i), classify_cb, &c);
   }
   else {
      switch (vlog_subkind(s)) {
      case V_ALWAYS_COMB:
      case V_ALWAYS_LATCH:
         vlog_visit(s0, classify_cb, &c);
         break;
      case V_ALWAYS_COMB_DONE:
      case V_ALWAYS_LATCH_DONE:
         // The event control at the end of the block was made up
         if (vlog_kind(s0) == V_SEQ_BLOCK) {
            const int nstmts = vlog_stmts(s0);
            for (int i = 0; i < nstmts - 1; i++)
               vlog_visit(vlog_stmt(s0, i), classify_cb, &c);
         }
         else
            vlog_visit(s0, classify_cb, &c);
         break;
      default:
         return true;
      }
   }

   return c.procedural;
}

static bool value_is_procedural(vlog_node_t v)
{
   // A continuous assignment or initial value which calls a system function
   // that runs as a VPI call ($clog2 of a variable) reads its arguments by
   // name

   classify_t c = {};
   vlog_visit(v, classify_cb, &c);
   return c.procedural;
}

static void add_driver(svsim_plan_t *p, hash_t *drivers, vlog_node_t decl,
                       const loc_t *loc)
{
   if ((decl = plan_decl(decl)) == NULL)
      return;

   // Counted per body: instance bodies can share declaration nodes, and
   // each instance drives its own copy of the net
   const uintptr_t n = (uintptr_t)hash_get(drivers, decl) + 1;
   hash_put(drivers, decl, (void *)n);
   if (n == 2)
      mark(p, decl, ACCESS_RW, OBS_MULTI_DRIVER, loc);
}

static void count_driver(svsim_plan_t *p, hash_t *drivers, vlog_node_t target)
{
   if (vlog_kind(target) == V_CONCAT) {
      const int nparams = vlog_params(target);
      for (int i = 0; i < nparams; i++)
         count_driver(p, drivers, vlog_param(target, i));
   }
   else if (vlog_kind(target) == V_REF && vlog_has_ref(target)) {
      // A select drives only some of the bits: not counted
      add_driver(p, drivers, vlog_ref(target), vlog_loc(target));
   }
}

static vlog_node_t child_body(tree_t c)
{
   if (tree_kind(c) != T_BLOCK || tree_decls(c) == 0)
      return NULL;

   tree_t hier = tree_decl(c, 0);
   if (tree_kind(hier) != T_HIER || tree_subkind(hier) != T_VERILOG
       || tree_kind(tree_ref(hier)) != T_VERILOG)
      return NULL;

   return tree_vlog(tree_ref(hier));
}

static bool has_inout_port(vlog_node_t body)
{
   const int nports = vlog_ports(body);
   for (int i = 0; i < nports; i++) {
      vlog_node_t ref = vlog_port(body, i);
      if (vlog_kind(ref) != V_REF || !vlog_has_ref(ref))
         continue;

      vlog_node_t pd = vlog_ref(ref);
      if (vlog_kind(pd) == V_PORT_DECL
          && (vlog_subkind(pd) == V_PORT_INOUT
              || vlog_subkind(pd) == V_PORT_REF))
         return true;
   }

   return false;
}

static void mark_inout_actuals(svsim_plan_t *p, tree_t b, vlog_node_t body)
{
   // The actual of an inout port is a resolved net shared with the child:
   // the formals are those of the body of each child instance

   mark_ctx_t mc = { .plan = p };
   hash_t *insts = NULL;

   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t cb = child_body(tree_stmt(b, i));
      if (cb == NULL || !has_inout_port(cb))
         continue;

      if (insts == NULL) {
         insts = hash_new(64);
         const int nbs = vlog_stmts(body);
         for (int j = 0; j < nbs; j++) {
            vlog_node_t list = vlog_stmt(body, j);
            if (vlog_kind(list) != V_INST_LIST)
               continue;

            const int ninsts = vlog_stmts(list);
            for (int k = 0; k < ninsts; k++) {
               vlog_node_t inst = vlog_stmt(list, k);
               if (vlog_kind(inst) == V_MOD_INST)
                  hash_put(insts, vlog_ident(inst), inst);
            }
         }
      }

      vlog_node_t inst = hash_get(insts, tree_ident(tree_stmt(b, i)));
      if (inst == NULL)
         continue;

      const int nports = vlog_ports(cb);
      const int nconns = vlog_params(inst);
      for (int j = 0; j < nconns; j++) {
         vlog_node_t conn = vlog_param(inst, j);
         if (vlog_kind(conn) != V_PORT_CONN || !vlog_has_value(conn))
            continue;

         vlog_node_t formal = NULL;
         for (int n = 0; n < nports && formal == NULL; n++) {
            vlog_node_t ref = vlog_port(cb, n);
            if (vlog_kind(ref) != V_REF || !vlog_has_ref(ref))
               continue;
            vlog_node_t pd = vlog_ref(ref);
            if (vlog_has_ident(conn) ? vlog_ident(pd) == vlog_ident(conn)
                : n == j)
               formal = pd;
         }

         if (formal != NULL && vlog_kind(formal) == V_PORT_DECL
             && (vlog_subkind(formal) == V_PORT_INOUT
                 || vlog_subkind(formal) == V_PORT_REF))
            mark_target(&mc, vlog_value(conn), OBS_INOUT);
      }
   }

   if (insts != NULL)
      hash_free(insts);
}

static void scan_body(svsim_plan_t *p, plan_block_t *pb, vlog_node_t body)
{
   if (hset_contains(p->bodies, body))
      return;

   hset_insert(p->bodies, body);

   const int nports = vlog_ports(body);
   for (int i = 0; i < nports; i++) {
      vlog_node_t ref = vlog_port(body, i);
      if (vlog_kind(ref) != V_REF || !vlog_has_ref(ref))
         continue;

      vlog_node_t pd = vlog_ref(ref);
      if (vlog_kind(pd) != V_PORT_DECL)
         continue;

      vlog_node_t net = plan_decl(pd);
      if (net == NULL)
         continue;

      hset_insert(p->port_nets, net);

      switch (vlog_subkind(pd)) {
      case V_PORT_INOUT:
      case V_PORT_REF:
         mark(p, net, ACCESS_RW, OBS_INOUT, vlog_loc(pd));
         break;
      default:
         break;
      }
   }

   plan_block_t *owner = pb;
   while (owner->parent != NULL
          && (vlog_flags(owner->body) & VLOG_F_GEN_BODY))
      owner = owner->parent;
   plan_block_t *first_owner = hash_get(p->body_first, owner->body);
   if (first_owner != NULL)
      owner = first_owner;
   if (owner->drivers == NULL)
      owner->drivers = hash_new(MAX(16, vlog_decls(owner->body) * 2));
   hash_t *drivers = owner->drivers;
   const int ndecls = vlog_decls(body);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(body, i);
      switch (vlog_kind(d)) {
      case V_NET_DECL:
         switch (vlog_subkind(d)) {
         case V_NET_TRI:
         case V_NET_TRIAND:
         case V_NET_TRIOR:
         case V_NET_TRIREG:
         case V_NET_TRI0:
         case V_NET_TRI1:
         case V_NET_WAND:
         case V_NET_WOR:
         case V_NET_SUPPLY0:
         case V_NET_SUPPLY1:
            mark(p, d, ACCESS_RW, OBS_RESOLVED, vlog_loc(d));
            break;
         default:
            break;
         }
         if (vlog_is_real(d) || vlog_is_dynamic_type(vlog_get_type(d)))
            mark(p, d, ACCESS_RW, OBS_KERNEL_TYPE, vlog_loc(d));
         if (vlog_has_value(d)) {
            add_driver(p, drivers, d, vlog_loc(d));
            scan_tree(p, d, vlog_value(d),
                      value_is_procedural(vlog_value(d)));
         }
         break;
      case V_VAR_DECL:
         if (vlog_flags(d) & VLOG_F_USERNET)
            mark(p, d, ACCESS_RW, OBS_RESOLVED, vlog_loc(d));
         if (vlog_is_real(d) || vlog_is_dynamic_type(vlog_get_type(d))
             || vlog_sparse_is(d))
            mark(p, d, ACCESS_RW, OBS_KERNEL_TYPE, vlog_loc(d));
         // The initial value is evaluated by the kernel when the instance
         // is created, so the signals it reads must exist
         if (vlog_has_value(d))
            scan_tree(p, d, vlog_value(d), true);
         break;
      case V_TASK_DECL:
      case V_FUNC_DECL:
         if (is_uvm_hdl_dpi(d)) {
            p->has_runtime_hdl = true;
            p->has_uvm_hdl = true;
         }
         // Called from procedural code, or may be
         scan_tree(p, d, d, true);
         break;
      case V_CLASS_DECL:
         // Class methods may call into packages (e.g. UVM register backdoors)
         p->has_runtime_hdl = true;
         scan_tree(p, d, d, true);
         break;
      case V_IMPORT_DECL:
         if (vlog_has_ref(d) && vlog_kind(vlog_ref(d)) == V_PACKAGE)
            scan_pkg_for_hdl(p, vlog_ref(d));
         break;
      default:
         break;
      }
   }

   const int nstmts = vlog_stmts(body);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(body, i);
      switch (vlog_kind(s)) {
      case V_ASSIGN:
         count_driver(p, drivers, vlog_target(s));
         scan_tree(p, s, s, vlog_has_delay(s)
                   || value_is_procedural(vlog_value(s)));
         break;
      case V_ALWAYS:
         scan_tree(p, s, s, always_is_procedural(s));
         break;
      case V_INST_LIST:
      case V_GATE_INST:
      case V_UDP_TABLE:
      case V_SPECIFY:
         // Only hierarchical references are observers here
         scan_tree(p, s, s, false);
         break;
      case V_IF_GENERATE:
      case V_FOR_GENERATE:
      case V_GEN_BLOCK:
         break;   // Separate blocks in the elaborated tree
      default:
         scan_tree(p, s, s, true);
         break;
      }
   }
}

////////////////////////////////////////////////////////////////////////////
// Instances

static void walk_block(svsim_plan_t *p, tree_t b, const char *ppath,
                       plan_block_t *parent, bool parent_vhdl, bool top)
{
   if (tree_kind(b) != T_BLOCK || tree_decls(b) == 0)
      return;

   tree_t hier = tree_decl(b, 0);
   if (tree_kind(hier) != T_HIER)
      return;

   LOCAL_TEXT_BUF tb = tb_new();
   if (ppath != NULL) {
      tb_cat(tb, ppath);
      tb_append(tb, '.');
   }
   access_normalise(istr(tree_ident(b)), tb);

   const bool is_vlog = tree_subkind(hier) == T_VERILOG
      && tree_kind(tree_ref(hier)) == T_VERILOG;

   if (is_vlog) {
      vlog_node_t body = tree_vlog(tree_ref(hier));

      plan_block_t *pb = xcalloc(sizeof(plan_block_t));
      pb->block = b;
      pb->body  = body;
      pb->path  = xstrdup(tb_get(tb));
      pb->top   = top;
      pb->mixed = parent_vhdl;
      pb->shim  = find_vhdl_shim_entity(b) != NULL;
      pb->iface = !!(vlog_flags(body) & VLOG_F_INTERFACE);
      pb->parent = parent;

      APUSH(p->blocks, pb);
      hash_put(p->block_map, b, pb);

      plan_block_t *first = hash_get(p->body_first, body);
      if (first == NULL)
         hash_put(p->body_first, body, pb);
      else {
         pb->next_same_body = first->next_same_body;
         first->next_same_body = pb;
      }

      if (first == NULL) {
         scan_body(p, pb, body);
         mark_inout_actuals(p, b, body);
      }
   }

   plan_block_t *self = is_vlog ? p->blocks.items[p->blocks.count - 1] : NULL;

   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++)
      walk_block(p, tree_stmt(b, i), tb_get(tb), self, !is_vlog, false);
}

static bool path_ends_with(const char *path, const char *suffix)
{
   const size_t plen = strlen(path), slen = strlen(suffix);
   if (plen < slen || strcmp(path + plen - slen, suffix) != 0)
      return false;

   return plen == slen || path[plen - slen - 1] == '.';
}

static bool same_source_decl(vlog_node_t a, vlog_node_t b)
{
   // The same declaration in two bodies of one module, such as two
   // specialisations with different parameters
   return a == b || (vlog_kind(a) == vlog_kind(b)
                     && vlog_ident(a) == vlog_ident(b)
                     && loc_eq(vlog_loc(a), vlog_loc(b)));
}

typedef struct {
   vlog_node_t decl;
   vlog_node_t body;
} href_twin_t;

static void resolve_hrefs(svsim_plan_t *p)
{
   // A hierarchical reference makes its target visible in the instances
   // whose path ends with the names of its prefix, or if none does (a
   // name relative to an enclosing module, an interface port) in every
   // instance of the body which declares it.  The reference is bound to
   // the declaration in one body of the module only: a body shared by
   // instances whose children are different specialisations names the
   // child of one of them.  So the same declaration in every other body
   // of the module is a target too.

   if (p->hrefs.count == 0)
      return;

   const int ntargets = p->hrefs.count;
   hash_t *by_name = hash_new(ntargets * 2);   // Name -> first href + 1
   int *next = xcalloc_array(ntargets, sizeof(int));
   for (int i = 0; i < ntargets; i++) {
      ident_t name = vlog_ident(p->hrefs.items[i].decl);
      next[i] = (intptr_t)hash_get(by_name, name);
      hash_put(by_name, name, (void *)(intptr_t)(i + 1));
   }

   A(href_twin_t) *twins = xcalloc_array(ntargets, sizeof(*twins));
   for (int i = 0; i < p->blocks.count; i++) {
      const plan_block_t *pb = p->blocks.items[i];
      if (hash_get(p->body_first, pb->body) != pb)
         continue;

      const int ndecls = vlog_decls(pb->body);
      for (int j = 0; j < ndecls; j++) {
         vlog_node_t d = vlog_decl(pb->body, j);
         if (plan_decl(d) != d)
            continue;

         intptr_t k = (intptr_t)hash_get(by_name, vlog_ident(d));
         for (; k != 0; k = next[k - 1]) {
            if (same_source_decl(d, p->hrefs.items[k - 1].decl)) {
               href_twin_t t = { d, pb->body };
               APUSH(twins[k - 1], t);
            }
         }
      }
   }

   for (int i = 0; i < ntargets; i++) {
      href_t *h = &(p->hrefs.items[i]);

      int matched = 0;
      if (h->suffix != NULL) {
         for (int j = 0; j < twins[i].count; j++) {
            const href_twin_t *t = &(twins[i].items[j]);
            for (plan_block_t *pb = hash_get(p->body_first, t->body);
                 pb != NULL; pb = pb->next_same_body) {
               if (!path_ends_with(pb->path, h->suffix))
                  continue;

               if (pb->marks == NULL)
                  pb->marks = hash_new(16);
               mark_in(p, pb->marks, t->decl, h->level, h->kind, &(h->loc));
               matched++;
            }
         }
      }

      if (matched == 0) {
         mark(p, h->decl, h->level, h->kind, &(h->loc));
         for (int j = 0; j < twins[i].count; j++)
            mark(p, twins[i].items[j].decl, h->level, h->kind, &(h->loc));
      }

      ACLEAR(twins[i]);
   }

   free(twins);
   free(next);
   hash_free(by_name);
}

static void resolve_hdl_paths(svsim_plan_t *p)
{
   // A constant uvm_hdl_* path names the signal in the instance with the
   // longest path that is a prefix of it

   for (int i = 0; i < p->hdl_paths.count; i++) {
      const hdl_path_t *hp = &(p->hdl_paths.items[i]);

      plan_block_t *best = NULL;
      size_t best_len = 0;
      for (int j = 0; j < p->blocks.count; j++) {
         plan_block_t *pb = p->blocks.items[j];
         const size_t len = strlen(pb->path);
         if (len > best_len && strncmp(hp->path, pb->path, len) == 0
             && hp->path[len] == '.') {
            best = pb;
            best_len = len;
         }
      }

      if (best == NULL)
         continue;

      const char *name = hp->path + best_len + 1;
      const size_t nlen = strcspn(name, ".[");

      const int ndecls = vlog_decls(best->body);
      for (int j = 0; j < ndecls; j++) {
         vlog_node_t d = vlog_decl(best->body, j);
         switch (vlog_kind(d)) {
         case V_NET_DECL:
         case V_VAR_DECL:
         case V_PORT_DECL:
            if (strlen(istr(vlog_ident(d))) == nlen
                && strncasecmp(istr(vlog_ident(d)), name, nlen) == 0) {
               if (best->marks == NULL)
                  best->marks = hash_new(16);
               mark_in(p, best->marks, d, hp->level, OBS_HDL_PATH,
                       &(hp->loc));
            }
            break;
         default:
            break;
         }
      }
   }
}

static bool inout_obs_has_write(const svsim_plan_t *p, const plan_block_t *pb,
                                vlog_node_t decl)
{
   if (decl == NULL)
      return false;
   const obs_t *o = hash_get(p->obs, decl);
   if (o != NULL && o->ext_write)
      return true;
   if (pb != NULL && pb->marks != NULL) {
      o = hash_get(pb->marks, decl);
      if (o != NULL && o->ext_write)
         return true;
   }
   return false;
}

static bool inout_is_plain_wire(vlog_node_t net, bool allow_vec)
{
   if (net == NULL || vlog_kind(net) != V_NET_DECL
       || vlog_subkind(net) != V_NET_WIRE || vlog_has_value(net))
      return false;
   if (vlog_has_type(net)) {
      vlog_node_t t = vlog_type(net);
      if (t != NULL && vlog_kind(t) == V_TYPE_DECL
          && (vlog_flags(t) & VLOG_F_NETTYPE))
         return false;
   }
   if (vlog_ranges(net) > 0)
      return false;
   if (!allow_vec && (vlog_size(net) != 1 || vlog_width(net) != 1))
      return false;
   return true;
}

typedef struct {
   uint32_t whole_cnt;
   bool     bad;
   ihash_t *bit_cnt;   // (uint64_t)(lsb_bit + 1) -> count
   uint32_t nbits;
} sig_drv_info_t;

typedef struct _pb_child_node {
   plan_block_t          *child;
   struct _pb_child_node *next;
} pb_child_node_t;

typedef struct {
   hash_t *drv_map;       // vlog_node_t net_decl -> sig_drv_info_t *
   hash_t *net_to_port;   // vlog_node_t net_decl -> V_PORT_DECL
   bool    has_wildcard;
} parent_drv_cache_t;

static sig_drv_info_t *drv_info_get(hash_t *map, vlog_node_t net)
{
   sig_drv_info_t *di = hash_get(map, net);
   if (di == NULL) {
      di = xcalloc(sizeof(sig_drv_info_t));
      hash_put(map, net, di);
   }
   return di;
}

static void drv_info_add_bit(sig_drv_info_t *di, int64_t bit)
{
   if (di->bit_cnt == NULL)
      di->bit_cnt = ihash_new(8);
   const uint64_t key = (uint64_t)bit + 1u;
   uintptr_t c = (uintptr_t)ihash_get(di->bit_cnt, key);
   if (c == 0)
      di->nbits++;
   ihash_put(di->bit_cnt, key, (void *)(c + 1u));
}

static uint32_t drv_info_bit_cnt(const sig_drv_info_t *di, int64_t bit)
{
   if (di->bit_cnt == NULL)
      return 0;
   return (uint32_t)(uintptr_t)ihash_get(di->bit_cnt, (uint64_t)bit + 1u);
}

static vlog_node_t inout_norm_net(vlog_node_t d)
{
   if (d != NULL && vlog_kind(d) == V_PORT_DECL && vlog_has_ref(d))
      return vlog_ref(d);
   return d;
}

static bool inout_canonical_bit(vlog_node_t net, int64_t idx,
                                int64_t *lsb_bit_out)
{
   if (net == NULL || !vlog_has_type(net) || vlog_ranges(net) != 0)
      return false;
   vlog_node_t type = vlog_get_type(net);
   if (type == NULL || vlog_ranges(type) != 1)
      return false;
   int64_t left = 0, right = 0;
   if (!vlog_bounds(vlog_range(type, 0), &left, &right))
      return false;
   const uint64_t width = vlog_width(net);
   const uint64_t span = left >= right
      ? (uint64_t)left - (uint64_t)right
      : (uint64_t)right - (uint64_t)left;
   if (width == 0 || span != width - 1u)
      return false;
   if (left >= right) {
      if (idx < right || idx > left)
         return false;
      *lsb_bit_out = idx - right;
   }
   else {
      if (idx < left || idx > right)
         return false;
      *lsb_bit_out = right - idx;
   }
   return true;
}

static void drv_mark_bad_cb(vlog_node_t v, void *arg)
{
   hash_t *drv_map = arg;
   if (vlog_kind(v) == V_REF && vlog_has_ref(v)) {
      vlog_node_t d = inout_norm_net(vlog_ref(v));
      if (d != NULL && vlog_kind(d) == V_NET_DECL)
         drv_info_get(drv_map, d)->bad = true;
   }
}

static void drv_record_expr(hash_t *drv_map, vlog_node_t expr, bool plain_ok)
{
   if (expr == NULL)
      return;
   if (plain_ok && vlog_kind(expr) == V_REF && vlog_has_ref(expr)) {
      vlog_node_t d = inout_norm_net(vlog_ref(expr));
      if (d != NULL && vlog_kind(d) == V_NET_DECL)
         drv_info_get(drv_map, d)->whole_cnt++;
      return;
   }
   if (plain_ok && vlog_kind(expr) == V_BIT_SELECT
       && vlog_params(expr) == 1
       && vlog_width(expr) == 1
       && vlog_kind(vlog_value(expr)) == V_REF
       && vlog_has_ref(vlog_value(expr))) {
      int64_t idx = 0, bit = 0;
      vlog_node_t d = inout_norm_net(vlog_ref(vlog_value(expr)));
      if (d != NULL && vlog_kind(d) == V_NET_DECL
          && vlog_get_const(vlog_param(expr, 0), &idx)
          && inout_canonical_bit(d, idx, &bit)) {
         drv_info_add_bit(drv_info_get(drv_map, d), bit);
         return;
      }
   }
   vlog_visit_only(expr, drv_mark_bad_cb, drv_map, V_REF);
}

static bool inout_is_bidir_gate(vlog_node_t s)
{
   switch (vlog_subkind(s)) {
   case V_GATE_TRAN:
   case V_GATE_TRANIF0:
   case V_GATE_TRANIF1:
   case V_GATE_RTRAN:
   case V_GATE_RTRANIF0:
   case V_GATE_RTRANIF1:
   case V_GATE_ALIAS:
      return true;
   default:
      return false;
   }
}

typedef struct {
   vlog_node_t net;
   bool        found;
} inout_mentions_t;

static void inout_mentions_cb(vlog_node_t v, void *arg)
{
   inout_mentions_t *m = arg;
   if (!m->found && vlog_kind(v) == V_REF && vlog_has_ref(v)
       && inout_norm_net(vlog_ref(v)) == m->net)
      m->found = true;
}

static bool inout_expr_mentions_net(vlog_node_t expr, vlog_node_t net)
{
   if (expr == NULL || net == NULL)
      return false;
   inout_mentions_t m = { .net = net, .found = false };
   vlog_visit_only(expr, inout_mentions_cb, &m, V_REF);
   return m.found;
}

static void drv_proc_write_cb(vlog_node_t v, void *arg)
{
   hash_t *drv_map = arg;
   switch (vlog_kind(v)) {
   case V_BASSIGN:
   case V_NBASSIGN:
   case V_OP_ASSIGN:
   case V_FORCE:
   case V_RELEASE:
   case V_DEASSIGN:
   case V_ASSIGN:
      if (vlog_has_target(v))
         drv_record_expr(drv_map, vlog_target(v), false);
      break;
   case V_SYS_TCALL:
      if (vlog_has_ident(v)) {
         const char *name = istr(vlog_ident(v));
         vlog_node_t tgt = NULL;
         if ((strcmp(name, "$readmemh") == 0
              || strcmp(name, "$readmemb") == 0) && vlog_params(v) >= 2)
            tgt = vlog_param(v, 1);
         else if (strcmp(name, "$deposit") == 0 && vlog_params(v) >= 1)
            tgt = vlog_param(v, 0);
         if (tgt != NULL)
            drv_record_expr(drv_map, tgt, false);
      }
      break;
   default:
      break;
   }
}

static void drv_has_wildcard_cb(vlog_node_t v, void *arg)
{
   bool *found = arg;
   if (!*found && vlog_kind(v) == V_PORT_CONN
       && (vlog_flags(v) & VLOG_F_WILDCARD))
      *found = true;
}

static bool drv_mark_shared_gen_bad(plan_block_t *gb, hash_t *drv_map,
                                    hash_t *child_lists)
{
   bool found_wc = false;
   vlog_visit_only(gb->body, drv_mark_bad_cb, drv_map, V_REF);
   vlog_visit_only(gb->body, drv_has_wildcard_cb, &found_wc, V_PORT_CONN);
   for (pb_child_node_t *cn = hash_get(child_lists, gb);
        cn != NULL; cn = cn->next) {
      plan_block_t *cpb = cn->child;
      if (vlog_flags(cpb->body) & VLOG_F_GEN_BODY) {
         if (drv_mark_shared_gen_bad(cpb, drv_map, child_lists))
            found_wc = true;
      }
      else {
         const int ndecls = tree_decls(cpb->block);
         for (int i = 0; i < ndecls; i++) {
            tree_t td = tree_decl(cpb->block, i);
            if (tree_kind(td) != T_VERILOG)
               continue;
            vlog_node_t pm = tree_vlog(td);
            if (vlog_kind(pm) == V_PORT_MAP && vlog_has_value(pm))
               vlog_visit_only(vlog_value(pm), drv_mark_bad_cb, drv_map, V_REF);
         }
      }
   }
   return found_wc;
}

static void mark_all_scope_nets_driven(vlog_node_t scope, hset_t *out)
{
   const int ndecls = vlog_decls(scope);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(scope, i);
      if (vlog_kind(d) == V_NET_DECL)
         hset_insert(out, d);
   }
}

static bool collect_driven_nets_pb(plan_block_t *pb, hash_t *child_lists,
                                   hash_t *driven_cache, hset_t *out,
                                   hash_t *active);

static hset_t *get_child_driven_nets(plan_block_t *cpb, hash_t *child_lists,
                                     hash_t *driven_cache, hash_t *active)
{
   const bool is_leaf = (hash_get(child_lists, cpb) == NULL);
   const void *dkey = is_leaf ? (const void *)cpb->body : (const void *)cpb;
   hset_t *res = hash_get(driven_cache, dkey);
   if (res != NULL)
      return res;
   if (hash_get(active, cpb) != NULL)
      return NULL;
   res = hset_new(16);
   hash_put(active, cpb, (void *)1);
   collect_driven_nets_pb(cpb, child_lists, driven_cache, res, active);
   hash_delete(active, cpb);
   hash_put(driven_cache, dkey, res);
   return res;
}

static void driven_mark_cb(vlog_node_t v, void *arg)
{
   hset_t *out = arg;
   if (vlog_kind(v) == V_REF && vlog_has_ref(v)) {
      vlog_node_t d = inout_norm_net(vlog_ref(v));
      if (d != NULL && vlog_kind(d) == V_NET_DECL)
         hset_insert(out, d);
   }
}

static void driven_proc_write_cb(vlog_node_t v, void *arg)
{
   hset_t *out = arg;
   switch (vlog_kind(v)) {
   case V_BASSIGN:
   case V_NBASSIGN:
   case V_OP_ASSIGN:
   case V_FORCE:
   case V_RELEASE:
   case V_DEASSIGN:
   case V_ASSIGN:
      if (vlog_has_target(v))
         vlog_visit_only(vlog_target(v), driven_mark_cb, out, V_REF);
      break;
   case V_SYS_TCALL:
      if (vlog_has_ident(v)) {
         const char *name = istr(vlog_ident(v));
         vlog_node_t tgt = NULL;
         if ((strcmp(name, "$readmemh") == 0
              || strcmp(name, "$readmemb") == 0) && vlog_params(v) >= 2)
            tgt = vlog_param(v, 1);
         else if (strcmp(name, "$deposit") == 0 && vlog_params(v) >= 1)
            tgt = vlog_param(v, 0);
         if (tgt != NULL)
            vlog_visit_only(tgt, driven_mark_cb, out, V_REF);
      }
      break;
   default:
      break;
   }
}

static bool collect_shared_gen_driven(plan_block_t *gb, hash_t *child_lists,
                                      hset_t *out)
{
   bool found_wc = false;
   vlog_visit_only(gb->body, driven_mark_cb, out, V_REF);
   vlog_visit_only(gb->body, drv_has_wildcard_cb, &found_wc, V_PORT_CONN);
   for (pb_child_node_t *cn = hash_get(child_lists, gb);
        cn != NULL; cn = cn->next) {
      plan_block_t *cpb = cn->child;
      if (vlog_flags(cpb->body) & VLOG_F_GEN_BODY) {
         if (collect_shared_gen_driven(cpb, child_lists, out))
            found_wc = true;
      }
      else {
         const int ndecls = tree_decls(cpb->block);
         for (int i = 0; i < ndecls; i++) {
            tree_t td = tree_decl(cpb->block, i);
            if (tree_kind(td) != T_VERILOG)
               continue;
            vlog_node_t pm = tree_vlog(td);
            if (vlog_kind(pm) == V_PORT_MAP && vlog_has_value(pm))
               vlog_visit_only(vlog_value(pm), driven_mark_cb, out, V_REF);
         }
      }
   }
   return found_wc;
}

static bool collect_driven_nets_pb(plan_block_t *pb, hash_t *child_lists,
                                   hash_t *driven_cache, hset_t *out,
                                   hash_t *active)
{
   bool found_wc = false;
   vlog_node_t scope = pb->body;
   const int ndecls = vlog_decls(scope);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(scope, i);
      if (vlog_kind(d) == V_TASK_DECL || vlog_kind(d) == V_FUNC_DECL
          || vlog_kind(d) == V_CLASS_DECL)
         vlog_visit(d, driven_proc_write_cb, out);
   }

   const int nstmts = vlog_stmts(scope);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(scope, i);
      switch (vlog_kind(s)) {
      case V_ASSIGN:
      case V_UDP_TABLE:
      case V_FORCE:
      case V_RELEASE:
      case V_DEASSIGN:
         if (vlog_has_target(s))
            vlog_visit_only(vlog_target(s), driven_mark_cb, out, V_REF);
         break;
      case V_GATE_INST:
         if (vlog_has_target(s))
            vlog_visit_only(vlog_target(s), driven_mark_cb, out, V_REF);
         if (inout_is_bidir_gate(s)) {
            const int np = vlog_params(s);
            for (int j = 0; j < np; j++)
               vlog_visit_only(vlog_param(s, j), driven_mark_cb, out, V_REF);
         }
         break;
      case V_IF_GENERATE:
      case V_FOR_GENERATE:
      case V_GEN_BLOCK:
         break;
      case V_INST_LIST:
         {
            const int ninst = vlog_stmts(s);
            for (int k = 0; k < ninst; k++) {
               vlog_node_t inst = vlog_stmt(s, k);
               if (vlog_kind(inst) != V_MOD_INST)
                  continue;
               bool has_cpb = false;
               for (pb_child_node_t *cn = hash_get(child_lists, pb);
                    cn != NULL; cn = cn->next) {
                  if (!(vlog_flags(cn->child->body) & VLOG_F_GEN_BODY)
                      && tree_ident(cn->child->block) == vlog_ident(inst)) {
                     has_cpb = true;
                     break;
                  }
               }
               if (!has_cpb || vlog_ranges(inst) > 0) {
                  const int nconns = vlog_params(inst);
                  for (int j = 0; j < nconns; j++) {
                     vlog_node_t conn = vlog_param(inst, j);
                     if (vlog_kind(conn) != V_PORT_CONN)
                        continue;
                     if (vlog_flags(conn) & VLOG_F_WILDCARD) {
                        found_wc = true;
                        mark_all_scope_nets_driven(scope, out);
                        continue;
                     }
                     if (vlog_has_value(conn))
                        vlog_visit_only(vlog_value(conn), driven_mark_cb, out,
                                        V_REF);
                  }
               }
            }
         }
         break;
      case V_ALWAYS:
      case V_INITIAL:
      case V_FINAL:
         vlog_visit(s, driven_proc_write_cb, out);
         break;
      default:
         break;
      }
   }

   for (pb_child_node_t *cn = hash_get(child_lists, pb);
        cn != NULL; cn = cn->next) {
      plan_block_t *cpb = cn->child;
      if (vlog_flags(cpb->body) & VLOG_F_GEN_BODY) {
         if (vlog_flags(cpb->body) & VLOG_F_GEN_SHARED) {
            if (collect_shared_gen_driven(cpb, child_lists, out)) {
               found_wc = true;
               mark_all_scope_nets_driven(scope, out);
            }
         }
         else if (collect_driven_nets_pb(cpb, child_lists, driven_cache, out,
                                         active)) {
            found_wc = true;
            mark_all_scope_nets_driven(scope, out);
         }
         continue;
      }
      hset_t *gdriven = NULL;
      bool gdriven_loaded = false;
      const int cdecls = tree_decls(cpb->block);
      for (int i = 0; i < cdecls; i++) {
         tree_t td = tree_decl(cpb->block, i);
         if (tree_kind(td) != T_VERILOG)
            continue;
         vlog_node_t pm = tree_vlog(td);
         if (vlog_kind(pm) != V_PORT_MAP || !vlog_has_ref(pm)
             || !vlog_has_value(pm))
            continue;
         vlog_node_t formal = vlog_ref(pm);
         vlog_node_t actual = vlog_value(pm);
         if (vlog_kind(formal) != V_PORT_DECL
             || vlog_subkind(formal) != V_PORT_INPUT) {
            vlog_visit_only(actual, driven_mark_cb, out, V_REF);
         }
         else {
            if (!gdriven_loaded) {
               gdriven = get_child_driven_nets(cpb, child_lists, driven_cache,
                                               active);
               gdriven_loaded = true;
            }
            vlog_node_t fnet = inout_norm_net(formal);
            if (gdriven == NULL || (fnet != NULL && hset_contains(gdriven, fnet)))
               vlog_visit_only(actual, driven_mark_cb, out, V_REF);
         }
      }
   }
   return found_wc;
}

static void drv_scan_pb(plan_block_t *pb, parent_drv_cache_t *pc,
                        hash_t *child_lists, hash_t *driven_cache)
{
   vlog_node_t scope = pb->body;
   const int ndecls = vlog_decls(scope);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(scope, i);
      if (vlog_kind(d) == V_NET_DECL && vlog_has_value(d)) {
         // Skip V_PORT_INPUT default values
         vlog_node_t pd = hash_get(pc->net_to_port, d);
         if (pd == NULL || vlog_subkind(pd) != V_PORT_INPUT)
            drv_info_get(pc->drv_map, d)->bad = true;
      }
      else if (vlog_kind(d) == V_TASK_DECL || vlog_kind(d) == V_FUNC_DECL) {
         vlog_visit(d, drv_proc_write_cb, pc->drv_map);
      }
   }

   hash_t *local_cpb_map = hash_new(32);
   for (pb_child_node_t *cn = hash_get(child_lists, pb);
        cn != NULL; cn = cn->next) {
      if (!(vlog_flags(cn->child->body) & VLOG_F_GEN_BODY))
         hash_put(local_cpb_map, tree_ident(cn->child->block), cn->child);
   }

   const int nstmts = vlog_stmts(scope);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(scope, i);
      switch (vlog_kind(s)) {
      case V_ASSIGN:
         {
            const bool plain = !vlog_has_delay(s) && vlog_params(s) == 0;
            drv_record_expr(pc->drv_map, vlog_target(s), plain);
         }
         break;
      case V_GATE_INST:
         if (vlog_has_target(s))
            drv_record_expr(pc->drv_map, vlog_target(s), false);
         if (inout_is_bidir_gate(s)) {
            const int np = vlog_params(s);
            for (int j = 0; j < np; j++)
               drv_record_expr(pc->drv_map, vlog_param(s, j), false);
         }
         break;
      case V_UDP_TABLE:
      case V_FORCE:
      case V_RELEASE:
      case V_DEASSIGN:
         if (vlog_has_target(s))
            drv_record_expr(pc->drv_map, vlog_target(s), false);
         break;
      case V_INST_LIST:
         {
            const int ninst = vlog_stmts(s);
            for (int k = 0; k < ninst; k++) {
               vlog_node_t inst = vlog_stmt(s, k);
               if (vlog_kind(inst) != V_MOD_INST)
                  continue;
               plan_block_t *cpb = hash_get(local_cpb_map, vlog_ident(inst));
               if (cpb != NULL && vlog_ranges(inst) == 0)
                  continue;   // Handled via elaborated V_PORT_MAPs below
               const int nconns = vlog_params(inst);
               for (int j = 0; j < nconns; j++) {
                  vlog_node_t conn = vlog_param(inst, j);
                  if (vlog_kind(conn) != V_PORT_CONN)
                     continue;
                  if (vlog_flags(conn) & VLOG_F_WILDCARD) {
                     pc->has_wildcard = true;
                     continue;
                  }
                  if (vlog_has_value(conn))
                     drv_record_expr(pc->drv_map, vlog_value(conn), false);
               }
            }
         }
         break;
      case V_IF_GENERATE:
      case V_FOR_GENERATE:
      case V_GEN_BLOCK:
         break;   // Separate elaborated VLOG_F_GEN_BODY blocks
      case V_ALWAYS:
      case V_INITIAL:
      case V_FINAL:
         vlog_visit(s, drv_proc_write_cb, pc->drv_map);
         break;
      default:
         break;
      }
   }
   hash_free(local_cpb_map);

   for (pb_child_node_t *cn = hash_get(child_lists, pb);
        cn != NULL; cn = cn->next) {
      plan_block_t *cpb = cn->child;
      if (vlog_flags(cpb->body) & VLOG_F_GEN_BODY) {
         if (vlog_flags(cpb->body) & VLOG_F_GEN_SHARED) {
            if (drv_mark_shared_gen_bad(cpb, pc->drv_map, child_lists))
               pc->has_wildcard = true;
         }
         else
            drv_scan_pb(cpb, pc, child_lists, driven_cache);
         continue;
      }

      hash_t *cd_active = NULL;
      hset_t *cd_driven = NULL;
      bool cd_loaded = false;
      const int cdecls = tree_decls(cpb->block);
      for (int i = 0; i < cdecls; i++) {
         tree_t td = tree_decl(cpb->block, i);
         if (tree_kind(td) != T_VERILOG)
            continue;
         vlog_node_t pm = tree_vlog(td);
         if (vlog_kind(pm) != V_PORT_MAP || !vlog_has_ref(pm)
             || !vlog_has_value(pm))
            continue;
         vlog_node_t formal = vlog_ref(pm);
         vlog_node_t actual = vlog_value(pm);
         if (vlog_kind(formal) != V_PORT_DECL) {
            drv_record_expr(pc->drv_map, actual, false);
            continue;
         }
         const v_port_kind_t fdir = vlog_subkind(formal);
         if (fdir == V_PORT_OUTPUT || fdir == V_PORT_INOUT
             || fdir == V_PORT_REF)
            drv_record_expr(pc->drv_map, actual, true);
         else if (fdir == V_PORT_INPUT) {
            if (!cd_loaded) {
               cd_active = hash_new(8);
               cd_driven = get_child_driven_nets(cpb, child_lists,
                                                 driven_cache, cd_active);
               hash_free(cd_active);
               cd_loaded = true;
            }
            vlog_node_t fnet = inout_norm_net(formal);
            if (cd_driven == NULL
                || (fnet != NULL && hset_contains(cd_driven, fnet)))
               drv_record_expr(pc->drv_map, actual, false);
         }
      }
   }
}

static parent_drv_cache_t *get_parent_drv_cache(svsim_plan_t *p,
                                                plan_block_t *pb,
                                                hash_t *cache,
                                                hash_t *child_lists,
                                                hash_t *driven_cache)
{
   parent_drv_cache_t *pc = hash_get(cache, pb);
   if (pc != NULL)
      return pc;

   pc = xcalloc(sizeof(parent_drv_cache_t));
   pc->drv_map      = hash_new(64);
   pc->net_to_port  = hash_new(32);

   const int nports = vlog_ports(pb->body);
   for (int i = 0; i < nports; i++) {
      vlog_node_t pr = vlog_port(pb->body, i);
      if (vlog_kind(pr) == V_REF && vlog_has_ref(pr)) {
         vlog_node_t pd = vlog_ref(pr);
         if (vlog_kind(pd) == V_PORT_DECL && vlog_has_ref(pd))
            hash_put(pc->net_to_port, vlog_ref(pd), pd);
      }
   }

   drv_scan_pb(pb, pc, child_lists, driven_cache);
   hash_put(cache, pb, pc);
   (void)p;
   return pc;
}

static bool inout_verify_sole_up(svsim_plan_t *p, plan_block_t *child,
                                 vlog_node_t formal, int64_t carried_bit,
                                 hash_t *cache, hash_t *child_lists,
                                 hash_t *driven_cache, int depth)
{
   if (depth > 32 || child == NULL || child->top || child->mixed
       || child->shim || child->iface || child->parent == NULL)
      return false;

   plan_block_t *mod_parent = child->parent;
   while (mod_parent != NULL
          && (vlog_flags(mod_parent->body) & VLOG_F_GEN_BODY)) {
      if (vlog_flags(mod_parent->body) & VLOG_F_GEN_SHARED)
         return false;
      mod_parent = mod_parent->parent;
   }
   if (mod_parent == NULL || mod_parent->mixed || mod_parent->shim
       || mod_parent->iface)
      return false;
   const vlog_kind_t pk = vlog_kind(mod_parent->body);
   if (pk != V_INST_BODY && pk != V_MODULE)
      return false;

   parent_drv_cache_t *pc = get_parent_drv_cache(p, mod_parent, cache,
                                                 child_lists, driven_cache);
   if (pc->has_wildcard)
      return false;

   vlog_node_t pm = NULL;
   const int ndecls = tree_decls(child->block);
   for (int i = 0; i < ndecls; i++) {
      tree_t td = tree_decl(child->block, i);
      if (tree_kind(td) != T_VERILOG)
         continue;
      vlog_node_t d = tree_vlog(td);
      if (vlog_kind(d) == V_PORT_MAP && vlog_has_ref(d)
          && vlog_ref(d) == formal) {
         pm = d;
         break;
      }
   }
   if (pm == NULL || !vlog_has_value(pm))
      return true;   // Unconnected: no external driver

   vlog_node_t actual = vlog_value(pm);
   vlog_node_t sig = NULL;
   int64_t bit = carried_bit;

   if (vlog_kind(actual) == V_REF && vlog_has_ref(actual)) {
      sig = inout_norm_net(vlog_ref(actual));
      if (carried_bit >= 0 && vlog_width(sig) != vlog_width(formal))
         return false;
   }
   else if (vlog_kind(actual) == V_BIT_SELECT && carried_bit < 0
            && vlog_params(actual) == 1
            && vlog_width(actual) == 1
            && vlog_kind(vlog_value(actual)) == V_REF
            && vlog_has_ref(vlog_value(actual))) {
      int64_t idx = 0, cbit = 0;
      if (!vlog_get_const(vlog_param(actual, 0), &idx))
         return false;
      sig = inout_norm_net(vlog_ref(vlog_value(actual)));
      if (!inout_canonical_bit(sig, idx, &cbit))
         return false;
      bit = cbit;
   }
   else
      return false;

   if (!inout_is_plain_wire(sig, bit >= 0))
      return false;
   if (inout_obs_has_write(p, mod_parent, sig))
      return false;

   const sig_drv_info_t *di = hash_get(pc->drv_map, sig);
   if (di == NULL || di->bad)
      return false;

   const uint32_t total = bit < 0
      ? (di->whole_cnt + di->nbits)
      : (di->whole_cnt + drv_info_bit_cnt(di, bit));
   if (total != 1u)
      return false;

   vlog_node_t pport = hash_get(pc->net_to_port, sig);
   if (pport == NULL)
      return true;   // Local wire with no other driver

   if (inout_obs_has_write(p, mod_parent, pport))
      return false;

   const v_port_kind_t pdir = vlog_subkind(pport);
   if (pdir == V_PORT_OUTPUT) {
      if (mod_parent->top)
         return true;
      return inout_verify_sole_up(p, mod_parent, pport, bit, cache,
                                  child_lists, driven_cache, depth + 1);
   }
   if (pdir == V_PORT_INOUT) {
      if (mod_parent->top)
         return false;
      return inout_verify_sole_up(p, mod_parent, pport, bit, cache,
                                  child_lists, driven_cache, depth + 1);
   }
   return false;   // V_PORT_INPUT or V_PORT_REF
}

typedef struct {
   vlog_node_t net;
   bool       *bad;
} inout_proc_write_t;

static void inout_proc_write_cb(vlog_node_t v, void *arg)
{
   inout_proc_write_t *pw = arg;
   if (*pw->bad)
      return;
   switch (vlog_kind(v)) {
   case V_BASSIGN:
   case V_NBASSIGN:
   case V_OP_ASSIGN:
   case V_FORCE:
   case V_RELEASE:
   case V_DEASSIGN:
   case V_ASSIGN:
      if (vlog_has_target(v)
          && inout_expr_mentions_net(vlog_target(v), pw->net))
         *pw->bad = true;
      break;
   case V_SYS_TCALL:
      if (vlog_has_ident(v)) {
         const char *name = istr(vlog_ident(v));
         if ((strcmp(name, "$readmemh") == 0
              || strcmp(name, "$readmemb") == 0) && vlog_params(v) >= 2
             && inout_expr_mentions_net(vlog_param(v, 1), pw->net))
            *pw->bad = true;
         else if (strcmp(name, "$deposit") == 0 && vlog_params(v) >= 1
                  && inout_expr_mentions_net(vlog_param(v, 0), pw->net))
            *pw->bad = true;
      }
      break;
   default:
      break;
   }
}

static bool inout_shared_gen_mentions(plan_block_t *gb, vlog_node_t net,
                                      hash_t *child_lists)
{
   if (inout_expr_mentions_net(gb->body, net))
      return true;
   bool found_wc = false;
   vlog_visit_only(gb->body, drv_has_wildcard_cb, &found_wc, V_PORT_CONN);
   if (found_wc)
      return true;
   for (pb_child_node_t *cn = hash_get(child_lists, gb);
        cn != NULL; cn = cn->next) {
      plan_block_t *cpb = cn->child;
      if (vlog_flags(cpb->body) & VLOG_F_GEN_BODY) {
         if (inout_shared_gen_mentions(cpb, net, child_lists))
            return true;
      }
      else {
         const int ndecls = tree_decls(cpb->block);
         for (int i = 0; i < ndecls; i++) {
            tree_t td = tree_decl(cpb->block, i);
            if (tree_kind(td) != T_VERILOG)
               continue;
            vlog_node_t pm = tree_vlog(td);
            if (vlog_kind(pm) == V_PORT_MAP && vlog_has_value(pm)
                && inout_expr_mentions_net(vlog_value(pm), net))
               return true;
         }
      }
   }
   return false;
}

static void inout_scan_internal(plan_block_t *pb, vlog_node_t net,
                                hash_t *child_lists, int *n_assign, bool *bad)
{
   if (*bad)
      return;
   vlog_node_t scope = pb->body;
   const int ndecls = vlog_decls(scope);
   for (int i = 0; i < ndecls && !*bad; i++) {
      vlog_node_t d = vlog_decl(scope, i);
      if (vlog_kind(d) == V_TASK_DECL || vlog_kind(d) == V_FUNC_DECL) {
         inout_proc_write_t pw = { .net = net, .bad = bad };
         vlog_visit(d, inout_proc_write_cb, &pw);
      }
   }

   const int nstmts = vlog_stmts(scope);
   for (int i = 0; i < nstmts && !*bad; i++) {
      vlog_node_t s = vlog_stmt(scope, i);
      switch (vlog_kind(s)) {
      case V_ASSIGN:
         {
            vlog_node_t tgt = vlog_target(s);
            if (vlog_kind(tgt) == V_REF && vlog_has_ref(tgt)
                && inout_norm_net(vlog_ref(tgt)) == net) {
               if (vlog_has_delay(s) || vlog_params(s) > 0)
                  *bad = true;
               else
                  (*n_assign)++;
            }
            else if (inout_expr_mentions_net(tgt, net))
               *bad = true;
         }
         break;
      case V_IF_GENERATE:
      case V_FOR_GENERATE:
      case V_GEN_BLOCK:
         break;   // Separate elaborated VLOG_F_GEN_BODY blocks
      case V_INST_LIST:
         {
            const int ninst = vlog_stmts(s);
            for (int k = 0; k < ninst && !*bad; k++) {
               vlog_node_t inst = vlog_stmt(s, k);
               if (vlog_kind(inst) != V_MOD_INST)
                  continue;
               const int nconns = vlog_params(inst);
               for (int j = 0; j < nconns && !*bad; j++) {
                  vlog_node_t conn = vlog_param(inst, j);
                  if (vlog_kind(conn) != V_PORT_CONN)
                     continue;
                  if (vlog_flags(conn) & VLOG_F_WILDCARD) {
                     *bad = true;
                     break;
                  }
                  if (vlog_has_value(conn)
                      && inout_expr_mentions_net(vlog_value(conn), net))
                     *bad = true;
               }
            }
         }
         break;
      case V_SPECIFY:
         break;
      case V_GATE_INST:
         if (vlog_has_target(s)
             && inout_expr_mentions_net(vlog_target(s), net))
            *bad = true;
         else if (inout_is_bidir_gate(s)) {
            const int np = vlog_params(s);
            for (int j = 0; j < np && !*bad; j++) {
               if (inout_expr_mentions_net(vlog_param(s, j), net))
                  *bad = true;
            }
         }
         break;
      case V_UDP_TABLE:
         if (vlog_has_target(s)
             && inout_expr_mentions_net(vlog_target(s), net))
            *bad = true;
         break;
      default:
         {
            inout_proc_write_t pw = { .net = net, .bad = bad };
            vlog_visit(s, inout_proc_write_cb, &pw);
         }
         break;
      }
   }

   for (pb_child_node_t *cn = hash_get(child_lists, pb);
        cn != NULL && !*bad; cn = cn->next) {
      plan_block_t *cpb = cn->child;
      if (vlog_flags(cpb->body) & VLOG_F_GEN_BODY) {
         if (vlog_flags(cpb->body) & VLOG_F_GEN_SHARED) {
            if (inout_shared_gen_mentions(cpb, net, child_lists))
               *bad = true;
         }
         else
            inout_scan_internal(cpb, net, child_lists, n_assign, bad);
      }
      else {
         const int cdecls = tree_decls(cpb->block);
         for (int i = 0; i < cdecls && !*bad; i++) {
            tree_t td = tree_decl(cpb->block, i);
            if (tree_kind(td) != T_VERILOG)
               continue;
            vlog_node_t pm = tree_vlog(td);
            if (vlog_kind(pm) == V_PORT_MAP && vlog_has_value(pm)
                && inout_expr_mentions_net(vlog_value(pm), net))
               *bad = true;
         }
      }
   }
}

static void compute_inout_modes(svsim_plan_t *p)
{
   if (p->has_uvm_hdl)
      return;

   hash_t *child_lists = hash_new(256);
   A(pb_child_node_t *) child_nodes = AINIT;
   for (int i = 0; i < p->blocks.count; i++) {
      plan_block_t *pb = p->blocks.items[i];
      if (pb->parent == NULL)
         continue;
      pb_child_node_t *cn = xmalloc(sizeof(pb_child_node_t));
      cn->child = pb;
      cn->next = hash_get(child_lists, pb->parent);
      hash_put(child_lists, pb->parent, cn);
      APUSH(child_nodes, cn);
   }

   hash_t *cache = hash_new(64);
   hash_t *driven_cache = hash_new(64);
   p->inout_modes = hash_new(64);

   const void *key;
   void *val;
   for (hash_iter_t it = HASH_BEGIN;
        hash_iter(p->body_first, &it, &key, &val); ) {
      vlog_node_t body = (vlog_node_t)key;
      plan_block_t *first = val;
      const vlog_kind_t bk = vlog_kind(body);
      if (bk != V_INST_BODY && bk != V_MODULE)
         continue;
      if (vlog_flags(body) & VLOG_F_GEN_BODY)
         continue;
      if (!has_inout_port(body))
         continue;

      bool any_special = false;
      for (plan_block_t *pb = first; pb != NULL; pb = pb->next_same_body) {
         if (pb->mixed || pb->shim || pb->iface) {
            any_special = true;
            break;
         }
      }
      if (any_special)
         continue;

      const int nports = vlog_ports(body);
      for (int i = 0; i < nports; i++) {
         vlog_node_t pr = vlog_port(body, i);
         if (vlog_kind(pr) != V_REF || !vlog_has_ref(pr))
            continue;
         vlog_node_t pd = vlog_ref(pr);
         if (vlog_kind(pd) != V_PORT_DECL || vlog_subkind(pd) != V_PORT_INOUT
             || !vlog_has_ref(pd))
            continue;

         vlog_node_t net = vlog_ref(pd);
         if (!inout_is_plain_wire(net, false))
            continue;

         bool write_obs = false;
         for (plan_block_t *pb = first; pb != NULL && !write_obs;
              pb = pb->next_same_body) {
            write_obs = inout_obs_has_write(p, pb, pd)
               || inout_obs_has_write(p, pb, net);
         }
         if (write_obs)
            continue;

         int n_assign = -1;
         bool bad = false;
         for (plan_block_t *pb = first; pb != NULL && !bad;
              pb = pb->next_same_body) {
            int inst_n_assign = 0;
            bool inst_bad = false;
            inout_scan_internal(pb, net, child_lists, &inst_n_assign,
                                &inst_bad);
            if (inst_bad || (inst_n_assign != 0 && inst_n_assign != 1)) {
               bad = true;
               break;
            }
            if (n_assign < 0)
               n_assign = inst_n_assign;
            else if (inst_n_assign != n_assign) {
               bad = true;
               break;
            }
         }
         if (bad || (n_assign != 0 && n_assign != 1))
            continue;

         svsim_inout_mode_t mode = SVSIM_INOUT_BIDIR;
         if (n_assign == 0) {
            mode = SVSIM_INOUT_READ_ONLY;
         }
         else {
            bool all_sole = true;
            for (plan_block_t *pb = first; pb != NULL && all_sole;
                 pb = pb->next_same_body) {
               all_sole = inout_verify_sole_up(p, pb, pd, -1, cache,
                                               child_lists, driven_cache, 0);
            }
            if (all_sole)
               mode = SVSIM_INOUT_SOLE_DRIVER;
         }
         if (mode != SVSIM_INOUT_BIDIR) {
            hash_t *pmap = hash_get(p->inout_modes, body);
            if (pmap == NULL) {
               pmap = hash_new(8);
               hash_put(p->inout_modes, body, pmap);
            }
            hash_put(pmap, pd, (void *)(uintptr_t)mode);
         }
      }
   }

   for (hash_iter_t it = HASH_BEGIN; hash_iter(cache, &it, &key, &val); ) {
      parent_drv_cache_t *pc = val;
      const void *dk;
      void *dv;
      for (hash_iter_t dit = HASH_BEGIN;
           hash_iter(pc->drv_map, &dit, &dk, &dv); ) {
         sig_drv_info_t *di = dv;
         if (di->bit_cnt != NULL)
            ihash_free(di->bit_cnt);
         free(di);
      }
      hash_free(pc->drv_map);
      hash_free(pc->net_to_port);
      free(pc);
   }
   hash_free(cache);

   for (hash_iter_t it = HASH_BEGIN;
        hash_iter(driven_cache, &it, &key, &val); )
      hset_free(val);
   hash_free(driven_cache);

   for (int i = 0; i < child_nodes.count; i++)
      free(child_nodes.items[i]);
   ACLEAR(child_nodes);
   hash_free(child_lists);
}

svsim_inout_mode_t svsim_plan_inout_mode(const svsim_plan_t *p,
                                         vlog_node_t body,
                                         vlog_node_t port_decl)
{
   if (p == NULL || body == NULL || port_decl == NULL)
      return SVSIM_INOUT_BIDIR;
   if (!load_acquire(&p->inout_modes_ready)) {
      svsim_plan_t *mp = (svsim_plan_t *)p;
      SCOPED_LOCK(mp->inout_lock);
      if (!load_acquire(&mp->inout_modes_ready)) {
         compute_inout_modes(mp);
         store_release(&mp->inout_modes_ready, 1);
      }
   }
   if (p->inout_modes == NULL)
      return SVSIM_INOUT_BIDIR;
   hash_t *pmap = hash_get(p->inout_modes, body);
   if (pmap == NULL)
      return SVSIM_INOUT_BIDIR;
   return (svsim_inout_mode_t)(uintptr_t)hash_get(pmap, port_decl);
}

svsim_plan_t *svsim_plan_build(tree_t top)
{
   assert(tree_kind(top) == T_ELAB);

   svsim_plan_t *p = xcalloc(sizeof(svsim_plan_t));
   p->block_map = hash_new(256);
   p->obs       = hash_new(1024);
   p->proc      = hash_new(1024);
   p->kernel    = hash_new(64);
   p->bodies    = hset_new(256);
   p->port_nets = hset_new(256);
   p->body_first = hash_new(256);

   const int ntops = tree_stmts(top);
   for (int i = 0; i < ntops; i++)
      walk_block(p, tree_stmt(top, i), NULL, NULL, false, true);

   const int ndecls = tree_decls(top);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(top, i);
      if (tree_kind(d) == T_VERILOG && vlog_kind(tree_vlog(d)) == V_NAMESPACE)
         scan_tree(p, tree_vlog(d), tree_vlog(d), true);
   }

   resolve_hrefs(p);
   resolve_hdl_paths(p);

   return p;
}

void svsim_plan_free(svsim_plan_t *p)
{
   if (p == NULL)
      return;

   if (current_plan == p)
      current_plan = NULL;

   for (int i = 0; i < p->blocks.count; i++) {
      if (p->blocks.items[i]->marks != NULL)
         hash_free(p->blocks.items[i]->marks);
      if (p->blocks.items[i]->drivers != NULL)
         hash_free(p->blocks.items[i]->drivers);
      free(p->blocks.items[i]->path);
      free(p->blocks.items[i]);
   }
   ACLEAR(p->blocks);

   for (int i = 0; i < p->hrefs.count; i++)
      free(p->hrefs.items[i].suffix);
   ACLEAR(p->hrefs);

   for (int i = 0; i < p->obs_pool.count; i++)
      free(p->obs_pool.items[i]);
   ACLEAR(p->obs_pool);

   for (int i = 0; i < p->dumpscopes.count; i++)
      free(p->dumpscopes.items[i].suffix);
   ACLEAR(p->dumpscopes);

   for (int i = 0; i < p->hdl_paths.count; i++)
      free(p->hdl_paths.items[i].path);
   ACLEAR(p->hdl_paths);

   const void *key;
   void *value;
   for (hash_iter_t it = HASH_BEGIN;
        hash_iter(p->kernel, &it, &key, &value); ) {
      kernel_refs_t *kr = value;
      hset_free(kr->modelled);
      hset_free(kr->kernel);
      free(kr);
   }
   hash_free(p->kernel);
   if (p->inout_modes != NULL) {
      for (hash_iter_t it = HASH_BEGIN;
           hash_iter(p->inout_modes, &it, &key, &value); )
         hash_free((hash_t *)value);
      hash_free(p->inout_modes);
   }
   hash_free(p->proc);

   for (int i = 0; i < p->kernel_recs.count; i++) {
      free(p->kernel_recs.items[i].modelled);
      free(p->kernel_recs.items[i].kernel);
   }
   ACLEAR(p->kernel_recs);

   hash_free(p->block_map);
   hash_free(p->obs);
   hash_free(p->body_first);
   hset_free(p->bodies);
   hset_free(p->port_nets);
   if (p->hdl_seen != NULL)
      hset_free(p->hdl_seen);
   if (p->cond_dv != NULL)
      hset_free(p->cond_dv);
   free(p);
}

void svsim_plan_set_current(svsim_plan_t *p)
{
   current_plan = p;
}

svsim_plan_t *svsim_plan_current(void)
{
   return current_plan;
}

bool svsim_plan_needs_runtime(const svsim_plan_t *p)
{
   return p != NULL && p->has_runtime_hdl;
}

bool svsim_plan_has_uvm_hdl(const svsim_plan_t *p)
{
   return p != NULL && p->has_uvm_hdl;
}

static void decl_path(const plan_block_t *pb, vlog_node_t decl,
                      text_buf_t *tb)
{
   tb_cat(tb, pb->path);
   tb_append(tb, '.');

   // A static variable of a named block has a unique suffix
   const char *id = istr(vlog_ident(decl));
   const char *suffix = strstr(id, "$static");
   LOCAL_TEXT_BUF raw = tb_new();
   if (suffix != NULL) {
      tb_catn(raw, id, suffix - id);
      id = tb_get(raw);
   }

   access_normalise(id, tb);
}

static bool dumpvars_scope(svsim_plan_t *p, const plan_block_t *pb,
                           bool include_cond)
{
   // Whether $dumpvars names this instance or a scope above it within the
   // number of levels it was given

   for (int i = 0; i < p->dumpscopes.count; i++) {
      const dumpscope_t *ds = &(p->dumpscopes.items[i]);
      if (ds->cond && !include_cond)
         continue;
      LOCAL_TEXT_BUF tb = tb_new();
      tb_cat(tb, pb->path);
      for (int depth = 0; ; depth++) {
         if (ds->levels > 0 && depth >= ds->levels)
            break;
         else if (path_ends_with(tb_get(tb), ds->suffix))
            return true;

         const char *dot = strrchr(tb_get(tb), '.');
         if (dot == NULL)
            break;
         tb_trim(tb, dot - tb_get(tb));
      }
   }

   return false;
}

static access_level_t block_level_ex(svsim_plan_t *p, const plan_block_t *pb,
                                     vlog_node_t decl, bool procedural,
                                     obs_kind_t *kind, const loc_t **loc,
                                     const char **why)
{
   access_level_t level = ACCESS_NONE;
   *kind = OBS_NONE;
   *loc = NULL;
   *why = NULL;

#define CONSIDER(l, k, lc) do {                     \
      if ((l) > level) {                            \
         level = (l); *kind = (k); *loc = (lc);     \
      }                                             \
   } while (0)

   const bool is_port = hset_contains(p->port_nets, decl);

   if (pb->shim)
      CONSIDER(ACCESS_RW, OBS_MIXED, NULL);
   if (is_port && pb->top)
      CONSIDER(ACCESS_RW, OBS_TOP_PORT, NULL);
   if (is_port && pb->mixed)
      CONSIDER(ACCESS_RW, OBS_MIXED, NULL);

   const obs_t *o = hash_get(p->obs, decl);
   if (o != NULL)
      CONSIDER(o->level, o->kind, &(o->loc));

   if (procedural) {
      // In a body run by svsim the kernel processes are those it did not
      // make cones of: they read and write the nets it found for them,
      // whatever their form (svsim_plan_set_kernel)
      const kernel_refs_t *kr = hash_get(p->kernel, pb->body);
      if (kr != NULL && hset_contains(kr->modelled, decl)) {
         if (hset_contains(kr->kernel, decl))
            CONSIDER(ACCESS_READ, OBS_KERNEL, NULL);
      }
      else if ((o = hash_get(p->proc, decl)) != NULL)
         CONSIDER(o->level, o->kind, &(o->loc));
   }

   if (pb->marks != NULL && (o = hash_get(pb->marks, decl)) != NULL)
      CONSIDER(o->level, o->kind, &(o->loc));

   if (pb->iface)
      CONSIDER(ACCESS_READ, OBS_INTERFACE, NULL);
   // Conditional $dumpvars (e.g. guarded by $test$plusargs) is a no-op
   // unless a waveform dump is active, so it must not pin internal nets.
   // Unconditional $dumpvars remains visible and reported even without --wave.
   const bool wave = access_has_wave_specs();
   if (p->dumpvars
       || (p->dumpscopes.count > 0 && dumpvars_scope(p, pb, wave)))
      CONSIDER(ACCESS_READ, OBS_DUMPVARS, &(p->dumpvars_loc));
   else if (wave && p->dumpvars_cond)
      CONSIDER(ACCESS_READ, OBS_DUMPVARS, &(p->dumpvars_cond_loc));

   if (level < ACCESS_RW && access_has_specs()) {
      LOCAL_TEXT_BUF tb = tb_new();
      decl_path(pb, decl, tb);

      const char *spec = NULL;
      // The waveform dump writes a memory only with --dump-arrays, so
      // --wave alone is no reason to keep one visible
      const vlog_kind_t dk = vlog_kind(decl);
      const bool memory = (dk == V_VAR_DECL || dk == V_NET_DECL)
         && vlog_ranges(decl) > 0;
      const access_level_t ol = memory
         ? access_match_memory(tb_get(tb), decl, &spec)
         : access_match_path_ex(tb_get(tb), wave, &spec);
      if (ol > level) {
         level = ol;
         *kind = OBS_OPTION;
         *loc = NULL;
         *why = spec;
      }
   }

#undef CONSIDER

   return level;
}

static access_level_t block_level(svsim_plan_t *p, const plan_block_t *pb,
                                  vlog_node_t decl, obs_kind_t *kind,
                                  const loc_t **loc, const char **why)
{
   return block_level_ex(p, pb, decl, true, kind, loc, why);
}

static bool propagates(obs_kind_t kind)
{
   // Observers of a child port which also observe the actual: the code
   // that reads or writes the port reads or writes the same storage
   switch (kind) {
   case OBS_NONE:
   case OBS_TOP_PORT:
   case OBS_INTERFACE:
   case OBS_DUMPVARS:
   case OBS_OPTION:
   case OBS_UNKNOWN:
      return false;
   default:
      return true;
   }
}

static vlog_node_t conn_formal(vlog_node_t cb, vlog_node_t conn, int pos)
{
   const int nports = vlog_ports(cb);
   for (int n = 0; n < nports; n++) {
      vlog_node_t ref = vlog_port(cb, n);
      if (vlog_kind(ref) != V_REF || !vlog_has_ref(ref))
         continue;
      vlog_node_t pd = vlog_ref(ref);
      if (vlog_has_ident(conn) ? vlog_ident(pd) == vlog_ident(conn) : n == pos)
         return pd;
   }

   return NULL;
}

static void actual_read_cb(vlog_node_t v, void *arg)
{
   mark_ctx_t *mc = arg;
   if (vlog_kind(v) == V_REF && vlog_has_ref(v))
      mark_in(mc->plan, mc->marks, vlog_ref(v), mc->level, OBS_CHILD_PORT,
              mc->loc);
}

static void propagate_child_ports(svsim_plan_t *p)
{
   // A port that an observer of section 1 makes visible in a child
   // instance makes the nets of its actual visible in the parent: a
   // bound instance or a checker reads its ports in kernel processes, and
   // a port connected to a whole net is that net.  Children follow their
   // parents in the block list, so one pass from the end reaches every
   // level.

   hash_t *body_insts = hash_new(64);   // Body -> (name -> V_MOD_INST)

   for (int i = p->blocks.count - 1; i >= 0; i--) {
      plan_block_t *cpb = p->blocks.items[i];
      plan_block_t *ppb = cpb->parent;
      if (ppb == NULL || cpb->shim || cpb->iface)
         continue;

      hash_t *insts = hash_get(body_insts, ppb->body);
      if (insts == NULL) {
         insts = hash_new(16);
         hash_put(body_insts, ppb->body, insts);
         const int nbs = vlog_stmts(ppb->body);
         for (int j = 0; j < nbs; j++) {
            vlog_node_t list = vlog_stmt(ppb->body, j);
            if (vlog_kind(list) != V_INST_LIST)
               continue;

            const int ninsts = vlog_stmts(list);
            for (int k = 0; k < ninsts; k++) {
               vlog_node_t inst = vlog_stmt(list, k);
               if (vlog_kind(inst) == V_MOD_INST && vlog_has_ident(inst))
                  hash_put(insts, vlog_ident(inst), inst);
            }
         }
      }

      vlog_node_t inst = hash_get(insts, tree_ident(cpb->block));
      if (inst == NULL)
         continue;

      const int nconns = vlog_params(inst);
      for (int j = 0; j < nconns; j++) {
         vlog_node_t conn = vlog_param(inst, j);
         if (vlog_kind(conn) != V_PORT_CONN || !vlog_has_value(conn))
            continue;

         vlog_node_t formal = plan_decl(conn_formal(cpb->body, conn, j));
         if (formal == NULL)
            continue;

         obs_kind_t kind;
         const loc_t *loc;
         const char *spec;
         const access_level_t level =
            block_level(p, cpb, formal, &kind, &loc, &spec);
         if (level == ACCESS_NONE || !propagates(kind))
            continue;

         if (ppb->marks == NULL)
            ppb->marks = hash_new(16);

         mark_ctx_t mc = {
            .plan  = p,
            .marks = ppb->marks,
            .level = level,
            .loc   = vlog_loc(conn),
         };
         vlog_visit(vlog_value(conn), actual_read_cb, &mc);
      }
   }

   const void *key;
   void *value;
   for (hash_iter_t it = HASH_BEGIN;
        hash_iter(body_insts, &it, &key, &value); )
      hash_free(value);
   hash_free(body_insts);
}

void svsim_plan_finalise(svsim_plan_t *p)
{
   if (p == NULL || p->finalised)
      return;

   p->finalised = true;
   propagate_child_ports(p);
}

bool svsim_plan_body_hidden(svsim_plan_t *p, vlog_node_t body,
                            vlog_node_t decl)
{
   // Hidden in every instance of the body by the observers known without
   // the kernel processes, which svsim decides when it lowers the body

   if ((decl = plan_decl(decl)) == NULL)
      return false;

   const plan_block_t *pb = hash_get(p->body_first, body);
   if (pb == NULL)
      return false;

   for (; pb != NULL; pb = pb->next_same_body) {
      obs_kind_t kind;
      const loc_t *loc;
      const char *spec;
      if (block_level_ex(p, pb, decl, false, &kind, &loc, &spec)
          != ACCESS_NONE)
         return false;
   }

   return true;
}

bool svsim_plan_body_writable(svsim_plan_t *p, vlog_node_t body,
                              vlog_node_t decl)
{
   // Whether a run-time tool or a hierarchical reference may write DECL in
   // some instance of the body (a force or release of it, a VPI put):
   // true when the plan does not know it
   if (p == NULL || access_is_full(NULL))
      return true;

   if ((decl = plan_decl(decl)) == NULL)
      return true;

   const plan_block_t *pb = hash_get(p->body_first, body);
   if (pb == NULL)
      return true;

   for (; pb != NULL; pb = pb->next_same_body) {
      obs_kind_t kind;
      const loc_t *loc;
      const char *spec;
      if (block_level_ex(p, pb, decl, false, &kind, &loc, &spec) == ACCESS_RW)
         return true;
   }

   return false;
}

access_level_t svsim_plan_ext_level(svsim_plan_t *p, tree_t block,
                                    vlog_node_t decl, bool include_wave)
{
   if (p == NULL || (decl = plan_decl(decl)) == NULL)
      return ACCESS_NONE;

   const plan_block_t *pb = hash_get(p->block_map, block);
   if (pb == NULL)
      return ACCESS_NONE;

   access_level_t level = ACCESS_NONE;

   const obs_t *o = hash_get(p->obs, decl);
   if (o != NULL) {
      switch (o->kind) {
      case OBS_FORCE:
      case OBS_DEPOSIT:
      case OBS_HDL_PATH:
         if (o->level > level)
            level = o->level;
         break;
      case OBS_DUMPVARS:
         if (include_wave && o->level > level)
            level = o->level;
         break;
      default:
         break;
      }
   }

   if (pb->marks != NULL && (o = hash_get(pb->marks, decl)) != NULL) {
      switch (o->kind) {
      case OBS_FORCE:
      case OBS_DEPOSIT:
      case OBS_HDL_PATH:
         if (o->level > level)
            level = o->level;
         break;
      case OBS_DUMPVARS:
         if (include_wave && o->level > level)
            level = o->level;
         break;
      default:
         break;
      }
   }

   if (include_wave
       && (p->dumpvars || p->dumpvars_cond
           || (p->dumpscopes.count > 0 && dumpvars_scope(p, pb, true)))) {
      if (ACCESS_READ > level)
         level = ACCESS_READ;
   }

   if (level < ACCESS_RW && access_has_specs()) {
      LOCAL_TEXT_BUF tb = tb_new();
      decl_path(pb, decl, tb);

      const vlog_kind_t dk = vlog_kind(decl);
      const bool memory = (dk == V_VAR_DECL || dk == V_NET_DECL)
         && vlog_ranges(decl) > 0;
      const access_level_t ol = memory
         ? (include_wave ? access_match_memory(tb_get(tb), decl, NULL)
                         : access_match_path_ex(tb_get(tb), false, NULL))
         : access_match_path_ex(tb_get(tb), include_wave, NULL);
      if (ol > level)
         level = ol;
   }

   return level;
}

void svsim_plan_set_kernel(svsim_plan_t *p, vlog_node_t body,
                           vlog_node_t *modelled, unsigned nmodelled,
                           vlog_node_t *kernel, unsigned nkernel)
{
   kernel_refs_t *kr = hash_get(p->kernel, body);
   if (kr == NULL) {
      kr = xcalloc(sizeof(kernel_refs_t));
      kr->modelled = hset_new(MAX(16, nmodelled * 2));
      kr->kernel = hset_new(MAX(16, nkernel * 2));
      hash_put(p->kernel, body, kr);
   }

   for (unsigned i = 0; i < nmodelled; i++) {
      vlog_node_t d = plan_decl(modelled[i]);
      if (d != NULL)
         hset_insert(kr->modelled, d);
   }

   for (unsigned i = 0; i < nkernel; i++) {
      vlog_node_t d = plan_decl(kernel[i]);
      if (d != NULL)
         hset_insert(kr->kernel, d);
   }

   svsim_plan_kernel_rec_t rec = {
      .body      = body,
      .nmodelled = nmodelled,
      .nkernel   = nkernel,
   };
   if (nmodelled > 0) {
      rec.modelled = xmalloc_array(nmodelled, sizeof(vlog_node_t));
      memcpy(rec.modelled, modelled, nmodelled * sizeof(vlog_node_t));
   }
   if (nkernel > 0) {
      rec.kernel = xmalloc_array(nkernel, sizeof(vlog_node_t));
      memcpy(rec.kernel, kernel, nkernel * sizeof(vlog_node_t));
   }
   APUSH(p->kernel_recs, rec);
}

unsigned svsim_plan_export_kernels(svsim_plan_t *p,
                                   const svsim_plan_kernel_rec_t **recs)
{
   *recs = p != NULL ? p->kernel_recs.items : NULL;
   return p != NULL ? p->kernel_recs.count : 0;
}

void svsim_plan_replay_kernels(svsim_plan_t *p,
                               const svsim_plan_kernel_rec_t *recs,
                               unsigned nrecs)
{
   if (p == NULL)
      return;

   for (unsigned i = 0; i < nrecs; i++)
      svsim_plan_set_kernel(p, recs[i].body, recs[i].modelled,
                            recs[i].nmodelled, recs[i].kernel, recs[i].nkernel);
}

static bool name_eq(ident_t id, const char *name, size_t len)
{
   const char *str = istr(id);
   return strncasecmp(str, name, len) == 0 && str[len] == '\0';
}

bool svsim_plan_check_path(tree_t block, const char *path, bool write,
                           char **msg)
{
   // PATH names generate scopes or instances below BLOCK, then a signal
   // declared there, with '/', '.' or ':' between the names

   if (current_plan == NULL || block == NULL)
      return true;

   const char *elem = path;
   for (;;) {
      while (*elem == '/' || *elem == '.' || *elem == ':')
         elem++;
      const size_t len = strcspn(elem, "/.:");
      if (len == 0)
         return true;

      const char *next = elem + len;
      while (*next == '/' || *next == '.' || *next == ':')
         next++;

      if (*next != '\0') {
         tree_t child = NULL;
         const int nstmts = tree_stmts(block);
         for (int i = 0; i < nstmts && child == NULL; i++) {
            tree_t s = tree_stmt(block, i);
            if (tree_kind(s) == T_BLOCK && name_eq(tree_ident(s), elem, len))
               child = s;
         }

         if (child == NULL)
            return true;

         block = child;
         elem = next;
         continue;
      }

      const plan_block_t *pb = hash_get(current_plan->block_map, block);
      if (pb == NULL)
         return true;

      const int ndecls = vlog_decls(pb->body);
      for (int i = 0; i < ndecls; i++) {
         vlog_node_t d = vlog_decl(pb->body, i);
         switch (vlog_kind(d)) {
         case V_NET_DECL:
         case V_VAR_DECL:
         case V_PORT_DECL:
            if (name_eq(vlog_ident(d), elem, len)) {
               return svsim_plan_check(block, d, NULL, write, msg);
            }
            break;
         default:
            break;
         }
      }

      return true;
   }
}

static void format_why(obs_kind_t kind, const loc_t *loc, const char *spec,
                       text_buf_t *tb)
{
   if (kind == OBS_OPTION && spec != NULL)
      tb_cat(tb, spec);
   else {
      tb_cat(tb, obs_str[kind]);
      if (loc != NULL && !loc_invalid_p(loc))
         tb_printf(tb, " (%s:%d)", loc_file_str(loc), loc->first_line);
   }
}

access_level_t svsim_plan_level(svsim_plan_t *p, tree_t block,
                                vlog_node_t decl, text_buf_t *why)
{
   const plan_block_t *pb = hash_get(p->block_map, block);
   vlog_node_t d = plan_decl(decl);
   if (pb == NULL || d == NULL) {
      if (why != NULL)
         tb_cat(why, obs_str[OBS_UNKNOWN]);
      return ACCESS_RW;
   }

   obs_kind_t kind;
   const loc_t *loc;
   const char *spec;
   const access_level_t level = block_level(p, pb, d, &kind, &loc, &spec);

   if (why != NULL)
      format_why(kind, loc, spec, why);

   return level;
}

bool svsim_plan_has_hier_write(svsim_plan_t *p, tree_t block,
                               vlog_node_t decl)
{
   const plan_block_t *pb = hash_get(p->block_map, block);
   vlog_node_t d = plan_decl(decl);
   if (pb == NULL || d == NULL)
      return false;

   obs_kind_t kind = OBS_NONE;
   const loc_t *loc = NULL;
   const char *spec = NULL;
   const access_level_t level = block_level(p, pb, d, &kind, &loc, &spec);
   return level != ACCESS_NONE && kind == OBS_HIER_WRITE;
}

bool svsim_plan_check(tree_t block, vlog_node_t decl, const char *name,
                      bool write, char **msg)
{
   if (current_plan == NULL || block == NULL)
      return true;

   // Reading and writing are not told apart yet: a visible signal can
   // also be forced and deposited
   if (svsim_plan_level(current_plan, block, decl, NULL) != ACCESS_NONE)
      return true;

   LOCAL_TEXT_BUF tb = tb_new();
   if (name == NULL) {
      const plan_block_t *pb = hash_get(current_plan->block_map, block);
      assert(pb != NULL);   // Else visible
      decl_path(pb, plan_decl(decl), tb);
      name = tb_get(tb);
   }

   const char *dot = strrchr(name, '.');
   const int scope_len = dot == NULL ? strlen(name) : dot - name;

   *msg = xasprintf("signal %s is not visible; rerun with --access=%s:%.*s%s "
                    "(or --access=full)", name, write ? "rw" : "r",
                    scope_len, name, dot == NULL ? "" : ".*");
   return false;
}

void svsim_plan_report(svsim_plan_t *p, FILE *f)
{
   const char *full_why;
   const bool full = access_is_full(&full_why);

   fprintf(f, "# Signal visibility (--access-report)\n");
   if (full)
      fprintf(f, "# In effect: every signal can be read and written (%s);\n"
              "# the levels below are those without full visibility\n",
              full_why);
   else
      fprintf(f, "# In effect: the levels below\n");
   fprintf(f, "# level  signal  reason\n");

   unsigned counts[3] = {}, by_kind[OBS_LAST + 1] = {}, nbodies = 0;

   LOCAL_TEXT_BUF path = tb_new();
   LOCAL_TEXT_BUF why = tb_new();
   hset_t *seen = hset_new(256);
   for (int i = 0; i < p->blocks.count; i++) {
      const plan_block_t *pb = p->blocks.items[i];

      if (!hset_contains(seen, pb->body)) {
         hset_insert(seen, pb->body);
         nbodies++;
      }

      const int ndecls = vlog_decls(pb->body);
      for (int j = 0; j < ndecls; j++) {
         vlog_node_t d = vlog_decl(pb->body, j);
         if (vlog_kind(d) != V_NET_DECL && vlog_kind(d) != V_VAR_DECL)
            continue;
         else if (istr(vlog_ident(d))[0] == '$')
            continue;   // Made by the compiler

         obs_kind_t kind;
         const loc_t *loc;
         const char *spec;
         const access_level_t level =
            block_level(p, pb, d, &kind, &loc, &spec);

         tb_rewind(path);
         decl_path(pb, d, path);

         tb_rewind(why);
         format_why(kind, loc, spec, why);

         fprintf(f, "%-2s %s  %s\n", access_level_str(level), tb_get(path),
                 tb_get(why));

         counts[level]++;
         by_kind[kind]++;
      }
   }

   hset_free(seen);

   const unsigned total = counts[0] + counts[1] + counts[2];
   fprintf(f, "# %u signals in %u instances (%u bodies): %u rw, %u r, "
           "%u hidden (%.1f%%)\n", total, p->blocks.count,
           nbodies, counts[ACCESS_RW], counts[ACCESS_READ],
           counts[ACCESS_NONE],
           total ? 100.0 * counts[ACCESS_NONE] / total : 0.0);

   for (int k = OBS_NONE + 1; k <= OBS_LAST; k++) {
      if (by_kind[k] > 0)
         fprintf(f, "#   %-38s %u\n", obs_str[k], by_kind[k]);
   }

   fflush(f);
}

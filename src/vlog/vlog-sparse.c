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
#include "array.h"
#include "diag.h"
#include "hash.h"
#include "ident.h"
#include "lib.h"
#include "option.h"
#include "tree.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-sparse.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <inttypes.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define SPARSE_MIN_ARRAY_BITS (1ULL << 19)   // 512 Kbit per-array floor
// Banked aggregate promotion requires a higher total footprint than a single
// array because sparse storage ejects the owning process from RTL islands.
#define SPARSE_AGG_MULTIPLIER 16ULL          // 256 Mbit aggregate at 16 Mbit default

typedef struct {
   vlog_node_t  decl;
   vlog_node_t  body;
   uint64_t     count;
   uint64_t     elem_bits;
   uint64_t     total_bits;
   bool         sparse;
   bool         disqualified;
   loc_t        disqual_loc;
   const char  *disqual_reason;
} sparse_cand_t;

struct _vlog_sparse_plan {
   tree_t              top;
   hash_t             *cands;      // V_VAR_DECL -> sparse_cand_t *
   hash_t             *pkg_cands;  // scope.name -> sparse_cand_t * (pkg/$unit)
   hash_t             *ns_scopes;  // ident -> rewritten V_NAMESPACE on top
   A(sparse_cand_t *)  order;      // Deterministic declaration order
   A(sparse_cand_t *)  iface_cands;
   A(vlog_node_t)      bodies;     // Unique Verilog instance bodies
   A(vlog_node_t)      pkgs;       // Unique reachable V_PACKAGE / V_NAMESPACE
   A(tree_t)           blocks;     // Elaborated Verilog T_BLOCKs (for V_PORT_MAP)
   hset_t             *seen_bodies;
   hash_t             *body_inst_counts; // vlog_node_t body -> instance count
   hset_t             *seen_pkgs;
   hset_t             *seen_collect_pkgs;
   hset_t             *seen_discover;
   hset_t             *seen_ext;
   hset_t             *port_vars;
   vlog_node_t         cur_ctor;
   uint64_t            threshold;
};

typedef enum {
   CTX_PROC,       // Normal procedural statement / expression
   CTX_CONT,       // Continuous assignment / always_comb / input port actual
   CTX_CONT_UNSUP, // Unsupported continuous context (gate, delay assign, out port)
   CTX_EVENT,      // Event control (@(...)) or wait condition
   CTX_FORCE,      // Target of force / release / procedural assign / deassign / $deposit
   CTX_SVA,        // Assertion / property / sequence / constraint expression
   CTX_QUERY,      // $bits / $size / $left / ... query argument
   CTX_READMEM,    // Memory argument of $readmem* / $writemem*
   CTX_FOREACH,    // Array target of foreach
   CTX_OUT_ARG,    // Actual for output / inout / ref subroutine argument
} use_ctx_t;

static vlog_sparse_plan_t *current_sparse_plan = NULL;

static inline uint64_t sat_mul_u64(uint64_t a, uint64_t b)
{
   if (a == 0 || b == 0)
      return 0;
   if (a > UINT64_MAX / b)
      return UINT64_MAX;
   return a * b;
}

static inline use_ctx_t index_ctx(use_ctx_t outer)
{
   return (outer == CTX_OUT_ARG || outer == CTX_FORCE
           || outer == CTX_CONT_UNSUP) ? CTX_PROC : outer;
}

static bool sparse_verbose(void)
{
   if (opt_get_int(OPT_VERBOSE))
      return true;

   const char *env = getenv("NVC_SPARSE_VERBOSE");
   return env != NULL && *env != '\0' && strcmp(env, "0") != 0;
}

static void disqualify(sparse_cand_t *cand, const loc_t *loc,
                       const char *reason)
{
   if (cand == NULL || cand->disqualified)
      return;

   cand->disqualified   = true;
   cand->disqual_loc    = loc != NULL ? *loc : LOC_INVALID;
   cand->disqual_reason = reason;
}

static sparse_cand_t *find_cand(vlog_sparse_plan_t *p, vlog_node_t d)
{
   if (d == NULL)
      return NULL;

   if (vlog_kind(d) == V_PORT_DECL && vlog_has_ref(d))
      d = vlog_ref(d);

   if (vlog_kind(d) != V_VAR_DECL)
      return NULL;

   sparse_cand_t *cand = hash_get(p->cands, d);
   if (cand == NULL && vlog_has_ident2(d) && !vlog_has_ref(d))
      cand = hash_get(p->pkg_cands,
                      ident_prefix(vlog_ident2(d), vlog_ident(d), '.'));
   return cand;
}

static sparse_cand_t *bare_cand_ref(vlog_sparse_plan_t *p, vlog_node_t v)
{
   if (v == NULL)
      return NULL;

   const vlog_kind_t kind = vlog_kind(v);
   if ((kind == V_REF || kind == V_HIER_REF) && vlog_has_ref(v))
      return find_cand(p, vlog_ref(v));

   return NULL;
}

static vlog_node_t unwrap_type(vlog_node_t t)
{
   while (t != NULL && vlog_kind(t) == V_TYPE_DECL && vlog_has_type(t))
      t = vlog_type(t);
   return t;
}

static bool is_array_or_type_query(vlog_node_t v)
{
   if (vlog_params(v) < 1)
      return false;
   if (vlog_subkind(v) == V_SYSTF_BITS)
      return true;
   if (vlog_subkind(v) != V_SYSTF_NONE)
      return false;

   static const char *const names[] = {
      "$size", "$left", "$right", "$low", "$high", "$increment",
      "$dimensions", "$unpacked_dimensions", "$typename",
   };

   ident_t id = vlog_ident(v);
   for (int i = 0; i < ARRAY_LEN(names); i++) {
      if (id == ident_new(names[i]))
         return true;
   }

   return false;
}

static bool is_sampled_value_func(vlog_node_t v)
{
   if (vlog_params(v) < 1)
      return false;

   static const char *const names[] = {
      "$past", "$sampled", "$rose", "$fell", "$stable", "$changed",
   };

   ident_t id = vlog_ident(v);
   for (int i = 0; i < ARRAY_LEN(names); i++) {
      if (id == ident_new(names[i]))
         return true;
   }

   return false;
}

static bool is_mem_systask(ident_t id)
{
   return id == ident_new("$readmemh")
      || id == ident_new("$readmemb")
      || id == ident_new("$writememh")
      || id == ident_new("$writememb");
}

static bool is_virtual_iface_expr(vlog_node_t v, ident_t *iface_name)
{
   if (v == NULL)
      return false;

   if (vlog_kind(v) == V_MEMBER_REF && vlog_has_ref(v)
       && vlog_kind(vlog_ref(v)) == V_MODPORT)
      return is_virtual_iface_expr(vlog_value(v), iface_name);

   vlog_node_t t = unwrap_type(vlog_get_type(v));
   if (t != NULL && vlog_kind(t) == V_DATA_TYPE
       && vlog_subkind(t) == DT_VIRTUAL) {
      if (iface_name != NULL) {
         if (vlog_has_ref(t) && vlog_has_ident2(vlog_ref(t)))
            *iface_name = vlog_ident2(vlog_ref(t));
         else if (vlog_has_ident(t))
            *iface_name = vlog_ident(t);
         else
            *iface_name = NULL;
      }
      return true;
   }

   if (vlog_virtual_chain(v)) {
      if (iface_name != NULL)
         *iface_name = NULL;
      return true;
   }

   return false;
}

static bool iface_name_matches(vlog_node_t body, ident_t iface_name)
{
   if (iface_name == NULL)
      return true;
   if (!vlog_has_ident2(body))
      return true;

   ident_t bid = vlog_ident2(body);
   if (bid == iface_name)
      return true;

   const char *bshort = istr(ident_until(ident_rfrom(bid, '.'), '#'));
   const char *ishort = istr(ident_until(ident_rfrom(iface_name, '.'), '#'));
   return strcasecmp(bshort, ishort) == 0;
}

static bool is_const_default_scalar_expr(vlog_node_t e)
{
   if (e == NULL)
      return false;

   switch (vlog_kind(e)) {
   case V_NUMBER:
   case V_REAL:
      return true;
   case V_REF:
      if (!vlog_has_ref(e))
         return false;
      switch (vlog_kind(vlog_ref(e))) {
      case V_PARAM_DECL:
      case V_LOCALPARAM:
      case V_ENUM_NAME:
         return true;
      default:
         return false;
      }
   case V_UNARY:
      return vlog_has_value(e) && is_const_default_scalar_expr(vlog_value(e));
   case V_BINARY:
      return is_const_default_scalar_expr(vlog_left(e))
         && is_const_default_scalar_expr(vlog_right(e));
   case V_COND_EXPR:
      return is_const_default_scalar_expr(vlog_value(e))
         && is_const_default_scalar_expr(vlog_left(e))
         && is_const_default_scalar_expr(vlog_right(e));
   case V_CAST:
      return vlog_has_value(e) && is_const_default_scalar_expr(vlog_value(e));
   case V_CONCAT:
      {
         if (vlog_has_value(e) && !is_const_default_scalar_expr(vlog_value(e)))
            return false;
         const int nparams = vlog_params(e);
         if (nparams == 0)
            return false;
         for (int i = 0; i < nparams; i++) {
            if (!is_const_default_scalar_expr(vlog_param(e, i)))
               return false;
         }
         return true;
      }
   default:
      return false;
   }
}

bool vlog_sparse_const_default_expr(vlog_node_t decl, vlog_node_t *expr_out)
{
   if (decl == NULL || !vlog_has_value(decl))
      return false;

   vlog_node_t v = vlog_value(decl);
   // Allow single-item '{default: c} (and nested '{default: '{default: c}}
   // for multi-dimensional unpacked arrays)
   bool saw_pattern = false;
   while (v != NULL && vlog_kind(v) == V_PATTERN_EXPR) {
      if (vlog_params(v) != 1)
         return false;
      vlog_node_t item = vlog_param(v, 0);
      if (vlog_kind(item) != V_PATTERN_ITEM || vlog_subkind(item) != 1
          || !vlog_has_right(item))
         return false;
      saw_pattern = true;
      v = vlog_right(item);
   }

   if (!saw_pattern || !is_const_default_scalar_expr(v))
      return false;

   if (expr_out != NULL)
      *expr_out = v;
   return true;
}

static void check_elem_type_eligibility(sparse_cand_t *cand)
{
   vlog_node_t d = cand->decl;
   vlog_node_t et = unwrap_type(vlog_type(d));
   if (et == NULL) {
      disqualify(cand, vlog_loc(d), "unsupported element type");
      return;
   }

   bool is_real = false;
   switch (vlog_kind(et)) {
   case V_DATA_TYPE:
      switch (vlog_subkind(et)) {
      case DT_REAL:
      case DT_SHORTREAL:
      case DT_REALTIME:
         is_real = true;
         break;
      case DT_STRING:
      case DT_DYNARRAY:
      case DT_QUEUE:
      case DT_ASSOC:
      case DT_MAILBOX:
      case DT_VIRTUAL:
      case DT_PROCESS:
      case DT_CHANDLE:
      case DT_SEMAPHORE:
      case DT_EVENT:
         disqualify(cand, vlog_loc(d),
                    "dynamic or handle element type cannot use sparse storage");
         return;
      default:
         if (vlog_is_dynamic_type(et)) {
            disqualify(cand, vlog_loc(d),
                       "dynamic element type cannot use sparse storage");
            return;
         }
         break;
      }
      break;
   case V_ENUM_DECL:
      break;
   case V_STRUCT_DECL:
   case V_UNION_DECL:
      if (!(vlog_flags(et) & VLOG_F_PACKED)) {
         disqualify(cand, vlog_loc(d),
                    "unpacked struct/union element type cannot use sparse storage");
         return;
      }
      break;
   case V_CLASS_DECL:
      disqualify(cand, vlog_loc(d),
                 "class handle element type cannot use sparse storage");
      return;
   default:
      disqualify(cand, vlog_loc(d), "unsupported element type for sparse storage");
      return;
   }

   if (!is_real && cand->elem_bits == 0)
      disqualify(cand, vlog_loc(d), "element width is not constant");
   else if (vlog_has_value(d) && !vlog_sparse_const_default_expr(d, NULL))
      disqualify(cand, vlog_loc(vlog_value(d)),
                 "non-default declaration initialiser not supported for "
                 "sparse arrays");
}

////////////////////////////////////////////////////////////////////////////////
// Pass 1: collect unique bodies and candidate declarations

static void try_add_cand(vlog_sparse_plan_t *p, vlog_node_t scope,
                         vlog_node_t d, bool is_iface, bool is_pkg,
                         uint64_t inst_count)
{
   if (vlog_kind(d) != V_VAR_DECL)
      return;

   const vlog_flags_t flags = vlog_flags(d);
   if (flags & (VLOG_F_VHDL | VLOG_F_USERNET | VLOG_F_STRUCT_NET
                | VLOG_F_SIGNAL_STATIC | VLOG_F_NESTED_INST))
      return;

   if (is_pkg) {
      if (!vlog_has_ident2(d) || vlog_has_ref(d))
         return;   // Only top-level package / $unit variables
   }
   else {
      if (vlog_has_ident2(d))
         return;   // Package or $unit variable (collected from its scope)

      if (hset_contains(p->port_vars, d))
         return;   // Port variable
   }

   if (!vlog_is_fixed_unpacked(d))
      return;

   uint64_t count = 0, elem_bits = 0;
   if (!vlog_unpacked_count64(d, &count, &elem_bits))
      return;

   // For real/shortreal, vlog_size64 returns 1 scalar element; count total
   // bits for the threshold check using 64/32 bits while still allowing
   // required-band detection.
   uint64_t eff_bits = elem_bits;
   vlog_node_t et = unwrap_type(vlog_type(d));
   if (et != NULL && vlog_kind(et) == V_DATA_TYPE) {
      if (vlog_subkind(et) == DT_REAL || vlog_subkind(et) == DT_REALTIME)
         eff_bits = 64;
      else if (vlog_subkind(et) == DT_SHORTREAL)
         eff_bits = 32;
   }

   const uint64_t total_bits = sat_mul_u64(count, eff_bits);
   const uint64_t scalar_total = sat_mul_u64(count, elem_bits);
   const uint64_t agg_threshold = sat_mul_u64(p->threshold, SPARSE_AGG_MULTIPLIER);
   const bool meets_threshold =
      total_bits >= p->threshold
      || (inst_count > 1 && total_bits >= SPARSE_MIN_ARRAY_BITS
          && sat_mul_u64(total_bits, inst_count) >= agg_threshold);
   if (!meets_threshold && scalar_total <= (uint64_t)INT32_MAX)
      return;

   sparse_cand_t *cand = xcalloc(sizeof(sparse_cand_t));
   cand->decl       = d;
   cand->body       = scope;
   cand->count      = count;
   cand->elem_bits  = eff_bits;
   cand->total_bits = total_bits;

   check_elem_type_eligibility(cand);

   hash_put(p->cands, d, cand);
   if (is_pkg)
      hash_put(p->pkg_cands,
               ident_prefix(vlog_ident2(d), vlog_ident(d), '.'), cand);
   APUSH(p->order, cand);
   if (is_iface)
      APUSH(p->iface_cands, cand);
}

static void collect_body_cands(vlog_sparse_plan_t *p, vlog_node_t body,
                               uint64_t inst_count)
{
   const int nports = vlog_ports(body);
   for (int i = 0; i < nports; i++) {
      vlog_node_t ref = vlog_port(body, i);
      if (vlog_kind(ref) != V_REF || !vlog_has_ref(ref))
         continue;
      vlog_node_t pd = vlog_ref(ref);
      if (vlog_kind(pd) == V_PORT_DECL && vlog_has_ref(pd))
         hset_insert(p->port_vars, vlog_ref(pd));
   }

   const bool is_iface = !!(vlog_flags(body) & VLOG_F_INTERFACE);
   const int ndecls = vlog_decls(body);
   for (int i = 0; i < ndecls; i++)
      try_add_cand(p, body, vlog_decl(body, i), is_iface, false, inst_count);
}

static vlog_node_t find_scope_by_name(vlog_sparse_plan_t *p, ident_t name)
{
   if (name == NULL)
      return NULL;

   for (ident_t prefix = name; prefix != NULL; ) {
      vlog_node_t ns = hash_get(p->ns_scopes, prefix);
      if (ns != NULL)
         return ns;

      lib_t lib = lib_find(ident_until(prefix, '.'));
      if (lib != NULL) {
         object_t *obj = lib_get_generic(lib, prefix, NULL);
         vlog_node_t scope = obj != NULL ? vlog_from_object(obj) : NULL;
         if (scope != NULL && (vlog_kind(scope) == V_PACKAGE
                               || vlog_kind(scope) == V_NAMESPACE))
            return scope;
      }

      ident_t next = ident_runtil(prefix, '.');
      if (next == prefix)
         break;
      prefix = next;
   }

   return NULL;
}

static void discover_pkg_scope(vlog_sparse_plan_t *p, vlog_node_t scope);

static void discover_scope_by_name(vlog_sparse_plan_t *p, ident_t name)
{
   if (name == NULL || hset_contains(p->seen_discover, name))
      return;
   hset_insert(p->seen_discover, name);

   vlog_node_t scope = find_scope_by_name(p, name);
   if (scope != NULL)
      discover_pkg_scope(p, scope);
}

static void discover_pkg_cb(vlog_node_t v, void *ctx)
{
   vlog_sparse_plan_t *p = ctx;

   switch (vlog_kind(v)) {
   case V_IMPORT_DECL:
      if (vlog_has_ref(v) && vlog_kind(vlog_ref(v)) == V_PACKAGE)
         discover_pkg_scope(p, vlog_ref(v));
      break;
   case V_SYS_TCALL:
      if (vlog_has_ident(v)) {
         const char *s = istr(vlog_ident(v));
         if (strncmp(s, "$__init:", 8) == 0)
            discover_scope_by_name(p, ident_new(s + 8));
      }
      break;
   case V_REF:
      if (vlog_has_ref(v)) {
         vlog_node_t d = vlog_ref(v);
         if ((vlog_kind(d) == V_VAR_DECL || vlog_kind(d) == V_CLASS_DECL)
             && vlog_has_ident2(d))
            discover_scope_by_name(p, vlog_ident2(d));
      }
      break;
   case V_DATA_TYPE:
      if (vlog_has_ref(v) && vlog_kind(vlog_ref(v)) == V_CLASS_DECL
          && vlog_has_ident2(vlog_ref(v)))
         discover_scope_by_name(p, vlog_ident2(vlog_ref(v)));
      break;
   case V_TYPE_DECL:
   case V_FUNC_DECL:
   case V_TASK_DECL:
   case V_CLASS_DECL:
      if (vlog_has_ident2(v))
         discover_scope_by_name(p, vlog_ident2(v));
      break;
   case V_USER_FCALL:
   case V_USER_TCALL:
   case V_METHOD_CALL:
      if (vlog_has_ref(v)) {
         vlog_node_t r = vlog_ref(v);
         if (vlog_kind_has_ident2(vlog_kind(r)) && vlog_has_ident2(r))
            discover_scope_by_name(p, vlog_ident2(r));
      }
      break;
   default:
      break;
   }
}

static void discover_pkg_scope(vlog_sparse_plan_t *p, vlog_node_t scope)
{
   if (scope == NULL || hset_contains(p->seen_collect_pkgs, scope))
      return;
   hset_insert(p->seen_collect_pkgs, scope);
   APUSH(p->pkgs, scope);

   const int ndecls = vlog_decls(scope);
   for (int i = 0; i < ndecls; i++)
      try_add_cand(p, scope, vlog_decl(scope, i), false, true, 1);

   vlog_visit(scope, discover_pkg_cb, p);
}

static void collect_blocks(vlog_sparse_plan_t *p, tree_t b)
{
   if (tree_kind(b) != T_BLOCK || tree_decls(b) == 0)
      return;

   tree_t hier = tree_decl(b, 0);
   if (tree_kind(hier) != T_HIER)
      return;

   if (tree_subkind(hier) == T_VERILOG
       && tree_kind(tree_ref(hier)) == T_VERILOG) {
      APUSH(p->blocks, b);
      vlog_node_t body = tree_vlog(tree_ref(hier));
      uintptr_t cnt = (uintptr_t)hash_get(p->body_inst_counts, body);
      if (cnt == 0) {
         hset_insert(p->seen_bodies, body);
         APUSH(p->bodies, body);
      }
      hash_put(p->body_inst_counts, body, (void *)(cnt + 1));
   }

   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++)
      collect_blocks(p, tree_stmt(b, i));
}

////////////////////////////////////////////////////////////////////////////////
// Pass 2: walk every body (and imported packages) to classify uses

static void walk_node(vlog_sparse_plan_t *p, vlog_node_t v, use_ctx_t ctx);

static vlog_node_t find_class_ctor(vlog_node_t cls)
{
   for (vlog_node_t c = cls; c != NULL && vlog_kind(c) == V_CLASS_DECL; ) {
      const int ndecls = vlog_decls(c);
      for (int i = 0; i < ndecls; i++) {
         vlog_node_t d = vlog_decl(c, i);
         if (vlog_kind(d) == V_CONSTRUCTOR)
            return d;
      }
      c = vlog_has_ref(c) ? vlog_ref(c) : NULL;
   }
   return NULL;
}

static void walk_call_args(vlog_sparse_plan_t *p, vlog_node_t call,
                           vlog_node_t subr, use_ctx_t ctx)
{
   const int nparams = vlog_params(call);
   const vlog_kind_t sk = subr != NULL ? vlog_kind(subr) : V_LAST_NODE_KIND;
   const bool is_ctor = sk == V_CONSTRUCTOR;
   const bool has_ports = is_ctor || sk == V_FUNC_DECL || sk == V_TASK_DECL;
   const int nports = !has_ports ? 0
      : (is_ctor ? vlog_params(subr) : vlog_ports(subr));

   for (int i = 0; i < nparams; i++) {
      vlog_node_t arg = vlog_param(call, i);
      vlog_node_t expr = arg;
      vlog_node_t formal = NULL;

      if (vlog_kind(arg) == V_NAMED_ARG) {
         expr = vlog_has_value(arg) ? vlog_value(arg) : NULL;
         if (has_ports) {
            for (int j = 0; j < nports; j++) {
               vlog_node_t fp = is_ctor ? vlog_param(subr, j) : vlog_port(subr, j);
               if (vlog_ident(fp) == vlog_ident(arg)) {
                  formal = fp;
                  break;
               }
            }
         }
      }
      else if (has_ports && i < nports)
         formal = is_ctor ? vlog_param(subr, i) : vlog_port(subr, i);

      if (expr == NULL)
         continue;

      bool by_ref_or_out = false;
      if (formal != NULL && vlog_kind(formal) == V_TF_PORT_DECL) {
         const v_port_kind_t dir = vlog_subkind(formal);
         if (dir == V_PORT_OUTPUT || dir == V_PORT_INOUT || dir == V_PORT_REF)
            by_ref_or_out = true;
      }

      if (by_ref_or_out)
         walk_node(p, expr, CTX_OUT_ARG);
      else {
         sparse_cand_t *cand = bare_cand_ref(p, expr);
         if (cand != NULL)
            disqualify(cand, vlog_loc(expr),
                       "whole array passed to subroutine");
         else
            walk_node(p, expr, ctx);
      }
   }
}

static void walk_class_new(vlog_sparse_plan_t *p, vlog_node_t v,
                           vlog_node_t fallback_type, use_ctx_t ctx)
{
   if (vlog_has_value(v))
      walk_node(p, vlog_value(v), ctx);

   vlog_node_t cls = vlog_has_type(v) ? unwrap_type(vlog_type(v)) : NULL;
   if (cls == NULL && fallback_type != NULL)
      cls = unwrap_type(fallback_type);

   if (cls != NULL && vlog_kind(cls) == V_CLASS_DECL) {
      walk_node(p, cls, CTX_PROC);
      walk_call_args(p, v, find_class_ctor(cls), ctx);
   }
   else if (cls != NULL) {
      const int nparams = vlog_params(v);
      for (int i = 0; i < nparams; i++)
         walk_node(p, vlog_param(v, i), ctx);
   }
   else {
      const int nparams = vlog_params(v);
      for (int i = 0; i < nparams; i++)
         walk_node(p, vlog_param(v, i), CTX_OUT_ARG);
   }
}

static void walk_package(vlog_sparse_plan_t *p, vlog_node_t pkg);

static void walk_scope_by_name(vlog_sparse_plan_t *p, ident_t name)
{
   if (name == NULL || hset_contains(p->seen_ext, name))
      return;
   hset_insert(p->seen_ext, name);

   vlog_node_t scope = find_scope_by_name(p, name);
   if (scope != NULL)
      walk_package(p, scope);
}

static void walk_type(vlog_sparse_plan_t *p, vlog_node_t t)
{
   if (t == NULL || hset_contains(p->seen_ext, t))
      return;

   switch (vlog_kind(t)) {
   case V_TYPE_DECL:
      hset_insert(p->seen_ext, t);
      if (vlog_has_ident2(t))
         walk_scope_by_name(p, vlog_ident2(t));
      if (vlog_has_type(t))
         walk_type(p, vlog_type(t));
      break;
   case V_CLASS_DECL:
      walk_node(p, t, CTX_PROC);
      break;
   case V_DATA_TYPE:
      hset_insert(p->seen_ext, t);
      if (vlog_has_type(t))
         walk_type(p, vlog_type(t));
      if (vlog_has_ref(t) && vlog_kind(vlog_ref(t)) == V_CLASS_DECL)
         walk_node(p, vlog_ref(t), CTX_PROC);
      break;
   case V_STRUCT_DECL:
   case V_UNION_DECL:
      hset_insert(p->seen_ext, t);
      {
         const int ndecls = vlog_decls(t);
         for (int i = 0; i < ndecls; i++)
            walk_node(p, vlog_decl(t, i), CTX_PROC);
      }
      break;
   default:
      break;
   }
}

static void walk_package(vlog_sparse_plan_t *p, vlog_node_t pkg)
{
   if (pkg == NULL || hset_contains(p->seen_pkgs, pkg))
      return;
   hset_insert(p->seen_pkgs, pkg);

   const int ndecls = vlog_decls(pkg);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(pkg, i);
      switch (vlog_kind(d)) {
      case V_IMPORT_DECL:
         if (vlog_has_ref(d) && vlog_kind(vlog_ref(d)) == V_PACKAGE)
            walk_package(p, vlog_ref(d));
         break;
      case V_FUNC_DECL:
      case V_TASK_DECL:
      case V_CLASS_DECL:
      case V_VAR_DECL:
         walk_node(p, d, CTX_PROC);
         break;
      case V_TYPE_DECL:
         walk_type(p, d);
         break;
      default:
         break;
      }
   }
}

static void walk_node(vlog_sparse_plan_t *p, vlog_node_t v, use_ctx_t ctx)
{
   if (v == NULL)
      return;

   switch (vlog_kind(v)) {
   case V_NUMBER:
   case V_STRING:
   case V_REAL:
   case V_EMPTY:
   case V_NULL:
   case V_THIS:
   case V_DOLLAR:
   case V_LOOP_JUMP:
   case V_FORK_CTRL:
   case V_STRENGTH:
   case V_ATTR_INST:
   case V_DATA_TYPE:
   case V_ENUM_DECL:
   case V_ENUM_NAME:
   case V_STRUCT_DECL:
   case V_UNION_DECL:
   case V_GENVAR_DECL:
   case V_SPECPARAM:
   case V_DIMENSION:
   case V_UDP_LEVEL:
   case V_UDP_EDGE:
   case V_MODPORT:
   case V_MODPORT_PORT:
   case V_IFACE_PORT:
   case V_DPI_EXPORT:
   case V_BIND:
   case V_CONFIG:
   case V_CONFIG_RULE:
   case V_PORT_DECL:
   case V_IF_GENERATE:
   case V_FOR_GENERATE:
   case V_GEN_BLOCK:
      break;

   case V_TYPE_DECL:
      walk_type(p, v);
      break;

   case V_IMPORT_DECL:
      if (vlog_has_ref(v) && vlog_kind(vlog_ref(v)) == V_PACKAGE)
         walk_package(p, vlog_ref(v));
      break;

   case V_REF:
      if (vlog_has_ref(v)) {
         vlog_node_t d = vlog_ref(v);
         if (vlog_kind(d) == V_CLASS_DECL)
            walk_node(p, d, CTX_PROC);
         else if (vlog_kind(d) == V_VAR_DECL && vlog_has_ident2(d))
            walk_scope_by_name(p, vlog_ident2(d));

         sparse_cand_t *cand = find_cand(p, d);
         if (cand != NULL) {
            switch (ctx) {
            case CTX_QUERY:
            case CTX_READMEM:
            case CTX_FOREACH:
               break;
            case CTX_EVENT:
               disqualify(cand, vlog_loc(v),
                          "whole-array event control or wait");
               break;
            case CTX_CONT:
            case CTX_CONT_UNSUP:
               disqualify(cand, vlog_loc(v),
                          "whole-array continuous assignment or port connection");
               break;
            case CTX_FORCE:
               disqualify(cand, vlog_loc(v),
                          "force/release/assign/deassign on array");
               break;
            case CTX_SVA:
               disqualify(cand, vlog_loc(v),
                          "array used in assertion, property, or constraint");
               break;
            case CTX_OUT_ARG:
               disqualify(cand, vlog_loc(v),
                          "whole array passed to subroutine");
               break;
            case CTX_PROC:
               disqualify(cand, vlog_loc(v), "whole-array operation");
               break;
            }
         }
      }
      break;

   case V_HIER_REF:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), index_ctx(ctx));
      if (vlog_has_ref(v)) {
         sparse_cand_t *cand = find_cand(p, vlog_ref(v));
         if (cand != NULL) {
            switch (ctx) {
            case CTX_QUERY:
            case CTX_READMEM:
               break;
            case CTX_FOREACH:
               disqualify(cand, vlog_loc(v),
                          "hierarchical reference in foreach not yet supported "
                          "for sparse arrays");
               break;
            case CTX_EVENT:
               disqualify(cand, vlog_loc(v),
                          "hierarchical reference in event control or wait");
               break;
            case CTX_CONT:
            case CTX_CONT_UNSUP:
               disqualify(cand, vlog_loc(v),
                          "hierarchical reference in continuous assignment or "
                          "port connection");
               break;
            case CTX_FORCE:
               disqualify(cand, vlog_loc(v),
                          "hierarchical force/release/assign/deassign on array");
               break;
            case CTX_SVA:
               disqualify(cand, vlog_loc(v),
                          "hierarchical reference in assertion, property, or "
                          "constraint");
               break;
            case CTX_OUT_ARG:
               disqualify(cand, vlog_loc(v),
                          "hierarchical reference passed to subroutine");
               break;
            case CTX_PROC:
               disqualify(cand, vlog_loc(v),
                          "whole-array hierarchical reference");
               break;
            }
         }
      }
      break;

   case V_MOD_REF:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), ctx);
      {
         const int nparams = vlog_params(v);
         const use_ctx_t ictx = index_ctx(ctx);
         for (int i = 0; i < nparams; i++)
            walk_node(p, vlog_param(v, i), ictx);
      }
      break;

   case V_MEMBER_REF:
      {
         vlog_node_t base = vlog_value(v);
         ident_t iface_name = NULL;
         if (is_virtual_iface_expr(base, &iface_name)) {
            ident_t member = vlog_ident(v);
            for (unsigned i = 0; i < p->iface_cands.count; i++) {
               sparse_cand_t *cand = p->iface_cands.items[i];
               if (vlog_ident(cand->decl) == member
                   && iface_name_matches(cand->body, iface_name))
                  disqualify(cand, vlog_loc(v),
                             "accessed through a virtual interface");
            }
         }
         else if (vlog_has_ref(v)) {
            sparse_cand_t *cand = find_cand(p, vlog_ref(v));
            if (cand != NULL)
               disqualify(cand, vlog_loc(v),
                          "accessed through an interface member reference");
         }

         walk_node(p, base, ctx);
      }
      break;

   case V_BIT_SELECT:
      {
         const use_ctx_t ictx = index_ctx(ctx);
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            walk_node(p, vlog_param(v, i), ictx);

         vlog_node_t base = vlog_value(v);
         if (vlog_kind(base) == V_REF && vlog_has_ref(base)) {
            sparse_cand_t *cand = find_cand(p, vlog_ref(base));
            if (cand != NULL) {
               if (nparams < (int)vlog_ranges(cand->decl)) {
                  if (ctx != CTX_QUERY)
                     disqualify(cand, vlog_loc(v),
                                "partial array slice not supported for sparse arrays");
                  break;
               }
               switch (ctx) {
               case CTX_PROC:
               case CTX_QUERY:
               case CTX_CONT:
               case CTX_EVENT:
                  break;
               case CTX_CONT_UNSUP:
                  disqualify(cand, vlog_loc(v),
                             "element used in unsupported continuous context");
                  break;
               case CTX_FORCE:
                  disqualify(cand, vlog_loc(v),
                             "element used in force/release/assign/deassign");
                  break;
               case CTX_SVA:
                  disqualify(cand, vlog_loc(v),
                             "element used in assertion, property, or constraint");
                  break;
               case CTX_OUT_ARG:
                  disqualify(cand, vlog_loc(v),
                             "element passed to output/inout/ref subroutine argument");
                  break;
               case CTX_READMEM:
               case CTX_FOREACH:
                  disqualify(cand, vlog_loc(v),
                             "element used where whole array is expected");
                  break;
               }
               break;
            }
         }
         else if (vlog_kind(base) == V_HIER_REF && vlog_has_ref(base)) {
            sparse_cand_t *cand = find_cand(p, vlog_ref(base));
            if (cand != NULL) {
               if (vlog_has_value(base))
                  walk_node(p, vlog_value(base), ictx);
               if (nparams < (int)vlog_ranges(cand->decl)) {
                  if (ctx != CTX_QUERY)
                     disqualify(cand, vlog_loc(v),
                                "partial array slice not supported for sparse arrays");
                  break;
               }
               switch (ctx) {
               case CTX_PROC:
               case CTX_QUERY:
               case CTX_CONT:
               case CTX_EVENT:
                  break;
               case CTX_CONT_UNSUP:
                  disqualify(cand, vlog_loc(v),
                             "hierarchical element used in unsupported "
                             "continuous context");
                  break;
               case CTX_FORCE:
                  disqualify(cand, vlog_loc(v),
                             "hierarchical element used in "
                             "force/release/assign/deassign");
                  break;
               case CTX_SVA:
                  disqualify(cand, vlog_loc(v),
                             "hierarchical element used in assertion, property, "
                             "or constraint");
                  break;
               case CTX_OUT_ARG:
                  disqualify(cand, vlog_loc(v),
                             "hierarchical element passed to "
                             "output/inout/ref subroutine argument");
                  break;
               case CTX_READMEM:
               case CTX_FOREACH:
                  disqualify(cand, vlog_loc(v),
                             "hierarchical element used where whole array is "
                             "expected");
                  break;
               }
               break;
            }
         }

         walk_node(p, base, ctx);
      }
      break;

   case V_PART_SELECT:
      {
         const use_ctx_t ictx = index_ctx(ctx);
         if (vlog_has_left(v))
            walk_node(p, vlog_left(v), ictx);
         if (vlog_has_right(v))
            walk_node(p, vlog_right(v), ictx);

         vlog_node_t base = vlog_value(v);
         sparse_cand_t *cand = bare_cand_ref(p, base);
         if (cand != NULL) {
            if (vlog_kind(base) == V_HIER_REF && vlog_has_value(base))
               walk_node(p, vlog_value(base), ictx);
            if (ctx != CTX_QUERY)
               disqualify(cand, vlog_loc(v),
                          "array slice not supported for sparse arrays");
            break;
         }

         walk_node(p, base, ctx);
      }
      break;

   case V_SYS_TCALL:
      {
         ident_t id = vlog_ident(v);
         const int nparams = vlog_params(v);
         if (is_mem_systask(id)) {
            for (int i = 0; i < nparams; i++)
               walk_node(p, vlog_param(v, i),
                         i == 1 ? CTX_READMEM : CTX_PROC);
         }
         else if (id == ident_new("$deposit")) {
            for (int i = 0; i < nparams; i++)
               walk_node(p, vlog_param(v, i),
                         i == 0 ? CTX_FORCE : CTX_PROC);
         }
         else {
            for (int i = 0; i < nparams; i++)
               walk_node(p, vlog_param(v, i), ctx);
         }
      }
      break;

   case V_SYS_FCALL:
      {
         const int nparams = vlog_params(v);
         if (is_array_or_type_query(v)) {
            const use_ctx_t ictx = index_ctx(ctx);
            for (int i = 0; i < nparams; i++)
               walk_node(p, vlog_param(v, i), i == 0 ? CTX_QUERY : ictx);
         }
         else if (is_sampled_value_func(v)) {
            for (int i = 0; i < nparams; i++)
               walk_node(p, vlog_param(v, i), CTX_SVA);
         }
         else {
            for (int i = 0; i < nparams; i++)
               walk_node(p, vlog_param(v, i), ctx);
         }
      }
      break;

   case V_USER_FCALL:
   case V_USER_TCALL:
      {
         vlog_node_t subr = vlog_has_ref(v) ? vlog_ref(v) : NULL;
         walk_call_args(p, v, subr, ctx);
         if (subr != NULL && (vlog_kind(subr) == V_FUNC_DECL
                              || vlog_kind(subr) == V_TASK_DECL))
            walk_node(p, subr, CTX_PROC);
      }
      break;

   case V_METHOD_CALL:
      {
         if (vlog_has_value(v)) {
            vlog_node_t recv = vlog_value(v);
            sparse_cand_t *cand = bare_cand_ref(p, recv);
            if (cand != NULL)
               disqualify(cand, vlog_loc(v),
                          "array method call not supported for sparse arrays");
            else
               walk_node(p, recv, ctx);
         }

         vlog_node_t subr = NULL;
         if ((vlog_subkind(v) == V_METHOD_USER
              || vlog_subkind(v) == V_METHOD_CLASS)
             && vlog_has_ref(v))
            subr = vlog_ref(v);
         walk_call_args(p, v, subr, ctx);
         if (subr != NULL && (vlog_kind(subr) == V_FUNC_DECL
                              || vlog_kind(subr) == V_TASK_DECL))
            walk_node(p, subr, CTX_PROC);

         const int nstmts = vlog_stmts(v);
         for (int i = 0; i < nstmts; i++)
            walk_node(p, vlog_stmt(v, i), ctx);
      }
      break;

   case V_FOREACH:
      walk_node(p, vlog_value(v), CTX_FOREACH);
      {
         const int nstmts = vlog_stmts(v);
         for (int i = 0; i < nstmts; i++)
            walk_node(p, vlog_stmt(v, i), ctx);
      }
      break;

   case V_ALWAYS:
      {
         const vlog_always_kind_t ak = vlog_subkind(v);
         const bool is_comb = (ak == V_ALWAYS_COMB || ak == V_ALWAYS_LATCH
                               || ak == V_ALWAYS_COMB_DONE
                               || ak == V_ALWAYS_LATCH_DONE);
         const use_ctx_t sctx = is_comb ? CTX_CONT : CTX_PROC;
         const int nstmts = vlog_stmts(v);
         if ((ak == V_ALWAYS_COMB_DONE || ak == V_ALWAYS_LATCH_DONE)
             && nstmts == 1 && vlog_kind(vlog_stmt(v, 0)) == V_SEQ_BLOCK
             && vlog_stmts(vlog_stmt(v, 0)) == 2
             && vlog_kind(vlog_stmt(vlog_stmt(v, 0), 1)) == V_TIMING) {
            // Skip synthetic trailing @(mem, ...) generated by simp_always;
            // every actual element read/write in the body is walked in CTX_CONT.
            walk_node(p, vlog_stmt(vlog_stmt(v, 0), 0), sctx);
            break;
         }
         for (int i = 0; i < nstmts; i++)
            walk_node(p, vlog_stmt(v, i), sctx);
      }
      break;

   case V_INITIAL:
   case V_FINAL:
      {
         const int nstmts = vlog_stmts(v);
         for (int i = 0; i < nstmts; i++)
            walk_node(p, vlog_stmt(v, i), CTX_PROC);
      }
      break;

   case V_TIMING:
      walk_node(p, vlog_value(v), CTX_PROC);
      {
         const int nstmts = vlog_stmts(v);
         for (int i = 0; i < nstmts; i++)
            walk_node(p, vlog_stmt(v, i), ctx);
      }
      break;

   case V_EVENT_CONTROL:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), CTX_EVENT);
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            walk_node(p, vlog_param(v, i), CTX_EVENT);
      }
      break;

   case V_EVENT:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), CTX_EVENT);
      if (vlog_has_left(v))
         walk_node(p, vlog_left(v), CTX_EVENT);
      break;

   case V_WAIT:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), CTX_EVENT);
      {
         const int nstmts = vlog_stmts(v);
         for (int i = 0; i < nstmts; i++)
            walk_node(p, vlog_stmt(v, i), ctx);
      }
      break;

   case V_ASSIGN:
      if (ctx == CTX_PROC) {
         // Procedural assign statement
         walk_node(p, vlog_target(v), CTX_FORCE);
         walk_node(p, vlog_value(v), CTX_CONT);
      }
      else {
         const bool has_delay = vlog_has_delay(v);
         walk_node(p, vlog_target(v), has_delay ? CTX_CONT_UNSUP : CTX_CONT);
         walk_node(p, vlog_value(v), CTX_CONT);
      }
      if (vlog_has_delay(v))
         walk_node(p, vlog_delay(v), CTX_PROC);
      break;

   case V_FORCE:
   case V_RELEASE:
      if (vlog_has_target(v))
         walk_node(p, vlog_target(v), CTX_FORCE);
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), CTX_CONT_UNSUP);
      break;

   case V_DEASSIGN:
      if (vlog_has_target(v))
         walk_node(p, vlog_target(v), CTX_FORCE);
      break;

   case V_BASSIGN:
   case V_NBASSIGN:
   case V_OP_ASSIGN:
      {
         vlog_node_t target = vlog_target(v);
         sparse_cand_t *cand = bare_cand_ref(p, target);
         if (cand != NULL)
            disqualify(cand, vlog_loc(v), "whole-array assignment");
         else
            walk_node(p, target, ctx);

         vlog_node_t rhs = vlog_value(v);
         if (vlog_kind(rhs) == V_CLASS_NEW)
            walk_class_new(p, rhs, vlog_get_type(target), ctx);
         else
            walk_node(p, rhs, ctx);

         if (vlog_kind(v) != V_OP_ASSIGN && vlog_has_delay(v))
            walk_node(p, vlog_delay(v), CTX_PROC);
      }
      break;

   case V_PREFIX:
   case V_POSTFIX:
      walk_node(p, vlog_target(v), ctx);
      break;

   case V_PORT_CONN:
      if (vlog_has_value(v)) {
         vlog_node_t val = vlog_value(v);
         sparse_cand_t *cand = bare_cand_ref(p, val);
         if (cand != NULL)
            disqualify(cand, vlog_loc(v), "whole-array port connection");
         else
            walk_node(p, val, CTX_CONT);
      }
      break;

   case V_PORT_MAP:
      {
         use_ctx_t pctx = CTX_CONT_UNSUP;
         if (vlog_has_ref(v)) {
            vlog_node_t port = vlog_ref(v);
            if (vlog_kind(port) == V_PORT_DECL
                && vlog_subkind(port) == V_PORT_INPUT)
               pctx = CTX_CONT;
         }
         if (vlog_has_value(v)) {
            vlog_node_t val = vlog_value(v);
            sparse_cand_t *cand = bare_cand_ref(p, val);
            if (cand != NULL)
               disqualify(cand, vlog_loc(v), "whole-array port connection");
            else
               walk_node(p, val, pctx);
         }
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            walk_node(p, vlog_param(v, i), pctx);
      }
      break;

   case V_INST_LIST:
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            walk_node(p, vlog_param(v, i), CTX_PROC);

         const int nstmts = vlog_stmts(v);
         for (int i = 0; i < nstmts; i++)
            walk_node(p, vlog_stmt(v, i), CTX_CONT);
      }
      break;

   case V_MOD_INST:
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            walk_node(p, vlog_param(v, i), CTX_CONT);
      }
      break;

   case V_GATE_INST:
      if (vlog_has_target(v))
         walk_node(p, vlog_target(v), CTX_CONT_UNSUP);
      if (vlog_has_delay(v))
         walk_node(p, vlog_delay(v), CTX_PROC);
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            walk_node(p, vlog_param(v, i), CTX_CONT_UNSUP);
      }
      break;

   case V_SPECIFY:
      {
         const int nstmts = vlog_stmts(v);
         for (int i = 0; i < nstmts; i++)
            walk_node(p, vlog_stmt(v, i), CTX_CONT_UNSUP);
      }
      break;

   case V_TCHECK:
      if (vlog_has_left(v))
         walk_node(p, vlog_left(v), CTX_CONT_UNSUP);
      if (vlog_has_right(v))
         walk_node(p, vlog_right(v), CTX_CONT_UNSUP);
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            walk_node(p, vlog_param(v, i), CTX_CONT_UNSUP);
      }
      break;

   case V_TCHECK_EVENT:
   case V_UDP_TABLE:
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            walk_node(p, vlog_param(v, i), CTX_CONT_UNSUP);
      }
      break;

   case V_PATH:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), CTX_CONT_UNSUP);
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            walk_node(p, vlog_param(v, i), CTX_CONT_UNSUP);
      }
      break;

   case V_DEFPARAM:
      if (vlog_has_target(v))
         walk_node(p, vlog_target(v), CTX_CONT_UNSUP);
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), CTX_CONT_UNSUP);
      break;

   case V_ASSERT:
   case V_ASSUME:
   case V_COVER:
   case V_EXPECT:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), CTX_SVA);
      {
         const int nconds = vlog_conds(v);
         for (int i = 0; i < nconds; i++)
            walk_node(p, vlog_cond(v, i), CTX_PROC);
      }
      break;

   case V_SVA_DECL:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), CTX_SVA);
      break;

   case V_SVA_OP:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), CTX_SVA);
      if (vlog_has_left(v))
         walk_node(p, vlog_left(v), CTX_SVA);
      if (vlog_has_right(v))
         walk_node(p, vlog_right(v), CTX_SVA);
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            walk_node(p, vlog_param(v, i), CTX_SVA);
      }
      break;

   case V_PROP_SPEC:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), CTX_SVA);
      if (vlog_has_target(v))
         walk_node(p, vlog_target(v), CTX_SVA);
      if (vlog_has_left(v))
         walk_node(p, vlog_left(v), CTX_SVA);
      break;

   case V_STREAM:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), index_ctx(ctx));
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++) {
            vlog_node_t item = vlog_param(v, i);
            sparse_cand_t *cand = bare_cand_ref(p, item);
            if (cand != NULL)
               disqualify(cand, vlog_loc(v), "streaming operator on array");
            else
               walk_node(p, item, ctx);
         }
      }
      break;

   case V_STD_RANDOMIZE:
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            walk_node(p, vlog_param(v, i), CTX_OUT_ARG);
         const int nstmts = vlog_stmts(v);
         for (int i = 0; i < nstmts; i++)
            walk_node(p, vlog_stmt(v, i), CTX_SVA);
      }
      break;

   case V_CONSTRAINT:
   case V_CONS_BLOCK:
      {
         const int nstmts = vlog_stmts(v);
         for (int i = 0; i < nstmts; i++)
            walk_node(p, vlog_stmt(v, i), CTX_SVA);
      }
      break;

   case V_CONS_EXPR:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), CTX_SVA);
      break;

   case V_CONS_IMPLY:
   case V_CONS_FOREACH:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), CTX_SVA);
      {
         const int nstmts = vlog_stmts(v);
         for (int i = 0; i < nstmts; i++)
            walk_node(p, vlog_stmt(v, i), CTX_SVA);
      }
      break;

   case V_CONS_IF:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), CTX_SVA);
      if (vlog_has_left(v))
         walk_node(p, vlog_left(v), CTX_SVA);
      if (vlog_has_right(v))
         walk_node(p, vlog_right(v), CTX_SVA);
      break;

   case V_CONS_UNIQUE:
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            walk_node(p, vlog_param(v, i), CTX_SVA);
      }
      break;

   case V_CONS_SOLVE:
      if (vlog_has_left(v))
         walk_node(p, vlog_left(v), CTX_SVA);
      if (vlog_has_right(v))
         walk_node(p, vlog_right(v), CTX_SVA);
      break;

   case V_TASK_DECL:
   case V_FUNC_DECL:
      if (hset_contains(p->seen_ext, v))
         break;
      hset_insert(p->seen_ext, v);
      if (vlog_has_ident2(v))
         walk_scope_by_name(p, vlog_ident2(v));
      if (vlog_kind(v) == V_FUNC_DECL && vlog_has_type(v))
         walk_type(p, vlog_type(v));
      {
         const int nports = vlog_ports(v);
         for (int i = 0; i < nports; i++)
            walk_node(p, vlog_port(v, i), CTX_PROC);
         const int ndecls = vlog_decls(v);
         for (int i = 0; i < ndecls; i++)
            walk_node(p, vlog_decl(v, i), CTX_PROC);
         const int nstmts = vlog_stmts(v);
         for (int i = 0; i < nstmts; i++)
            walk_node(p, vlog_stmt(v, i), CTX_PROC);
      }
      break;

   case V_CONSTRUCTOR:
      {
         vlog_node_t prev_ctor = p->cur_ctor;
         p->cur_ctor = v;
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            walk_node(p, vlog_param(v, i), CTX_PROC);
         const int ndecls = vlog_decls(v);
         for (int i = 0; i < ndecls; i++)
            walk_node(p, vlog_decl(v, i), CTX_PROC);
         const int nstmts = vlog_stmts(v);
         for (int i = 0; i < nstmts; i++)
            walk_node(p, vlog_stmt(v, i), CTX_PROC);
         p->cur_ctor = prev_ctor;
      }
      break;

   case V_CLASS_DECL:
      if (hset_contains(p->seen_ext, v))
         break;
      hset_insert(p->seen_ext, v);
      if (vlog_has_ident2(v))
         walk_scope_by_name(p, vlog_ident2(v));
      if (vlog_has_ref(v)) {
         vlog_node_t base = vlog_ref(v);
         walk_node(p, base, CTX_PROC);
         if (vlog_params(v) > 0 && vlog_kind(base) == V_CLASS_DECL)
            walk_call_args(p, v, find_class_ctor(base), CTX_PROC);
      }
      {
         const int ndecls = vlog_decls(v);
         for (int i = 0; i < ndecls; i++)
            walk_node(p, vlog_decl(v, i), CTX_PROC);
      }
      break;

   case V_VAR_DECL:
   case V_LOCAL_DECL:
   case V_TF_PORT_DECL:
      if (vlog_has_type(v))
         walk_type(p, vlog_type(v));
      if (vlog_has_value(v)) {
         vlog_node_t val = vlog_value(v);
         if (vlog_kind(val) == V_CLASS_NEW)
            walk_class_new(p, val, vlog_has_type(v) ? vlog_type(v) : NULL,
                           CTX_PROC);
         else
            walk_node(p, val, CTX_PROC);
      }
      break;

   case V_PARAM_DECL:
   case V_LOCALPARAM:
   case V_PARAM_ASSIGN:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), CTX_PROC);
      break;

   case V_NET_DECL:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), CTX_CONT);
      break;

   case V_SEQ_BLOCK:
   case V_FORK:
      {
         const int ndecls = vlog_decls(v);
         for (int i = 0; i < ndecls; i++)
            walk_node(p, vlog_decl(v, i), ctx);
         const int nstmts = vlog_stmts(v);
         for (int i = 0; i < nstmts; i++)
            walk_node(p, vlog_stmt(v, i), ctx);
      }
      break;

   case V_IF:
      {
         const int nconds = vlog_conds(v);
         for (int i = 0; i < nconds; i++)
            walk_node(p, vlog_cond(v, i), ctx);
      }
      break;

   case V_COND:
   case V_WHILE:
   case V_DO_WHILE:
   case V_REPEAT:
   case V_CASE:
   case V_RANDCASE_ITEM:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), ctx);
      {
         const int nstmts = vlog_stmts(v);
         for (int i = 0; i < nstmts; i++)
            walk_node(p, vlog_stmt(v, i), ctx);
      }
      break;

   case V_CASE_ITEM:
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            walk_node(p, vlog_param(v, i), ctx);
         const int nstmts = vlog_stmts(v);
         for (int i = 0; i < nstmts; i++)
            walk_node(p, vlog_stmt(v, i), ctx);
      }
      break;

   case V_FOREVER:
   case V_FOR_STEP:
   case V_RANDCASE:
      {
         const int nstmts = vlog_stmts(v);
         for (int i = 0; i < nstmts; i++)
            walk_node(p, vlog_stmt(v, i), ctx);
      }
      break;

   case V_FOR_LOOP:
      if (vlog_has_left(v))
         walk_node(p, vlog_left(v), ctx);
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), ctx);
      if (vlog_has_right(v))
         walk_node(p, vlog_right(v), ctx);
      {
         const int nstmts = vlog_stmts(v);
         for (int i = 0; i < nstmts; i++)
            walk_node(p, vlog_stmt(v, i), ctx);
      }
      break;

   case V_FOR_INIT:
      {
         const int ndecls = vlog_decls(v);
         for (int i = 0; i < ndecls; i++)
            walk_node(p, vlog_decl(v, i), ctx);
         const int nstmts = vlog_stmts(v);
         for (int i = 0; i < nstmts; i++)
            walk_node(p, vlog_stmt(v, i), ctx);
      }
      break;

   case V_BINARY:
   case V_INSIDE_RANGE:
      walk_node(p, vlog_left(v), ctx);
      walk_node(p, vlog_right(v), ctx);
      break;

   case V_COND_EXPR:
   case V_MIN_TYP_MAX:
      walk_node(p, vlog_value(v), ctx);
      walk_node(p, vlog_left(v), ctx);
      walk_node(p, vlog_right(v), ctx);
      break;

   case V_UNARY:
   case V_VOID_CALL:
   case V_RETURN:
   case V_EVENT_TRIGGER:
   case V_DISABLE:
   case V_NAMED_ARG:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), ctx);
      break;

   case V_DELAY_CONTROL:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), ctx);
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            walk_node(p, vlog_param(v, i), ctx);
      }
      break;

   case V_CONCAT:
   case V_INSIDE:
   case V_DIST:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), ctx);
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            walk_node(p, vlog_param(v, i), ctx);
      }
      break;

   case V_CLASS_NEW:
      walk_class_new(p, v, NULL, ctx);
      break;

   case V_PATTERN_EXPR:
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            walk_node(p, vlog_param(v, i), ctx);
      }
      break;

   case V_SUPER_CALL:
      {
         vlog_node_t base_ctor = NULL;
         if (p->cur_ctor != NULL && vlog_has_ref(p->cur_ctor)) {
            vlog_node_t cls = vlog_ref(p->cur_ctor);
            if (vlog_kind(cls) == V_CLASS_DECL && vlog_has_ref(cls))
               base_ctor = find_class_ctor(vlog_ref(cls));
         }
         if (base_ctor != NULL)
            walk_call_args(p, v, base_ctor, ctx);
         else {
            const int nparams = vlog_params(v);
            for (int i = 0; i < nparams; i++)
               walk_node(p, vlog_param(v, i), CTX_OUT_ARG);
         }
      }
      break;

   case V_PATTERN_ITEM:
      if (vlog_has_left(v))
         walk_node(p, vlog_left(v), ctx);
      if (vlog_has_right(v))
         walk_node(p, vlog_right(v), ctx);
      break;

   case V_DIST_ITEM:
      if (vlog_has_left(v))
         walk_node(p, vlog_left(v), ctx);
      if (vlog_has_right(v))
         walk_node(p, vlog_right(v), ctx);
      if (vlog_has_delay(v))
         walk_node(p, vlog_delay(v), ctx);
      break;

   case V_CAST:
      if (vlog_has_type(v))
         walk_type(p, vlog_type(v));
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), ctx);
      if (vlog_has_left(v))
         walk_node(p, vlog_left(v), ctx);
      break;

   case V_DYNAMIC_NEW:
      if (vlog_has_left(v))
         walk_node(p, vlog_left(v), ctx);
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), ctx);
      break;

   case V_MATCHES:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), ctx);
      if (vlog_has_left(v))
         walk_node(p, vlog_left(v), ctx);
      break;

   case V_MATCH_PAT:
      if (vlog_has_value(v))
         walk_node(p, vlog_value(v), ctx);
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            walk_node(p, vlog_param(v, i), ctx);
      }
      break;

   default:
      break;
   }
}

static void scan_body(vlog_sparse_plan_t *p, vlog_node_t body)
{
   const int ndecls = vlog_decls(body);
   for (int i = 0; i < ndecls; i++)
      walk_node(p, vlog_decl(body, i), CTX_PROC);

   const int nstmts = vlog_stmts(body);
   for (int i = 0; i < nstmts; i++)
      walk_node(p, vlog_stmt(body, i), CTX_CONT);
}

////////////////////////////////////////////////////////////////////////////////
// Public API

vlog_sparse_plan_t *vlog_sparse_plan_build(tree_t top)
{
   assert(tree_kind(top) == T_ELAB);

   vlog_sparse_plan_t *p = xcalloc(sizeof(vlog_sparse_plan_t));
   p->top         = top;
   p->threshold   = (uint64_t)opt_get_size(OPT_SPARSE_THRESHOLD);
   p->cands             = hash_new(64);
   p->pkg_cands         = hash_new(16);
   p->ns_scopes         = hash_new(16);
   p->seen_bodies       = hset_new(64);
   p->body_inst_counts  = hash_new(64);
   p->seen_pkgs         = hset_new(16);
   p->seen_collect_pkgs = hset_new(16);
   p->seen_discover     = hset_new(32);
   p->seen_ext          = hset_new(64);
   p->port_vars         = hset_new(64);

   // Threshold 0 disables sparse arrays completely (today's behaviour)
   if (p->threshold == 0)
      return p;

   const int ntop_decls = tree_decls(top);
   for (int i = 0; i < ntop_decls; i++) {
      tree_t td = tree_decl(top, i);
      if (tree_kind(td) == T_VERILOG
          && vlog_kind(tree_vlog(td)) == V_NAMESPACE) {
         vlog_node_t ns = tree_vlog(td);
         hash_put(p->ns_scopes, tree_ident(td), ns);
         discover_pkg_scope(p, ns);
      }
   }

   const int ntops = tree_stmts(top);
   for (int i = 0; i < ntops; i++)
      collect_blocks(p, tree_stmt(top, i));

   for (unsigned i = 0; i < p->bodies.count; i++) {
      vlog_node_t body = p->bodies.items[i];
      const uint64_t inst_count =
         (uint64_t)(uintptr_t)hash_get(p->body_inst_counts, body);
      collect_body_cands(p, body, inst_count > 0 ? inst_count : 1);
   }

   for (unsigned i = 0; i < p->bodies.count; i++)
      vlog_visit(p->bodies.items[i], discover_pkg_cb, p);

   for (unsigned i = 0; i < p->blocks.count; i++) {
      tree_t b = p->blocks.items[i];
      const int ndecls = tree_decls(b);
      for (int j = 1; j < ndecls; j++) {
         tree_t td = tree_decl(b, j);
         if (tree_kind(td) == T_VERILOG) {
            vlog_node_t vn = tree_vlog(td);
            if (vlog_kind(vn) == V_PORT_MAP)
               vlog_visit(vn, discover_pkg_cb, p);
         }
      }
   }

   if (p->order.count > 0) {
      for (unsigned i = 0; i < p->bodies.count; i++)
         scan_body(p, p->bodies.items[i]);

      for (unsigned i = 0; i < p->pkgs.count; i++)
         walk_package(p, p->pkgs.items[i]);

      for (unsigned i = 0; i < p->blocks.count; i++) {
         tree_t b = p->blocks.items[i];
         const int ndecls = tree_decls(b);
         for (int j = 1; j < ndecls; j++) {
            tree_t td = tree_decl(b, j);
            if (tree_kind(td) == T_VERILOG) {
               vlog_node_t vn = tree_vlog(td);
               if (vlog_kind(vn) == V_PORT_MAP)
                  walk_node(p, vn, CTX_CONT);
            }
         }
      }

      const bool verbose = sparse_verbose();
      for (unsigned i = 0; i < p->order.count; i++) {
         sparse_cand_t *cand = p->order.items[i];
         cand->sparse = !cand->disqualified;

         if (verbose) {
            const char *band = cand->total_bits > (uint64_t)INT32_MAX
               ? "required" : "optional";
            if (cand->sparse)
               notef("sparse array '%s.%s' (%"PRIu64" x %"PRIu64" = %"PRIu64
                     " bits): sparse (%s)",
                     istr(vlog_ident(cand->body)), istr(vlog_ident(cand->decl)),
                     cand->count, cand->elem_bits, cand->total_bits, band);
            else if (!loc_invalid_p(&cand->disqual_loc)
                     && !loc_eq(&cand->disqual_loc, vlog_loc(cand->decl)))
               notef("sparse array '%s.%s' (%"PRIu64" x %"PRIu64" = %"PRIu64
                     " bits): dense (%s) -- %s (%s:%u)",
                     istr(vlog_ident(cand->body)), istr(vlog_ident(cand->decl)),
                     cand->count, cand->elem_bits, cand->total_bits, band,
                     cand->disqual_reason, loc_file_str(&cand->disqual_loc),
                     cand->disqual_loc.first_line);
            else
               notef("sparse array '%s.%s' (%"PRIu64" x %"PRIu64" = %"PRIu64
                     " bits): dense (%s) -- %s",
                     istr(vlog_ident(cand->body)), istr(vlog_ident(cand->decl)),
                     cand->count, cand->elem_bits, cand->total_bits, band,
                     cand->disqual_reason);
         }
      }
   }

   return p;
}

void vlog_sparse_plan_free(vlog_sparse_plan_t *p)
{
   if (p == NULL)
      return;

   if (current_sparse_plan == p)
      current_sparse_plan = NULL;

   for (unsigned i = 0; i < p->order.count; i++)
      free(p->order.items[i]);

   ACLEAR(p->order);
   ACLEAR(p->iface_cands);
   ACLEAR(p->bodies);
   ACLEAR(p->pkgs);
   ACLEAR(p->blocks);
   hash_free(p->cands);
   hash_free(p->pkg_cands);
   hash_free(p->ns_scopes);
   hset_free(p->seen_bodies);
   hash_free(p->body_inst_counts);
   hset_free(p->seen_pkgs);
   hset_free(p->seen_collect_pkgs);
   hset_free(p->seen_discover);
   hset_free(p->seen_ext);
   hset_free(p->port_vars);
   free(p);
}

vlog_sparse_plan_t *vlog_sparse_plan_set_current(vlog_sparse_plan_t *p)
{
   vlog_sparse_plan_t *prev = current_sparse_plan;
   current_sparse_plan = p;
   return prev;
}

vlog_sparse_plan_t *vlog_sparse_plan_current(void)
{
   return current_sparse_plan;
}

tree_t vlog_sparse_plan_top(const vlog_sparse_plan_t *p)
{
   return p != NULL ? p->top : NULL;
}

bool vlog_sparse_is(vlog_node_t decl)
{
   if (current_sparse_plan == NULL || decl == NULL)
      return false;

   sparse_cand_t *cand = find_cand(current_sparse_plan, decl);
   return cand != NULL && cand->sparse;
}

bool vlog_sparse_disqualified(vlog_node_t decl, const loc_t **use_loc,
                              const char **reason)
{
   if (current_sparse_plan == NULL || decl == NULL)
      return false;

   sparse_cand_t *cand = find_cand(current_sparse_plan, decl);
   if (cand == NULL || !cand->disqualified)
      return false;

   if (use_loc != NULL)
      *use_loc = loc_invalid_p(&cand->disqual_loc) ? NULL : &cand->disqual_loc;
   if (reason != NULL)
      *reason = cand->disqual_reason;
   return true;
}

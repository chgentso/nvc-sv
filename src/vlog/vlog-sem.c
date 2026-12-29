//
//  Copyright (C) 2022-2026  Nick Gasson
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
#include "common.h"
#include "array.h"
#include "diag.h"
#include "hash.h"
#include "ident.h"
#include "mask.h"
#include "object.h"
#include "option.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-number.h"
#include "vlog/vlog-phase.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t type_mask_t;
#define TM(x) (1u << (x))
#define TM_ERROR  0
#define TM_ANY    ~0u
#define TM_EMPTY  TM(31)
#define TM_CONST  TM(30)
#define TM_CLASS  TM(29)
#define TM_STRUCT TM(28)
#define TM_UNION  TM(27)
#define TM_ENUM   TM(26)
#define TM_VOID   TM(25)
#define TM_ARRAY  \
   (TM(DT_DYNARRAY) | TM(DT_QUEUE) | TM(DT_STRING) | TM(DT_ASSOC))
#define TM_INTEGRAL \
   (TM(DT_LOGIC) | TM(DT_INTEGER) | TM(DT_BYTE) | TM(DT_SHORTINT) \
    | TM(DT_INT) | TM(DT_LONGINT) | TM(DT_TIME) | TM(DT_BIT) | TM_ENUM \
    | TM(DT_IMPLICIT))
#define TM_REAL (TM(DT_REAL) | TM(DT_SHORTREAL) | TM(DT_REALTIME))
#define TM_STRICT (TM_STRUCT | TM_UNION | TM_CLASS)

static void vlog_check_decls(vlog_node_t v);
static void vlog_check_stmts(vlog_node_t v);
static void vlog_check_ranges(vlog_node_t v);
static bool vlog_check_callee(vlog_node_t v);
static type_mask_t vlog_check_expr(vlog_node_t v);
static void vlog_check_ref_ports(vlog_node_t v);
static type_mask_t vlog_check_cast_call(vlog_node_t v);
static bool in_constructor = false;
static bool in_interface = false;
static bool in_checker = false;
static bool in_checker_initial = false;
static bool in_always_comb = false;
static bool in_always_ff = false;
static unsigned loop_depth = 0;
static unsigned in_generate = 0;
static unsigned in_constraint = 0;
static unsigned check_depth = 0;
static A(vlog_node_t) const_funcs = AINIT;
static A(vlog_node_t) class_stack = AINIT;

static vlog_node_t vlog_find_class_ctor(vlog_node_t cls, vlog_node_t *owner)
{
   for (vlog_node_t c = cls; c != NULL && vlog_kind(c) == V_CLASS_DECL; ) {
      const int ndecls = vlog_decls(c);
      for (int i = 0; i < ndecls; i++) {
         vlog_node_t d = vlog_decl(c, i);
         if (vlog_kind(d) == V_CONSTRUCTOR) {
            if (owner != NULL)
               *owner = c;
            return d;
         }
      }
      if (vlog_params(c) > 0)
         return NULL;   // Explicit extends Base(args) satisfies parent ctor
      c = vlog_has_ref(c) ? vlog_ref(c) : NULL;
   }
   return NULL;
}

static vlog_node_t vlog_class_member_owner(vlog_node_t cls, vlog_node_t decl)
{
   for (vlog_node_t c = cls; c != NULL && vlog_kind(c) == V_CLASS_DECL; ) {
      const int ndecls = vlog_decls(c);
      for (int i = 0; i < ndecls; i++) {
         if (vlog_decl(c, i) == decl)
            return c;
      }
      c = vlog_has_ref(c) ? vlog_ref(c) : NULL;
   }
   return NULL;
}

static bool vlog_same_generic_class(vlog_node_t a, vlog_node_t b)
{
   if (a == b || vlog_ident(a) == vlog_ident(b))
      return true;
   if (!((vlog_flags(a) | vlog_flags(b)) & (VLOG_F_GENERIC | VLOG_F_SPEC)))
      return false;

   const char *sa = istr(vlog_ident(a)), *sb = istr(vlog_ident(b));
   const char *ea = strchr(sa, '@');
   const char *eb = strchr(sb, '@');
   const size_t la = ea ? (size_t)(ea - sa) : strlen(sa);
   const size_t lb = eb ? (size_t)(eb - sb) : strlen(sb);
   return la == lb && strncmp(sa, sb, la) == 0;
}

static bool vlog_can_access_member(vlog_node_t owner, vlog_node_t decl)
{
   if (owner == NULL || decl == NULL)
      return true;
   const vlog_flags_t vis = vlog_flags(decl) & (VLOG_F_LOCAL | VLOG_F_PROTECTED);
   if (vis == 0)
      return true;

   for (unsigned i = 0; i < class_stack.count; i++) {
      vlog_node_t cur = class_stack.items[i];
      if (vlog_same_generic_class(cur, owner))
         return true;
      if ((vis & VLOG_F_PROTECTED) && vlog_class_derives(cur, owner))
         return true;
   }
   return false;
}

static bool vlog_decl_visible_in_stack(vlog_node_t decl)
{
   const vlog_flags_t vis = vlog_flags(decl) & (VLOG_F_LOCAL | VLOG_F_PROTECTED);
   if (vis == 0)
      return true;

   for (unsigned i = 0; i < class_stack.count; i++) {
      vlog_node_t cur = class_stack.items[i];
      vlog_node_t owner = vlog_class_member_owner(cur, decl);
      if (owner == cur)
         return true;
      if (owner != NULL && (vis & VLOG_F_PROTECTED))
         return true;
   }
   return false;
}

static void name_for_diag(diag_t *d, vlog_node_t v, const char *alt)
{
   switch (vlog_kind(v)) {
   case V_REF:
      diag_printf(d, "'%s'", istr(vlog_ident(v)));
      break;
   default:
      diag_printf(d, "%s", alt);
      break;
   }
}

static type_mask_t get_type_mask(vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_DATA_TYPE:
      switch (vlog_subkind(v)) {
      case DT_PROCESS:
      case DT_VIRTUAL:
      case DT_CHANDLE:
      case DT_EVENT:
      case DT_MAILBOX:
      case DT_SEMAPHORE:
         return TM(vlog_subkind(v)) | TM_CLASS;   // Can be compared with null
      default:
         return TM(vlog_subkind(v));
      }
   case V_STRUCT_DECL:
      return (vlog_flags(v) & VLOG_F_PACKED) ? TM_INTEGRAL : TM_STRUCT;
   case V_UNION_DECL:
      return (vlog_flags(v) & VLOG_F_PACKED) ? TM_INTEGRAL : TM_UNION;
   case V_CLASS_DECL:
      return TM_CLASS;
   case V_ENUM_DECL:
      return TM_ENUM;
   case V_ENUM_NAME:
      return TM_ENUM | TM_CONST;
   case V_PARAM_DECL:
   case V_LOCALPARAM:
   case V_GENVAR_DECL:
      return get_type_mask(vlog_type(v)) | TM_CONST;
   case V_VAR_DECL:
   case V_NET_DECL:
   case V_PORT_DECL:
   case V_TF_PORT_DECL:
   case V_TYPE_DECL:
   case V_LOCAL_DECL:
      return get_type_mask(vlog_type(v));
   case V_FUNC_DECL:
      if (!vlog_has_type(v))
         return TM_VOID;
      return get_type_mask(vlog_type(v));
   case V_TASK_DECL:
      return TM_VOID;
   case V_MODULE:
   case V_MOD_INST:
      return TM_INTEGRAL;   // Scope given to a system task
   default:
      CANNOT_HANDLE(v);
   }
}

static const char *type_mask_str(type_mask_t tm)
{
   switch (tm & ~(TM_CONST)) {
   case TM(DT_LOGIC): return "logic";
   case TM(DT_BIT): return "bit";
   case TM(DT_BYTE): return "byte";
   case TM(DT_INT): return "int";
   case TM(DT_SHORTINT): return "shortint";
   case TM(DT_REAL): return "real";
   case TM(DT_SHORTREAL): return "shortreal";
   case TM(DT_REALTIME): return "realtime";
   case TM(DT_TIME): return "time";
   case TM(DT_STRING): return "string";
   case TM(DT_DYNARRAY): return "dynamic array";
   case TM(DT_QUEUE): return "queue";
   case TM(DT_ASSOC): return "associative array";
   case TM_REAL: return "real";
   case TM_CLASS: return "class";
   case TM(DT_PROCESS) | TM_CLASS: return "process";
   case TM(DT_CHANDLE) | TM_CLASS: return "chandle";
   case TM(DT_EVENT) | TM_CLASS: return "event";
   case TM(DT_VIRTUAL) | TM_CLASS: return "virtual interface";
   case TM(DT_MAILBOX) | TM_CLASS: return "mailbox";
   case TM(DT_SEMAPHORE) | TM_CLASS: return "semaphore";
   case TM_STRUCT: return "struct";
   case TM_UNION: return "union";
   case TM_ENUM: return "enum";
   default: return (tm & TM_INTEGRAL) ? "integral" : "unknown";
   }
}

static int vlog_unpacked_dims(vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_VAR_DECL:
   case V_NET_DECL:
   case V_PORT_DECL:
   case V_LOCAL_DECL:
   case V_TF_PORT_DECL:
   case V_PARAM_DECL:
   case V_LOCALPARAM:
      {
         int ndims = vlog_ranges(v);
         if (vlog_has_type(v)) {
            vlog_node_t dt = vlog_get_type(vlog_type(v));
            if (dt != NULL && vlog_kind(dt) == V_DATA_TYPE
                && vlog_subkind(dt) == DT_DYNARRAY)
               ndims += vlog_ranges(dt);
         }
         return ndims;
      }
   case V_REF:
   case V_MEMBER_REF:
      {
         vlog_node_t decl = vlog_has_ref(v) ? vlog_ref(v) : NULL;
         if (decl == NULL)
            return 0;

         int ndims = 0;
         switch (vlog_kind(decl)) {
         case V_VAR_DECL:
         case V_NET_DECL:
         case V_PORT_DECL:
         case V_LOCAL_DECL:
         case V_TF_PORT_DECL:
         case V_PARAM_DECL:
         case V_LOCALPARAM:
            ndims += vlog_ranges(decl);
            if (vlog_has_type(decl)) {
               vlog_node_t dt = vlog_get_type(vlog_type(decl));
               if (dt != NULL && vlog_kind(dt) == V_DATA_TYPE
                   && vlog_subkind(dt) == DT_DYNARRAY)
                  ndims += vlog_ranges(dt);
            }
            break;
         default:
            break;
         }
         return ndims;
      }
   case V_BIT_SELECT:
      {
         const int d = vlog_unpacked_dims(vlog_value(v)) - vlog_params(v);
         return d > 0 ? d : 0;
      }
   case V_PART_SELECT:
      return vlog_unpacked_dims(vlog_value(v));
   default:
      return 0;
   }
}

static void vlog_check_concat_lvalue(vlog_node_t v)
{
   if (vlog_kind(v) == V_CONCAT)
      return;

   if (vlog_unpacked_dims(v) > 0) {
      error_at(vlog_loc(v), "unpacked array cannot be used in an lvalue "
               "concatenation");
      return;
   }

   vlog_node_t type = vlog_get_type(v);
   if (type == NULL)
      return;

   const type_mask_t mask = get_type_mask(type);
   if (mask != TM_ERROR && !(mask & TM_INTEGRAL))
      error_at(vlog_loc(v), "non-integral target of type '%s' cannot be used "
               "in an lvalue concatenation", type_mask_str(mask));
}

static bool vlog_is_handle_member(vlog_node_t v)
{
   vlog_node_t pt = vlog_get_type(vlog_value(v));
   return pt != NULL
      && (vlog_kind(pt) == V_CLASS_DECL
          || (vlog_kind(pt) == V_DATA_TYPE && vlog_subkind(pt) == DT_VIRTUAL));
}

static bool in_pca_process = false;
static vlog_node_t stmt_method_call = NULL;
static vlog_node_t void_call_target = NULL;

static bool vlog_stable_const(vlog_node_t v, int64_t *value)
{
   // A constant that cannot change when a parameter is overridden

   switch (vlog_kind(v)) {
   case V_NUMBER:
      {
         number_t n = vlog_number(v);
         if (!number_is_defined(n))
            return false;
         *value = number_integer(n);
         return true;
      }
   case V_REF:
      return vlog_has_ref(v) && vlog_stable_const(vlog_ref(v), value);
   case V_LOCALPARAM:
      return !(vlog_flags(v) & VLOG_F_SPECPARAM) && vlog_has_value(v)
         && vlog_stable_const(vlog_value(v), value);
   case V_ENUM_NAME:
      return vlog_has_value(v) && vlog_stable_const(vlog_value(v), value);
   case V_UNARY:
      if (vlog_subkind(v) == V_UNARY_NEG && vlog_stable_const(vlog_value(v), value)) {
         *value = -*value;
         return true;
      }
      return false;
   case V_BINARY:
      {
         int64_t l, r;
         if (!vlog_stable_const(vlog_left(v), &l)
             || !vlog_stable_const(vlog_right(v), &r))
            return false;

         switch (vlog_subkind(v)) {
         case V_BINARY_PLUS: *value = l + r; return true;
         case V_BINARY_MINUS: *value = l - r; return true;
         case V_BINARY_TIMES: *value = l * r; return true;
         default: return false;
         }
      }
   default:
      return false;
   }
}

static bool vlog_is_variable_ref(vlog_node_t v)
{
   if (vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return false;

   switch (vlog_kind(vlog_ref(v))) {
   case V_VAR_DECL:
   case V_NET_DECL:
   case V_LOCAL_DECL:
   case V_TF_PORT_DECL:
      return true;
   default:
      return false;
   }
}

static void vlog_check_variable_lvalue(vlog_node_t v, vlog_node_t where)
{
   switch (vlog_kind(v)) {
   case V_VAR_DECL:
   case V_LOCAL_DECL:
      if (vlog_flags(v) & VLOG_F_CONST) {
         // An instance constant (non-static class property without an initial
         // value) may be assigned in the class constructor (8.19)
         const bool inst_const = vlog_kind(v) == V_VAR_DECL
            && (vlog_flags(v) & VLOG_F_PROPERTY)
            && !(vlog_flags(v) & VLOG_F_STATIC)
            && !vlog_has_value(v);
         const bool on_this = vlog_kind(where) != V_MEMBER_REF
            || vlog_kind(vlog_value(where)) == V_THIS;
         const bool same_owner = class_stack.count == 0
            || vlog_class_member_owner(class_stack.items[class_stack.count - 1],
                                       v)
               == class_stack.items[class_stack.count - 1];
         if (!(in_constructor && inst_const && on_this && same_owner))
            error_at(vlog_loc(where), "cannot assign to const variable '%s'",
                     istr(vlog_ident(v)));
      }
      return;
   case V_FUNC_DECL:
   case V_STRUCT_DECL:
   case V_ENUM_DECL:
   case V_UNION_DECL:
   case V_GENVAR_DECL:
   case V_TF_PORT_DECL:
   case V_HIER_REF:
      return;
   case V_THIS:
   case V_METHOD_CALL:
   case V_USER_FCALL:
      if (v != where)
         return;
      break;
   case V_REF:
      if (vlog_has_ref(v))
         vlog_check_variable_lvalue(vlog_ref(v), v);
      return;
   case V_BIT_SELECT:
   case V_PART_SELECT:
      vlog_check_variable_lvalue(vlog_value(v), v);
      return;
   case V_MEMBER_REF:
      // Modifying a property of a const class handle or virtual interface
      // modifies the referenced object, not the handle itself (8.19)
      if (vlog_is_handle_member(v)) {
         if (vlog_has_ref(v))
            vlog_check_variable_lvalue(vlog_ref(v), v);
         return;
      }
      vlog_check_variable_lvalue(vlog_value(v), v);
      return;
   case V_CONCAT:
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++) {
            vlog_node_t p = vlog_param(v, i);
            vlog_check_variable_lvalue(p, p);
            vlog_check_concat_lvalue(p);
         }
      }
      return;
   case V_STREAM:
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++) {
            vlog_node_t p = vlog_param(v, i);
            vlog_check_variable_lvalue(p, p);
         }
      }
      return;
   case V_PORT_DECL:
      if (vlog_has_ref(v)) {
         vlog_check_variable_lvalue(vlog_ref(v), where);
         return;
      }
      else if (!is_implicit_data_type(vlog_type(v)))
         return;
      break;
   default:
      break;
   }

   diag_t *d = diag_new(DIAG_ERROR, vlog_loc(where));
   name_for_diag(d, where, "target");
   diag_printf(d, " cannot be assigned in a procedural block");
   diag_emit(d);
}

static void vlog_check_net_lvalue(vlog_node_t v, vlog_node_t where)
{
   switch (vlog_kind(v)) {
   case V_VAR_DECL:
      if (vlog_flags(v) & VLOG_F_CONST)
         error_at(vlog_loc(where), "cannot assign to const variable '%s'",
                  istr(vlog_ident(v)));
      return;
   case V_NET_DECL:
   case V_HIER_REF:
      return;
   case V_PORT_DECL:
      if (vlog_has_ref(v)) {
         if (vlog_subkind(v) == V_PORT_INPUT
             && vlog_kind(vlog_ref(v)) == V_VAR_DECL)
            break;
         vlog_check_net_lvalue(vlog_ref(v), where);
         return;
      }
      else if (vlog_subkind(v) != V_PORT_INPUT)
         return;
      else if (vlog_has_type(v)) {
         vlog_node_t dt = vlog_type(v);
         if (is_implicit_data_type(dt)
             || (!(vlog_flags(v) & VLOG_F_VAR_PORT)
                 && vlog_kind(dt) == V_DATA_TYPE
                 && (vlog_subkind(dt) == DT_LOGIC
                     || vlog_subkind(dt) == DT_INTEGER
                     || vlog_subkind(dt) == DT_TIME))
             || (vlog_kind(dt) == V_TYPE_DECL
                 && (vlog_flags(dt) & VLOG_F_NETTYPE)))
            return;    // Input net port (IEEE 1800-2017 23.2.2.3)
      }
      break;
   case V_REF:
      if (vlog_has_ref(v))
         vlog_check_net_lvalue(vlog_ref(v), v);
      return;
   case V_BIT_SELECT:
   case V_PART_SELECT:
   case V_MEMBER_REF:
      vlog_check_net_lvalue(vlog_value(v), v);
      return;
   case V_CONCAT:
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++) {
            vlog_node_t p = vlog_param(v, i);
            vlog_check_net_lvalue(p, p);
            vlog_check_concat_lvalue(p);
         }
      }
      return;
   case V_STREAM:
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++) {
            vlog_node_t p = vlog_param(v, i);
            vlog_check_net_lvalue(p, p);
         }
      }
      return;
   default:
      break;
   }

   diag_t *d = diag_new(DIAG_ERROR, vlog_loc(where));
   name_for_diag(d, where, "target");
   diag_printf(d, " cannot be driven by continuous assignment");
   diag_emit(d);
}

static bool in_function = false;
static bool in_final = false;
static bool in_static_method = false;
static bool in_sv_unit = false;
static bool in_sva_expr = false;
static bool in_non_proc = false;

static bool vlog_is_assoc_type(vlog_node_t type)
{
   return type != NULL && vlog_kind(type) == V_DATA_TYPE
      && vlog_subkind(type) == DT_ASSOC;
}

static bool vlog_same_assoc_type(vlog_node_t a, vlog_node_t b)
{
   vlog_node_t ka = vlog_assoc_key(a), kb = vlog_assoc_key(b);
   if ((ka == NULL) != (kb == NULL))
      return false;
   else if (ka != NULL) {
      if (get_type_mask(ka) != get_type_mask(kb))
         return false;
      else if (vlog_size(ka) != vlog_size(kb)
               || vlog_is_signed(ka) != vlog_is_signed(kb))
         return false;
   }

   vlog_node_t ea = vlog_get_type(vlog_type(a));
   vlog_node_t eb = vlog_get_type(vlog_type(b));
   if (vlog_is_assoc_type(ea) || vlog_is_assoc_type(eb))
      return vlog_is_assoc_type(ea) && vlog_is_assoc_type(eb)
         && vlog_same_assoc_type(ea, eb);

   return get_type_mask(ea) == get_type_mask(eb);
}

static vlog_node_t vlog_unpacked_dim_at(vlog_node_t v, int idx)
{
   vlog_node_t decl = NULL;
   switch (vlog_kind(v)) {
   case V_VAR_DECL:
   case V_NET_DECL:
   case V_PORT_DECL:
   case V_LOCAL_DECL:
   case V_TF_PORT_DECL:
   case V_PARAM_DECL:
   case V_LOCALPARAM:
      decl = v;
      break;
   case V_REF:
   case V_MEMBER_REF:
      decl = vlog_has_ref(v) ? vlog_ref(v) : NULL;
      break;
   default:
      return NULL;
   }

   if (decl == NULL)
      return NULL;

   switch (vlog_kind(decl)) {
   case V_VAR_DECL:
   case V_NET_DECL:
   case V_PORT_DECL:
   case V_LOCAL_DECL:
   case V_TF_PORT_DECL:
   case V_PARAM_DECL:
   case V_LOCALPARAM:
      break;
   default:
      return NULL;
   }

   const int dr = vlog_ranges(decl);
   if (idx < dr)
      return vlog_range(decl, idx);
   idx -= dr;
   if (vlog_has_type(decl)) {
      vlog_node_t dt = vlog_get_type(vlog_type(decl));
      if (dt != NULL && vlog_kind(dt) == V_DATA_TYPE
          && vlog_subkind(dt) == DT_DYNARRAY && idx < vlog_ranges(dt))
         return vlog_range(dt, idx);
   }
   return NULL;
}

static void vlog_check_unpacked_dims_match(vlog_node_t left, vlog_node_t right)
{
   const int ldims = vlog_unpacked_dims(left);
   const int rdims = vlog_unpacked_dims(right);
   if (ldims <= 0 || rdims <= 0)
      return;

   if (ldims != rdims) {
      error_at(vlog_loc(right), "unpacked array dimensions do not match "
               "(%d vs %d)", rdims, ldims);
      return;
   }

   for (int i = 0; i < ldims; i++) {
      vlog_node_t ld = vlog_unpacked_dim_at(left, i);
      vlog_node_t rd = vlog_unpacked_dim_at(right, i);
      if (ld == NULL || rd == NULL)
         continue;
      if (vlog_subkind(ld) != V_DIM_UNPACKED
          || vlog_subkind(rd) != V_DIM_UNPACKED)
         continue;
      if (!vlog_has_left(ld) || !vlog_has_right(ld)
          || !vlog_has_left(rd) || !vlog_has_right(rd))
         continue;
      int64_t l1, l2, r1, r2;
      if (!vlog_stable_const(vlog_left(ld), &l1)
          || !vlog_stable_const(vlog_right(ld), &l2)
          || !vlog_stable_const(vlog_left(rd), &r1)
          || !vlog_stable_const(vlog_right(rd), &r2))
         continue;
      if (llabs(l1 - l2) != llabs(r1 - r2)) {
         error_at(vlog_loc(right), "unpacked array size mismatch "
                  "(%"PRIi64" vs %"PRIi64")",
                  (int64_t)llabs(r1 - r2) + 1, (int64_t)llabs(l1 - l2) + 1);
         return;
      }
   }
}

static void vlog_check_same_type(vlog_node_t left, type_mask_t lmask,
                                 vlog_node_t right, type_mask_t rmask)
{
   if (lmask == TM_ERROR || rmask == TM_ERROR)
      return;   // Suppress cascading errors
   else if (vlog_kind(right) == V_HIER_REF && !vlog_has_ref(right))
      return;   // Type not known until elaboration
   else if (vlog_kind(left) == V_HIER_REF && !vlog_has_ref(left))
      return;
   else if ((vlog_kind(left) == V_REF && vlog_has_ref(left)
             && vlog_kind(vlog_ref(left)) == V_LOCAL_DECL
             && (vlog_flags(vlog_ref(left)) & VLOG_F_FORWARD))
            || (vlog_kind(right) == V_REF && vlog_has_ref(right)
                && vlog_kind(vlog_ref(right)) == V_LOCAL_DECL
                && (vlog_flags(vlog_ref(right)) & VLOG_F_FORWARD)))
      return;   // Deferred foreach index type not known until lowering

   vlog_node_t ltype = vlog_get_type(left), rtype = vlog_get_type(right);
   if (ltype != NULL && rtype != NULL && vlog_kind(ltype) == V_DATA_TYPE
       && vlog_kind(rtype) == V_DATA_TYPE && vlog_subkind(ltype) == DT_PROCESS
       && vlog_subkind(rtype) == DT_PROCESS)
      return;

   if (vlog_kind(right) == V_CONCAT && ltype != NULL
       && vlog_kind(ltype) == V_DATA_TYPE
       && (vlog_subkind(ltype) == DT_QUEUE
           || vlog_subkind(ltype) == DT_DYNARRAY))
      return;   // The elements are the items of the concatenation

   if (vlog_kind(right) == V_STREAM && ltype != NULL
       && (vlog_kind(ltype) == V_STRUCT_DECL
           || (vlog_kind(ltype) == V_DATA_TYPE
               && (vlog_subkind(ltype) == DT_QUEUE
                   || vlog_subkind(ltype) == DT_DYNARRAY))))
      return;   // Streaming concatenation unpacked into bit-stream target (11.4.14)

   if (vlog_kind(left) == V_STREAM && rtype != NULL
       && (vlog_kind(rtype) == V_STRUCT_DECL
           || vlog_kind(rtype) == V_UNION_DECL
           || (vlog_kind(rtype) == V_DATA_TYPE
               && (vlog_subkind(rtype) == DT_QUEUE
                   || vlog_subkind(rtype) == DT_DYNARRAY))
           || vlog_unpacked_dims(right) > 0))
      return;   // Bit-stream source packed into a streaming target (11.4.14)

   vlog_check_unpacked_dims_match(left, right);

   if (vlog_is_assoc_type(ltype) || vlog_is_assoc_type(rtype)) {
      if (vlog_kind(right) == V_PATTERN_EXPR
          || lmask == ~TM_CONST || rmask == ~TM_CONST)
         return;
      else if (!vlog_is_assoc_type(ltype) || !vlog_is_assoc_type(rtype)
               || !vlog_same_assoc_type(ltype, rtype))
         error_at(vlog_loc(right), "value is not compatible with an "
                  "associative array of a different type");
      return;
   }
   else if (lmask == ~TM_CONST || rmask == ~TM_CONST
            || ((lmask | rmask) & TM_STRICT) == 0)
      return;   // Convertible or deferred to elaboration
   else if (lmask & rmask) {
      if (vlog_kind(left) == V_NULL)
         vlog_set_type(left, vlog_get_type(right));
      else if (vlog_kind(right) == V_NULL)
         vlog_set_type(right, vlog_get_type(left));
      else {
         vlog_node_t ltype = vlog_get_type(left);
         vlog_node_t rtype = vlog_get_type(right);

         if (ltype == NULL || rtype == NULL)
            return;   // Not known until elaboration
         else if (vlog_kind(ltype) == V_CLASS_DECL
                  && vlog_kind(rtype) == V_CLASS_DECL) {
            // Upcasts are always allowed and a downcast needs $cast
            // which is not implemented: this is checked at runtime only
            if (vlog_class_derives(rtype, ltype))
               return;
         }
         else if (vlog_kind(ltype) == V_DATA_TYPE
                  && vlog_kind(rtype) == V_DATA_TYPE
                  && vlog_subkind(ltype) == vlog_subkind(rtype)) {
            // These types are built in and have no declaration to compare
            if (vlog_subkind(ltype) != DT_VIRTUAL
                || !vlog_has_ref(ltype) || !vlog_has_ref(rtype))
               return;

            if (vlog_ref(ltype) == vlog_ref(rtype)) {
               // Compare constant parameter overrides of virtual interfaces
               const int nlp = vlog_params(ltype), nrp = vlog_params(rtype);
               if (nlp > 0 && nlp == nrp) {
                  for (int i = 0; i < nlp; i++) {
                     vlog_node_t lp = vlog_param(ltype, i);
                     vlog_node_t rp = vlog_param(rtype, i);
                     if (vlog_has_ident(lp) && vlog_has_ident(rp)
                         && vlog_ident(lp) != vlog_ident(rp))
                        continue;
                     int64_t lv, rv;
                     if (vlog_has_value(lp) && vlog_has_value(rp)
                         && vlog_get_const(vlog_value(lp), &lv)
                         && vlog_get_const(vlog_value(rp), &rv)
                         && lv != rv) {
                        error_at(vlog_loc(right), "cannot assign virtual "
                                 "interface %pQ with different parameter "
                                 "values", vlog_ident(ltype));
                        return;
                     }
                  }
               }
               return;
            }
         }

         if (ltype != rtype)
            error_at(vlog_loc(right), "value of type '%s' is not compatible "
                     "with '%s'", istr(vlog_ident(rtype)),
                     istr(vlog_ident(ltype)));
      }
   }
   else
      error_at(vlog_loc(right), "value of type '%s' is not compatible with "
               "'%s'", type_mask_str(rmask), type_mask_str(lmask));
}

static void vlog_check_dpi_struct_type(vlog_node_t type, const loc_t *loc)
{
   type = vlog_get_type(type);
   while (type != NULL && vlog_kind(type) == V_DATA_TYPE
          && vlog_subkind(type) == DT_DYNARRAY && vlog_ranges(type) > 0)
      type = vlog_get_type(vlog_type(type));

   if (type == NULL || vlog_kind(type) != V_STRUCT_DECL
       || (vlog_flags(type) & VLOG_F_PACKED))
      return;

   const int ndecls = vlog_decls(type);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t m = vlog_decl(type, i);
      if (vlog_kind(m) != V_VAR_DECL)
         continue;

      const int nranges = vlog_ranges(m);
      for (int r = 0; r < nranges; r++) {
         vlog_node_t dim = vlog_range(m, r);
         if (vlog_subkind(dim) == V_DIM_UNSIZED
             || vlog_subkind(dim) == V_DIM_ASSOC
             || (vlog_has_left(dim) && vlog_kind(vlog_left(dim)) == V_DOLLAR)
             || (vlog_has_right(dim) && vlog_kind(vlog_right(dim)) == V_DOLLAR))
            error_at(loc, "DPI-C unpacked struct member %pQ cannot have a "
                     "dynamically sized array type", vlog_ident(m));
      }

      vlog_node_t mt = vlog_get_type(m);
      while (mt != NULL && vlog_kind(mt) == V_DATA_TYPE
             && vlog_subkind(mt) == DT_DYNARRAY && vlog_ranges(mt) > 0)
         mt = vlog_get_type(vlog_type(mt));

      if (mt == NULL)
         continue;

      if (vlog_kind(mt) == V_UNION_DECL
          && (!(vlog_flags(mt) & VLOG_F_PACKED)
              || (vlog_flags(mt) & VLOG_F_UNPACKED_VIEW)))
         error_at(loc, "DPI-C unpacked struct member %pQ cannot be an "
                  "unpacked union", vlog_ident(m));
      else if (vlog_kind(mt) == V_CLASS_DECL)
         error_at(loc, "DPI-C unpacked struct member %pQ cannot be a class "
                  "handle", vlog_ident(m));
      else if (vlog_kind(mt) == V_DATA_TYPE
               && (vlog_subkind(mt) == DT_QUEUE
                   || (vlog_subkind(mt) == DT_DYNARRAY && vlog_ranges(mt) == 0)
                   || vlog_subkind(mt) == DT_ASSOC
                   || vlog_subkind(mt) == DT_EVENT))
         error_at(loc, "DPI-C unpacked struct member %pQ has a type not "
                  "allowed in DPI-C", vlog_ident(m));
      else if (vlog_kind(mt) == V_STRUCT_DECL
               && !(vlog_flags(mt) & VLOG_F_PACKED))
         vlog_check_dpi_struct_type(mt, loc);
   }
}

static bool vlog_dpi_same_sig(vlog_node_t a, vlog_node_t b)
{
   if (vlog_kind(a) != vlog_kind(b) || vlog_ports(a) != vlog_ports(b))
      return false;
   if (vlog_kind(a) == V_FUNC_DECL) {
      if (vlog_has_type(a) != vlog_has_type(b))
         return false;
      if (vlog_has_type(a) && get_type_mask(vlog_type(a))
          != get_type_mask(vlog_type(b)))
         return false;
   }

   const int nports = vlog_ports(a);
   for (int i = 0; i < nports; i++) {
      vlog_node_t pa = vlog_port(a, i), pb = vlog_port(b, i);
      if (vlog_subkind(pa) != vlog_subkind(pb))
         return false;
      if (vlog_has_type(pa) != vlog_has_type(pb))
         return false;
      if (vlog_has_type(pa) && get_type_mask(vlog_type(pa))
          != get_type_mask(vlog_type(pb)))
         return false;
   }

   return true;
}

static void vlog_check_dpi_export(vlog_node_t v, vlog_node_t scope)
{
   // An exported subroutine cannot have unsized arguments (35.5.6.1)

   const int ndecls = vlog_decls(scope);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t sub = vlog_decl(scope, i);
      const vlog_kind_t kind = vlog_kind(sub);
      if ((kind != V_FUNC_DECL && kind != V_TASK_DECL)
          || (vlog_flags(sub) & VLOG_F_DPI)
          || vlog_ident(sub) != vlog_ident(v))
         continue;

      const int nports = vlog_ports(sub);
      for (int j = 0; j < nports; j++) {
         vlog_node_t port = vlog_port(sub, j);
         if (vlog_kind(port) == V_TF_PORT_DECL && vlog_is_open_array(port)) {
            error_at(vlog_loc(v), "exported DPI subroutine '%s' cannot have "
                     "dynamic array argument '%s'", istr(vlog_ident(v)),
                     istr(vlog_ident(port)));
            return;
         }
         if (vlog_has_type(port))
            vlog_check_dpi_struct_type(vlog_type(port), vlog_loc(port));
      }

      return;
   }
}

static bool vlog_pkg_has_local(vlog_node_t pkg, ident_t id)
{
   const int ndecls = vlog_decls(pkg);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(pkg, i);
      if (vlog_kind(d) == V_IMPORT_DECL)
         continue;
      if (vlog_has_ident(d) && vlog_ident(d) == id)
         return true;

      vlog_node_t ed = NULL;
      if (vlog_kind(d) == V_ENUM_DECL)
         ed = d;
      else if (vlog_kind(d) == V_TYPE_DECL && vlog_has_type(d)
               && vlog_kind(vlog_type(d)) == V_ENUM_DECL)
         ed = vlog_type(d);
      if (ed != NULL) {
         const int nenums = vlog_decls(ed);
         for (int k = 0; k < nenums; k++) {
            if (vlog_ident(vlog_decl(ed, k)) == id)
               return true;
         }
      }
   }
   return false;
}

static bool vlog_pkg_exports_symbol(vlog_node_t pkg, ident_t id, int depth)
{
   if (pkg == NULL || vlog_kind(pkg) != V_PACKAGE || depth > 8)
      return false;

   if (vlog_pkg_has_local(pkg, id))
      return true;

   const int ndecls = vlog_decls(pkg);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(pkg, i);
      if (vlog_kind(d) != V_IMPORT_DECL || !(vlog_flags(d) & VLOG_F_EXPORT))
         continue;

      if (!vlog_has_ref(d)) {
         // export *::* re-exports anything imported by pkg
         for (int j = 0; j < ndecls; j++) {
            vlog_node_t imp = vlog_decl(pkg, j);
            if (vlog_kind(imp) != V_IMPORT_DECL
                || (vlog_flags(imp) & VLOG_F_EXPORT) || !vlog_has_ref(imp))
               continue;
            if ((!vlog_has_ident(imp) || vlog_ident(imp) == id)
                && vlog_pkg_exports_symbol(vlog_ref(imp), id, depth + 1))
               return true;
         }
      }
      else if (!vlog_has_ident(d) || vlog_ident(d) == id) {
         if (vlog_pkg_exports_symbol(vlog_ref(d), id, depth + 1))
            return true;
      }
   }

   return false;
}

static void vlog_check_pkg_export(vlog_node_t d, vlog_node_t pkg)
{
   if (!vlog_has_ref(d) || !vlog_has_ident(d))
      return;

   vlog_node_t from = vlog_ref(d);
   if (from == NULL || vlog_kind(from) != V_PACKAGE)
      return;

   ident_t id = vlog_ident(d);

   if (vlog_pkg_has_local(pkg, id)) {
      error_at(vlog_loc(d), "exported symbol %pQ conflicts with local "
               "declaration in package %pQ", id, vlog_ident(pkg));
      return;
   }

   if (!vlog_pkg_exports_symbol(from, id, 0)) {
      error_at(vlog_loc(d), "%pQ is not exported by package %pQ",
               id, vlog_ident(from));
      return;
   }

   bool imported = false;
   const int ndecls = vlog_decls(pkg);
   for (int i = 0; i < ndecls && !imported; i++) {
      vlog_node_t imp = vlog_decl(pkg, i);
      if (vlog_kind(imp) != V_IMPORT_DECL || (vlog_flags(imp) & VLOG_F_EXPORT)
          || !vlog_has_ref(imp) || vlog_ref(imp) != from)
         continue;
      if (!vlog_has_ident(imp) || vlog_ident(imp) == id)
         imported = true;
   }

   if (!imported)
      error_at(vlog_loc(d), "cannot export %pQ from package %pQ without "
               "importing it", id, vlog_ident(from));

   for (int i = 0; i < ndecls; i++) {
      vlog_node_t other = vlog_decl(pkg, i);
      if (other == d)
         break;
      if (vlog_kind(other) == V_IMPORT_DECL && (vlog_flags(other) & VLOG_F_EXPORT)
          && vlog_has_ident(other) && vlog_ident(other) == id
          && vlog_has_ref(other) && vlog_ref(other) != from) {
         error_at(vlog_loc(d), "export of %pQ collides with an earlier export "
                  "from package %pQ", id, vlog_ident(vlog_ref(other)));
         break;
      }
   }
}

static void vlog_check_decls(vlog_node_t v)
{
   const int ndecls = vlog_decls(v);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(v, i);
      // Static locals inside a block live on the enclosing unit via
      // pending_statics and are checked there
      if (vlog_kind(v) == V_SEQ_BLOCK && vlog_kind(d) == V_VAR_DECL
          && (vlog_flags(d) & VLOG_F_STATIC))
         continue;
      vlog_check(d);

      if (vlog_kind(d) == V_IMPORT_DECL && (vlog_flags(d) & VLOG_F_EXPORT)
          && vlog_kind(v) == V_PACKAGE)
         vlog_check_pkg_export(d, v);
      else if (vlog_kind(d) == V_DPI_EXPORT) {
         for (int j = 0; j < i; j++) {
            vlog_node_t prev = vlog_decl(v, j);
            if (vlog_kind(prev) != V_DPI_EXPORT)
               continue;
            if (vlog_ident(prev) == vlog_ident(d)) {
               diag_t *dg = diag_new(DIAG_ERROR, vlog_loc(d));
               diag_printf(dg, "subroutine %pQ is already exported via DPI-C",
                           vlog_ident(d));
               diag_hint(dg, vlog_loc(prev), "previously exported here");
               diag_emit(dg);
               break;
            }
            else if (vlog_ident3(prev) == vlog_ident3(d)) {
               diag_t *dg = diag_new(DIAG_ERROR, vlog_loc(d));
               diag_printf(dg, "duplicate DPI-C export name %pQ",
                           vlog_ident3(d));
               diag_hint(dg, vlog_loc(prev), "previously exported here");
               diag_emit(dg);
               break;
            }
         }
         vlog_check_dpi_export(d, v);
      }
      else if ((vlog_kind(d) == V_FUNC_DECL || vlog_kind(d) == V_TASK_DECL)
               && (vlog_flags(d) & VLOG_F_DPI)) {
         if (vlog_kind(d) == V_FUNC_DECL && vlog_has_type(d)) {
            vlog_node_t rt = vlog_get_type(vlog_type(d));
            if (rt != NULL && vlog_kind(rt) == V_ENUM_DECL && vlog_has_type(rt))
               rt = vlog_get_type(vlog_type(rt));
            if (rt != NULL && vlog_kind(rt) == V_DATA_TYPE
                && (vlog_subkind(rt) == DT_INTEGER
                    || vlog_subkind(rt) == DT_TIME))
               error_at(vlog_loc(d), "'%s' is not a valid return type for DPI "
                        "function %pQ",
                        vlog_subkind(rt) == DT_TIME ? "time" : "integer",
                        vlog_ident(d));
         }

         ident_t cid = vlog_has_ident3(d) ? vlog_ident3(d) : vlog_ident(d);
         for (int j = 0; j < i; j++) {
            vlog_node_t prev = vlog_decl(v, j);
            if ((vlog_kind(prev) != V_FUNC_DECL && vlog_kind(prev) != V_TASK_DECL)
                || !(vlog_flags(prev) & VLOG_F_DPI))
               continue;
            ident_t pcid = vlog_has_ident3(prev)
               ? vlog_ident3(prev) : vlog_ident(prev);
            if (pcid == cid && !vlog_dpi_same_sig(prev, d)) {
               diag_t *dg = diag_new(DIAG_ERROR, vlog_loc(d));
               diag_printf(dg, "DPI-C import %pQ conflicts with previous "
                           "declaration", cid);
               diag_hint(dg, vlog_loc(prev), "previously declared here");
               diag_emit(dg);
               break;
            }
         }

         const int nports = vlog_ports(d);
         for (int j = 0; j < nports; j++) {
            vlog_node_t port = vlog_port(d, j);
            if (vlog_has_type(port))
               vlog_check_dpi_struct_type(vlog_type(port), vlog_loc(port));
         }
         if (vlog_kind(d) == V_FUNC_DECL && vlog_has_type(d))
            vlog_check_dpi_struct_type(vlog_type(d), vlog_loc(d));
      }
   }
}

static void vlog_blocking_cb(vlog_node_t v, void *ctx)
{
   switch (vlog_kind(v)) {
   case V_TIMING:
   case V_WAIT:
   case V_FORK:
   case V_FORK_CTRL:
   case V_USER_TCALL:
   case V_METHOD_CALL:
   case V_DISABLE:
   case V_EVENT_CONTROL:
   case V_DELAY_CONTROL:
      *(bool *)ctx = true;
      break;
   case V_SYS_FCALL:
      if (vlog_ident(v) == ident_new("$__wait_order"))
         *(bool *)ctx = true;
      break;
   default:
      break;
   }
}

static void vlog_check_always_blocks(vlog_node_t v)
{
   // A plain always procedure which can never wait would loop forever
   // without time advancing

   if (vlog_subkind(v) != V_ALWAYS_PLAIN)
      return;

   bool blocks = false;
   vlog_visit(v, vlog_blocking_cb, &blocks);

   // Legal, but the procedure never lets time advance: a warning, not an
   // error, so that nothing the standard allows is refused
   if (!blocks)
      warn_at(vlog_loc(v), "always procedure has no timing control, delay "
              "or blocking statement so it would loop forever without "
              "advancing time");
}

static void vlog_check_stmts(vlog_node_t v)
{
   const int nstmts = vlog_stmts(v);
   for (int i = 0; i < nstmts; i++)
      vlog_check(vlog_stmt(v, i));
}

static void vlog_check_ranges(vlog_node_t v)
{
   const int nranges = vlog_ranges(v);
   for (int i = 0; i < nranges; i++)
      vlog_check(vlog_range(v, i));
}

static type_mask_t vlog_check_params(vlog_node_t v)
{
   type_mask_t mask = TM_CONST;
   const int nparams = vlog_params(v);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(v, i);
      if (vlog_kind(p) == V_EVENT_CONTROL)
         vlog_check(p);
      else
         mask &= vlog_check_expr(p);
   }
   return mask;
}

static void vlog_check_enum_value(vlog_node_t target, vlog_node_t value)
{
   // An enumeration variable can only be assigned a value of the same
   // enumeration type, but not every expression has a known type

   vlog_node_t ttype = vlog_get_type(target);
   if (ttype == NULL || vlog_kind(ttype) != V_ENUM_DECL)
      return;

   vlog_node_t vtype = vlog_get_type(value);
   if (vtype != NULL && vlog_kind(vtype) == V_ENUM_DECL)
      return;

   bool bad = false;
   switch (vlog_kind(value)) {
   case V_NUMBER:
   case V_REAL:
   case V_STRING:
   case V_BINARY:
   case V_UNARY:
      bad = true;
      break;
   case V_COND_EXPR:
      vlog_check_enum_value(target, vlog_left(value));
      vlog_check_enum_value(target, vlog_right(value));
      return;
   case V_REF:
   case V_MEMBER_REF:
   case V_BIT_SELECT:
   case V_USER_FCALL:
      bad = vtype != NULL;
      break;
   default:
      break;
   }

   if (bad)
      error_at(vlog_loc(value), "cannot assign this value to a variable of "
               "enumeration type without a cast");
}

static bool vlog_nba_target_is_automatic(vlog_node_t target)
{
   // Class objects, the elements they own and the interface instance
   // behind a virtual interface outlive the assignment

   for (;;) {
      switch (vlog_kind(target)) {
      case V_BIT_SELECT:
      case V_PART_SELECT:
         target = vlog_value(target);
         break;
      case V_MEMBER_REF:
         {
            vlog_node_t prefix = vlog_value(target);
            vlog_node_t type = vlog_get_type(prefix);
            if (type == NULL || vlog_kind(type) == V_CLASS_DECL
                || (vlog_kind(type) == V_DATA_TYPE
                    && vlog_subkind(type) == DT_VIRTUAL))
               return false;
            target = prefix;
         }
         break;
      case V_REF:
         {
            if (!vlog_has_ref(target))
               return false;

            vlog_node_t d = vlog_ref(target);
            switch (vlog_kind(d)) {
            case V_TF_PORT_DECL:
               return !(vlog_flags(d) & (VLOG_F_IMPLICIT_STATIC | VLOG_F_STATIC));
            case V_LOCAL_DECL:
               return true;
            default:
               return false;
            }
         }
      default:
         return false;
      }
   }
}

static bool vlog_nba_target_is_dynamic_elem(vlog_node_t target)
{
   int total_idx = 0;
   for (; vlog_kind(target) == V_BIT_SELECT
           || vlog_kind(target) == V_PART_SELECT;
        target = vlog_value(target)) {
      total_idx += (vlog_kind(target) == V_BIT_SELECT)
         ? vlog_params(target) : 1;

      vlog_node_t base = vlog_value(target);
      vlog_node_t btype = vlog_get_type(base);
      if (btype != NULL) {
         if (vlog_is_assoc_type(btype))
            return true;
         if (vlog_kind(btype) == V_DATA_TYPE
             && (vlog_subkind(btype) == DT_QUEUE
                 || (vlog_subkind(btype) == DT_DYNARRAY
                     && vlog_ranges(btype) == 0)))
            return true;
      }

      if ((vlog_kind(base) == V_REF || vlog_kind(base) == V_MEMBER_REF)
          && vlog_has_ref(base)) {
         vlog_node_t d = vlog_ref(base);
         if (vlog_kind(d) == V_VAR_DECL || vlog_kind(d) == V_LOCAL_DECL) {
            const int nranges = vlog_ranges(d);
            for (int i = 0; i < nranges && i < total_idx; i++) {
               vlog_node_t r = vlog_range(d, i);
               const vlog_dimension_kind_t dk = vlog_subkind(r);
               if (dk == V_DIM_UNSIZED || dk == V_DIM_ASSOC)
                  return true;
               if (vlog_has_left(r) && vlog_kind(vlog_left(r)) == V_DOLLAR)
                  return true;
               if (vlog_has_right(r) && vlog_kind(vlog_right(r)) == V_DOLLAR)
                  return true;
            }
         }
      }
   }

   return false;
}

static vlog_node_t vlog_unpacked_element(vlog_node_t v)
{
   // The element type of a whole unpacked array named by V

   if (vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return NULL;

   vlog_node_t decl = vlog_ref(v);
   switch (vlog_kind(decl)) {
   case V_VAR_DECL:
   case V_NET_DECL:
   case V_PORT_DECL:
   case V_TF_PORT_DECL:
   case V_LOCAL_DECL:
      break;
   default:
      return NULL;
   }

   if (!vlog_has_type(decl))
      return NULL;

   vlog_node_t type = vlog_get_type(vlog_type(decl));
   bool unpacked = vlog_is_fixed_unpacked(decl);
   while (type != NULL && vlog_kind(type) == V_DATA_TYPE
          && (vlog_subkind(type) == DT_QUEUE
              || vlog_subkind(type) == DT_DYNARRAY)) {
      type = vlog_get_type(vlog_type(type));
      unpacked = true;
   }

   return unpacked ? type : NULL;
}

static uint64_t vlog_eval_size(vlog_node_t v);

static bool vlog_equivalent_elements(vlog_node_t a, vlog_node_t b)
{
   // Packed and built-in integral types are equivalent if they have the
   // same number of bits, signedness and state (6.22.2)

   const type_mask_t ma = get_type_mask(a), mb = get_type_mask(b);
   const bool ia = (ma & TM_INTEGRAL) && !(ma & TM_ENUM);
   const bool ib = (mb & TM_INTEGRAL) && !(mb & TM_ENUM);

   if (ia && ib)
      return vlog_eval_size(a) == vlog_eval_size(b)
         && vlog_is_signed(a) == vlog_is_signed(b)
         && vlog_is_two_state(a) == vlog_is_two_state(b);
   else if (ia || ib)
      return !((ma | mb) & (TM_REAL | TM(DT_STRING)));
   else
      return true;   // Checked elsewhere
}

static void vlog_check_unpacked_assign(vlog_node_t target, vlog_node_t value)
{
   // Assignment between unpacked arrays needs equivalent element types
   // (7.6)

   vlog_node_t te = vlog_unpacked_element(target);
   vlog_node_t ve = vlog_unpacked_element(value);
   if (te == NULL || ve == NULL || te == ve)
      return;
   else if (vlog_equivalent_elements(te, ve))
      return;

   diag_t *d = diag_new_relaxable(vlog_loc(value));
   diag_printf(d, "cannot assign unpacked array %s to unpacked array %s as "
               "their element types are not equivalent",
               istr(vlog_ident(value)), istr(vlog_ident(target)));
   diag_hint(d, vlog_loc(value), "the elements of an unpacked array must "
             "have the same number of bits, signedness and 2-state or "
             "4-state kind as those of the target");
   diag_emit(d);
}

static bool vlog_modport_input(vlog_node_t target, ident_t name,
                               vlog_node_t mp)
{
   // Report an assignment to an item that the modport lists as an input

   const int nmembers = vlog_decls(mp);
   for (int i = 0; i < nmembers; i++) {
      vlog_node_t m = vlog_decl(mp, i);
      if (vlog_kind(m) != V_MODPORT_PORT || !vlog_has_ident(m)
          || vlog_ident(m) != name)
         continue;
      else if (vlog_subkind(m) != V_MODPORT_INPUT)
         return false;

      diag_t *d = diag_new_relaxable(vlog_loc(target));
      diag_printf(d, "cannot assign %s which is an input of modport %s",
                  istr(name), istr(vlog_ident(mp)));
      diag_hint(d, vlog_loc(m), "declared as an input here");
      diag_emit(d);
      return true;
   }

   return false;
}

static void vlog_check_modport_write(vlog_node_t target)
{
   // A module cannot assign an interface item that its modport declares
   // as an input, nor can code that uses the interface through a virtual
   // interface with that modport (25.5, 25.9, 23.3.3.2)

   vlog_node_t v = target;
   for (;;) {
      switch (vlog_kind(v)) {
      case V_BIT_SELECT:
      case V_PART_SELECT:
         v = vlog_value(v);
         continue;
      case V_MEMBER_REF:
         {
            vlog_node_t type = vlog_get_type(vlog_value(v));
            if (type != NULL && vlog_kind(type) == V_DATA_TYPE
                && vlog_subkind(type) == DT_VIRTUAL && vlog_has_type(type)
                && vlog_kind(vlog_type(type)) == V_MODPORT
                && vlog_modport_input(target, vlog_ident(v), vlog_type(type)))
               return;
         }
         v = vlog_value(v);
         continue;
      case V_HIER_REF:
         if (vlog_has_value(v) && vlog_kind(vlog_value(v)) == V_MOD_REF)
            break;
         return;
      case V_CONCAT:
         {
            const int nparams = vlog_params(v);
            for (int i = 0; i < nparams; i++)
               vlog_check_modport_write(vlog_param(v, i));
         }
         return;
      default:
         return;
      }
      break;
   }

   vlog_node_t mr = vlog_value(v);
   if (vlog_has_value(mr) || !vlog_has_ref(mr)
       || vlog_kind(vlog_ref(mr)) != V_IFACE_PORT)
      return;

   vlog_node_t port = vlog_ref(mr);
   if (!vlog_has_ref(port))
      return;

   vlog_node_t mp = vlog_ref(port);
   if (vlog_kind(mp) != V_MODPORT)
      return;

   (void)vlog_modport_input(target, vlog_ident(v), mp);
}

static vlog_node_t vlog_select_dim(vlog_node_t v, int skip);

static bool vlog_eval_const(vlog_node_t v, int64_t *value)
{
   if (vlog_get_const(v, value))
      return true;

   if (v == NULL)
      return false;

   switch (vlog_kind(v)) {
   case V_BINARY:
      {
         int64_t l, r;
         if (vlog_eval_const(vlog_left(v), &l)
             && vlog_eval_const(vlog_right(v), &r)) {
            switch (vlog_subkind(v)) {
            case V_BINARY_PLUS:     *value = l + r; return true;
            case V_BINARY_MINUS:    *value = l - r; return true;
            case V_BINARY_TIMES:    *value = l * r; return true;
            case V_BINARY_DIVIDE:   if (r != 0) { *value = l / r; return true; } return false;
            case V_BINARY_MOD:      if (r != 0) { *value = l % r; return true; } return false;
            case V_BINARY_SHIFT_LL: *value = l << r; return true;
            case V_BINARY_SHIFT_RL: *value = (uint64_t)l >> r; return true;
            default: return false;
            }
         }
      }
      return false;
   case V_UNARY:
      {
         int64_t r;
         if (vlog_eval_const(vlog_value(v), &r)) {
            switch (vlog_subkind(v)) {
            case V_UNARY_NEG:      *value = -r; return true;
            case V_UNARY_IDENTITY: *value = r; return true;
            default: return false;
            }
         }
      }
      return false;
   case V_REF:
      return vlog_has_ref(v) && vlog_eval_const(vlog_ref(v), value);
   case V_LOCALPARAM:
   case V_PARAM_DECL:
      return vlog_has_value(v) && vlog_eval_const(vlog_value(v), value);
   default:
      return false;
   }
}

static bool vlog_eval_bounds(vlog_node_t dim, int64_t *left, int64_t *right)
{
   return vlog_eval_const(vlog_left(dim), left)
      && vlog_eval_const(vlog_right(dim), right);
}

static uint64_t vlog_eval_size(vlog_node_t v)
{
   if (v == NULL)
      return 0;

   const uint64_t sz = vlog_size64(v);
   if (sz > 0)
      return sz;

   switch (vlog_kind(v)) {
   case V_DATA_TYPE:
      {
         uint64_t size = 1;
         const int nranges = vlog_ranges(v);
         for (int i = 0; i < nranges; i++) {
            vlog_node_t dim = vlog_range(v, i);
            int64_t left, right;
            if (!vlog_eval_bounds(dim, &left, &right))
               return 0;
            const uint64_t span = left < right
               ? (uint64_t)right - (uint64_t)left
               : (uint64_t)left - (uint64_t)right;
            size *= (span + 1);
         }
         if (vlog_has_type(v) && !vlog_is_dynamic_type(v))
            size *= vlog_eval_size(vlog_type(v));
         return size;
      }
   case V_TYPE_DECL:
   case V_ENUM_DECL:
      return vlog_eval_size(vlog_type(v));
   case V_REF:
      return vlog_has_ref(v) ? vlog_eval_size(vlog_ref(v)) : 0;
   default:
      return 0;
   }
}

static int vlog_target_unpacked_dims(vlog_node_t target)
{
   switch (vlog_kind(target)) {
   case V_VAR_DECL:
   case V_LOCAL_DECL:
   case V_NET_DECL:
   case V_PORT_DECL:
   case V_TF_PORT_DECL:
      {
         int ndims = vlog_ranges(target);
         if (vlog_has_type(target)) {
            vlog_node_t dt = vlog_get_type(vlog_type(target));
            if (dt != NULL && vlog_kind(dt) == V_DATA_TYPE
                && vlog_subkind(dt) == DT_DYNARRAY)
               ndims += vlog_ranges(dt);
         }
         return ndims;
      }
   default:
      return vlog_unpacked_dims(target);
   }
}

static void vlog_check_unpacked_scalar_assign(vlog_node_t target,
                                              vlog_node_t value,
                                              type_mask_t rmask)
{
   const int ndims = vlog_target_unpacked_dims(target);
   if (ndims <= 0 || rmask == TM_ERROR)
      return;

   if (vlog_kind(value) == V_STRING) {
      vlog_node_t et = vlog_get_type(target);
      if (et != NULL && vlog_kind(et) == V_DATA_TYPE
          && vlog_subkind(et) == DT_DYNARRAY && vlog_has_type(et))
         et = vlog_get_type(vlog_type(et));

      const bool ok_byte = ndims == 1 && et != NULL
         && vlog_kind(et) == V_DATA_TYPE
         && (get_type_mask(et) & TM_INTEGRAL)
         && !vlog_is_four_state(et)
         && vlog_size(et) == 8;
      if (!ok_byte)
         error_at(vlog_loc(value), "string literal can only be assigned to a "
                  "1-dimensional unpacked array of 8-bit 2-state elements");
      return;
   }

   switch (vlog_kind(value)) {
   case V_PATTERN_EXPR:
   case V_CONCAT:
   case V_STREAM:
   case V_DYNAMIC_NEW:
   case V_COND_EXPR:
   case V_USER_FCALL:
   case V_METHOD_CALL:
   case V_CAST:
   case V_HIER_REF:
   case V_SYS_FCALL:
      return;
   default:
      break;
   }

   if ((rmask & TM_ARRAY) || vlog_unpacked_dims(value) > 0)
      return;

   error_at(vlog_loc(value), "cannot assign scalar value to unpacked array");
}

static vlog_node_t vlog_target_outer_dim(vlog_node_t target)
{
   switch (vlog_kind(target)) {
   case V_VAR_DECL:
   case V_LOCAL_DECL:
   case V_NET_DECL:
   case V_PORT_DECL:
   case V_TF_PORT_DECL:
      if (vlog_ranges(target) > 0)
         return vlog_range(target, 0);
      if (vlog_has_type(target)) {
         vlog_node_t dt = vlog_get_type(vlog_type(target));
         if (dt != NULL && vlog_kind(dt) == V_DATA_TYPE
             && vlog_subkind(dt) == DT_DYNARRAY && vlog_ranges(dt) > 0)
            return vlog_range(dt, 0);
      }
      return NULL;
   default:
      if (vlog_unpacked_dims(target) > 0)
         return vlog_select_dim(target, 0);
      return NULL;
   }
}

static bool vlog_dims_fixed(vlog_node_t decl)
{
   // True if the unpacked dimensions of a declaration are known before
   // elaboration: [N] where N is a parameter has the size of the value
   // the instance gives it

   const int nranges = vlog_ranges(decl);
   for (int i = 0; i < nranges; i++) {
      vlog_node_t r = vlog_range(decl, i);
      int64_t left, right;
      if (vlog_kind(r) != V_DIMENSION
          || (vlog_subkind(r) != V_DIM_UNPACKED
              && vlog_subkind(r) != V_DIM_PACKED)
          || !vlog_range_bound(vlog_left(r), &left)
          || !vlog_range_bound(vlog_right(r), &right))
         return false;

      if (!vlog_known_before_elab(r))
         return false;
   }

   return true;
}

static void vlog_check_empty_pattern(vlog_node_t target, vlog_node_t pat)
{
   // An assignment pattern has at least one item (1800-2017 section
   // 10.9 and A.6.7.1): '{} is accepted as the empty value of a dynamic
   // array, queue or associative array only

   if (vlog_kind(pat) != V_PATTERN_EXPR || vlog_params(pat) > 0)
      return;

   vlog_node_t decl = target;
   if (vlog_kind(target) == V_REF || vlog_kind(target) == V_MEMBER_REF) {
      if (!vlog_has_ref(target))
         return;
      decl = vlog_ref(target);
   }

   switch (vlog_kind(decl)) {
   case V_VAR_DECL:
   case V_NET_DECL:
   case V_PARAM_DECL:
   case V_LOCALPARAM:
      break;
   default:
      return;
   }

   if (vlog_ranges(decl) > 0) {
      // The size of the array is not known until the instance gives
      // the parameters in its dimensions a value, and the default
      // value of a parameter array is not used when an instance
      // overrides it
      if (!vlog_dims_fixed(decl))
         return;
   }
   else {
      if (!vlog_has_type(decl) || vlog_uses_typeparam(vlog_type(decl)))
         return;

      vlog_node_t bt = vlog_get_type(vlog_type(decl));
      if (bt == NULL)
         return;

      switch (vlog_kind(bt)) {
      case V_DATA_TYPE:
         switch (vlog_subkind(bt)) {
         case DT_QUEUE:
         case DT_DYNARRAY:
         case DT_ASSOC:
            return;
         default:
            break;
         }
         break;
      case V_STRUCT_DECL:
      case V_UNION_DECL:
      case V_ENUM_DECL:
         break;
      default:
         return;
      }
   }

   diag_t *d = diag_new(DIAG_ERROR, vlog_loc(pat));
   diag_printf(d, "empty assignment pattern cannot be assigned to %pQ",
               vlog_ident(decl));
   diag_hint(d, NULL, "an assignment pattern has at least one item and "
             "'{} is only accepted as the empty value of a dynamic array, "
             "queue or associative array");
   diag_emit(d);
}

static void vlog_check_struct_pattern_keys(vlog_node_t bt, vlog_node_t pat,
                                           bool nested_only)
{
   // A key in an assignment pattern for a structure is the name of a
   // member, a type or default (1800-2017 section 10.9.2), also in the
   // pattern for a member which is a structure

   const int nparams = vlog_params(pat), ndecls = vlog_decls(bt);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t item = vlog_param(pat, i);
      if (vlog_kind(item) != V_PATTERN_ITEM || vlog_subkind(item) != 0)
         continue;

      vlog_node_t member = NULL;
      if (vlog_has_left(item)) {
         vlog_node_t key = vlog_left(item);
         if (vlog_kind(key) == V_REF && !vlog_has_ref(key))
            continue;   // Unknown member already reported by parser

         for (int j = 0; vlog_kind(key) == V_REF && j < ndecls; j++) {
            if (vlog_decl(bt, j) == vlog_ref(key)) {
               member = vlog_decl(bt, j);
               break;
            }
         }

         if (member == NULL) {
            if (!nested_only)
               error_at(vlog_loc(key), "struct assignment pattern key must "
                        "be a member name");
            continue;
         }
      }
      else if (i < ndecls)
         member = vlog_decl(bt, i);

      if (member == NULL || !vlog_has_right(item)
          || vlog_kind(vlog_right(item)) != V_PATTERN_EXPR
          || vlog_ranges(member) > 0 || !vlog_has_type(member))
         continue;

      vlog_node_t mt = vlog_get_type(vlog_type(member));
      if (mt != NULL && (vlog_kind(mt) == V_STRUCT_DECL
                         || vlog_kind(mt) == V_UNION_DECL))
         vlog_check_struct_pattern_keys(mt, vlog_right(item), false);
   }
}

static void vlog_check_param_pattern(vlog_node_t v)
{
   // The value of a parameter of a structure type

   vlog_node_t value = vlog_value(v);
   if (vlog_kind(value) != V_PATTERN_EXPR || vlog_ranges(v) > 0
       || !vlog_has_type(v) || vlog_uses_typeparam(vlog_type(v)))
      return;

   vlog_node_t bt = vlog_get_type(vlog_type(v));
   if (bt != NULL && (vlog_kind(bt) == V_STRUCT_DECL
                      || vlog_kind(bt) == V_UNION_DECL))
      vlog_check_struct_pattern_keys(bt, value, false);
}

static int vlog_sem_sized_dims(vlog_node_t expr, vlog_node_t *outer)
{
   int ndims = 0;
   *outer = NULL;
   for (vlog_node_t t = vlog_get_type(expr);
        t != NULL && vlog_kind(t) == V_DATA_TYPE
           && vlog_subkind(t) == DT_DYNARRAY && vlog_ranges(t) == 1
           && vlog_kind(vlog_range(t, 0)) == V_DIMENSION
           && vlog_subkind(vlog_range(t, 0)) != V_DIM_UNSIZED;
        t = vlog_get_type(vlog_type(t))) {
      if (ndims == 0)
         *outer = vlog_range(t, 0);
      ndims++;
      vlog_node_t et = vlog_get_type(vlog_type(t));
      if (et == NULL || vlog_kind(et) != V_DATA_TYPE
          || vlog_subkind(et) != DT_DYNARRAY)
         return ndims;
   }
   return 0;
}

static int vlog_target_ndims(vlog_node_t target)
{
   switch (vlog_kind(target)) {
   case V_VAR_DECL:
   case V_LOCAL_DECL:
   case V_NET_DECL:
   case V_PORT_DECL:
   case V_TF_PORT_DECL:
   case V_PARAM_DECL:
   case V_LOCALPARAM:
      {
         int n = vlog_ranges(target);
         if (vlog_has_type(target)) {
            vlog_node_t outer;
            n += vlog_sem_sized_dims(vlog_type(target), &outer);
         }
         return n;
      }
   case V_REF:
   case V_MEMBER_REF:
      return vlog_has_ref(target) ? vlog_target_ndims(vlog_ref(target)) : 0;
   case V_BIT_SELECT:
      {
         const int d = vlog_target_ndims(vlog_value(target))
            - vlog_params(target);
         return d > 0 ? d : 0;
      }
   case V_PART_SELECT:
      return vlog_target_ndims(vlog_value(target));
   default:
      return vlog_unpacked_dims(target);
   }
}

static void vlog_check_pattern_target(vlog_node_t target, vlog_node_t pat)
{
   if (vlog_kind(pat) != V_PATTERN_EXPR)
      return;

   vlog_check_empty_pattern(target, pat);
   if (!vlog_has_type(pat) || vlog_uses_typeparam(vlog_type(pat)))
      return;

   const int nparams = vlog_params(pat);
   if (nparams == 0)
      return;

   bool seen_pos = false, seen_keyed = false, seen_default = false;
   bool seen_type = false;
   for (int i = 0; i < nparams; i++) {
      vlog_node_t item = vlog_param(pat, i);
      if (vlog_kind(item) != V_PATTERN_ITEM)
         continue;
      switch (vlog_subkind(item)) {
      case 0:
         if (vlog_has_left(item))
            seen_keyed = true;
         else
            seen_pos = true;
         break;
      case 1:
         seen_default = true;
         seen_keyed = true;
         break;
      case 2:
         seen_pos = true;
         break;
      case 3:
         seen_type = true;
         seen_keyed = true;
         break;
      }
   }

   if (seen_pos && seen_keyed)
      return;   // Already reported in vlog_check_pattern_expr

   vlog_node_t dim = vlog_target_outer_dim(target);
   if (dim != NULL) {
      int64_t dl, dr;
      if (!vlog_eval_bounds(dim, &dl, &dr))
         return;

      const int64_t lo = MIN(dl, dr), hi = MAX(dl, dr);
      const int64_t size = hi - lo + 1;

      if (seen_pos) {
         const int tndims = vlog_target_ndims(target);
         int64_t total = 0;
         bool known = true;
         for (int i = 0; i < nparams && known; i++) {
            vlog_node_t item = vlog_param(pat, i);
            if (vlog_subkind(item) == 2) {
               int64_t rep;
               if (!vlog_get_const(vlog_left(item), &rep) || rep <= 0)
                  known = false;
               else {
                  const int64_t inner = vlog_params(vlog_right(item));
                  if (inner > 0 && rep > (INT64_MAX - total) / inner)
                     total = size + 1;
                  else
                     total += rep * inner;
               }
            }
            else if (tndims > 0 && vlog_has_right(item)) {
               vlog_node_t expr = vlog_right(item);
               vlog_node_t edim = NULL;
               int endims = vlog_target_ndims(expr);
               if (endims > 0)
                  edim = vlog_select_dim(expr, 0);
               if (edim == NULL)
                  endims = vlog_sem_sized_dims(expr, &edim);

               if (endims == tndims && edim != NULL) {
                  int64_t el, er;
                  if (!vlog_eval_bounds(edim, &el, &er))
                     known = false;
                  else
                     total += (el <= er ? er - el : el - er) + 1;
               }
               else
                  total++;
            }
            else
               total++;
         }

         if (known && total != size)
            error_at(vlog_loc(pat), "array assignment pattern has %"PRIi64
                     " element%s but target array has %"PRIi64,
                     total, total == 1 ? "" : "s", size);
      }
      else if (seen_keyed && !seen_type) {
         SCOPED_A(int64_t) keys = AINIT;
         bool all_const = true;
         for (int i = 0; i < nparams; i++) {
            vlog_node_t item = vlog_param(pat, i);
            if (vlog_subkind(item) != 0 || !vlog_has_left(item))
               continue;

            int64_t k;
            if (!vlog_get_const(vlog_left(item), &k)) {
               all_const = false;
               continue;
            }

            if (k < lo || k > hi) {
               error_at(vlog_loc(vlog_left(item)), "array assignment pattern "
                        "key %"PRIi64" is outside declared range "
                        "[%"PRIi64":%"PRIi64"]", k, dl, dr);
               continue;
            }

            bool dup = false;
            for (unsigned j = 0; j < keys.count; j++) {
               if (keys.items[j] == k) {
                  dup = true;
                  break;
               }
            }

            if (dup)
               error_at(vlog_loc(vlog_left(item)), "duplicate key %"PRIi64
                        " in array assignment pattern", k);
            else
               APUSH(keys, k);
         }

         if (!seen_default && all_const && (int64_t)keys.count < size)
            error_at(vlog_loc(pat), "keyed array assignment pattern does not "
                     "cover all %"PRIi64" elements and has no default", size);
      }
      return;
   }

   // Non-array struct/union or packed vector target
   vlog_node_t ttype = vlog_get_type(target);
   if (ttype != NULL && seen_pos && vlog_kind(ttype) == V_STRUCT_DECL) {
      const int ndecls = vlog_decls(ttype);
      int64_t total = 0;
      bool known = true;
      for (int i = 0; i < nparams && known; i++) {
         vlog_node_t item = vlog_param(pat, i);
         if (vlog_subkind(item) == 2) {
            int64_t rep;
            if (!vlog_get_const(vlog_left(item), &rep) || rep <= 0)
               known = false;
            else {
               const int64_t inner = vlog_params(vlog_right(item));
               if (inner > 0 && rep > (INT64_MAX - total) / inner)
                  total = (int64_t)ndecls + 1;
               else
                  total += rep * inner;
            }
         }
         else if (vlog_subkind(item) == 0 && !vlog_has_left(item))
            total++;
      }

      if (known && total != ndecls)
         error_at(vlog_loc(pat), "struct assignment pattern has %"PRIi64
                  " element%s but target struct has %d member%s",
                  total, total == 1 ? "" : "s",
                  ndecls, ndecls == 1 ? "" : "s");
      return;
   }
   else if (ttype != NULL && seen_pos && vlog_kind(ttype) == V_DATA_TYPE
            && vlog_ranges(ttype) > 0
            && vlog_subkind(ttype) != DT_DYNARRAY
            && vlog_subkind(ttype) != DT_QUEUE
            && vlog_subkind(ttype) != DT_ASSOC
            && vlog_kind(target) != V_BIT_SELECT
            && vlog_kind(target) != V_PART_SELECT) {
      int64_t dl, dr;
      if (vlog_eval_bounds(vlog_range(ttype, 0), &dl, &dr)) {
         const int64_t lo = MIN(dl, dr), hi = MAX(dl, dr);
         const int64_t size = hi - lo + 1;
         int64_t total = 0;
         bool known = true;
         for (int i = 0; i < nparams && known; i++) {
            vlog_node_t item = vlog_param(pat, i);
            if (vlog_subkind(item) == 2) {
               int64_t rep;
               if (!vlog_get_const(vlog_left(item), &rep) || rep <= 0)
                  known = false;
               else {
                  const int64_t inner = vlog_params(vlog_right(item));
                  if (inner > 0 && rep > (INT64_MAX - total) / inner)
                     total = size + 1;
                  else
                     total += rep * inner;
               }
            }
            else if (vlog_subkind(item) == 0 && !vlog_has_left(item))
               total++;
         }

         if (known && total != size)
            error_at(vlog_loc(pat), "array assignment pattern has %"PRIi64
                     " element%s but target array has %"PRIi64,
                     total, total == 1 ? "" : "s", size);
      }
      return;
   }

   if (ttype != NULL && (vlog_kind(ttype) == V_STRUCT_DECL
                         || vlog_kind(ttype) == V_UNION_DECL)
       && seen_keyed) {
      const int ndecls = vlog_decls(ttype);
      LOCAL_BIT_MASK seen;
      mask_init(&seen, MAX(ndecls, 1));
      bool all_valid = true;

      for (int i = 0; i < nparams; i++) {
         vlog_node_t item = vlog_param(pat, i);
         if (vlog_subkind(item) != 0 || !vlog_has_left(item))
            continue;

         vlog_node_t key = vlog_left(item);
         if (vlog_kind(key) == V_REF && !vlog_has_ref(key)) {
            all_valid = false;   // Unknown member already reported by parser
            continue;
         }

         int idx = -1;
         if (vlog_kind(key) == V_REF && vlog_has_ref(key)) {
            vlog_node_t ref = vlog_ref(key);
            for (int j = 0; j < ndecls; j++) {
               if (vlog_decl(ttype, j) == ref) {
                  idx = j;
                  break;
               }
            }
         }

         if (idx < 0) {
            error_at(vlog_loc(key), "struct assignment pattern key must be a "
                     "member name");
            all_valid = false;
         }
         else if (mask_test(&seen, idx))
            error_at(vlog_loc(key), "duplicate member %pQ in struct assignment "
                     "pattern", vlog_ident(vlog_decl(ttype, idx)));
         else
            mask_set(&seen, idx);
      }

      if (vlog_kind(ttype) == V_STRUCT_DECL && !seen_default && !seen_type
          && all_valid && (int)mask_popcount(&seen) < ndecls)
         error_at(vlog_loc(pat), "keyed struct assignment pattern does not "
                  "specify all members and has no default");
   }

   if (ttype != NULL && (vlog_kind(ttype) == V_STRUCT_DECL
                         || vlog_kind(ttype) == V_UNION_DECL))
      vlog_check_struct_pattern_keys(ttype, pat, true);
}

static bool vlog_is_packed_target(vlog_node_t target)
{
   // The target of an assignment is a packed integral object, so a
   // concatenation assigned to it is not an unpacked array concatenation

   vlog_node_t root = target;
   while (vlog_kind(root) == V_PART_SELECT)
      root = vlog_value(root);

   if (vlog_kind(root) != V_REF || !vlog_has_ref(root))
      return false;

   vlog_node_t decl = vlog_ref(root);
   switch (vlog_kind(decl)) {
   case V_VAR_DECL:
   case V_NET_DECL:
   case V_PORT_DECL:
   case V_LOCAL_DECL:
      break;
   default:
      return false;
   }

   if (vlog_is_fixed_unpacked(decl) || !vlog_has_type(decl))
      return false;

   vlog_node_t type = vlog_get_type(vlog_type(decl));
   if (type == NULL || vlog_kind(type) != V_DATA_TYPE)
      return false;

   switch (vlog_subkind(type)) {
   case DT_LOGIC:
   case DT_BIT:
   case DT_INTEGER:
   case DT_INT:
   case DT_BYTE:
   case DT_SHORTINT:
   case DT_LONGINT:
   case DT_IMPLICIT:
      return true;
   default:
      return false;
   }
}

static void vlog_check_unsized_concat(vlog_node_t v, bool packed)
{
   // Unsized constant numbers are not allowed in a concatenation as the
   // width of each operand is needed (11.4.12).  Only a concatenation
   // which is known to be packed is checked as an unpacked array
   // concatenation can hold them.

   switch (vlog_kind(v)) {
   case V_CONCAT:
      {
         packed |= vlog_has_value(v);

         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++) {
            vlog_node_t p = vlog_param(v, i);
            if (packed && vlog_kind(p) == V_NUMBER
                && (vlog_flags(p) & VLOG_F_UNSIZED))
               error_at(vlog_loc(p), "unsized constant cannot be an operand "
                        "of a concatenation");
            else
               vlog_check_unsized_concat(p, packed);
         }
      }
      break;
   case V_BINARY:
      switch (vlog_subkind(v)) {
      case V_BINARY_LOG_EQ:
      case V_BINARY_LOG_NEQ:
      case V_BINARY_CASE_EQ:
      case V_BINARY_CASE_NEQ:
         // Unpacked arrays can be compared
         vlog_check_unsized_concat(vlog_left(v), false);
         vlog_check_unsized_concat(vlog_right(v), false);
         break;
      default:
         vlog_check_unsized_concat(vlog_left(v), true);
         vlog_check_unsized_concat(vlog_right(v), true);
         break;
      }
      break;
   case V_UNARY:
      vlog_check_unsized_concat(vlog_value(v), true);
      break;
   case V_COND_EXPR:
      vlog_check_unsized_concat(vlog_value(v), true);
      vlog_check_unsized_concat(vlog_left(v), packed);
      vlog_check_unsized_concat(vlog_right(v), packed);
      break;
   default:
      break;
   }
}

static bool allow_real_concat = false;

static bool vlog_is_unpacked_concat_target(vlog_node_t target)
{
   if (target == NULL)
      return false;

   vlog_node_t t = vlog_get_type(target);
   if (t != NULL && vlog_kind(t) == V_DATA_TYPE
       && (vlog_subkind(t) == DT_QUEUE || vlog_subkind(t) == DT_DYNARRAY))
      return true;

   switch (vlog_kind(target)) {
   case V_VAR_DECL:
   case V_LOCAL_DECL:
   case V_TF_PORT_DECL:
      return vlog_ranges(target) > 0;
   case V_REF:
      return vlog_has_ref(target)
         && vlog_is_unpacked_concat_target(vlog_ref(target));
   default:
      return false;
   }
}

static void vlog_nba_event_auto_cb(vlog_node_t v, void *ctx)
{
   if (vlog_kind(v) == V_REF && vlog_has_ref(v)) {
      vlog_node_t d = vlog_ref(v);
      if ((vlog_kind(d) == V_LOCAL_DECL || vlog_kind(d) == V_TF_PORT_DECL)
          && !(vlog_flags(d) & (VLOG_F_STATIC | VLOG_F_IMPLICIT_STATIC)))
         error_at(vlog_loc(v), "automatic variable '%s' cannot be referenced "
                  "in a non-blocking intra-assignment event control",
                  istr(vlog_ident(d)));
   }
}

static bool vlog_is_clocking_drive(vlog_node_t target)
{
   while (target != NULL) {
      switch (vlog_kind(target)) {
      case V_BIT_SELECT:
      case V_PART_SELECT:
         target = vlog_value(target);
         break;
      case V_REF:
         if (vlog_has_ref(target)) {
            vlog_node_t d = vlog_ref(target);
            return vlog_kind(d) == V_VAR_DECL
               && (vlog_flags(d) & VLOG_F_CLOCKVAR);
         }
         return false;
      case V_MEMBER_REF:
         {
            vlog_node_t d = NULL;
            if (vlog_has_ref(target))
               d = vlog_member_decl(target);
            else {
               vlog_node_t ptype = vlog_get_type(vlog_value(target));
               if (ptype != NULL && vlog_kind(ptype) == V_DATA_TYPE
                   && vlog_subkind(ptype) == DT_VIRTUAL
                   && vlog_virtual_iface(ptype) != NULL)
                  d = vlog_virtual_decl(target);
            }
            if (d != NULL && vlog_kind(d) == V_VAR_DECL
                && (vlog_flags(d) & VLOG_F_CLOCKVAR))
               return true;
            target = vlog_value(target);
         }
         break;
      case V_HIER_REF:
         if (vlog_has_ref(target)) {
            vlog_node_t d = vlog_ref(target);
            return vlog_kind(d) == V_VAR_DECL
               && (vlog_flags(d) & VLOG_F_CLOCKVAR);
         }
         return strchr(istr(vlog_ident(target)), '$') != NULL;
      default:
         return false;
      }
   }
   return false;
}

static void vlog_check_nbassign(vlog_node_t v)
{
   vlog_node_t target = vlog_target(v);
   type_mask_t lmask = vlog_check_expr(target);

   if (in_final)
      error_at(vlog_loc(v), "non-blocking assignment is not allowed in a "
               "final procedure");
   else if (in_function && !in_sv_unit && !vlog_is_clocking_drive(target))
      error_at(vlog_loc(v), "non-blocking assignment is not allowed in a "
               "function");

   vlog_check_variable_lvalue(target, target);

   if (vlog_kind(target) == V_CONCAT) {
      const int nparams = vlog_params(target);
      for (int i = 0; i < nparams; i++) {
         vlog_node_t p = vlog_param(target, i);
         if (vlog_nba_target_is_automatic(p))
            error_at(vlog_loc(p), "a non-blocking "
                     "assignment cannot write to an automatic variable or a "
                     "ref argument");
      }
   }
   else if (vlog_nba_target_is_automatic(target))
      error_at(vlog_loc(target), "a non-blocking assignment cannot write to "
               "an automatic variable or a ref argument");

   vlog_node_t value = vlog_value(v);
   const bool prev_real_concat = allow_real_concat;
   allow_real_concat = vlog_kind(value) == V_CONCAT
      && vlog_is_unpacked_concat_target(target);
   type_mask_t rmask = vlog_check_expr(value);
   allow_real_concat = prev_real_concat;

   if (vlog_has_delay(v)) {
      vlog_node_t delay = vlog_delay(v);
      vlog_check(delay);
      if (vlog_kind(delay) == V_EVENT_CONTROL) {
         const int nparams = vlog_params(delay);
         for (int i = 0; i < nparams; i++)
            vlog_visit(vlog_param(delay, i), vlog_nba_event_auto_cb, NULL);
      }
   }

   vlog_check_same_type(target, lmask, value, rmask);
   if (vlog_kind(value) == V_SYS_FCALL && vlog_is_sformatf(vlog_ident(value))
       && lmask != TM_ERROR && (lmask & TM_REAL) && !(lmask & TM_INTEGRAL))
      error_at(vlog_loc(target), "output variable of string formatting call "
               "cannot have a real type");
   vlog_check_enum_value(target, value);
   vlog_check_unpacked_assign(target, value);
   vlog_check_unpacked_scalar_assign(target, value, rmask);
   vlog_check_pattern_target(target, value);
   vlog_check_modport_write(target);
   vlog_check_unsized_concat(value, vlog_is_packed_target(target));
}

static void vlog_check_bassign(vlog_node_t v)
{
   vlog_node_t target = vlog_target(v);
   type_mask_t lmask = vlog_check_expr(target);

   if (vlog_has_delay(v) && (in_function || in_always_ff || in_always_comb))
      error_at(vlog_loc(v), "blocking intra-assignment timing control is not "
               "allowed in %s",
               in_always_ff ? "always_ff"
               : (in_always_comb ? "always_comb" : "a function"));

   vlog_check_variable_lvalue(target, target);

   vlog_node_t value = vlog_value(v);
   const bool prev_real_concat = allow_real_concat;
   allow_real_concat = vlog_kind(value) == V_CONCAT
      && vlog_is_unpacked_concat_target(target);
   type_mask_t rmask = vlog_check_expr(value);
   allow_real_concat = prev_real_concat;

   vlog_check_same_type(target, lmask, value, rmask);
   if (vlog_kind(value) == V_SYS_FCALL && vlog_is_sformatf(vlog_ident(value))
       && lmask != TM_ERROR && (lmask & TM_REAL) && !(lmask & TM_INTEGRAL))
      error_at(vlog_loc(target), "output variable of string formatting call "
               "cannot have a real type");
   vlog_check_enum_value(target, value);
   vlog_check_unpacked_assign(target, value);
   vlog_check_unpacked_scalar_assign(target, value, rmask);
   vlog_check_pattern_target(target, value);
   vlog_check_modport_write(target);
   vlog_check_unsized_concat(value, vlog_is_packed_target(target));
}

static void vlog_check_assign(vlog_node_t v)
{
   vlog_node_t target = vlog_target(v);
   type_mask_t lmask = vlog_check_expr(target);

   if (lmask != TM_ERROR && (lmask & TM(DT_CHANDLE)) && !(lmask & TM_INTEGRAL))
      error_at(vlog_loc(target), "chandle cannot be driven by a continuous "
               "assignment");

   vlog_check_net_lvalue(target, target);

   vlog_node_t value = vlog_value(v);
   const bool prev_real_concat = allow_real_concat;
   const bool prev_non_proc = in_non_proc;
   allow_real_concat = vlog_kind(value) == V_CONCAT
      && vlog_is_unpacked_concat_target(target);
   in_non_proc = true;
   type_mask_t rmask = vlog_check_expr(value);
   in_non_proc = prev_non_proc;
   allow_real_concat = prev_real_concat;

   vlog_check_same_type(target, lmask, value, rmask);
   vlog_check_unpacked_scalar_assign(target, value, rmask);
   vlog_check_pattern_target(target, value);
   vlog_check_modport_write(target);
   vlog_check_unsized_concat(value, vlog_is_packed_target(target));
}

static void vlog_force_auto_cb(vlog_node_t v, void *ctx)
{
   if (vlog_kind(v) == V_REF && vlog_has_ref(v)) {
      vlog_node_t d = vlog_ref(v);
      if ((vlog_kind(d) == V_LOCAL_DECL || vlog_kind(d) == V_TF_PORT_DECL)
          && !(vlog_flags(d) & (VLOG_F_STATIC | VLOG_F_IMPLICIT_STATIC)))
         error_at(vlog_loc(v), "automatic variable '%s' cannot be referenced "
                  "in a force statement", istr(vlog_ident(d)));
   }
}

static void vlog_variable_ref_cb(vlog_node_t v, void *ctx)
{
   if (vlog_is_variable_ref(v))
      *(bool *)ctx = true;
}

static void vlog_check_force_select(vlog_node_t target)
{
   // The target of a force or release cannot be a select of a variable or
   // net with a variable index (10.6.2)

   if (in_pca_process)
      return;

   for (vlog_node_t v = target;; ) {
      switch (vlog_kind(v)) {
      case V_BIT_SELECT:
         {
            const int nparams = vlog_params(v);
            for (int i = 0; i < nparams; i++) {
               bool var = false;
               vlog_visit_only(vlog_param(v, i), vlog_variable_ref_cb, &var,
                               V_REF);
               if (var) {
                  diag_t *d = diag_new(relaxed_rules() ? DIAG_WARN
                                       : DIAG_ERROR, vlog_loc(vlog_param(v, i)));
                  diag_printf(d, "the index of a select in the target of a "
                              "force or release must be constant");
                  diag_emit(d);
               }
            }
         }
         v = vlog_value(v);
         continue;
      case V_PART_SELECT:
         {
            bool var = false;
            if (vlog_has_left(v))
               vlog_visit_only(vlog_left(v), vlog_variable_ref_cb, &var, V_REF);
            vlog_visit_only(vlog_right(v), vlog_variable_ref_cb, &var, V_REF);
            if (var) {
               diag_t *d = diag_new(relaxed_rules() ? DIAG_WARN : DIAG_ERROR,
                                    vlog_loc(v));
               diag_printf(d, "the range of a select in the target of a force "
                           "or release must be constant");
               diag_emit(d);
            }
         }
         v = vlog_value(v);
         continue;
      case V_CONCAT:
         {
            const int nparams = vlog_params(v);
            for (int i = 0; i < nparams; i++)
               vlog_check_force_select(vlog_param(v, i));
         }
         return;
      default:
         return;
      }
   }
}

static bool vlog_is_unpacked_struct_type(vlog_node_t type)
{
   if (type == NULL)
      return false;

   switch (vlog_kind(type)) {
   case V_STRUCT_DECL:
   case V_UNION_DECL:
      return !(vlog_flags(type) & VLOG_F_PACKED);
   default:
      return false;
   }
}

static bool vlog_force_aggregate(vlog_node_t type, bool dims, int depth)
{
   // True if the type is a dynamic array, queue or associative array, an
   // unpacked array of singular dynamic types (strings, handles, etc.),
   // or an unpacked structure/union containing one (IEEE 1800-2017 6.4, 10.6.2).

   if (type == NULL || depth > 8)
      return false;

   switch (vlog_kind(type)) {
   case V_TYPE_DECL:
   case V_ENUM_DECL:
      return vlog_force_aggregate(vlog_type(type), dims, depth + 1);
   case V_STRUCT_DECL:
   case V_UNION_DECL:
      {
         if (vlog_flags(type) & VLOG_F_PACKED)
            return false;

         const int ndecls = vlog_decls(type);
         for (int i = 0; i < ndecls; i++) {
            vlog_node_t d = vlog_decl(type, i);
            if (vlog_has_type(d)
                && vlog_force_aggregate(vlog_get_type(vlog_type(d)),
                                        vlog_ranges(d) > 0, depth + 1))
               return true;
         }
         return false;
      }
   case V_DATA_TYPE:
      switch (vlog_subkind(type)) {
      case DT_QUEUE:
      case DT_ASSOC:
         return true;
      case DT_DYNARRAY:
         if (vlog_ranges(type) == 0
             || vlog_subkind(vlog_range(type, 0)) != V_DIM_UNPACKED)
            return true;
         return !vlog_has_type(type)
            || vlog_force_aggregate(vlog_get_type(vlog_type(type)), true,
                                    depth + 1);
      default:
         return dims && vlog_is_dynamic_type(type);
      }
   case V_CLASS_DECL:
      return dims;
   default:
      return false;
   }
}

static void vlog_check_force_type(vlog_node_t target)
{
   // The target of a force or release must be a singular variable or a
   // net (IEEE 1800-2017 6.4 and 10.6.2).

   if (in_pca_process)
      return;

   if (vlog_kind(target) == V_CONCAT) {
      const int nparams = vlog_params(target);
      for (int i = 0; i < nparams; i++)
         vlog_check_force_type(vlog_param(target, i));
      return;
   }

   for (vlog_node_t v = target;; ) {
      switch (vlog_kind(v)) {
      case V_BIT_SELECT:
      case V_PART_SELECT:
         {
            vlog_node_t btype = vlog_get_type(vlog_value(v));
            while (btype != NULL && vlog_kind(btype) == V_DATA_TYPE
                   && vlog_subkind(btype) == DT_DYNARRAY
                   && vlog_ranges(btype) > 0
                   && vlog_subkind(vlog_range(btype, 0)) == V_DIM_UNPACKED
                   && vlog_has_type(btype))
               btype = vlog_get_type(vlog_type(btype));

            if (btype != NULL && vlog_is_dynamic_type(btype)
                && !vlog_is_unpacked_struct_type(btype)) {
               error_at(vlog_loc(v), "cannot force or release a select of "
                        "a dynamic type (IEEE 1800-2017 6.4 and 10.6.2)");
               return;
            }
            v = vlog_value(v);
            continue;
         }
      case V_MEMBER_REF:
         {
            vlog_node_t btype = vlog_get_type(vlog_value(v));
            if (btype != NULL && vlog_kind(btype) == V_CLASS_DECL) {
               error_at(vlog_loc(v), "cannot force or release a class "
                        "property: the target must be a singular variable or "
                        "a net (IEEE 1800-2017 10.6.2)");
               return;
            }
            if (btype != NULL && vlog_kind(btype) == V_DATA_TYPE
                && vlog_subkind(btype) == DT_VIRTUAL) {
               error_at(vlog_loc(v), "cannot force or release a member of "
                        "a virtual interface (IEEE 1800-2017 10.6.2 and 25.9)");
               return;
            }
            v = vlog_value(v);
            continue;
         }
      default:
         break;
      }
      break;
   }

   vlog_node_t type = NULL;
   bool dims = false;
   vlog_node_t decl = NULL;
   switch (vlog_kind(target)) {
   case V_REF:
   case V_HIER_REF:
      if (vlog_has_ref(target)) {
         decl = vlog_ref(target);
         if (vlog_kind(decl) == V_PORT_DECL && vlog_has_ref(decl))
            decl = vlog_ref(decl);
      }
      break;
   case V_MEMBER_REF:
      if (vlog_has_ref(target))
         decl = vlog_member_decl(target);
      break;
   case V_BIT_SELECT:
   case V_PART_SELECT:
      type = vlog_get_type(target);
      break;
   default:
      return;
   }

   if (decl != NULL) {
      switch (vlog_kind(decl)) {
      case V_VAR_DECL:
      case V_NET_DECL:
      case V_PORT_DECL:
      case V_LOCAL_DECL:
         if (vlog_has_type(decl)) {
            type = vlog_get_type(vlog_type(decl));
            dims = vlog_ranges(decl) > 0;
         }
         break;
      default:
         return;
      }
   }

   if (type != NULL && vlog_force_aggregate(type, dims, 0))
      error_at(vlog_loc(target), "the target of a force or release must be "
               "a singular variable or a net, not a dynamic array, queue, "
               "associative array or unpacked array of dynamic types "
               "(IEEE 1800-2017 6.4 and 10.6.2)");
}

static void vlog_check_force(vlog_node_t v)
{
   vlog_node_t target = vlog_target(v);
   type_mask_t lmask = vlog_check_expr(target);

   vlog_check_net_lvalue(target, target);
   vlog_check_force_select(target);
   vlog_check_force_type(target);

   vlog_node_t value = vlog_value(v);
   type_mask_t rmask = vlog_check_expr(value);

   vlog_check_same_type(target, lmask, value, rmask);
   vlog_visit_only(value, vlog_force_auto_cb, NULL, V_REF);
}

static void vlog_check_release(vlog_node_t v)
{
   vlog_node_t target = vlog_target(v);

   vlog_check_expr(target);
   vlog_check_net_lvalue(target, target);
   vlog_check_force_select(target);
   vlog_check_force_type(target);
}

static void vlog_check_type(vlog_node_t v)
{
   vlog_node_t type = vlog_type(v);

   switch (vlog_kind(type)) {
   case V_CLASS_DECL:
   case V_TYPE_DECL:
      return;   // Checked at original declaration
   default:
      break;
   }

   vlog_check(type);
}

static void vlog_has_call_cb(vlog_node_t v, void *context)
{
   *(bool *)context = true;
}

static bool vlog_has_user_call(vlog_node_t v)
{
   bool found = false;
   vlog_visit_only(v, vlog_has_call_cb, &found, V_USER_FCALL);
   return found;
}

static bool vlog_has_name_ref(vlog_node_t v)
{
   bool found = false;
   vlog_visit_only(v, vlog_has_call_cb, &found, V_REF);
   return found;
}

static void vlog_inconsistent_dims(vlog_node_t a, vlog_node_t b,
                                   const loc_t *loc)
{
   diag_t *d = diag_new(DIAG_ERROR, loc);
   diag_printf(d, "inconsistent dimensions for '%s'", istr(vlog_ident(a)));
   diag_hint(d, vlog_loc(a), "earlier declaration here");
   diag_emit(d);
}

static void vlog_check_consistent(vlog_node_t a, vlog_node_t b)
{
   vlog_node_t at = vlog_type(a);
   vlog_node_t bt = vlog_type(b);

   if (at == bt)
      return;

   // A port with a named type is completely declared and cannot be
   // declared again, which the caller reports
   if (vlog_kind(at) != V_DATA_TYPE)
      return;

   // The range of a port declared again as a vector must be identical
   // (1800-2017 section 23.2.2.1): the second declaration may be of
   // any type, including a type name
   bt = vlog_get_type(bt);
   if (bt == NULL)
      return;   // Earlier error

   const int aranges = vlog_ranges(at);
   const int branges = vlog_kind(bt) == V_DATA_TYPE ? vlog_ranges(bt) : 0;
   if (aranges != branges) {
      vlog_inconsistent_dims(a, b, vlog_loc(b));
      return;
   }

   for (int i = 0; i < aranges; i++) {
      vlog_node_t ar = vlog_range(at, i);
      vlog_node_t br = vlog_range(bt, i);

      if (vlog_subkind(ar) == V_DIM_UNSIZED
          || vlog_subkind(br) == V_DIM_UNSIZED) {
         vlog_inconsistent_dims(a, b, vlog_loc(b));
         return;
      }

      vlog_node_t aleft = vlog_left(ar);
      vlog_node_t bleft = vlog_left(br);

      vlog_node_t aright = vlog_right(ar);
      vlog_node_t bright = vlog_right(br);

      if (vlog_has_user_call(aleft) || vlog_has_user_call(aright)
          || vlog_has_user_call(bleft) || vlog_has_user_call(bright))
         continue;   // Constant function calls are checked after folding

      if (vlog_equal_node(aleft, bleft) && vlog_equal_node(aright, bright))
         continue;

      // The ranges must have the same value: bounds written with
      // different parameters or literals are compared after folding
      if (vlog_has_name_ref(aleft) || vlog_has_name_ref(aright)
          || vlog_has_name_ref(bleft) || vlog_has_name_ref(bright))
         continue;

      vlog_inconsistent_dims(a, b, vlog_loc(br));
   }
}

static void vlog_check_port_decl(vlog_node_t v)
{
   if (vlog_has_ref(v)) {
      vlog_node_t ref = vlog_ref(v);
      vlog_node_t type = vlog_type(v);

      if (vlog_kind(ref) == V_VAR_DECL)
         vlog_set_flags(ref, VLOG_F_PORT_VAR);

      if (vlog_flags(type) & VLOG_F_SIGNED)
         vlog_set_flags(vlog_type(ref), VLOG_F_SIGNED);

      if (is_implicit_data_type(type) && vlog_ranges(type) == 0)
         vlog_set_type(v, vlog_type(ref));

      if (is_implicit_data_type(type))
         vlog_check_consistent(v, ref);
      else {
         diag_t *d = diag_new(DIAG_ERROR, vlog_loc(ref));
         diag_printf(d, "completely declared port '%s' cannot be declared "
                     "again in a data type declaration", istr(vlog_ident(v)));
         diag_hint(d, vlog_loc(v), "port declaration contains a data type");
         diag_hint(d, vlog_loc(ref), "redeclared here");
         diag_emit(d);
      }
   }
   else {
      vlog_check_type(v);
      vlog_check_ranges(v);
   }

   if (vlog_kind(v) == V_PORT_DECL) {
      if (vlog_subkind(v) == V_PORT_INOUT
          && ((vlog_flags(v) & VLOG_F_VAR_PORT)
              || (vlog_has_ref(v) && vlog_kind(vlog_ref(v)) == V_VAR_DECL
                  && !(vlog_flags(vlog_ref(v))
                       & (VLOG_F_USERNET | VLOG_F_STRUCT_NET)))))
         error_at(vlog_loc(v), "variable port %pQ cannot have direction "
                  "'inout'", vlog_ident(v));
      else if (vlog_subkind(v) == V_PORT_REF
               && vlog_has_ref(v) && vlog_kind(vlog_ref(v)) == V_NET_DECL)
         error_at(vlog_loc(v), "ref port %pQ cannot be a net", vlog_ident(v));
   }

   if (vlog_has_value(v)) {
      vlog_check_expr(vlog_value(v));

      // Only an input port of a module, interface or program can have a
      // default value and only a variable output port an initial value
      // (1800-2017 A.2.1.2 footnote 2) but an argument of a subroutine
      // of any direction can have a default value (13.5.3)
      if (vlog_kind(v) != V_PORT_DECL)
         return;

      switch (vlog_subkind(v)) {
      case V_PORT_INOUT:
      case V_PORT_REF:
         error_at(vlog_loc(vlog_value(v)), "%s port %pQ cannot have a "
                  "default or initial value", vlog_subkind(v) == V_PORT_REF
                  ? "ref" : "inout", vlog_ident(v));
         break;
      default:
         break;
      }
   }
}

static const char *vlog_bad_net_type(vlog_node_t type)
{
   // The data type of a net must be 4-state integral or an array, union or
   // structure of such (6.7.1)

   if (type == NULL)
      return NULL;

   switch (vlog_kind(type)) {
   case V_CLASS_DECL:
      return "class handle";
   case V_STRUCT_DECL:
   case V_UNION_DECL:
      if ((vlog_flags(type) & VLOG_F_PACKED) && vlog_is_two_state(type))
         return "2-state packed";
      return NULL;
   case V_DATA_TYPE:
      switch (vlog_subkind(type)) {
      case DT_REAL:
      case DT_SHORTREAL:
      case DT_REALTIME:
         return "real";
      case DT_STRING:
         return "string";
      case DT_QUEUE:
      case DT_DYNARRAY:
      case DT_ASSOC:
         return "dynamically sized array";
      case DT_BIT:
      case DT_BYTE:
      case DT_SHORTINT:
      case DT_INT:
      case DT_LONGINT:
         return "2-state";
      default:
         return NULL;
      }
   default:
      return NULL;
   }
}

static void vlog_check_net_decl(vlog_node_t v)
{
   vlog_check_type(v);
   vlog_check_ranges(v);

   if (vlog_has_type(v)) {
      const char *bad = vlog_bad_net_type(vlog_get_type(vlog_type(v)));
      if (bad != NULL) {
         // Compatibility extension beyond IEEE 1800-2017 6.7.1: allow
         // real/shortreal/realtime on wire/tri/uwire nets for mixed-signal
         // and Verilog-AMS-adjacent testbenches. Wired-logic/supply nets
         // still require 4-state integral types.
         const bool is_real = strcmp(bad, "real") == 0;
         const vlog_net_kind_t nk = vlog_subkind(v);
         const bool allow_real = is_real
            && (nk == V_NET_WIRE || nk == V_NET_TRI || nk == V_NET_UWIRE);
         if (!allow_real) {
            diag_t *d = diag_new(relaxed_rules() && !is_real ? DIAG_WARN
                                 : DIAG_ERROR, vlog_loc(v));
            diag_printf(d, "net %pQ cannot have a %s data type", vlog_ident(v),
                        bad);
            diag_hint(d, NULL, "the data type of a net must be 4-state "
                      "integral or an array, union or structure of such");
            diag_emit(d);
         }
      }
   }

   if (vlog_has_value(v))
      vlog_check_expr(vlog_value(v));
}

static void vlog_check_rand_var(vlog_node_t v)
{
   const bool is_randc = !!(vlog_flags(v) & VLOG_F_RANDC);

   // The elements of nested arrays, any of which may be associative
   int nassoc = 0;
   vlog_node_t base = vlog_get_type(vlog_type(v));
   while (base != NULL && vlog_kind(base) == V_DATA_TYPE
          && (vlog_subkind(base) == DT_DYNARRAY
              || vlog_subkind(base) == DT_QUEUE
              || vlog_subkind(base) == DT_ASSOC)) {
      nassoc += vlog_subkind(base) == DT_ASSOC;
      base = vlog_get_type(vlog_type(base));
   }

   if (base == NULL)
      return;   // Was earlier error

   if (nassoc > 0) {
      // Integral elements and the rand members of structures are
      // randomized, and the objects of an associative array of handles
      const type_mask_t amask = get_type_mask(base);
      const bool ok = ((amask & TM_INTEGRAL) && !(amask & TM_ARRAY))
         || (!is_randc && (amask & TM_STRUCT) && !(amask & TM_UNION))
         || (!is_randc && (amask & TM_CLASS));
      if (!ok) {
         warn_at(vlog_loc(v), "sorry, the elements of the rand associative "
                 "array %pQ are not randomized", vlog_ident(v));
         vlog_clear_flags(v, VLOG_F_RAND | VLOG_F_RANDC);
      }
      return;
   }

   const type_mask_t tmask = get_type_mask(base);
   const type_mask_t allow = is_randc ? TM_INTEGRAL : TM_INTEGRAL | TM_CLASS;

   if (tmask & (TM_STRUCT | TM_UNION)) {
      if (is_randc)
         error_at(vlog_loc(v), "sorry, randc variable %pQ of structure type "
                  "is not supported", vlog_ident(v));
   }
   else if (!(tmask & allow) || (tmask & (TM_REAL | TM_ARRAY))) {
      diag_t *d = diag_new(DIAG_ERROR, vlog_loc(v));
      diag_printf(d, "%s variable %pQ must have %s",
                  is_randc ? "randc" : "rand", vlog_ident(v),
                  is_randc ? "an integral or enum type"
                  : "an integral, enum, or class handle type or be an array "
                  "of these");
      diag_hint(d, vlog_loc(v), "have '%s'", type_mask_str(tmask));
      diag_emit(d);
   }
}

static bool vlog_type_has_virtual(vlog_node_t t, int depth)
{
   if (t == NULL || depth > 16)
      return false;

   t = vlog_get_type(t);
   if (t == NULL)
      return false;

   switch (vlog_kind(t)) {
   case V_DATA_TYPE:
      if (vlog_subkind(t) == DT_VIRTUAL)
         return true;
      if ((vlog_subkind(t) == DT_QUEUE || vlog_subkind(t) == DT_DYNARRAY
           || vlog_subkind(t) == DT_ASSOC) && vlog_has_type(t))
         return vlog_type_has_virtual(vlog_type(t), depth + 1);
      return false;
   case V_STRUCT_DECL:
   case V_UNION_DECL:
      for (int i = 0; i < vlog_decls(t); i++) {
         vlog_node_t d = vlog_decl(t, i);
         if (vlog_kind(d) == V_VAR_DECL && vlog_has_type(d)
             && vlog_type_has_virtual(vlog_type(d), depth + 1))
            return true;
      }
      return false;
   default:
      return false;
   }
}

static void vlog_check_var_decl(vlog_node_t v)
{
   vlog_check_type(v);
   vlog_check_ranges(v);

   if (in_checker && vlog_kind(v) == V_VAR_DECL
       && (vlog_flags(v) & VLOG_F_USERNET))
      error_at(vlog_loc(v), "nettype declaration %pQ is not allowed in a "
               "checker", vlog_ident(v));

   if (vlog_has_value(v)) {
      vlog_node_t val = vlog_value(v);
      const bool prev_real_concat = allow_real_concat;
      allow_real_concat = vlog_kind(val) == V_CONCAT
         && vlog_is_unpacked_concat_target(v);
      const type_mask_t rmask = vlog_check_expr(val);
      allow_real_concat = prev_real_concat;
      // The initial value is assigned as by an assignment (10.5)
      if (vlog_kind(v) == V_VAR_DECL && vlog_ranges(v) == 0
          && vlog_kind(vlog_type(v)) == V_DATA_TYPE)
         vlog_check_same_type(v, get_type_mask(v), vlog_value(v), rmask);
      vlog_check_enum_value(v, vlog_value(v));
      vlog_check_unpacked_scalar_assign(v, vlog_value(v), rmask);
      vlog_check_pattern_target(v, vlog_value(v));
   }
   else if ((vlog_flags(v) & VLOG_F_CONST)
            && (vlog_flags(v) & VLOG_F_PROPERTY)
            && (vlog_flags(v) & VLOG_F_STATIC)
            && !(vlog_flags(v) & VLOG_F_EXTERN)) {
      error_at(vlog_loc(v), "constant variable %pQ must have an initializer",
               vlog_ident(v));
   }

   if (vlog_kind(v) == V_VAR_DECL
       && (vlog_flags(v) & (VLOG_F_RAND | VLOG_F_RANDC)))
      vlog_check_rand_var(v);
}

static void vlog_specparam_cb(vlog_node_t v, void *context)
{
   if (vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return;

   vlog_node_t decl = vlog_ref(v);
   if (vlog_kind(decl) == V_LOCALPARAM && (vlog_flags(decl) & VLOG_F_SPECPARAM))
      error_at(vlog_loc(v), "specparam %pQ cannot be used in the value of a "
               "parameter", vlog_ident(decl));
}

static void vlog_check_param_unbounded(vlog_node_t v)
{
   // IEEE 1800-2017 6.20.2.1: unbounded literal '$' can only be assigned to
   // integral or untyped parameters
   if (!vlog_has_value(v) || vlog_kind(vlog_value(v)) != V_DOLLAR
       || !vlog_has_type(v))
      return;

   vlog_node_t dt = vlog_get_type(vlog_type(v));
   if (dt != NULL && !(get_type_mask(dt) & TM_INTEGRAL))
      error_at(vlog_loc(vlog_value(v)), "unbounded literal '$' cannot be "
               "assigned to parameter %pQ of non-integral type",
               vlog_ident(v));
}

static void vlog_check_param_decl(vlog_node_t v)
{
   if (vlog_has_value(v)) {
      type_mask_t rmask = vlog_check_expr(vlog_value(v));
      if (vlog_has_type(v)) {
         vlog_node_t dt = vlog_get_type(vlog_type(v));
         if (dt != NULL && !(vlog_kind(dt) == V_DATA_TYPE
                             && vlog_subkind(dt) == DT_IMPLICIT))
            vlog_check_same_type(v, get_type_mask(v), vlog_value(v), rmask);
      }
      vlog_check_empty_pattern(v, vlog_value(v));
      vlog_check_param_pattern(v);
      vlog_check_param_unbounded(v);
      vlog_visit(vlog_value(v), vlog_specparam_cb, NULL);
   }
}

static void vlog_check_genvar_decl(vlog_node_t v)
{
}

static void vlog_check_type_decl(vlog_node_t v)
{
   // A class is checked at its original declaration
   if (vlog_kind(vlog_type(v)) != V_CLASS_DECL)
      vlog_check(vlog_type(v));
}

static void vlog_check_data_type(vlog_node_t v)
{
   vlog_check_ranges(v);

   if (vlog_subkind(v) == DT_VIRTUAL) {
      vlog_node_t iface = vlog_virtual_iface(v);
      if (iface != NULL) {
         const int ndecls = vlog_decls(iface);
         for (int i = 0; i < ndecls; i++) {
            if (vlog_kind(vlog_decl(iface, i)) == V_IFACE_PORT) {
               error_at(vlog_loc(v), "interface %pQ with interface ports "
                        "cannot be used in a virtual interface",
                        vlog_ident(iface));
               break;
            }
         }
      }
   }

   if (vlog_has_type(v)) {
      vlog_node_t inner = vlog_type(v);
      if (vlog_kind(inner) == V_STRUCT_DECL || vlog_kind(inner) == V_UNION_DECL)
         vlog_check(inner);
   }
}

static bool vlog_has_unknown_literal(vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_NUMBER:
      return !number_is_defined(vlog_number(v));
   case V_CONCAT:
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++) {
            if (vlog_has_unknown_literal(vlog_param(v, i)))
               return true;
         }
         return false;
      }
   default:
      return false;
   }
}

static void enum_number_mag(number_t num, bool *neg, unsigned *mag_bits,
                            bool *is_pow2, uint64_t *low64)
{
   const unsigned width = number_width(num);
   const unsigned nwords = (width + 63) / 64;
   const uint64_t *abits, *bbits;
   number_get(num, &abits, &bbits);

   const unsigned top_bits = (width % 64) ? (width % 64) : 64;
   const uint64_t top_mask = top_bits == 64
      ? UINT64_MAX : ((UINT64_C(1) << top_bits) - 1);
   const bool is_neg = number_signed(num) && width > 0
      && ((abits[nwords - 1] >> (top_bits - 1)) & 1) != 0;

   uint64_t carry = is_neg ? 1 : 0;
   unsigned highest = 0;
   unsigned set_bits = 0;
   uint64_t w0 = 0;

   for (unsigned i = 0; i < nwords; i++) {
      uint64_t w = abits[i];
      if (i == nwords - 1)
         w &= top_mask;
      if (is_neg) {
         w = ~w;
         if (i == nwords - 1)
            w &= top_mask;
         const unsigned __int128 sum = (unsigned __int128)w + carry;
         w = (uint64_t)sum;
         carry = (uint64_t)(sum >> 64);
      }
      if (i == 0)
         w0 = w;
      if (w != 0) {
         highest = i * 64 + (64 - (unsigned)__builtin_clzll(w));
         set_bits += (unsigned)__builtin_popcountll(w);
      }
   }

   *neg = is_neg;
   *mag_bits = highest;
   *is_pow2 = (set_bits == 1);
   *low64 = w0;
}

static void enum_range_error(const loc_t *loc, ident_t name,
                             bool neg, unsigned mag_bits, uint64_t low64,
                             unsigned base_bits, bool base_signed)
{
   const char *sign_str = base_signed ? "signed" : "unsigned";
   if (mag_bits <= 64)
      error_at(loc, "enumeration value %s%"PRIu64" for %pQ is out of range "
               "for %u-bit %s base type",
               neg ? "-" : "", low64, name, base_bits, sign_str);
   else
      error_at(loc, "enumeration value for %pQ is out of range for %u-bit "
               "%s base type", name, base_bits, sign_str);
}

static bool enum_value_fits(bool neg, unsigned mag_bits, bool is_pow2,
                            unsigned base_bits, bool base_signed)
{
   if (base_signed) {
      if (neg)
         return mag_bits < base_bits || (mag_bits == base_bits && is_pow2);
      else
         return mag_bits < base_bits;
   }
   else
      return !neg && mag_bits <= base_bits;
}

static void vlog_check_enum_decl(vlog_node_t v)
{
   vlog_check_decls(v);

   vlog_node_t base = vlog_has_type(v) ? vlog_get_type(vlog_type(v)) : NULL;

   // The base type has packed dimensions only (1800-2017 section 6.19)
   const int nbase_ranges =
      base != NULL && vlog_kind(base) == V_DATA_TYPE ? vlog_ranges(base) : 0;
   for (int i = 0; i < nbase_ranges; i++) {
      vlog_node_t r = vlog_range(base, i);
      if (vlog_kind(r) == V_DIMENSION && vlog_subkind(r) == V_DIM_UNSIZED) {
         error_at(vlog_loc(r), "the base type of an enumeration cannot have "
                  "an unsized dimension");
         return;
      }
   }
   const bool four_state = base != NULL && vlog_kind(base) == V_DATA_TYPE
      && vlog_subkind(base) != DT_BYTE && vlog_subkind(base) != DT_SHORTINT
      && vlog_subkind(base) != DT_INT && vlog_subkind(base) != DT_LONGINT
      && vlog_subkind(base) != DT_BIT && vlog_subkind(base) != DT_IMPLICIT;

   unsigned base_bits = 32;
   bool base_signed = true;
   if (base != NULL && vlog_kind(base) == V_DATA_TYPE) {
      base_signed = vlog_is_signed(base);
      switch (vlog_subkind(base)) {
      case DT_BYTE:     base_bits = 8; break;
      case DT_SHORTINT: base_bits = 16; break;
      case DT_INT:
      case DT_INTEGER:  base_bits = 32; break;
      case DT_LONGINT:
      case DT_TIME:     base_bits = 64; break;
      default:
         base_bits = vlog_ranges(base) > 0 ? vlog_size(base) : 1;
         break;
      }
   }

   bool after_unknown = false, have_val = false;
   int64_t sval = 0;
   uint64_t uval = 0;
   const int ndecls = vlog_decls(v);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t n = vlog_decl(v, i);
      if (!vlog_has_value(n)) {
         if (after_unknown) {
            error_at(vlog_loc(n), "enumeration name %pQ without a value "
                     "cannot follow a name with an unknown value",
                     vlog_ident(n));
            after_unknown = false;
            have_val = false;
         }
         else if (base_bits > 0 && base_bits <= 64) {
            if (i == 0) {
               have_val = true;
               sval = 0;
               uval = 0;
            }
            else if (have_val) {
               if (base_signed) {
                  const int64_t max_s = base_bits == 64
                     ? INT64_MAX : ((INT64_C(1) << (base_bits - 1)) - 1);
                  if (sval == max_s) {
                     error_at(vlog_loc(n), "enumeration name %pQ overflows "
                              "base type", vlog_ident(n));
                     have_val = false;
                  }
                  else
                     sval++;
               }
               else {
                  const uint64_t max_u = base_bits == 64
                     ? UINT64_MAX : ((UINT64_C(1) << base_bits) - 1);
                  if (uval == max_u) {
                     error_at(vlog_loc(n), "enumeration name %pQ overflows "
                              "base type", vlog_ident(n));
                     have_val = false;
                  }
                  else
                     uval++;
               }
            }
         }
         continue;
      }

      vlog_node_t value = vlog_value(n);
      if (vlog_kind(value) == V_UNARY && vlog_subkind(value) == V_UNARY_NEG
          && vlog_kind(vlog_value(value)) == V_NUMBER
          && !(vlog_flags(vlog_value(value)) & VLOG_F_FILL)
          && !vlog_has_unknown_literal(vlog_value(value))
          && base_bits > 0) {
         vlog_node_t unode = vlog_value(value);
         number_t unum = vlog_number(unode);
         if ((vlog_flags(unode) & VLOG_F_SIZED_LIT)
             && number_width(unum) != base_bits)
            error_at(vlog_loc(unode), "the size of the value of enumeration "
                     "name %pQ is %u but the base type has %u bits",
                     vlog_ident(n), number_width(unum), base_bits);

         bool neg, is_pow2;
         unsigned mag_bits;
         uint64_t low64;
         enum_number_mag(unum, &neg, &mag_bits, &is_pow2, &low64);
         if (mag_bits != 0)
            neg = !neg;

         if (!enum_value_fits(neg, mag_bits, is_pow2, base_bits, base_signed)) {
            enum_range_error(vlog_loc(value), vlog_ident(n), neg, mag_bits,
                             low64, base_bits, base_signed);
            have_val = false;
         }
         else if (base_bits <= 64) {
            uint64_t raw = neg ? (UINT64_C(0) - low64) : low64;
            if (base_bits < 64)
               raw &= (UINT64_C(1) << base_bits) - 1;
            uval = raw;
            if (base_signed && base_bits < 64
                && (raw & (UINT64_C(1) << (base_bits - 1))))
               sval = (int64_t)(raw | (~UINT64_C(0) << base_bits));
            else
               sval = (int64_t)raw;
            have_val = true;
         }
         else
            have_val = false;
         continue;
      }

      if (vlog_kind(value) != V_NUMBER && vlog_kind(value) != V_CONCAT) {
         have_val = false;
         continue;
      }

      const bool has_xz = vlog_has_unknown_literal(value);
      if (has_xz) {
         if (!four_state)
            error_at(vlog_loc(value), "the value of enumeration name %pQ "
                     "cannot contain x or z as the base type is two-state",
                     vlog_ident(n));
         else
            after_unknown = true;
         have_val = false;
      }
      else if (vlog_kind(value) == V_NUMBER && base_bits > 0) {
         if (vlog_flags(value) & VLOG_F_FILL) {
            if (base_bits <= 64) {
               const uint64_t raw = number_integer(vlog_number(value)) ?
                  (base_bits == 64 ? UINT64_MAX : (UINT64_C(1) << base_bits) - 1)
                  : 0;
               uval = raw;
               sval = raw ? -1 : 0;
               have_val = true;
            }
            else
               have_val = false;
         }
         else {
            number_t num = vlog_number(value);
            const bool sized_lit = !!(vlog_flags(value) & VLOG_F_SIZED_LIT);
            bool neg, is_pow2;
            unsigned mag_bits;
            uint64_t low64;
            enum_number_mag(num, &neg, &mag_bits, &is_pow2, &low64);

            bool ok = true;
            if ((!sized_lit || number_width(num) != base_bits)
                && !enum_value_fits(neg, mag_bits, is_pow2, base_bits,
                                    base_signed)) {
               enum_range_error(vlog_loc(value), vlog_ident(n), neg, mag_bits,
                                low64, base_bits, base_signed);
               ok = false;
            }

            if (ok && base_bits <= 64) {
               uint64_t raw = neg ? (UINT64_C(0) - low64) : low64;
               if (base_bits < 64)
                  raw &= (UINT64_C(1) << base_bits) - 1;
               uval = raw;
               if (base_signed && base_bits < 64
                   && (raw & (UINT64_C(1) << (base_bits - 1))))
                  sval = (int64_t)(raw | (~UINT64_C(0) << base_bits));
               else
                  sval = (int64_t)raw;
               have_val = true;
            }
            else
               have_val = false;
         }
      }
      else
         have_val = false;

      if (vlog_kind(value) != V_NUMBER
          || (vlog_flags(value) & VLOG_F_FILL))
         continue;   // An unbased unsized literal fills the base type

      number_t num = vlog_number(value);

      // Only an explicitly sized literal must match the base type width
      // (IEEE 1800-2017 6.19); folded queries such as $bits(byte) are allowed
      if (base_bits > 0 && (vlog_flags(value) & VLOG_F_SIZED_LIT)
          && number_width(num) != base_bits)
         error_at(vlog_loc(value), "the size of the value of enumeration "
                  "name %pQ is %u but the base type has %u bits",
                  vlog_ident(n), number_width(num), base_bits);
   }
}

static const char *vlog_unpacked_member_kind(vlog_node_t d)
{
   // Names the reason that a member cannot be part of a packed structure
   // or union, which must only hold packed data (7.2.1)

   if (vlog_ranges(d) > 0 && vlog_subkind(vlog_range(d, 0)) == V_DIM_UNPACKED)
      return "an unpacked array";
   else if (!vlog_has_type(d))
      return NULL;

   vlog_node_t type = vlog_get_type(vlog_type(d));
   if (type == NULL)
      return NULL;

   switch (vlog_kind(type)) {
   case V_CLASS_DECL:
      return "a class handle";
   case V_STRUCT_DECL:
   case V_UNION_DECL:
      return ((vlog_flags(type) & VLOG_F_PACKED)
              && !(vlog_flags(type) & VLOG_F_UNPACKED_VIEW)) ? NULL
         : "an unpacked structure or union";
   case V_DATA_TYPE:
      switch (vlog_subkind(type)) {
      case DT_REAL:
      case DT_SHORTREAL:
      case DT_REALTIME:
         return "a real";
      case DT_STRING:
         return "a string";
      case DT_EVENT:
         return "an event";
      case DT_CHANDLE:
         return "a chandle";
      case DT_QUEUE:
      case DT_DYNARRAY:
      case DT_ASSOC:
         return "a dynamically sized array";
      default:
         return NULL;
      }
   default:
      return NULL;
   }
}

static void vlog_check_packed_members(vlog_node_t v)
{
   const int ndecls = vlog_decls(v);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(v, i);
      if (vlog_kind(d) != V_VAR_DECL)
         continue;

      const char *bad = vlog_unpacked_member_kind(d);
      if (bad != NULL) {
         diag_t *dg = diag_new(relaxed_rules() ? DIAG_WARN : DIAG_ERROR,
                               vlog_loc(d));
         diag_printf(dg, "member %pQ of a packed %s cannot be %s",
                     vlog_ident(d),
                     vlog_kind(v) == V_UNION_DECL ? "union" : "structure",
                     bad);
         diag_hint(dg, NULL, "the members of a packed structure or union "
                   "must be integral or packed");
         diag_emit(dg);
      }
   }
}

static void vlog_check_struct_default_expr(vlog_node_t e, vlog_node_t member)
{
   if (e == NULL)
      return;

   switch (vlog_kind(e)) {
   case V_REF:
      if (vlog_has_ref(e)) {
         vlog_node_t d = vlog_ref(e);
         switch (vlog_kind(d)) {
         case V_VAR_DECL:
         case V_NET_DECL:
         case V_PORT_DECL:
         case V_LOCAL_DECL:
            error_at(vlog_loc(e), "reference to non-constant %pQ is not "
                     "allowed in default value for member %pQ",
                     vlog_ident(d), vlog_ident(member));
            break;
         default:
            break;
         }
      }
      break;
   case V_HIER_REF:
      error_at(vlog_loc(e), "hierarchical reference is not allowed in default "
               "value for member %pQ", vlog_ident(member));
      break;
   case V_SYS_FCALL:
      {
         const char *name = istr(vlog_ident(e));
         if (strcmp(name, "$bits") == 0 || strcmp(name, "$typename") == 0
             || strcmp(name, "$left") == 0 || strcmp(name, "$right") == 0
             || strcmp(name, "$low") == 0 || strcmp(name, "$high") == 0
             || strcmp(name, "$size") == 0 || strcmp(name, "$increment") == 0
             || strcmp(name, "$dimensions") == 0
             || strcmp(name, "$unpacked_dimensions") == 0)
            return;
         for (int i = 0; i < vlog_params(e); i++)
            vlog_check_struct_default_expr(vlog_param(e, i), member);
      }
      break;
   case V_CAST:
      if (vlog_subkind(e) != V_CAST_TYPEREF && vlog_has_value(e))
         vlog_check_struct_default_expr(vlog_value(e), member);
      break;
   case V_BINARY:
      vlog_check_struct_default_expr(vlog_left(e), member);
      vlog_check_struct_default_expr(vlog_right(e), member);
      break;
   case V_UNARY:
      vlog_check_struct_default_expr(vlog_value(e), member);
      break;
   case V_COND_EXPR:
      vlog_check_struct_default_expr(vlog_value(e), member);
      vlog_check_struct_default_expr(vlog_left(e), member);
      vlog_check_struct_default_expr(vlog_right(e), member);
      break;
   case V_CONCAT:
   case V_USER_FCALL:
      if (vlog_kind(e) == V_CONCAT && vlog_has_value(e))
         vlog_check_struct_default_expr(vlog_value(e), member);
      for (int i = 0; i < vlog_params(e); i++)
         vlog_check_struct_default_expr(vlog_param(e, i), member);
      break;
   case V_PATTERN_EXPR:
      for (int i = 0; i < vlog_params(e); i++)
         vlog_check_struct_default_expr(vlog_param(e, i), member);
      break;
   case V_PATTERN_ITEM:
      if (vlog_has_right(e))
         vlog_check_struct_default_expr(vlog_right(e), member);
      break;
   case V_BIT_SELECT:
      vlog_check_struct_default_expr(vlog_value(e), member);
      for (int i = 0; i < vlog_params(e); i++)
         vlog_check_struct_default_expr(vlog_param(e, i), member);
      break;
   case V_PART_SELECT:
      vlog_check_struct_default_expr(vlog_value(e), member);
      vlog_check_struct_default_expr(vlog_left(e), member);
      vlog_check_struct_default_expr(vlog_right(e), member);
      break;
   case V_MEMBER_REF:
      vlog_check_struct_default_expr(vlog_value(e), member);
      break;
   default:
      break;
   }
}

static void vlog_check_struct_decl(vlog_node_t v)
{
   vlog_check_decls(v);

   if (!(vlog_flags(v) & VLOG_F_PACKED)) {
      const int ndecls = vlog_decls(v);
      for (int i = 0; i < ndecls; i++) {
         vlog_node_t d = vlog_decl(v, i);
         if (vlog_kind(d) == V_VAR_DECL && vlog_has_value(d))
            vlog_check_struct_default_expr(vlog_value(d), d);
      }
      return;
   }

   const int ndecls = vlog_decls(v);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(v, i);
      if (vlog_kind(d) == V_VAR_DECL && vlog_has_value(d))
         error_at(vlog_loc(d), "a member of a packed structure cannot have "
                  "a default value");
   }

   vlog_check_packed_members(v);
}

static bool vlog_type_size_known(vlog_node_t v, int depth)
{
   if (v == NULL || depth > 32)
      return false;

   switch (vlog_kind(v)) {
   case V_DATA_TYPE:
      {
         if (vlog_is_dynamic_type(v) || vlog_uses_typeparam(v)
             || !vlog_known_before_elab(v))
            return false;

         const int nranges = vlog_ranges(v);
         for (int i = 0; i < nranges; i++) {
            vlog_node_t r = vlog_range(v, i);
            int64_t l, ri;
            if (!vlog_bounds(r, &l, &ri))
               return false;
         }

         if (vlog_has_type(v))
            return vlog_type_size_known(vlog_type(v), depth + 1);

         return true;
      }
   case V_TYPE_DECL:
   case V_ENUM_DECL:
      return vlog_has_type(v) && vlog_type_size_known(vlog_type(v), depth + 1);
   case V_REF:
      return vlog_has_ref(v) && vlog_type_size_known(vlog_ref(v), depth + 1);
   case V_STRUCT_DECL:
   case V_UNION_DECL:
      if (!(vlog_flags(v) & VLOG_F_PACKED))
         return false;
      for (int i = 0; i < vlog_decls(v); i++) {
         vlog_node_t d = vlog_decl(v, i);
         if (vlog_kind(d) != V_VAR_DECL)
            continue;
         if (!vlog_has_type(d) || vlog_ranges(d) > 0
             || !vlog_type_size_known(vlog_type(d), depth + 1))
            return false;
      }
      return true;
   default:
      return false;
   }
}

static void vlog_check_union_decl(vlog_node_t v)
{
   vlog_check_decls(v);

   if ((vlog_flags(v) & VLOG_F_PACKED)
       && !(vlog_flags(v) & VLOG_F_UNPACKED_VIEW)) {
      const int ndecls = vlog_decls(v);
      for (int i = 0; i < ndecls; i++) {
         vlog_node_t d = vlog_decl(v, i);
         if (vlog_kind(d) == V_VAR_DECL && vlog_has_value(d))
            error_at(vlog_loc(d), "a member of a packed union cannot have "
                     "a default value");
      }

      vlog_check_packed_members(v);

      // IEEE 1800-2017 7.3.1: all members of a packed union (other than
      // tagged or 1800-2023 soft packed unions) must have the same bit width
      if (!(vlog_flags(v) & (VLOG_F_TAGGED | VLOG_F_SOFT))) {
         uint64_t expected_bits = 0;
         for (int i = 0; i < ndecls; i++) {
            vlog_node_t d = vlog_decl(v, i);
            if (vlog_kind(d) != V_VAR_DECL || !vlog_has_type(d)
                || vlog_ranges(d) > 0 || vlog_unpacked_member_kind(d) != NULL)
               continue;

            vlog_node_t dt = vlog_type(d);
            if (!vlog_type_size_known(dt, 0))
               continue;

            const uint64_t bits = vlog_size64(dt);
            if (bits == 0)
               continue;

            if (expected_bits == 0)
               expected_bits = bits;
            else if (bits != expected_bits)
               error_at(vlog_loc(d), "all members of a packed union must have "
                        "the same width; member %pQ has width %"PRIu64", "
                        "expected %"PRIu64, vlog_ident(d), bits, expected_bits);
         }
      }
   }
   else if (!(vlog_flags(v) & VLOG_F_TAGGED)) {
      const int ndecls = vlog_decls(v);
      for (int i = 0; i < ndecls; i++) {
         vlog_node_t d = vlog_decl(v, i);
         if (vlog_kind(d) == V_VAR_DECL && vlog_has_type(d)) {
            vlog_node_t dt = vlog_get_type(vlog_type(d));
            if (dt != NULL && vlog_kind(dt) == V_DATA_TYPE
                && vlog_subkind(dt) == DT_CHANDLE)
               error_at(vlog_loc(d), "chandle cannot be a member of an "
                        "untagged union");
            else if (vlog_type_has_virtual(vlog_type(d), 0))
               error_at(vlog_loc(d), "virtual interface cannot be a member of "
                        "an untagged union");
         }
      }
   }
}

typedef struct {
   vlog_node_t func;
   hset_t     *struct_keys;
} const_func_ctx_t;

static void collect_struct_keys_cb(vlog_node_t v, void *ctx)
{
   if (!vlog_has_type(v))
      return;

   vlog_node_t bt = vlog_get_type(vlog_type(v));
   if (bt == NULL || (vlog_kind(bt) != V_STRUCT_DECL
                      && vlog_kind(bt) != V_UNION_DECL))
      return;

   const int nparams = vlog_params(v);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t item = vlog_param(v, i);
      if (vlog_kind(item) == V_PATTERN_ITEM && vlog_subkind(item) == 0
          && vlog_has_left(item) && vlog_kind(vlog_left(item)) == V_REF)
         hset_insert(ctx, vlog_left(item));
   }
}

static void vlog_const_func_cb(vlog_node_t v, void *context)
{
   const_func_ctx_t *ctx = context;

   switch (vlog_kind(v)) {
   case V_REF:
      {
         if (!vlog_has_ref(v) || hset_contains(ctx->struct_keys, v))
            break;

         vlog_node_t decl = vlog_ref(v);
         switch (vlog_kind(decl)) {
         case V_PARAM_DECL:
         case V_LOCALPARAM:
         case V_GENVAR_DECL:
         case V_ENUM_NAME:
         case V_LOCAL_DECL:
         case V_FUNC_DECL:
         case V_TF_PORT_DECL:
         case V_TYPE_DECL:   // $bits(type) of a type that is not constant sized
            break;
         case V_VAR_DECL:
            // Variable local to this function: see vlog_lower_locals
            if (!(vlog_flags(decl) & VLOG_F_STATIC))
               vlog_clear_flags(ctx->func, VLOG_F_CONST);
            break;
         default:
            vlog_clear_flags(ctx->func, VLOG_F_CONST);
            break;
         }
      }
      break;
   case V_VAR_DECL:
   case V_LOCAL_DECL:
   case V_TF_PORT_DECL:
      if (vlog_has_type(v)) {
         vlog_node_t bt = vlog_get_type(vlog_type(v));
         if (bt != NULL && vlog_kind(bt) == V_CLASS_DECL)
            vlog_clear_flags(ctx->func, VLOG_F_CONST);
      }
      break;
   case V_USER_FCALL:
      // Callee const-ness is checked in vlog_resolve_const_funcs() after all
      // functions in the unit have been checked, so forward calls and mutually
      // recursive constant functions work regardless of declaration order.
      break;
   case V_SYS_FCALL:
      {
         ident_t id = vlog_ident(v);
         if (id == ident_new("$urandom") || id == ident_new("$urandom_range")
             || id == ident_new("$random") || id == ident_new("$time")
             || id == ident_new("$stime") || id == ident_new("$realtime")
             || id == ident_new("$fopen") || id == ident_new("$fgetc")
             || id == ident_new("$fgets") || id == ident_new("$fread")
             || id == ident_new("$ferror") || id == ident_new("$feof")
             || id == ident_new("$ftell") || id == ident_new("$fscanf")
             || id == ident_new("$countdrivers")
             || id == ident_new("$test$plusargs")
             || id == ident_new("$value$plusargs")
             || strncmp(istr(id), "$dist_", 6) == 0)
            vlog_clear_flags(ctx->func, VLOG_F_CONST);
      }
      break;
   case V_FORK:
   case V_FORK_CTRL:
   case V_CLASS_NEW:
   case V_THIS:
   case V_SUPER_CALL:
   case V_HIER_REF:
   case V_RANDCASE:
      vlog_clear_flags(ctx->func, VLOG_F_CONST);
      break;
   case V_SEQ_BLOCK:
      if (vlog_has_ident(v) && strncmp(istr(vlog_ident(v)), "$rs", 3) == 0)
         vlog_clear_flags(ctx->func, VLOG_F_CONST);
      break;
   default:
      break;
   }
}

typedef struct {
   vlog_node_t func;
   bool        changed;
} const_call_ctx_t;

static void vlog_const_call_cb(vlog_node_t v, void *context)
{
   const_call_ctx_t *ctx = context;

   // A call of a name which is not a function was reported
   if (!vlog_has_ref(v) || vlog_kind(vlog_ref(v)) != V_FUNC_DECL
       || !(vlog_flags(vlog_ref(v)) & VLOG_F_CONST)) {
      if (vlog_flags(ctx->func) & VLOG_F_CONST) {
         vlog_clear_flags(ctx->func, VLOG_F_CONST);
         ctx->changed = true;
      }
   }
}

static void vlog_resolve_const_funcs(void)
{
   bool changed;
   do {
      changed = false;
      for (unsigned i = 0; i < const_funcs.count; i++) {
         vlog_node_t fn = const_funcs.items[i];
         if (!(vlog_flags(fn) & VLOG_F_CONST))
            continue;

         const_call_ctx_t ctx = { .func = fn, .changed = false };
         vlog_visit_only(fn, vlog_const_call_cb, &ctx, V_USER_FCALL);
         changed |= ctx.changed;
      }
   } while (changed);

   ACLEAR(const_funcs);
}

static void vlog_let_call_cb(vlog_node_t v, void *context)
{
   if (vlog_has_ref(v))
      (void)vlog_check_callee(v);
}

typedef struct {
   vlog_node_t func;
   int         port_idx;
   bool        found;
} self_default_ctx_t;

static void vlog_check_self_default_cb(vlog_node_t v, void *ctx)
{
   self_default_ctx_t *s = ctx;
   if (s->found || vlog_kind(v) != V_USER_FCALL || !vlog_has_ref(v))
      return;
   if (vlog_ref(v) != s->func)
      return;
   if (s->port_idx < 0 || vlog_params(v) <= s->port_idx
       || vlog_kind(vlog_param(v, s->port_idx)) == V_EMPTY)
      s->found = true;
}

static void vlog_check_ret_cycle_cb(vlog_node_t v, void *ctx)
{
   self_default_ctx_t *s = ctx;
   if (s->found || vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return;
   vlog_node_t d = vlog_ref(v);
   if ((vlog_kind(d) == V_LOCALPARAM || vlog_kind(d) == V_PARAM_DECL)
       && vlog_has_value(d))
      vlog_visit_only(vlog_value(d), vlog_check_self_default_cb, s, V_USER_FCALL);
}

static void vlog_check_func_decl(vlog_node_t v)
{
   if (vlog_flags(v) & VLOG_F_LET) {
      // The body is checked where it is expanded but a name in it which
      // is called must be a function wherever that is
      vlog_visit_only(v, vlog_let_call_cb, NULL, V_USER_FCALL);
      return;
   }

   vlog_set_flags(v, VLOG_F_CONST);

   vlog_check_ref_ports(v);

   if (vlog_has_type(v)) {
      self_default_ctx_t rctx = { .func = v, .port_idx = -1, .found = false };
      vlog_visit_only(vlog_type(v), vlog_check_ret_cycle_cb, &rctx, V_REF);
      if (rctx.found)
         error_at(vlog_loc(v), "return type of function %pQ recursively "
                  "depends on calling %pQ", vlog_ident(v), vlog_ident(v));
   }

   const int nports = vlog_ports(v);
   for (int i = 0; i < nports; i++) {
      vlog_node_t p = vlog_port(v, i);
      vlog_check(p);
      if (vlog_kind(p) == V_TF_PORT_DECL && vlog_has_value(p)) {
         self_default_ctx_t dctx = { .func = v, .port_idx = i, .found = false };
         vlog_visit_only(vlog_value(p), vlog_check_self_default_cb, &dctx,
                         V_USER_FCALL);
         if (dctx.found)
            error_at(vlog_loc(vlog_value(p)), "default value of argument %pQ "
                     "recursively depends on its own definition",
                     vlog_ident(p));
      }
   }

   const bool was_in_function = in_function;
   const bool was_in_static = in_static_method;
   const bool was_in_interface = in_interface;
   const unsigned was_loop_depth = loop_depth;
   in_static_method = vlog_has_ref(v) && vlog_kind(vlog_ref(v)) == V_CLASS_DECL
      && (vlog_flags(v) & VLOG_F_STATIC);
   in_interface = false;
   loop_depth = 0;

   vlog_check_decls(v);

   in_function = true;
   vlog_check_stmts(v);
   in_function = was_in_function;
   in_static_method = was_in_static;
   in_interface = was_in_interface;
   loop_depth = was_loop_depth;

   const_func_ctx_t cfctx = {
      .func        = v,
      .struct_keys = hset_new(8),
   };
   vlog_visit_only(v, collect_struct_keys_cb, cfctx.struct_keys, V_PATTERN_EXPR);
   vlog_visit(v, vlog_const_func_cb, &cfctx);
   hset_free(cfctx.struct_keys);

   if (vlog_flags(v) & VLOG_F_CONST)
      APUSH(const_funcs, v);
}

static void vlog_check_ref_ports(vlog_node_t v)
{
   // A subroutine with ref arguments must be automatic (13.5.2)

   const int nports = vlog_ports(v);
   for (int i = 0; i < nports; i++) {
      vlog_node_t p = vlog_port(v, i);
      if (vlog_kind(p) == V_TF_PORT_DECL && vlog_subkind(p) == V_PORT_REF
          && (vlog_flags(p) & VLOG_F_IMPLICIT_STATIC))
         error_at(vlog_loc(p), "ref argument %pQ is not allowed in static "
                  "%s %pQ", vlog_ident(p),
                  vlog_kind(v) == V_TASK_DECL ? "task" : "function",
                  vlog_ident(v));
   }
}

static void vlog_check_task_decl(vlog_node_t v)
{
   vlog_check_ref_ports(v);

   const int nports = vlog_ports(v);
   for (int i = 0; i < nports; i++)
      vlog_check(vlog_port(v, i));

   const bool was_in_static = in_static_method;
   const bool was_in_interface = in_interface;
   const unsigned was_loop_depth = loop_depth;
   in_static_method = vlog_has_ref(v) && vlog_kind(vlog_ref(v)) == V_CLASS_DECL
      && (vlog_flags(v) & VLOG_F_STATIC);
   in_interface = false;
   loop_depth = 0;

   vlog_check_decls(v);
   vlog_check_stmts(v);
   in_static_method = was_in_static;
   in_interface = was_in_interface;
   loop_depth = was_loop_depth;
}

static unsigned vlog_udp_level_mask(int64_t ch)
{
   switch (ch) {
   case '0': return 1u << 0;
   case '1': return 1u << 1;
   case 'x':
   case 'X': return 1u << 2;
   case 'b':
   case 'B': return (1u << 0) | (1u << 1);
   case '?': return (1u << 0) | (1u << 1) | (1u << 2);
   default:  return 0;
   }
}

static unsigned vlog_udp_edge_mask(vlog_node_t sym)
{
   const unsigned lm = vlog_udp_level_mask(vlog_ival(vlog_left(sym)));
   const unsigned rm = vlog_udp_level_mask(vlog_ival(vlog_right(sym)));
   unsigned mask = 0;
   for (int a = 0; a < 3; a++) {
      if (!(lm & (1u << a)))
         continue;
      for (int b = 0; b < 3; b++) {
         if (a != b && (rm & (1u << b)))
            mask |= (1u << (a * 3 + b));
      }
   }
   return mask;
}

static char vlog_udp_out_char(vlog_node_t sym)
{
   int64_t c = vlog_ival(sym);
   return (c == 'X') ? 'x' : (char)c;
}

static void vlog_check_primitive(vlog_node_t udp)
{
   const int nports = vlog_ports(udp);
   for (int i = 0; i < nports; i++) {
      vlog_node_t p = vlog_port(udp, i);

      if (vlog_has_ref(p)) {
         vlog_node_t decl = vlog_ref(p);
         assert(vlog_kind(decl) == V_PORT_DECL);

         if (i == 0 && vlog_subkind(decl) != V_PORT_OUTPUT) {
            diag_t *d = diag_new(DIAG_ERROR, vlog_loc(p));
            diag_printf(d, "the first port of a primitive must be an output");
            diag_hint(d, vlog_loc(decl), "port declaration here");
            diag_emit(d);
         }
         else if (i > 0 && vlog_subkind(decl) != V_PORT_INPUT) {
            diag_t *d = diag_new(DIAG_ERROR, vlog_loc(p));
            diag_printf(d, "all ports of a primitive except the first must "
                        "be inputs");
            diag_hint(d, vlog_loc(decl), "port declaration here");
            diag_emit(d);
         }
      }
   }

   assert(vlog_stmts(udp) == 1);

   vlog_node_t table = vlog_stmt(udp, 0);
   assert(vlog_kind(table) == V_UDP_TABLE);

   const vlog_udp_kind_t kind = vlog_subkind(table);
   const int ninputs = nports - 1;
   const int expect = kind == V_UDP_SEQ ? nports + 1 : nports;

   const int nparams = vlog_params(table);
   bool ok_len = true;
   for (int i = 0; i < nparams; i++) {
      vlog_node_t row = vlog_param(table, i);
      assert(vlog_kind(row) == V_UDP_ENTRY);

      const int nsymbols = vlog_params(row);
      if (nsymbols != expect) {
         error_at(vlog_loc(row), "expected %d symbols in UDP table entry but "
                  "have %d", expect, nsymbols);
         ok_len = false;
         break;
      }

      // IEEE 1800-2017 29.3.6: a sequential UDP row with all 'x' inputs must
      // output 'x' (or '-' when current state is 'x')
      bool all_x = kind == V_UDP_SEQ && ninputs > 0;
      for (int c = 0; c < ninputs && all_x; c++) {
         vlog_node_t sym = vlog_param(row, c);
         if (vlog_kind(sym) != V_UDP_LEVEL
             || (vlog_ival(sym) != 'x' && vlog_ival(sym) != 'X'))
            all_x = false;
      }
      if (all_x) {
         const char outc = vlog_udp_out_char(vlog_param(row, expect - 1));
         bool valid = (outc == 'x');
         if (!valid && kind == V_UDP_SEQ && outc == '-') {
            vlog_node_t cur = vlog_param(row, ninputs);
            if (vlog_kind(cur) == V_UDP_LEVEL
                && (vlog_ival(cur) == 'x' || vlog_ival(cur) == 'X'))
               valid = true;
         }
         if (!valid)
            error_at(vlog_loc(row), "UDP table row with all 'x' inputs must "
                     "have 'x' output");
      }
   }

   if (!ok_len || kind != V_UDP_SEQ)
      return;

   // Check for overlapping rows with conflicting outputs (IEEE 1800 29.4)
   const int ncond = expect - 1;
   for (int i = 0; i < nparams; i++) {
      vlog_node_t ri = vlog_param(table, i);
      int edge_i = -1, nedge_i = 0;
      for (int c = 0; c < ninputs; c++) {
         if (vlog_kind(vlog_param(ri, c)) == V_UDP_EDGE) {
            edge_i = c;
            nedge_i++;
         }
      }
      if (nedge_i > 1)
         continue;
      const char out_i = vlog_udp_out_char(vlog_param(ri, expect - 1));

      for (int j = i + 1; j < nparams; j++) {
         vlog_node_t rj = vlog_param(table, j);
         const char out_j = vlog_udp_out_char(vlog_param(rj, expect - 1));
         if (out_i == out_j)
            continue;

         int edge_j = -1, nedge_j = 0;
         for (int c = 0; c < ninputs; c++) {
            if (vlog_kind(vlog_param(rj, c)) == V_UDP_EDGE) {
               edge_j = c;
               nedge_j++;
            }
         }
         if (nedge_j > 1 || edge_i != edge_j)
            continue;

         bool overlap = true;
         for (int c = 0; c < ncond && overlap; c++) {
            vlog_node_t si = vlog_param(ri, c);
            vlog_node_t sj = vlog_param(rj, c);
            if (c == edge_i) {
               if ((vlog_udp_edge_mask(si) & vlog_udp_edge_mask(sj)) == 0)
                  overlap = false;
            }
            else if (vlog_kind(si) != V_UDP_LEVEL
                     || vlog_kind(sj) != V_UDP_LEVEL)
               overlap = false;
            else if ((vlog_udp_level_mask(vlog_ival(si))
                      & vlog_udp_level_mask(vlog_ival(sj))) == 0)
               overlap = false;
         }

         if (overlap) {
            bool conflict = true;
            if (kind == V_UDP_SEQ && (out_i == '-' || out_j == '-')) {
               // '-' means retain current state; compatible if both rows
               // produce the same output for every overlapping state
               vlog_node_t ci = vlog_param(ri, ninputs);
               vlog_node_t cj = vlog_param(rj, ninputs);
               if (vlog_kind(ci) == V_UDP_LEVEL
                   && vlog_kind(cj) == V_UDP_LEVEL) {
                  const unsigned cm =
                     vlog_udp_level_mask(vlog_ival(ci))
                     & vlog_udp_level_mask(vlog_ival(cj));
                  static const char states[3] = { '0', '1', 'x' };
                  conflict = false;
                  for (int q = 0; q < 3; q++) {
                     if (!(cm & (1u << q)))
                        continue;
                     const char ei = (out_i == '-') ? states[q] : out_i;
                     const char ej = (out_j == '-') ? states[q] : out_j;
                     if (ei != ej) {
                        conflict = true;
                        break;
                     }
                  }
               }
            }
            if (conflict) {
               diag_t *d = diag_new(DIAG_ERROR, vlog_loc(rj));
               diag_printf(d, "UDP table row overlaps with an earlier row with "
                           "a different output");
               diag_hint(d, vlog_loc(ri), "earlier conflicting row here");
               diag_emit(d);
               break;
            }
         }
      }
   }
}

static void vlog_check_dimension(vlog_node_t v)
{
   if (vlog_subkind(v) == V_DIM_UNSIZED) {
      if ((vlog_flags(v) & VLOG_F_OPEN_PACKED) && !(vlog_flags(v) & VLOG_F_DPI))
         error_at(vlog_loc(v), "unsized packed dimension is only allowed in "
                  "a formal argument of a DPI import");
      return;
   }

   vlog_node_t left = vlog_left(v);
   vlog_check_expr(left);

   vlog_node_t right = vlog_right(v);
   vlog_check_expr(right);
}

static void vlog_check_localparam(vlog_node_t v)
{
   if (vlog_has_value(v)) {
      type_mask_t rmask = vlog_check_expr(vlog_value(v));
      if (vlog_has_type(v)) {
         vlog_node_t dt = vlog_get_type(vlog_type(v));
         if (dt != NULL && !(vlog_kind(dt) == V_DATA_TYPE
                             && vlog_subkind(dt) == DT_IMPLICIT))
            vlog_check_same_type(v, get_type_mask(v), vlog_value(v), rmask);
      }
      vlog_check_empty_pattern(v, vlog_value(v));
      vlog_check_param_pattern(v);
      vlog_check_param_unbounded(v);
      if (!(vlog_flags(v) & VLOG_F_SPECPARAM))
         vlog_visit(vlog_value(v), vlog_specparam_cb, NULL);
   }
   else
      error_at(vlog_loc(v), "local parameter declaration must have a "
               "default value");
}

static void vlog_check_defparam(vlog_node_t v)
{
   vlog_check_expr(vlog_value(v));
}

static void vlog_check_case(vlog_node_t v)
{
   vlog_node_t sel = vlog_value(v);
   vlog_check_expr(sel);

   const bool sel_typeref = vlog_kind(sel) == V_CAST
      && vlog_subkind(sel) == V_CAST_TYPEREF;

   bool seen_default = false;
   const int nstmts = vlog_stmts(v);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t item = vlog_stmt(v, i);
      assert(vlog_kind(item) == V_CASE_ITEM);

      const int nparams = vlog_params(item);
      if (nparams == 0 && !seen_default)
         seen_default = true;
      else if (nparams == 0)
         error_at(vlog_loc(item), "multiple default statements within a single "
                  "case statement");

      for (int j = 0; j < nparams; j++) {
         vlog_node_t p = vlog_param(item, j);
         const bool item_typeref = vlog_kind(p) == V_CAST
            && vlog_subkind(p) == V_CAST_TYPEREF;
         if (sel_typeref != item_typeref)
            error_at(vlog_loc(p), "type reference can only be compared with "
                     "another type reference");
      }

      vlog_check_stmts(item);
   }
}

static A(vlog_node_t) loop_genvars = AINIT;

static vlog_node_t vlog_loop_genvar(vlog_node_t v)
{
   // The genvar assigned by the initialisation of a loop generate scheme

   vlog_node_t init = vlog_left(v);
   if (vlog_kind(v) != V_FOR_GENERATE || vlog_stmts(init) == 0)
      return NULL;

   vlog_node_t s0 = vlog_stmt(init, 0);
   if (!vlog_has_target(s0))
      return NULL;

   vlog_node_t target = vlog_target(s0);
   if (vlog_kind(target) != V_REF || !vlog_has_ref(target)
       || vlog_kind(vlog_ref(target)) != V_GENVAR_DECL)
      return NULL;

   return vlog_ref(target);
}

static void vlog_check_for_loop(vlog_node_t v)
{
   vlog_node_t init = vlog_left(v);
   assert(vlog_kind(init) == V_FOR_INIT);
   vlog_check_decls(init);
   vlog_check_stmts(init);

   vlog_check_expr(vlog_value(v));

   vlog_node_t step = vlog_right(v);
   assert(vlog_kind(step) == V_FOR_STEP);
   vlog_check_stmts(step);

   // Two nested loop generate constructs cannot use the same genvar as
   // the inner one would see the localparam of the outer (27.4)
   vlog_node_t genvar = vlog_loop_genvar(v);
   for (int i = 0; genvar != NULL && i < loop_genvars.count; i++) {
      if (loop_genvars.items[i] == genvar) {
         error_at(vlog_loc(vlog_stmt(init, 0)), "genvar %pQ is already the "
                  "index of an enclosing loop generate construct",
                  vlog_ident(genvar));
         return;
      }
   }

   if (genvar != NULL)
      APUSH(loop_genvars, genvar);

   vlog_check_stmts(v);

   if (genvar != NULL)
      loop_genvars.count--;
}

static void vlog_check_repeat(vlog_node_t v)
{
   vlog_check_expr(vlog_value(v));

   loop_depth++;
   vlog_check_stmts(v);
   loop_depth--;
}

static void vlog_check_while(vlog_node_t v)
{
   vlog_check_expr(vlog_value(v));

   loop_depth++;
   vlog_check_stmts(v);
   loop_depth--;
}

static vlog_node_t vlog_simple_integral_type(vlog_node_t decl)
{
   // The type of a scalar or packed vector variable of a built-in type

   switch (vlog_kind(decl)) {
   case V_VAR_DECL:
   case V_LOCAL_DECL:
   case V_TF_PORT_DECL:
   case V_PORT_DECL:
      break;
   default:
      return NULL;
   }

   if (!vlog_has_type(decl))
      return NULL;

   const int nranges = vlog_ranges(decl);
   for (int i = 0; i < nranges; i++) {
      if (vlog_subkind(vlog_range(decl, i)) == V_DIM_UNPACKED)
         return NULL;
   }

   vlog_node_t type = vlog_type(decl);
   if (vlog_kind(type) != V_DATA_TYPE || vlog_has_type(type))
      return NULL;

   switch (vlog_subkind(type)) {
   case DT_LOGIC:
   case DT_INTEGER:
   case DT_BYTE:
   case DT_SHORTINT:
   case DT_INT:
   case DT_LONGINT:
   case DT_BIT:
   case DT_TIME:
      return type;
   default:
      return NULL;
   }
}

static const char *vlog_type_name(vlog_node_t type)
{
   static const char *names[] = {
      [DT_LOGIC] = "logic", [DT_INTEGER] = "integer", [DT_BYTE] = "byte",
      [DT_SHORTINT] = "shortint", [DT_INT] = "int", [DT_LONGINT] = "longint",
      [DT_BIT] = "bit", [DT_TIME] = "time",
   };

   return names[vlog_subkind(type)];
}

static void vlog_check_ref_arg(vlog_node_t port, vlog_node_t arg)
{
   // The actual for a ref argument is a variable of an equivalent type
   // (13.5.2)

   vlog_node_t decl = NULL;

   if ((vlog_flags(port) & VLOG_F_STATIC)
       && (vlog_nba_target_is_automatic(arg)
           || vlog_nba_target_is_dynamic_elem(arg))) {
      error_at(vlog_loc(arg), "cannot pass automatic variable or dynamic "
               "element to ref static argument %pQ", vlog_ident(port));
      return;
   }

   switch (vlog_kind(arg)) {
   case V_NUMBER:
      if (vlog_flags(port) & VLOG_F_CONST)
         return;
      // Fall-through
   case V_REAL:
   case V_STRING:
   case V_BINARY:
   case V_UNARY:
   case V_COND_EXPR:
   case V_CONCAT:
      error_at(vlog_loc(arg), "illegal ref argument for %pQ",
               vlog_ident(port));
      return;
   case V_REF:
      if (!vlog_has_ref(arg))
         return;
      decl = vlog_ref(arg);
      if (vlog_kind(decl) == V_NET_DECL) {
         error_at(vlog_loc(arg), "illegal ref argument for %pQ",
                  vlog_ident(port));
         return;
      }
      break;
   default:
      return;
   }

   vlog_node_t atype = vlog_simple_integral_type(decl);
   vlog_node_t ptype = vlog_simple_integral_type(port);
   if (atype == NULL || ptype == NULL) {
      vlog_node_t adt = vlog_get_type(decl);
      vlog_node_t pdt = vlog_get_type(port);
      if (adt != NULL && pdt != NULL && vlog_kind(adt) == V_DATA_TYPE
          && vlog_kind(pdt) == V_DATA_TYPE
          && vlog_subkind(adt) == vlog_subkind(pdt)
          && (vlog_subkind(adt) == DT_QUEUE
              || vlog_subkind(adt) == DT_DYNARRAY)
          && vlog_has_type(adt) && vlog_has_type(pdt)) {
         vlog_node_t ae = vlog_get_type(vlog_type(adt));
         vlog_node_t pe = vlog_get_type(vlog_type(pdt));
         if (ae != NULL && pe != NULL && vlog_kind(ae) == V_DATA_TYPE
             && vlog_kind(pe) == V_DATA_TYPE
             && (get_type_mask(ae) & TM_INTEGRAL)
             && (get_type_mask(pe) & TM_INTEGRAL)
             && (vlog_size(ae) != vlog_size(pe)
                 || vlog_is_signed(ae) != vlog_is_signed(pe)
                 || vlog_is_two_state(ae) != vlog_is_two_state(pe))) {
            diag_t *d = diag_new_relaxable(vlog_loc(arg));
            diag_printf(d, "element type of actual for ref argument %pQ is not "
                        "equivalent to %s", vlog_ident(port),
                        vlog_type_name(pe));
            diag_emit(d);
         }
      }
      return;
   }

   if (vlog_size(atype) * vlog_size(decl) != vlog_size(ptype) * vlog_size(port)
       || vlog_is_signed(atype) != vlog_is_signed(ptype)
       || vlog_is_two_state(atype) != vlog_is_two_state(ptype)) {
      diag_t *d = diag_new_relaxable(vlog_loc(arg));
      diag_printf(d, "type of actual for ref argument %pQ is not equivalent "
                  "to %s", vlog_ident(port), vlog_type_name(ptype));
      diag_emit(d);
   }
}

static void vlog_check_const_target(vlog_node_t arg)
{
   switch (vlog_kind(arg)) {
   case V_REF:
      if (vlog_has_ref(arg)) {
         vlog_node_t d = vlog_ref(arg);
         if ((vlog_kind(d) == V_VAR_DECL || vlog_kind(d) == V_LOCAL_DECL)
             && (vlog_flags(d) & VLOG_F_CONST))
            error_at(vlog_loc(arg), "cannot assign to const variable '%s'",
                     istr(vlog_ident(d)));
      }
      break;
   case V_BIT_SELECT:
   case V_PART_SELECT:
      vlog_check_const_target(vlog_value(arg));
      break;
   case V_MEMBER_REF:
      if (!vlog_is_handle_member(arg))
         vlog_check_const_target(vlog_value(arg));
      break;
   case V_CONCAT:
      {
         const int nparams = vlog_params(arg);
         for (int i = 0; i < nparams; i++)
            vlog_check_const_target(vlog_param(arg, i));
      }
      break;
   default:
      break;
   }
}

static void vlog_mark_port_var(vlog_node_t expr);

static void vlog_check_output_arg(vlog_node_t port, vlog_node_t arg)
{
   if (vlog_kind(port) != V_TF_PORT_DECL)
      return;

   const int dir = vlog_subkind(port);
   if (dir == V_PORT_REF) {
      vlog_check_ref_arg(port, arg);
      vlog_mark_port_var(arg);
      return;
   }

   if (dir != V_PORT_OUTPUT && dir != V_PORT_INOUT)
      return;

   switch (vlog_kind(arg)) {
   case V_NUMBER:
   case V_REAL:
   case V_STRING:
   case V_BINARY:
   case V_UNARY:
   case V_COND_EXPR:
      error_at(vlog_loc(arg), "illegal %s argument for %pQ",
               dir == V_PORT_OUTPUT ? "output" : "inout", vlog_ident(port));
      break;
   default:
      vlog_check_const_target(arg);
      break;
   }
}

static void vlog_open_actual(vlog_node_t arg, int *nfixed, int *ndyn,
                             vlog_node_t *elem, bool *known)
{
   // Dimensions and element type of an actual argument

   *nfixed = *ndyn = 0;
   *elem = NULL;
   *known = true;

   vlog_node_t base = arg;
   int nselects = 0;
   while (vlog_kind(base) == V_BIT_SELECT || vlog_kind(base) == V_PART_SELECT) {
      nselects += vlog_kind(base) == V_BIT_SELECT ? vlog_params(base) : 1;
      base = vlog_value(base);
   }

   switch (vlog_kind(base)) {
   case V_REF:
   case V_MEMBER_REF:
   case V_HIER_REF:
      if (!vlog_has_ref(base))
         break;
      else {
         vlog_node_t decl = vlog_ref(base);
         switch (vlog_kind(decl)) {
         case V_VAR_DECL:
         case V_NET_DECL:
         case V_PORT_DECL:
         case V_TF_PORT_DECL:
         case V_LOCAL_DECL:
            break;
         default:
            *known = false;
            return;
         }

         if (!vlog_has_type(decl)) {
            *known = false;
            return;
         }

         if (vlog_is_fixed_unpacked(decl))
            *nfixed = vlog_ranges(decl);

         vlog_node_t type = vlog_type(decl);
         while (vlog_kind(type) == V_DATA_TYPE && vlog_has_type(type)
                && (vlog_subkind(type) == DT_DYNARRAY
                    || vlog_subkind(type) == DT_QUEUE)) {
            (*ndyn)++;
            type = vlog_type(type);
         }

         if (nselects > 0 && *ndyn > 0) {
            *known = false;
            return;
         }

         if (nselects > 0)
            *nfixed = MAX(*nfixed - nselects, 0);

         *elem = vlog_get_type(type);
         return;
      }
   default:
      break;
   }

   *elem = vlog_get_type(base);
}

static void vlog_check_open_arg(vlog_node_t sub, vlog_node_t port,
                                vlog_node_t arg)
{
   // The actual argument for an open array formal of a DPI import must
   // have the same number of unpacked dimensions and equivalent elements
   // (35.5.6.1, 7.7)

   if (!(vlog_flags(sub) & VLOG_F_DPI) || vlog_kind(port) != V_TF_PORT_DECL
       || vlog_kind(arg) == V_EMPTY || vlog_kind(arg) == V_NAMED_ARG)
      return;

   vlog_node_t felem;
   const int fdims = vlog_open_dims(port, &felem);
   const bool open_packed = vlog_has_open_packed(felem);
   if (fdims == 0 && !open_packed)
      return;

   int nfixed, ndyn;
   vlog_node_t aelem;
   bool known;
   vlog_open_actual(arg, &nfixed, &ndyn, &aelem, &known);
   if (!known)
      return;

   if (fdims > 0 && ndyn > 0 && vlog_subkind(port) == V_PORT_OUTPUT) {
      diag_t *d = diag_new_relaxable(vlog_loc(arg));
      diag_printf(d, "dynamic array cannot be passed to unsized output "
                  "argument '%s' of DPI import '%s'",
                  istr(vlog_ident(port)), istr(vlog_ident(sub)));
      diag_emit(d);
      if (!relaxed_rules())
         return;
   }

   bool ok = nfixed + ndyn == fdims;
   if (ok && ndyn > 0 && nfixed > 0)
      ok = false;
   if (ok && aelem != NULL && !open_packed && fdims > 0) {
      vlog_node_t fe = vlog_get_type(felem);
      if (fe != NULL)
         ok = vlog_equivalent_elements(fe, aelem);
   }

   if (!ok)
      error_at(vlog_loc(arg), "actual argument is not compatible with open "
               "array argument '%s'", istr(vlog_ident(port)));
}

static void vlog_resolve_deferred_pattern(vlog_node_t expr, vlog_node_t dt,
                                          int array_depth)
{
   if (expr == NULL || dt == NULL)
      return;

   if (vlog_kind(expr) == V_COND_EXPR) {
      vlog_resolve_deferred_pattern(vlog_left(expr), dt, array_depth);
      vlog_resolve_deferred_pattern(vlog_right(expr), dt, array_depth);
      return;
   }

   if (vlog_kind(expr) != V_PATTERN_EXPR || vlog_has_type(expr))
      return;

   vlog_node_t bt = vlog_get_type(dt);
   if (bt == NULL)
      return;

   vlog_set_type(expr, bt);

   const bool is_struct = array_depth == 0
      && (vlog_kind(bt) == V_STRUCT_DECL || vlog_kind(bt) == V_UNION_DECL);

   const int nparams = vlog_params(expr);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t item = vlog_param(expr, i);
      if (vlog_kind(item) != V_PATTERN_ITEM)
         continue;

      vlog_node_t member = NULL;
      if (is_struct && vlog_subkind(item) == 0 && vlog_has_left(item)
          && vlog_kind(vlog_left(item)) == V_REF
          && !vlog_has_ref(vlog_left(item))) {
         vlog_node_t key = vlog_left(item);
         ident_t id = vlog_ident(key);
         const int ndecls = vlog_decls(bt);
         for (int j = 0; j < ndecls; j++) {
            vlog_node_t d = vlog_decl(bt, j);
            if (vlog_ident(d) == id) {
               vlog_set_ref(key, d);
               member = d;
               break;
            }
         }
         if (member == NULL) {
            diag_t *d = diag_new(DIAG_ERROR, vlog_loc(key));
            diag_printf(d, "struct or union has no field %pQ", id);
            diag_hint(d, vlog_loc(bt), "data type declared here");
            diag_emit(d);
         }
      }
      else if (is_struct && !vlog_has_left(item) && vlog_subkind(item) == 0
               && i < vlog_decls(bt))
         member = vlog_decl(bt, i);
      else if (is_struct && vlog_has_left(item) && vlog_subkind(item) == 0
               && vlog_kind(vlog_left(item)) != V_REF)
         error_at(vlog_loc(vlog_left(item)), "struct assignment pattern key "
                  "must be a member name");

      if (vlog_has_right(item)) {
         vlog_node_t right = vlog_right(item);
         if (vlog_kind(right) == V_PATTERN_EXPR && !vlog_has_type(right)) {
            vlog_node_t sub_dt = dt;
            int sub_depth = 0;
            if (array_depth > 1)
               sub_depth = array_depth - 1;
            else if (array_depth == 1)
               sub_dt = dt;
            else if (member != NULL) {
               sub_dt = vlog_type(member);
               sub_depth = vlog_unpacked_dims(member);
            }
            else if (vlog_kind(bt) == V_DATA_TYPE && vlog_has_type(bt))
               sub_dt = vlog_type(bt);
            vlog_resolve_deferred_pattern(right, sub_dt, sub_depth);
         }
      }
   }
}

static void vlog_check_arg_type(vlog_node_t port, vlog_node_t arg)
{
   if (vlog_kind(arg) == V_EMPTY || vlog_kind(arg) == V_NULL
       || vlog_kind(arg) == V_HIER_REF)
      return;
   else if (vlog_unpacked_dims(port) > 0 || vlog_unpacked_dims(arg) > 0)
      return;

   vlog_node_t pt = vlog_get_type(port);
   vlog_node_t at = vlog_get_type(arg);
   if (pt == NULL || at == NULL)
      return;

   const bool port_cls = vlog_kind(pt) == V_CLASS_DECL;
   const bool arg_cls = vlog_kind(at) == V_CLASS_DECL;
   if (port_cls && !arg_cls) {
      const type_mask_t amask = get_type_mask(at);
      if (amask != TM_ERROR && !(amask & TM_CLASS))
         error_at(vlog_loc(arg), "cannot pass %s to class argument %pQ",
                  type_mask_str(amask), vlog_ident(port));
   }
   else if (arg_cls && !port_cls) {
      const type_mask_t pmask = get_type_mask(pt);
      if (pmask != TM_ERROR && !(pmask & TM_CLASS))
         error_at(vlog_loc(arg), "cannot pass class %pQ to argument %pQ "
                  "of type '%s'", vlog_ident(at), vlog_ident(port),
                  type_mask_str(pmask));
   }
}

static void vlog_check_call_args(vlog_node_t v, vlog_node_t sub)
{
   const int nparams = vlog_params(v);
   const int nports = vlog_ports(sub);

   LOCAL_BIT_MASK optmask;
   mask_init(&optmask, nports);

   for (int i = 0; i < nports; i++) {
      if (vlog_has_value(vlog_port(sub, i)))
         mask_set(&optmask, i);
   }

   const int minargs = nports - mask_popcount(&optmask);

   int npositional = nparams;
   for (int i = 0; i < nparams; i++) {
      if (vlog_kind(vlog_param(v, i)) == V_NAMED_ARG) {
         npositional = i;
         break;
      }
   }

   if (npositional < nparams) {
      // Each argument by name must match a port that has no other value
      for (int i = npositional; i < nparams; i++) {
         vlog_node_t p = vlog_param(v, i);
         if (vlog_kind(p) != V_NAMED_ARG) {
            error_at(vlog_loc(p), "an argument by position cannot follow one "
                     "by name");
            return;
         }

         bool found = false;
         for (int j = npositional; j < nports; j++) {
            vlog_node_t port = vlog_port(sub, j);
            if (vlog_ident(port) != vlog_ident(p))
               continue;

            found = true;
            if (vlog_has_value(p)) {
               vlog_resolve_deferred_pattern(vlog_value(p), vlog_type(port),
                                             vlog_unpacked_dims(port));
               vlog_check_expr(vlog_value(p));
               vlog_check_output_arg(port, vlog_value(p));
               vlog_check_open_arg(sub, port, vlog_value(p));
               vlog_check_arg_type(port, vlog_value(p));
            }
         }

         if (!found) {
            if (vlog_has_value(p))
               vlog_check_expr(vlog_value(p));
            error_at(vlog_loc(p), "%pQ has no argument named %pQ that does "
                     "not already have a value", vlog_ident(sub),
                     vlog_ident(p));
            return;
         }
      }

      for (int i = 0; i < npositional && i < nports; i++) {
         vlog_node_t port = vlog_port(sub, i);
         vlog_resolve_deferred_pattern(vlog_param(v, i), vlog_type(port),
                                       vlog_unpacked_dims(port));
         vlog_check_expr(vlog_param(v, i));
         vlog_check_output_arg(port, vlog_param(v, i));
         vlog_check_open_arg(sub, port, vlog_param(v, i));
         vlog_check_arg_type(port, vlog_param(v, i));
      }

      for (int i = npositional; i < nports; i++) {
         vlog_node_t port = vlog_port(sub, i);
         bool found = vlog_has_value(port);
         for (int j = npositional; j < nparams; j++) {
            vlog_node_t p = vlog_param(v, j);
            found |= vlog_ident(p) == vlog_ident(port) && vlog_has_value(p);
         }

         if (!found) {
            diag_t *d = diag_new(DIAG_ERROR, vlog_loc(v));
            diag_printf(d, "missing %pQ argument %pQ without a default value",
                        vlog_ident(sub), vlog_ident(port));
            diag_hint(d, vlog_loc(port), "%pQ declared here",
                      vlog_ident(port));
            diag_emit(d);
         }
      }

      return;
   }

   if (nparams > nports || nparams < minargs) {
      diag_t *d = diag_new(DIAG_ERROR, vlog_loc(v));
      diag_printf(d, "expected ");
      if (minargs < nports && nparams < nports)
         diag_printf(d, "at least %d ", minargs);
      else if (minargs < nports && nparams > nports)
         diag_printf(d, "at most %d ", nports);
      else
         diag_printf(d, "%d ", nports);
      diag_printf(d, "argument%s for %pQ but have %d",
                  minargs != 1 ? "s" : "", vlog_ident(sub), nparams);
      diag_hint(d, vlog_loc(sub), "%pQ declared here", vlog_ident(sub));
      diag_emit(d);
      return;
   }

   for (int i = 0; i < nports; i++) {
      vlog_node_t port = vlog_port(sub, i);

      if (i < nparams) {
         vlog_node_t p = vlog_param(v, i);
         vlog_resolve_deferred_pattern(p, vlog_type(port),
                                       vlog_unpacked_dims(port));
         vlog_check_expr(p);
         vlog_check_output_arg(port, p);
         vlog_check_open_arg(sub, port, p);
         vlog_check_arg_type(port, p);

         if (vlog_kind(p) == V_EMPTY && !vlog_has_value(port)) {
            diag_t *d = diag_new(DIAG_ERROR, vlog_loc(v));
            diag_printf(d, "%pQ argument %pQ cannot be empty as it does "
                        "not have a default value", vlog_ident(sub),
                        vlog_ident(port));
            diag_hint(d, vlog_loc(port), "%pQ declared here",
                      vlog_ident(port));
            diag_emit(d);
         }
      }
      else if (!mask_test(&optmask, i)) {
         diag_t *d = diag_new(DIAG_ERROR, vlog_loc(v));
         diag_printf(d, "missing %pQ argument %pQ without a default value",
                     vlog_ident(sub), vlog_ident(port));
         diag_hint(d, vlog_loc(port), "%pQ declared here", vlog_ident(port));
         diag_emit(d);
      }
   }
}

static void vlog_check_discarded(vlog_node_t v, vlog_node_t func)
{
   // A function with a return value called as a statement is legal but
   // shall give a warning, which a cast to void avoids (13.4.1)

   if (vlog_kind(func) != V_FUNC_DECL || !vlog_has_type(func))
      return;

   diag_t *d = diag_new(DIAG_WARN, vlog_loc(v));
   diag_printf(d, "return value of function '%s' is discarded",
               istr(vlog_ident(func)));
   diag_hint(d, vlog_loc(v), "use void'(...) to discard the value without "
             "a warning");
   diag_emit(d);
}

typedef struct {
   bool blocked;
   int  depth;
} task_block_ctx_t;

static void vlog_task_blocks_cb(vlog_node_t v, void *ctx)
{
   task_block_ctx_t *tb = ctx;
   if (tb->blocked)
      return;

   switch (vlog_kind(v)) {
   case V_TIMING:
   case V_DELAY_CONTROL:
   case V_EVENT_CONTROL:
   case V_WAIT:
      tb->blocked = true;
      break;
   case V_BASSIGN:
      if (vlog_has_delay(v))
         tb->blocked = true;
      break;
   case V_SYS_FCALL:
      if (vlog_ident(v) == ident_new("$__wait_order"))
         tb->blocked = true;
      break;
   case V_USER_TCALL:
      if (tb->depth < 8 && vlog_has_ref(v)
          && vlog_kind(vlog_ref(v)) == V_TASK_DECL) {
         tb->depth++;
         vlog_visit(vlog_ref(v), vlog_task_blocks_cb, tb);
         tb->depth--;
      }
      break;
   default:
      break;
   }
}

static void vlog_check_user_tcall(vlog_node_t v)
{
   vlog_node_t func = vlog_ref(v);
   const vlog_kind_t fkind = vlog_kind(func);
   const bool is_let =
      fkind == V_FUNC_DECL && (vlog_flags(func) & VLOG_F_LET);
   if ((fkind != V_TASK_DECL && fkind != V_FUNC_DECL) || is_let) {
      diag_t *d = diag_new(DIAG_ERROR, vlog_loc(v));
      if (is_let)
         diag_printf(d, "let '%s' cannot be called as a statement",
                     istr(vlog_ident(func)));
      else
         diag_printf(d, "'%s' is not a task", istr(vlog_ident(func)));
      diag_hint(d, vlog_loc(func), "'%s' declared here",
                istr(vlog_ident(func)));
      diag_emit(d);
      return;
   }

   if (in_final && vlog_kind(func) == V_TASK_DECL) {
      diag_t *d = diag_new(relaxed_rules() ? DIAG_WARN : DIAG_ERROR,
                           vlog_loc(v));
      diag_printf(d, "task '%s' cannot be called from a final procedure as it "
                  "must not block", istr(vlog_ident(func)));
      diag_emit(d);
   }
   else if ((in_always_comb || in_always_ff)
            && vlog_kind(func) == V_TASK_DECL) {
      task_block_ctx_t tb = { .blocked = false, .depth = 0 };
      vlog_visit(func, vlog_task_blocks_cb, &tb);
      if (tb.blocked)
         error_at(vlog_loc(v), "task %pQ called from %s procedure cannot "
                  "contain blocking timing controls", vlog_ident(func),
                  in_always_ff ? "always_ff" : "always_comb");
   }
   else if (in_function && vlog_kind(func) == V_TASK_DECL)
      error_at(vlog_loc(v), "task '%s' cannot be called from a function as "
               "functions must not block", istr(vlog_ident(func)));

   if (in_static_method && vlog_has_ref(func)
       && vlog_kind(vlog_ref(func)) == V_CLASS_DECL
       && !(vlog_flags(func) & VLOG_F_STATIC)) {
      diag_t *d = diag_new(DIAG_ERROR, vlog_loc(v));
      diag_printf(d, "cannot call non-static method %pQ from a static method",
                  vlog_ident(func));
      diag_hint(d, vlog_loc(func), "declared here");
      diag_emit(d);
   }

   vlog_check_call_args(v, func);
   vlog_check_discarded(v, func);
}

static void vlog_check_arg_order(vlog_node_t v)
{
   bool seen_named = false;
   const int nparams = vlog_params(v);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(v, i);
      if (vlog_kind(p) == V_NAMED_ARG)
         seen_named = true;
      else if (seen_named) {
         error_at(vlog_loc(p), "an argument by position cannot follow one "
                  "by name");
         return;
      }
   }
}

static void vlog_check_super_call(vlog_node_t v)
{
   vlog_check_arg_order(v);
}

static void vlog_check_deassign(vlog_node_t v)
{
   error_at(vlog_loc(v), "procedural deassign statements are not supported "
            "as they are being considered for removal from the System Verilog "
            "standard");
}

static void vlog_check_return(vlog_node_t v)
{
   if (vlog_has_value(v))
      vlog_check_expr(vlog_value(v));

   if (!vlog_has_ref(v))
      return;   // Was earlier error

   vlog_node_t subr = vlog_ref(v);
   const vlog_kind_t kind = vlog_kind(subr);

   if (kind == V_FUNC_DECL && vlog_has_type(subr) && !vlog_has_value(v))
      error_at(vlog_loc(v), "return statement in a non-void function must "
               "have an expression");
   else if (kind == V_TASK_DECL && vlog_has_value(v))
      error_at(vlog_loc(v), "return statement in a task cannot have an "
               "expression");
   else if (kind == V_FUNC_DECL && vlog_has_value(v)
            && !vlog_has_type(subr))
      error_at(vlog_loc(v), "return statement in a void function cannot have "
               "an expression");
}

static unsigned vlog_systf_string_mask(ident_t id)
{
   if (id == ident_new("$fopen") || id == ident_new("$sscanf"))
      return (1u << 0) | (1u << 1);
   else if (id == ident_new("$fscanf"))
      return (1u << 1);
   else if (id == ident_new("$test$plusargs")
            || id == ident_new("$value$plusargs")
            || id == ident_new("$readmemb") || id == ident_new("$readmemh")
            || id == ident_new("$writememb") || id == ident_new("$writememh")
            || id == ident_new("$dumpfile") || id == ident_new("$system"))
      return (1u << 0);
   else
      return 0;
}

static void sva_clock_auto_cb(vlog_node_t v, void *ctx)
{
   if (vlog_kind(v) == V_REF && vlog_has_ref(v)) {
      vlog_node_t d = vlog_ref(v);
      if ((vlog_kind(d) == V_LOCAL_DECL
           || (vlog_kind(d) == V_TF_PORT_DECL && in_function))
          && !(vlog_flags(d) & (VLOG_F_STATIC | VLOG_F_IMPLICIT_STATIC
                                | VLOG_F_SVA_LOCAL)))
         error_at(vlog_loc(v), "clocking event cannot reference automatic "
                  "variable %pQ", vlog_ident(d));
   }
}

static type_mask_t vlog_check_systf_params(vlog_node_t v)
{
   const unsigned str_mask = vlog_systf_string_mask(vlog_ident(v));
   type_mask_t mask = TM_CONST;
   const int nparams = vlog_params(v);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(v, i);
      if (vlog_kind(p) == V_EVENT_CONTROL) {
         vlog_check(p);
         vlog_visit_only(p, sva_clock_auto_cb, NULL, V_REF);
      }
      else {
         const type_mask_t amask = vlog_check_expr(p);
         mask &= amask;
         if (i < 32 && (str_mask & (1u << i)) && amask != TM_ERROR
             && vlog_kind(p) != V_EMPTY
             && (vlog_unpacked_dims(p) > 0
                 || !(amask & (TM(DT_STRING) | TM_INTEGRAL))))
            error_at(vlog_loc(p), "argument %d of %pQ must be a string or "
                     "integral expression", i + 1, vlog_ident(v));
      }
   }
   return mask;
}

static bool vlog_check_assert_control(vlog_node_t v)
{
   ident_t id = vlog_ident(v);
   int min_args = 0, int_args = 0;
   if (id == ident_new("$assertcontrol")) {
      min_args = 1;
      int_args = 4;
   }
   else if (id == ident_new("$asserton") || id == ident_new("$assertoff")
            || id == ident_new("$assertkill")
            || id == ident_new("$assertpasson")
            || id == ident_new("$assertpassoff")
            || id == ident_new("$assertfailon")
            || id == ident_new("$assertfailoff")
            || id == ident_new("$assertnonvacuouson")
            || id == ident_new("$assertvacuousoff")) {
      min_args = 0;
      int_args = 1;
   }
   else
      return false;

   const int nparams = vlog_params(v);
   if (nparams < min_args)
      error_at(vlog_loc(v), "%pQ requires at least %d argument%s",
               id, min_args, min_args == 1 ? "" : "s");

   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(v, i);
      if (vlog_kind(p) == V_EMPTY) {
         if (id != ident_new("$assertcontrol") || i == 0 || i >= int_args)
            error_at(vlog_loc(p), "empty argument not allowed in %pQ", id);
         continue;
      }
      const type_mask_t amask = vlog_check_expr(p);
      if (i < int_args && amask != TM_ERROR
          && (vlog_unpacked_dims(p) > 0 || !(amask & TM_INTEGRAL)))
         error_at(vlog_loc(p), "argument %d of %pQ must be an integral "
                  "expression", i + 1, id);
      else if (i >= int_args && vlog_kind(p) == V_REF && vlog_has_ref(p)) {
         vlog_node_t target = vlog_ref(p);
         if (vlog_kind(target) == V_SVA_DECL
             || (vlog_kind(target) == V_FUNC_DECL
                 && (vlog_flags(target) & VLOG_F_LET)))
            error_at(vlog_loc(p), "assertion control target %pQ cannot be a "
                     "sequence, property, or let declaration", vlog_ident(p));
      }
   }

   return true;
}

static bool vlog_is_pla_task(ident_t id)
{
   const char *s = istr(id);
   if (strncmp(s, "$async$", 7) != 0 && strncmp(s, "$sync$", 6) != 0)
      return false;
   return strstr(s, "$array") != NULL || strstr(s, "$plane") != NULL;
}

static bool vlog_aggregate_has_real(vlog_node_t type, int depth);
static bool vlog_has_unpacked_union(vlog_node_t type, int depth);

static bool vlog_is_unformatted_bad_arg(vlog_node_t arg)
{
   if (vlog_unpacked_dims(arg) > 0)
      return true;
   vlog_node_t t = vlog_get_type(arg);
   if (t == NULL)
      return false;
   if (vlog_kind(t) == V_DATA_TYPE) {
      switch (vlog_subkind(t)) {
      case DT_DYNARRAY:
      case DT_QUEUE:
      case DT_ASSOC:
         return true;
      default:
         return false;
      }
   }
   if ((vlog_kind(t) == V_STRUCT_DECL || vlog_kind(t) == V_UNION_DECL)
       && !(vlog_flags(t) & VLOG_F_PACKED))
      return true;
   return false;
}

static bool vlog_is_byte_array(vlog_node_t arg)
{
   if (vlog_unpacked_dims(arg) != 1)
      return false;
   vlog_node_t t = vlog_get_type(arg);
   if (t != NULL && vlog_kind(t) == V_DATA_TYPE && vlog_subkind(t) == DT_BYTE)
      return true;
   return false;
}

static void vlog_check_fmt_string(vlog_node_t call, int fmt_idx, int *next_arg,
                                  bool strict_extra)
{
   vlog_node_t str = vlog_param(call, fmt_idx);
   if (vlog_kind(str) == V_REF && vlog_has_ref(str)) {
      vlog_node_t d = vlog_ref(str);
      if ((vlog_kind(d) == V_LOCALPARAM || vlog_kind(d) == V_PARAM_DECL)
          && vlog_has_value(d) && vlog_kind(vlog_value(d)) == V_STRING)
         str = vlog_value(d);
   }
   if (vlog_kind(str) != V_STRING)
      return;

   number_t n = vlog_number(str);
   if (!number_is_defined(n))
      return;

   const int len = number_width(n) / 8;
   char *text LOCAL = xmalloc(len + 1);
   for (int i = 0; i < len; i++)
      text[i] = number_byte(n, len - 1 - i);
   text[len] = '\0';

   const int nparams = vlog_params(call);
   int arg = *next_arg;

   for (const char *p = text; *p; p++) {
      if (*p != '%')
         continue;

      p++;
      bool has_prec = false;
      while (*p == '-' || *p == '+' || *p == '0'
             || (*p >= '0' && *p <= '9') || *p == '.') {
         if (*p == '.')
            has_prec = true;
         p++;
      }

      if (*p == '{') {
         while (*p != '}' && *p != '\0')
            p++;
         if (*p == '}')
            p++;
      }

      const char spec = *p;
      if (spec == '\0')
         break;

      switch (spec) {
      case '%':
      case 'm': case 'M':
      case 'l': case 'L':
         continue;
      case 'b': case 'B': case 'o': case 'O': case 'd': case 'D':
      case 'h': case 'H': case 'x': case 'X':
      case 'f': case 'F': case 'e': case 'E': case 'g': case 'G':
      case 'v': case 'V': case 't': case 'T': case 'c': case 'C':
      case 's': case 'S': case 'u': case 'U': case 'z': case 'Z':
      case 'p': case 'P':
         break;
      default:
         error_at(vlog_loc(str), "unknown format specifier '%%%c'", spec);
         continue;
      }

      if (has_prec && (spec == 'd' || spec == 'D' || spec == 'b' || spec == 'B'
                       || spec == 'o' || spec == 'O' || spec == 'h'
                       || spec == 'H' || spec == 'x' || spec == 'X'))
         error_at(vlog_loc(str), "precision is not allowed on '%%%c' format "
                  "specifier", spec);

      if (arg >= nparams) {
         if (strict_extra || nparams > fmt_idx + 1)
            error_at(vlog_loc(call), "missing argument for '%%%c' format "
                     "specifier", spec);
         continue;
      }

      vlog_node_t a = vlog_param(call, arg++);
      if (vlog_kind(a) == V_EMPTY) {
         error_at(vlog_loc(a), "empty argument not allowed for '%%%c' format "
                  "specifier", spec);
         continue;
      }

      vlog_node_t at = vlog_get_type(a);
      if (spec == 'u' || spec == 'U' || spec == 'z' || spec == 'Z') {
         if (at != NULL && ((vlog_kind(at) == V_DATA_TYPE
                             && vlog_subkind(at) == DT_STRING)
                            || vlog_aggregate_has_real(at, 0)
                            || vlog_has_unpacked_union(at, 0)))
            error_at(vlog_loc(a), "invalid argument type for '%%%c' format "
                     "specifier", spec);
      }
      else if (spec != 'p' && spec != 'P') {
         if (vlog_is_unformatted_bad_arg(a)
             && !((spec == 's' || spec == 'S') && vlog_is_byte_array(a)))
            error_at(vlog_loc(a), "invalid aggregate argument for '%%%c' "
                     "format specifier", spec);
      }
   }

   *next_arg = arg;
}

static int vlog_display_start_arg(ident_t id, bool *is_sformat_out,
                                  bool *is_fmt_only)
{
   *is_sformat_out = false;
   *is_fmt_only = false;

   if (vlog_is_sformatf(id)) {
      *is_fmt_only = true;
      return 0;
   }
   else if (id == ident_new("$sformat")) {
      *is_sformat_out = true;
      *is_fmt_only = true;
      return 1;
   }
   else if (id == ident_new("$swrite") || id == ident_new("$swriteb")
            || id == ident_new("$swriteh") || id == ident_new("$swriteo")) {
      *is_sformat_out = true;
      return 1;
   }
   else if (id == ident_new("$display") || id == ident_new("$displayb")
            || id == ident_new("$displayh") || id == ident_new("$displayo")
            || id == ident_new("$write") || id == ident_new("$writeb")
            || id == ident_new("$writeh") || id == ident_new("$writeo")
            || id == ident_new("$strobe") || id == ident_new("$strobeb")
            || id == ident_new("$strobeh") || id == ident_new("$strobeo")
            || id == ident_new("$monitor") || id == ident_new("$monitorb")
            || id == ident_new("$monitorh") || id == ident_new("$monitoro")
            || id == ident_new("$info") || id == ident_new("$warning")
            || id == ident_new("$error"))
      return 0;
   else if (id == ident_new("$fdisplay") || id == ident_new("$fdisplayb")
            || id == ident_new("$fdisplayh") || id == ident_new("$fdisplayo")
            || id == ident_new("$fwrite") || id == ident_new("$fwriteb")
            || id == ident_new("$fwriteh") || id == ident_new("$fwriteo")
            || id == ident_new("$fstrobe") || id == ident_new("$fstrobeb")
            || id == ident_new("$fstrobeh") || id == ident_new("$fstrobeo")
            || id == ident_new("$fmonitor") || id == ident_new("$fmonitorb")
            || id == ident_new("$fmonitorh") || id == ident_new("$fmonitoro")
            || id == ident_new("$fatal"))
      return 1;
   else
      return -1;
}

static void vlog_check_format_call(vlog_node_t v)
{
   bool is_sformat_out = false, is_fmt_only = false;
   const int start = vlog_display_start_arg(vlog_ident(v), &is_sformat_out,
                                            &is_fmt_only);
   if (start < 0)
      return;

   if (vlog_kind(v) == V_SYS_FCALL && (vlog_flags(v) & VLOG_F_EXTERN))
      is_fmt_only = false;

   const int nparams = vlog_params(v);
   if (is_sformat_out && nparams >= 1) {
      vlog_node_t out = vlog_param(v, 0);
      if (vlog_kind(out) != V_EMPTY) {
         type_mask_t om = vlog_check_expr(out);
         vlog_check_variable_lvalue(out, out);
         if (om != TM_ERROR
             && (vlog_unpacked_dims(out) > 0
                 || !(om & (TM(DT_STRING) | TM_INTEGRAL))))
            error_at(vlog_loc(out), "first argument of %pQ must be a string "
                     "or integral variable", vlog_ident(v));
      }
   }

   if (is_fmt_only) {
      if (start < nparams) {
         vlog_node_t fmt = vlog_param(v, start);
         if (vlog_kind(fmt) == V_EMPTY)
            error_at(vlog_loc(fmt), "empty format argument in %pQ",
                     vlog_ident(v));
         else {
            type_mask_t fm = vlog_check_expr(fmt);
            if (fm != TM_ERROR
                && (vlog_unpacked_dims(fmt) > 0
                    || !(fm & (TM(DT_STRING) | TM_INTEGRAL))))
               error_at(vlog_loc(fmt), "format argument of %pQ must be a "
                        "string or integral expression", vlog_ident(v));
         }
         int i = start;
         if (vlog_kind(fmt) == V_STRING
             || (vlog_kind(fmt) == V_REF && vlog_has_ref(fmt)
                 && (vlog_kind(vlog_ref(fmt)) == V_LOCALPARAM
                     || vlog_kind(vlog_ref(fmt)) == V_PARAM_DECL)
                 && vlog_has_value(vlog_ref(fmt))
                 && vlog_kind(vlog_value(vlog_ref(fmt))) == V_STRING)) {
            int next = start + 1;
            vlog_check_fmt_string(v, start, &next, true);
            i = next;
         }
         else
            return;
         while (i < nparams) {
            vlog_node_t p = vlog_param(v, i);
            if (vlog_kind(p) == V_EMPTY) {
               i++;
               continue;
            }
            if (vlog_kind(p) == V_STRING) {
               int next = i + 1;
               vlog_check_fmt_string(v, i, &next, false);
               i = next;
               continue;
            }
            if (vlog_is_unformatted_bad_arg(p))
               error_at(vlog_loc(p), "cannot format aggregate argument without "
                        "a format specification");
            i++;
         }
      }
      return;
   }

   for (int i = start; i < nparams; ) {
      vlog_node_t p = vlog_param(v, i);
      if (vlog_kind(p) == V_EMPTY) {
         i++;
         continue;
      }
      if (vlog_kind(p) == V_STRING) {
         int next = i + 1;
         vlog_check_fmt_string(v, i, &next, false);
         i = next;
         continue;
      }
      i++;
   }
}

static void vlog_check_scanf_call(vlog_node_t v)
{
   ident_t id = vlog_ident(v);
   if (id != ident_new("$sscanf") && id != ident_new("$fscanf"))
      return;

   const int nparams = vlog_params(v);
   for (int i = 0; i < nparams; i++) {
      if (vlog_kind(vlog_param(v, i)) == V_EMPTY)
         error_at(vlog_loc(vlog_param(v, i)), "empty argument not allowed in "
                  "%pQ", id);
   }

   if (nparams < 2)
      return;

   vlog_node_t fmt = vlog_param(v, 1);
   if (vlog_kind(fmt) != V_STRING)
      return;

   number_t n = vlog_number(fmt);
   if (!number_is_defined(n))
      return;

   const int len = number_width(n) / 8;
   char *text LOCAL = xmalloc(len + 1);
   for (int i = 0; i < len; i++)
      text[i] = number_byte(n, len - 1 - i);
   text[len] = '\0';

   int arg = 2;
   for (const char *p = text; *p; p++) {
      if (*p != '%')
         continue;

      p++;
      bool suppress = false;
      if (*p == '*') {
         suppress = true;
         p++;
      }
      while (*p >= '0' && *p <= '9')
         p++;
      if (*p == '.') {
         error_at(vlog_loc(fmt), "precision is not allowed in %pQ format "
                  "string", id);
         while (*p == '.' || (*p >= '0' && *p <= '9'))
            p++;
      }

      const char spec = *p;
      if (spec == '\0') {
         error_at(vlog_loc(fmt), "incomplete format specifier in %pQ", id);
         break;
      }

      switch (spec) {
      case '%':
         continue;
      case 'b': case 'B': case 'o': case 'O': case 'd': case 'D':
      case 'h': case 'H': case 'x': case 'X':
      case 'f': case 'F': case 'e': case 'E': case 'g': case 'G':
      case 'v': case 'V': case 't': case 'T': case 'c': case 'C':
      case 's': case 'S': case 'u': case 'U': case 'z': case 'Z':
      case 'm': case 'M':
         break;
      default:
         error_at(vlog_loc(fmt), "unknown format specifier '%%%c' in %pQ",
                  spec, id);
         continue;
      }

      if (suppress)
         continue;

      if (arg >= nparams) {
         error_at(vlog_loc(v), "missing argument for '%%%c' in %pQ", spec, id);
         continue;
      }

      vlog_node_t a = vlog_param(v, arg++);
      if (vlog_kind(a) == V_EMPTY)
         continue;

      type_mask_t am = vlog_check_expr(a);
      if (am == TM_ERROR)
         continue;

      if (vlog_is_unformatted_bad_arg(a)
          && !((spec == 's' || spec == 'S') && vlog_is_byte_array(a)))
         error_at(vlog_loc(a), "invalid target argument for '%%%c' in %pQ",
                  spec, id);
      else if ((spec == 's' || spec == 'S' || spec == 'u' || spec == 'U'
                || spec == 'z' || spec == 'Z')
               && (am & TM_REAL) && !(am & TM_INTEGRAL))
         error_at(vlog_loc(a), "real variable cannot be used with '%%%c' "
                  "in %pQ", spec, id);
      else if ((spec == 'f' || spec == 'F' || spec == 'e' || spec == 'E'
                || spec == 'g' || spec == 'G')
               && (am & TM(DT_STRING)) && !(am & (TM_REAL | TM_INTEGRAL)))
         error_at(vlog_loc(a), "string variable cannot be used with '%%%c' "
                  "in %pQ", spec, id);
   }

   if (arg < nparams)
      error_at(vlog_loc(vlog_param(v, arg)), "too many arguments for format "
               "string in %pQ", id);
}

static void vlog_check_sys_tcall(vlog_node_t v)
{
   ident_t id = vlog_ident(v);
   if (id == ident_new("$cast")) {
      (void)vlog_check_cast_call(v);
      return;
   }
   else if (vlog_check_assert_control(v))
      return;

   const int nparams = vlog_params(v);
   if (id == ident_new("$deposit")) {
      if (nparams != 2)
         error_at(vlog_loc(v), "$deposit requires 2 arguments but have %d",
                  nparams);
      else {
         type_mask_t m0 = vlog_check_expr(vlog_param(v, 0));
         type_mask_t m1 = vlog_check_expr(vlog_param(v, 1));
         vlog_node_t t0 = vlog_get_type(vlog_param(v, 0));
         vlog_node_t t1 = vlog_get_type(vlog_param(v, 1));
         const bool s0 = t0 != NULL && vlog_kind(t0) == V_DATA_TYPE
            && vlog_subkind(t0) == DT_STRING;
         const bool s1 = t1 != NULL && vlog_kind(t1) == V_DATA_TYPE
            && vlog_subkind(t1) == DT_STRING;
         if (m0 != TM_ERROR && m1 != TM_ERROR && s0 != s1)
            error_at(vlog_loc(vlog_param(v, 1)), "incompatible value type for "
                     "$deposit");
         return;
      }
   }
   else if (vlog_is_pla_task(id)) {
      if (nparams != 3)
         error_at(vlog_loc(v), "%pQ requires 3 arguments but have %d",
                  id, nparams);
      else {
         vlog_node_t mem = vlog_param(v, 0);
         vlog_node_t in = vlog_param(v, 1);
         vlog_node_t out = vlog_param(v, 2);
         type_mask_t mm = vlog_check_expr(mem);
         type_mask_t im = vlog_check_expr(in);
         type_mask_t om = vlog_check_expr(out);
         if (mm != TM_ERROR
             && (vlog_unpacked_dims(mem) != 1 || !(mm & TM_INTEGRAL)))
            error_at(vlog_loc(mem), "first argument of %pQ must be a 1-D "
                     "integral memory array", id);
         if (im != TM_ERROR
             && (vlog_unpacked_dims(in) > 0 || !(im & TM_INTEGRAL)))
            error_at(vlog_loc(in), "second argument of %pQ must be an integral "
                     "expression", id);
         if (om != TM_ERROR
             && (vlog_unpacked_dims(out) > 0 || !(om & TM_INTEGRAL)))
            error_at(vlog_loc(out), "third argument of %pQ must be an integral "
                     "variable", id);
         vlog_check_variable_lvalue(out, out);
         return;
      }
   }
   else if (id == ident_new("$sreadmemb") || id == ident_new("$sreadmemh")) {
      if (nparams >= 1) {
         vlog_node_t mem = vlog_param(v, 0);
         type_mask_t mm = vlog_check_expr(mem);
         if (mm != TM_ERROR && vlog_unpacked_dims(mem) == 0)
            error_at(vlog_loc(mem), "first argument of %pQ must be an unpacked "
                     "memory array", id);
      }
   }
   else if (id == ident_new("$sdf_annotate")) {
      if (nparams < 1 || vlog_kind(vlog_param(v, 0)) == V_EMPTY)
         error_at(vlog_loc(v), "$sdf_annotate requires a non-empty file name "
                  "argument");
      for (int i = 0; i < nparams; i++) {
         vlog_node_t p = vlog_param(v, i);
         if (vlog_kind(p) == V_EMPTY)
            continue;
         type_mask_t pm = vlog_check_expr(p);
         if (i == 1) {
            bool is_inst = false;
            if (vlog_kind(p) == V_MOD_REF)
               is_inst = true;
            else if (vlog_kind(p) == V_HIER_REF)
               is_inst = true;
            else if (vlog_kind(p) == V_STRING) {
               number_t n = vlog_number(p);
               is_inst = (number_width(n) == 0
                          || (number_width(n) == 8 && number_is_defined(n)
                              && number_byte(n, 0) == 0));
            }
            else if (vlog_kind(p) == V_REF && vlog_has_ref(p)) {
               vlog_kind_t dk = vlog_kind(vlog_ref(p));
               is_inst = (dk == V_MODULE || dk == V_MOD_INST
                          || dk == V_IFACE_PORT || dk == V_GEN_BLOCK);
            }
            if (!is_inst)
               error_at(vlog_loc(p), "second argument of $sdf_annotate must be "
                        "a module instance");
         }
         else if (pm != TM_ERROR
                  && (vlog_unpacked_dims(p) > 0
                      || !(pm & (TM(DT_STRING) | TM_INTEGRAL))))
            error_at(vlog_loc(p), "argument %d of $sdf_annotate must be a "
                     "string", i + 1);
      }
      return;
   }

   (void)vlog_check_systf_params(v);
   vlog_check_format_call(v);

   if (vlog_flags(v) & VLOG_F_CONST) {
      const int nparams = vlog_params(v);
      for (int i = 0; i < nparams; i++) {
         vlog_node_t p = vlog_param(v, i);
         bool has_var = false;
         vlog_visit_only(p, vlog_variable_ref_cb, &has_var, V_REF);
         if (has_var)
            error_at(vlog_loc(p), "argument to elaboration system task %pQ "
                     "must be a constant expression", id);
      }
   }
}

static void vlog_check_timing(vlog_node_t v)
{
   if (in_final)
      error_at(vlog_loc(v), "%s inside a final block is illegal as final "
               "procedures must not block",
               vlog_kind(vlog_value(v)) == V_DELAY_CONTROL
               ? "a delay control" : "an event control");
   else if (in_function)
      error_at(vlog_loc(v), "statements that pass time are not allowed in a "
               "function");
   else if (in_always_ff || in_always_comb)
      error_at(vlog_loc(v), "%s procedures cannot have blocking timing "
               "controls", in_always_ff ? "always_ff" : "always_comb");
   else if (in_checker_initial)
      error_at(vlog_loc(v), "timing control is not allowed in an initial "
               "procedure inside a checker");

   vlog_check(vlog_value(v));
   vlog_check_stmts(v);
}

static void vlog_check_sva_operand(vlog_node_t v)
{
   const bool saved = in_sva_expr;
   in_sva_expr = true;

   switch (vlog_kind(v)) {
   case V_SVA_OP:
   case V_EVENT_CONTROL:
      vlog_check(v);
      break;
   default:
      vlog_check_expr(v);
      break;
   }

   in_sva_expr = saved;
}

static bool sva_is_tracked_local(vlog_node_t d)
{
   switch (vlog_kind(d)) {
   case V_VAR_DECL:
   case V_TF_PORT_DECL:
      return !!(vlog_flags(d) & VLOG_F_SVA_LOCAL);
   default:
      return false;
   }
}

static void sva_abort_local_cb(vlog_node_t v, void *ctx)
{
   if (vlog_kind(v) == V_REF && vlog_has_ref(v)
       && sva_is_tracked_local(vlog_ref(v)))
      error_at(vlog_loc(v), "local variable '%s' cannot be used in %s",
               istr(vlog_ident(v)), (const char *)ctx);
}

#define SVA_MAX_LOCALS 64

typedef struct {
   uint64_t asg;     // Assigned on every path
   uint64_t both_and;  // Assigned in both operands of and
   uint64_t both_int;  // Assigned in both operands of intersect
} sva_flow_t;

static A(vlog_node_t) sva_locals = AINIT;

static int sva_local_index(vlog_node_t d)
{
   for (unsigned i = 0; i < sva_locals.count; i++) {
      if (sva_locals.items[i] == d)
         return i;
   }

   if (sva_locals.count == SVA_MAX_LOCALS)
      return -1;

   APUSH(sva_locals, d);
   return sva_locals.count - 1;
}

static A(vlog_node_t) sva_skip = AINIT;

static void sva_skip_args_cb(vlog_node_t v, void *ctx)
{
   vlog_node_t func = vlog_ref(v);
   if (vlog_kind(func) != V_FUNC_DECL)
      return;

   const int nparams = MIN(vlog_params(v), vlog_ports(func));
   for (int i = 0; i < nparams; i++) {
      switch (vlog_subkind(vlog_port(func, i))) {
      case V_PORT_OUTPUT:
      case V_PORT_INOUT:
      case V_PORT_REF:
         APUSH(sva_skip, vlog_param(v, i));
         break;
      default:
         break;
      }
   }
}

static void sva_flow_ref_cb(vlog_node_t v, void *ctx)
{
   sva_flow_t *st = ctx;

   if (vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return;

   vlog_node_t d = vlog_ref(v);
   if (!sva_is_tracked_local(d))
      return;

   for (unsigned i = 0; i < sva_skip.count; i++) {
      if (sva_skip.items[i] == v)
         return;
   }

   const int idx = sva_local_index(d);
   if (idx < 0)
      return;

   const uint64_t bit = UINT64_C(1) << idx;
   if (st->both_and & bit)
      error_at(vlog_loc(v), "local variable '%s' is assigned in both "
               "operands of and and cannot be referenced after it",
               istr(vlog_ident(v)));
   else if (st->both_int & bit)
      error_at(vlog_loc(v), "local variable '%s' is assigned in both "
               "operands of intersect and cannot be referenced after it",
               istr(vlog_ident(v)));
   else if (!(st->asg & bit))
      error_at(vlog_loc(v), "local variable '%s' may be unassigned here",
               istr(vlog_ident(v)));
}

static void sva_flow_mark_decls(vlog_node_t decl, sva_flow_t *st)
{
   const int nports = vlog_ports(decl);
   for (int i = 0; i < nports; i++) {
      vlog_node_t p = vlog_port(decl, i);
      if (sva_is_tracked_local(p)) {
         const int idx = sva_local_index(p);
         if (idx >= 0)
            st->asg |= UINT64_C(1) << idx;
      }
   }

   const int ndecls = vlog_decls(decl);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(decl, i);
      if (sva_is_tracked_local(d) && vlog_has_value(d)) {
         const int idx = sva_local_index(d);
         if (idx >= 0)
            st->asg |= UINT64_C(1) << idx;
      }
   }
}

static void sva_visit_expr(vlog_node_t v, sva_flow_t *st)
{
   sva_skip.count = 0;
   vlog_visit_only(v, sva_skip_args_cb, NULL, V_USER_FCALL);
   vlog_visit(v, sva_flow_ref_cb, st);
}

static sva_flow_t sva_flow(vlog_node_t v, sva_flow_t st);

static sva_flow_t sva_flow_join(sva_flow_t in, sva_flow_t a, sva_flow_t b,
                                bool both)
{
   // Combine two operands which each started from the state "in"

   sva_flow_t out = in;
   out.both_and |= a.both_and | b.both_and;
   out.both_int |= a.both_int | b.both_int;

   if (both) {
      out.asg = a.asg & b.asg;
      return out;
   }

   out.asg = a.asg | b.asg;
   return out;
}

static sva_flow_t sva_flow(vlog_node_t v, sva_flow_t st)
{
   switch (vlog_kind(v)) {
   case V_SVA_OP:
      break;
   case V_EVENT_CONTROL:
      return st;
   default:
      sva_visit_expr(v, &st);
      return st;
   }

   const int nparams = vlog_params(v);

   switch (vlog_subkind(v)) {
   case V_SVA_OR:
   case V_SVA_IF:
      {
         if (vlog_has_value(v))
            sva_visit_expr(vlog_value(v), &st);

         if (nparams < 2)
            break;

         const sva_flow_t a = sva_flow(vlog_param(v, 0), st);
         const sva_flow_t b = sva_flow(vlog_param(v, 1), st);
         return sva_flow_join(st, a, b, true);
      }
   case V_SVA_AND:
   case V_SVA_INTERSECT:
   case V_SVA_WITHIN:
      {
         if (nparams < 2)
            break;

         const sva_flow_t a = sva_flow(vlog_param(v, 0), st);
         const sva_flow_t b = sva_flow(vlog_param(v, 1), st);
         sva_flow_t out = sva_flow_join(st, a, b, false);

         const uint64_t both =
            (a.asg & ~st.asg) & (b.asg & ~st.asg);
         out.asg &= ~both;
         if (vlog_subkind(v) == V_SVA_AND)
            out.both_and |= both;
         else
            out.both_int |= both;
         return out;
      }
   case V_SVA_REPEAT:
   case V_SVA_GOTO:
   case V_SVA_NONCONS:
      {
         const sva_flow_t body = sva_flow(vlog_param(v, 0), st);
         if (vlog_has_left(v) && vlog_kind(vlog_left(v)) == V_NUMBER
             && number_is_defined(vlog_number(vlog_left(v)))
             && number_integer(vlog_number(vlog_left(v))) == 0)
            return sva_flow_join(st, st, body, true);
         return body;
      }
   case V_SVA_MATCH:
      {
         st = sva_flow(vlog_param(v, 0), st);
         for (int i = 1; i < nparams; i++) {
            vlog_node_t item = vlog_param(v, i);
            if (vlog_kind(item) == V_BASSIGN) {
               vlog_node_t target = vlog_target(item);
               sva_visit_expr(vlog_value(item), &st);
               if (vlog_kind(target) == V_REF && vlog_has_ref(target)
                   && sva_is_tracked_local(vlog_ref(target))) {
                  const int idx = sva_local_index(vlog_ref(target));
                  if (idx >= 0)
                     st.asg |= UINT64_C(1) << idx;
               }
               else
                  sva_visit_expr(target, &st);
            }
            else
               sva_visit_expr(item, &st);
         }
         return st;
      }
   default:
      break;
   }

   switch (vlog_subkind(v)) {
   case V_SVA_ACCEPT_ON:
   case V_SVA_REJECT_ON:
   case V_SVA_SYNC_ACCEPT_ON:
   case V_SVA_SYNC_REJECT_ON:
   case V_SVA_DISABLE:
   case V_SVA_CLOCKED:
      break;
   default:
      if (vlog_has_value(v) && vlog_kind(vlog_value(v)) != V_EVENT_CONTROL)
         sva_visit_expr(vlog_value(v), &st);
      break;
   }

   for (int i = 0; i < nparams; i++)
      st = sva_flow(vlog_param(v, i), st);

   return st;
}

static void vlog_check_sva_flow(vlog_node_t decl)
{
   sva_locals.count = 0;

   sva_flow_t st = {};
   sva_flow_mark_decls(decl, &st);
   (void)sva_flow(vlog_value(decl), st);

   sva_locals.count = 0;
}

static bool sva_can_match_empty(vlog_node_t v);
static int sva_op_depth = 0;

static void vlog_check_sva_bound_formal(vlog_node_t bound)
{
   if (bound == NULL || vlog_kind(bound) != V_REF || !vlog_has_ref(bound))
      return;
   vlog_node_t d = vlog_ref(bound);
   if (vlog_kind(d) != V_TF_PORT_DECL || !vlog_has_type(d))
      return;
   vlog_node_t dt = vlog_get_type(vlog_type(d));
   if (dt == NULL || vlog_kind(dt) != V_DATA_TYPE)
      return;
   switch (vlog_subkind(dt)) {
   case DT_IMPLICIT:
   case DT_SHORTINT:
   case DT_INT:
   case DT_LONGINT:
      break;
   default:
      error_at(vlog_loc(bound), "typed formal argument %pQ used in a cycle "
               "delay or sequence repetition must be shortint, int, or longint",
               vlog_ident(d));
      break;
   }
}

static void vlog_check_sva_match_call(vlog_node_t stmt)
{
   vlog_node_t call = stmt;
   if (vlog_kind(call) == V_VOID_CALL && vlog_has_value(call))
      call = vlog_value(call);
   if ((vlog_kind(call) != V_USER_FCALL && vlog_kind(call) != V_USER_TCALL)
       || !vlog_has_ref(call))
      return;

   vlog_node_t fn = vlog_ref(call);
   if (vlog_kind(fn) != V_FUNC_DECL && vlog_kind(fn) != V_TASK_DECL)
      return;

   const int nparams = MIN(vlog_params(call), vlog_ports(fn));
   for (int i = 0; i < nparams; i++) {
      vlog_node_t port = vlog_port(fn, i);
      const unsigned pk = vlog_subkind(port);
      if (pk != V_PORT_REF && pk != V_PORT_OUTPUT && pk != V_PORT_INOUT)
         continue;
      if (pk == V_PORT_REF && (vlog_flags(port) & VLOG_F_CONST))
         continue;
      vlog_node_t actual = vlog_param(call, i);
      if (vlog_kind(actual) == V_REF && vlog_has_ref(actual)
          && sva_is_tracked_local(vlog_ref(actual)))
         error_at(vlog_loc(actual), "sequence local variable %pQ cannot be "
                  "passed to a %s argument in a sequence match item",
                  vlog_ident(actual),
                  pk == V_PORT_REF ? "ref"
                  : (pk == V_PORT_OUTPUT ? "output" : "inout"));
   }
}

static void vlog_check_sva_op(vlog_node_t v)
{
   const vlog_sva_op_t op = vlog_subkind(v);
   switch (op) {
   case V_SVA_DISABLE:
      if (sva_op_depth > 0)
         error_at(vlog_loc(v), "disable iff is only allowed at the top level "
                  "of a property");
      if (vlog_has_value(v))
         vlog_visit(vlog_value(v), sva_abort_local_cb,
                    (void *)"a disable iff condition");
      break;
   case V_SVA_CLOCKED:
      if (vlog_has_value(v) && vlog_kind(vlog_value(v)) == V_EVENT_CONTROL)
         vlog_visit_only(vlog_value(v), sva_clock_auto_cb, NULL, V_REF);
      break;
   case V_SVA_STRONG:
   case V_SVA_WEAK:
      if (vlog_params(v) > 0 && sva_can_match_empty(vlog_param(v, 0)))
         error_at(vlog_loc(v), "sequence in %s() must not admit an empty match",
                  op == V_SVA_STRONG ? "strong" : "weak");
      break;
   case V_SVA_DELAY:
   case V_SVA_REPEAT:
   case V_SVA_GOTO:
   case V_SVA_NONCONS:
      if (vlog_has_left(v)) {
         vlog_node_t lo_n = vlog_left(v);
         if (vlog_kind(lo_n) == V_DOLLAR)
            error_at(vlog_loc(lo_n), "lower bound of a sequence range cannot "
                     "be '$'");
         vlog_check_sva_bound_formal(lo_n);
         int64_t lo, hi;
         if (vlog_stable_const(lo_n, &lo)) {
            if (lo < 0)
               error_at(vlog_loc(lo_n), "lower bound of a sequence range "
                        "cannot be negative");
            else if (vlog_has_right(v) && vlog_right(v) != lo_n
                     && vlog_kind(vlog_right(v)) != V_DOLLAR
                     && vlog_stable_const(vlog_right(v), &hi) && lo > hi)
               error_at(vlog_loc(lo_n), "sequence range lower bound %"PRIi64
                        " is greater than upper bound %"PRIi64, lo, hi);
         }
      }
      if (vlog_has_right(v) && vlog_right(v) != vlog_left(v))
         vlog_check_sva_bound_formal(vlog_right(v));
      break;
   default:
      break;
   }

   if (vlog_has_value(v))
      vlog_check_sva_operand(vlog_value(v));

   if (vlog_has_left(v))
      vlog_check_expr(vlog_left(v));

   if (vlog_has_right(v) && vlog_right(v) != vlog_left(v))
      vlog_check_expr(vlog_right(v));

   const int saved_depth = sva_op_depth;
   if (op != V_SVA_CLOCKED)
      sva_op_depth++;

   const int nparams = vlog_params(v);
   for (int i = 0; i < nparams; i++) {
      if (i > 0 && op == V_SVA_MATCH) {
         const bool saved = in_sva_expr;
         in_sva_expr = false;
         vlog_check(vlog_param(v, i));
         vlog_check_sva_match_call(vlog_param(v, i));
         in_sva_expr = saved;
      }
      else
         vlog_check_sva_operand(vlog_param(v, i));
   }

   sva_op_depth = saved_depth;
}

static void vlog_check_sva_decl(vlog_node_t v)
{
   const int nports = vlog_ports(v);
   for (int i = 0; i < nports; i++)
      vlog_check(vlog_port(v, i));

   if (vlog_has_value(v)) {
      vlog_check_sva_operand(vlog_value(v));
      vlog_check_sva_flow(v);
   }
}

static bool sva_const_bound(vlog_node_t v, int64_t *val)
{
   if (v == NULL || vlog_kind(v) != V_NUMBER)
      return false;
   if (!number_is_defined(vlog_number(v)))
      return false;
   *val = number_integer(vlog_number(v));
   return true;
}

static bool sva_can_match_empty(vlog_node_t v)
{
   if (v == NULL || vlog_kind(v) != V_SVA_OP)
      return false;

   const int np = vlog_params(v);
   switch (vlog_subkind(v)) {
   case V_SVA_CLOCKED:
   case V_SVA_MATCH:
   case V_SVA_FIRST_MATCH:
      return np > 0 && sva_can_match_empty(vlog_param(v, 0));
   case V_SVA_REPEAT:
      {
         int64_t lo = -1;
         return vlog_has_left(v) && sva_const_bound(vlog_left(v), &lo)
            && lo == 0;
      }
   case V_SVA_DELAY:
      {
         int64_t lo = -1;
         if (!vlog_has_left(v) || !sva_const_bound(vlog_left(v), &lo) || lo != 0)
            return false;
         if (np == 2)
            return sva_can_match_empty(vlog_param(v, 0))
               && sva_can_match_empty(vlog_param(v, 1));
         return np == 1 && sva_can_match_empty(vlog_param(v, 0));
      }
   case V_SVA_OR:
      return np == 2 && (sva_can_match_empty(vlog_param(v, 0))
                         || sva_can_match_empty(vlog_param(v, 1)));
   case V_SVA_AND:
   case V_SVA_INTERSECT:
      return np == 2 && sva_can_match_empty(vlog_param(v, 0))
         && sva_can_match_empty(vlog_param(v, 1));
   case V_SVA_THROUGHOUT:
      return np == 2 && sva_can_match_empty(vlog_param(v, 1));
   case V_SVA_WITHIN:
      return np == 2 && sva_can_match_empty(vlog_param(v, 1));
   default:
      return false;
   }
}

static vlog_node_t sva_first_clock(vlog_node_t v, vlog_node_t cur_clk)
{
   if (v == NULL || vlog_kind(v) != V_SVA_OP)
      return cur_clk;
   if (vlog_subkind(v) == V_SVA_CLOCKED && vlog_has_value(v))
      return vlog_value(v);
   if (vlog_params(v) > 0)
      return sva_first_clock(vlog_param(v, 0), cur_clk);
   return cur_clk;
}

static void vlog_check_multiclock(vlog_node_t v, vlog_node_t cur_clk,
                                  bool in_prop, vlog_node_t *end_clk)
{
   if (end_clk != NULL)
      *end_clk = cur_clk;
   if (v == NULL || vlog_kind(v) != V_SVA_OP)
      return;

   const vlog_sva_op_t op = vlog_subkind(v);
   const int np = vlog_params(v);

   if (op == V_SVA_CLOCKED) {
      vlog_node_t c = vlog_has_value(v) ? vlog_value(v) : cur_clk;
      if (np > 0)
         vlog_check_multiclock(vlog_param(v, 0), c, in_prop, end_clk);
      return;
   }

   if (op == V_SVA_DISABLE) {
      if (np > 0)
         vlog_check_multiclock(vlog_param(v, 0), cur_clk, in_prop, end_clk);
      return;
   }

   if (op == V_SVA_DELAY) {
      if (np == 1) {
         vlog_check_multiclock(vlog_param(v, 0), cur_clk, false, end_clk);
         return;
      }
      vlog_node_t lhs = vlog_param(v, 0), rhs = vlog_param(v, 1);
      vlog_node_t lhs_end = cur_clk, rhs_end = cur_clk;
      vlog_check_multiclock(lhs, cur_clk, false, &lhs_end);
      vlog_node_t rhs_start = sva_first_clock(rhs, lhs_end);
      vlog_check_multiclock(rhs, lhs_end, false, &rhs_end);

      if (lhs_end != NULL && rhs_start != NULL
          && !vlog_sva_clock_eq(lhs_end, rhs_start)) {
         int64_t lo = -1, hi = -1;
         const bool ok_dly = vlog_has_left(v) && vlog_has_right(v)
            && sva_const_bound(vlog_left(v), &lo)
            && sva_const_bound(vlog_right(v), &hi)
            && ((lo == 0 && hi == 0) || (lo == 1 && hi == 1));
         if (!ok_dly)
            error_at(vlog_loc(v), "multi-clock sequence concatenation requires "
                     "##0 or ##1 (IEEE 1800-2017 16.13.1)");
         else if (sva_can_match_empty(lhs) || sva_can_match_empty(rhs))
            error_at(vlog_loc(v), "sequence concatenated across different "
                     "clocks cannot match the empty word "
                     "(IEEE 1800-2017 16.13.1)");
      }
      if (end_clk != NULL)
         *end_clk = rhs_end;
      return;
   }

   switch (op) {
   case V_SVA_IMPL_OVER:
   case V_SVA_IMPL_NON:
   case V_SVA_FOLLOW_OVER:
   case V_SVA_FOLLOW_NON:
      if (np == 2) {
         vlog_node_t ant_end = cur_clk;
         vlog_check_multiclock(vlog_param(v, 0), cur_clk, false, &ant_end);
         vlog_check_multiclock(vlog_param(v, 1), ant_end, true, end_clk);
      }
      return;
   case V_SVA_STRONG:
   case V_SVA_WEAK:
      if (np > 0)
         vlog_check_multiclock(vlog_param(v, 0), cur_clk, false, end_clk);
      return;
   case V_SVA_NOT:
   case V_SVA_NEXTTIME:
   case V_SVA_S_NEXTTIME:
   case V_SVA_ALWAYS:
   case V_SVA_S_ALWAYS:
   case V_SVA_EVENTUALLY:
   case V_SVA_S_EVENTUALLY:
   case V_SVA_ACCEPT_ON:
   case V_SVA_REJECT_ON:
   case V_SVA_SYNC_ACCEPT_ON:
   case V_SVA_SYNC_REJECT_ON:
      if (np > 0)
         vlog_check_multiclock(vlog_param(v, 0), cur_clk, true, end_clk);
      return;
   case V_SVA_IF:
   case V_SVA_IMPLIES:
   case V_SVA_IFF:
   case V_SVA_UNTIL:
   case V_SVA_S_UNTIL:
   case V_SVA_UNTIL_WITH:
   case V_SVA_S_UNTIL_WITH:
      for (int i = 0; i < np; i++)
         vlog_check_multiclock(vlog_param(v, i), cur_clk, true, NULL);
      return;
   case V_SVA_AND:
   case V_SVA_OR:
      if (np == 2) {
         vlog_node_t e0 = cur_clk, e1 = cur_clk;
         vlog_check_multiclock(vlog_param(v, 0), cur_clk, in_prop, &e0);
         vlog_check_multiclock(vlog_param(v, 1), cur_clk, in_prop, &e1);
         if (!in_prop) {
            vlog_node_t c0 = sva_first_clock(vlog_param(v, 0), cur_clk);
            vlog_node_t c1 = sva_first_clock(vlog_param(v, 1), cur_clk);
            if ((c0 && c1 && !vlog_sva_clock_eq(c0, c1))
                || (e0 && e1 && !vlog_sva_clock_eq(e0, e1)))
               error_at(vlog_loc(v), "differently clocked sequences cannot be "
                        "combined with this sequence operator "
                        "(IEEE 1800-2017 16.13.1)");
         }
         if (end_clk != NULL)
            *end_clk = e0;
      }
      return;
   case V_SVA_INTERSECT:
   case V_SVA_WITHIN:
   case V_SVA_THROUGHOUT:
      if (np == 2) {
         vlog_node_t e0 = cur_clk, e1 = cur_clk;
         vlog_check_multiclock(vlog_param(v, 0), cur_clk, false, &e0);
         vlog_check_multiclock(vlog_param(v, 1), cur_clk, false, &e1);
         vlog_node_t c0 = sva_first_clock(vlog_param(v, 0), cur_clk);
         vlog_node_t c1 = sva_first_clock(vlog_param(v, 1), cur_clk);
         if ((c0 && c1 && !vlog_sva_clock_eq(c0, c1))
             || (e0 && e1 && !vlog_sva_clock_eq(e0, e1)))
            error_at(vlog_loc(v), "differently clocked sequences cannot be "
                     "combined with this sequence operator "
                     "(IEEE 1800-2017 16.13.1)");
         if (end_clk != NULL)
            *end_clk = e1;
      }
      return;
   case V_SVA_MATCH:
   case V_SVA_FIRST_MATCH:
   case V_SVA_REPEAT:
   case V_SVA_GOTO:
   case V_SVA_NONCONS:
      if (np > 0) {
         vlog_node_t e0 = cur_clk;
         vlog_check_multiclock(vlog_param(v, 0), cur_clk, false, &e0);
         if ((op == V_SVA_REPEAT || op == V_SVA_GOTO || op == V_SVA_NONCONS)
             && cur_clk != NULL && e0 != NULL
             && !vlog_sva_clock_eq(cur_clk, e0))
            error_at(vlog_loc(v), "differently clocked sequence cannot be "
                     "repeated (IEEE 1800-2017 16.13.1)");
         if (end_clk != NULL)
            *end_clk = e0;
      }
      return;
   default:
      for (int i = 0; i < np; i++)
         vlog_check_multiclock(vlog_param(v, i), cur_clk, in_prop, NULL);
      return;
   }
}

static void vlog_check_prop_spec(vlog_node_t v)
{
   vlog_node_t root_clk = vlog_has_target(v)
      ? vlog_target(v) : sva_first_clock(vlog_value(v), NULL);
   vlog_check_multiclock(vlog_value(v), root_clk, true, NULL);

   if (vlog_has_target(v)) {
      vlog_check(vlog_target(v));
      vlog_visit_only(vlog_target(v), sva_clock_auto_cb, NULL, V_REF);
   }

   if (vlog_has_left(v))
      vlog_check_expr(vlog_left(v));

   const int saved_depth = sva_op_depth;
   if (vlog_has_left(v))
      sva_op_depth++;
   vlog_check_sva_operand(vlog_value(v));
   sva_op_depth = saved_depth;
}

static void vlog_check_assertion(vlog_node_t v)
{
   if (vlog_kind(vlog_value(v)) == V_PROP_SPEC)
      vlog_check(vlog_value(v));
   else
      vlog_check_expr(vlog_value(v));

   const int nconds = vlog_conds(v);
   for (int i = 0; i < nconds; i++)
      vlog_check_stmts(vlog_cond(v, i));
}

static void vlog_check_if(vlog_node_t v)
{
   const int nconds = vlog_conds(v);
   for (int i = 0; i < nconds; i++)
      vlog_check(vlog_cond(v, i));
}

static void vlog_check_if_generate(vlog_node_t v)
{
   in_generate++;

   const int nconds = vlog_conds(v);
   for (int i = 0; i < nconds; i++) {
      vlog_node_t c = vlog_cond(v, i);
      assert(vlog_kind(c) == V_COND);

      if (vlog_has_value(c)) {
         vlog_node_t value = vlog_value(c);
         vlog_check_expr(value);
      }

      vlog_check_stmts(c);
   }

   in_generate--;
}

static void vlog_check_cond(vlog_node_t v)
{
   if (vlog_has_value(v))
      vlog_check_expr(vlog_value(v));

   vlog_check_stmts(v);
}

static void vlog_event_assign_cb(vlog_node_t v, void *context)
{
   switch (vlog_kind(v)) {
   case V_OP_ASSIGN:
   case V_PREFIX:
   case V_POSTFIX:
      error_at(vlog_loc(v), "assignment expression is not allowed in an "
               "event control");
      break;
   default:
      break;
   }
}

static void vlog_check_event_control(vlog_node_t v)
{
   const bool prev_non_proc = in_non_proc;
   in_non_proc = true;
   const int nparams = vlog_params(v);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(v, i);
      vlog_check_expr(p);
      vlog_visit(p, vlog_event_assign_cb, NULL);
   }
   in_non_proc = prev_non_proc;
}

static void vlog_check_delay_control(vlog_node_t v)
{
   vlog_node_t expr = vlog_value(v);
   type_mask_t mask = vlog_check_expr(expr);
   if (mask & TM_ERROR)
      return;

   if (vlog_unpacked_dims(expr) > 0 || !(mask & (TM_INTEGRAL | TM_REAL)))
      error_at(vlog_loc(expr), "delay expression must have a numeric type");
}

static void vlog_record_driver(hash_t *map, vlog_node_t target, bool cont)
{
   switch (vlog_kind(target)) {
   case V_CONCAT:
      {
         const int nparams = vlog_params(target);
         for (int i = 0; i < nparams; i++)
            vlog_record_driver(map, vlog_param(target, i), cont);
      }
      break;
   case V_REF:
      {
         if (!vlog_has_ref(target))
            break;

         vlog_node_t decl = vlog_ref(target);
         if (vlog_kind(decl) == V_PORT_DECL && vlog_has_ref(decl))
            decl = vlog_ref(decl);

         if (vlog_kind(decl) == V_NET_DECL) {
            if (cont && vlog_is_real(decl)) {
               const uintptr_t old = (uintptr_t)hash_get(map, decl);
               if (old == 1)
                  error_at(vlog_loc(target), "unresolved real net %pQ cannot "
                           "be driven by more than one continuous assignment",
                           vlog_ident(decl));
               hash_put(map, decl, (void *)(old | 1));
            }
            break;
         }

         if (vlog_kind(decl) != V_VAR_DECL
             || (vlog_flags(decl) & VLOG_F_USERNET))
            break;

         const uintptr_t mask = cont ? 1 : 2;
         const uintptr_t old = (uintptr_t)hash_get(map, decl);
         if (old == (mask ^ 3))
            error_at(vlog_loc(target), "variable %pQ cannot be written by "
                     "both a continuous assignment and a procedural "
                     "assignment", vlog_ident(decl));
         else if (old == 1 && cont) {
            if (opt_get_int(OPT_RELAXED))
               warn_at(vlog_loc(target), "variable %pQ is driven by "
                       "more than one continuous assignment", vlog_ident(decl));
            else
               error_at(vlog_loc(target), "variable %pQ cannot be driven by "
                        "more than one continuous assignment", vlog_ident(decl));
         }

         hash_put(map, decl, (void *)(old | mask));
      }
      break;
   default:
      break;
   }
}

static void vlog_driver_cb(vlog_node_t v, void *ctx)
{
   switch (vlog_kind(v)) {
   case V_ASSIGN:
      vlog_record_driver(ctx, vlog_target(v), true);
      break;
   case V_BASSIGN:
   case V_NBASSIGN:
      vlog_record_driver(ctx, vlog_target(v), false);
      break;
   default:
      break;
   }
}

typedef struct {
   hash_t      *map;
   vlog_node_t  proc;
} ff_driver_t;

static void vlog_ff_driver_cb(vlog_node_t v, void *ctx)
{
   ff_driver_t *d = ctx;

   switch (vlog_kind(v)) {
   case V_ASSIGN:
   case V_BASSIGN:
   case V_NBASSIGN:
      break;
   default:
      return;
   }

   vlog_node_t target = vlog_target(v);
   if (vlog_kind(target) != V_REF || !vlog_has_ref(target)
       || vlog_kind(vlog_ref(target)) != V_VAR_DECL)
      return;

   vlog_node_t decl = vlog_ref(target);
   vlog_node_t other = hash_get(d->map, decl);
   if (other == NULL)
      hash_put(d->map, decl, d->proc);
   else if (other != d->proc) {
      const bool ff = (vlog_kind(other) == V_ALWAYS
                       && vlog_subkind(other) == V_ALWAYS_FF)
         || (vlog_kind(d->proc) == V_ALWAYS
             && vlog_subkind(d->proc) == V_ALWAYS_FF);
      if (ff) {
         diag_t *dg = diag_new(DIAG_ERROR, vlog_loc(target));
         diag_printf(dg, "variable %pQ written in an always_ff process cannot "
                     "be written by any other process", vlog_ident(decl));
         diag_hint(dg, vlog_loc(other), "also written here");
         diag_emit(dg);
      }
   }
}

static void vlog_genvar_loop_cb(vlog_node_t v, void *ctx)
{
   if (vlog_kind(v) == V_REF && vlog_has_ref(v)
       && vlog_kind(vlog_ref(v)) == V_GENVAR_DECL)
      hset_insert(ctx, v);
}

static void vlog_genvar_for_cb(vlog_node_t v, void *ctx)
{
   if (vlog_kind(v) == V_FOR_GENERATE)
      vlog_visit(v, vlog_genvar_loop_cb, ctx);
}

static void vlog_genvar_use_cb(vlog_node_t v, void *ctx)
{
   if (vlog_kind(v) == V_REF && vlog_has_ref(v)
       && vlog_kind(vlog_ref(v)) == V_GENVAR_DECL
       && !hset_contains(ctx, v))
      error_at(vlog_loc(v), "genvar '%s' used outside generate for loop",
               istr(vlog_ident(v)));
}

static void vlog_check_genvar_uses(vlog_node_t v)
{
   // A genvar is only used in the generate loop which declares it
   // (IEEE 1800-2017 27.4)

   hset_t *legit = hset_new(16);
   vlog_visit(v, vlog_genvar_for_cb, legit);
   vlog_visit(v, vlog_genvar_use_cb, legit);
   hset_free(legit);
}

static void vlog_check_module(vlog_node_t v)
{
   const int nports = vlog_ports(v);
   for (int i = 0; i < nports; i++) {
      vlog_node_t ref = vlog_port(v, i);
      if (!vlog_has_ref(ref))
         error_at(vlog_loc(ref), "missing port declaration for '%s'",
                  istr(vlog_ident(ref)));
   }

   vlog_check_decls(v);
   vlog_check_stmts(v);
   vlog_check_genvar_uses(v);

   // Do not look inside generate blocks as only one branch is elaborated
   hash_t *drivers = hash_new(64);
   const int ndecls = vlog_decls(v);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(v, i);
      if (vlog_kind(d) == V_NET_DECL && vlog_has_value(d) && vlog_is_real(d))
         hash_put(drivers, d, (void *)1);
   }
   const int nstmts = vlog_stmts(v);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(v, i);
      switch (vlog_kind(s)) {
      case V_ASSIGN:
      case V_ALWAYS:
      case V_INITIAL:
      case V_FINAL:
         vlog_visit(s, vlog_driver_cb, drivers);
         break;
      default:
         break;
      }
   }
   hash_free(drivers);

   hash_t *writers = hash_new(64);
   ff_driver_t ff = { .map = writers };
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(v, i);
      switch (vlog_kind(s)) {
      case V_ASSIGN:
      case V_ALWAYS:
      case V_INITIAL:
         ff.proc = s;
         vlog_visit(s, vlog_ff_driver_cb, &ff);
         break;
      default:
         break;
      }
   }
   hash_free(writers);
}

static void vlog_mark_port_var(vlog_node_t expr)
{
   switch (vlog_kind(expr)) {
   case V_REF:
      if (vlog_has_ref(expr)) {
         vlog_node_t d = vlog_ref(expr);
         if (vlog_kind(d) == V_PORT_DECL && vlog_has_ref(d))
            d = vlog_ref(d);
         if (vlog_kind(d) == V_VAR_DECL && !(vlog_flags(d) & VLOG_F_PORT_VAR)
             && !arena_frozen(object_arena(vlog_to_object(d))))
            vlog_set_flags(d, VLOG_F_PORT_VAR);
      }
      break;
   case V_BIT_SELECT:
   case V_PART_SELECT:
      vlog_mark_port_var(vlog_value(expr));
      break;
   case V_MEMBER_REF:
      if (!vlog_is_handle_member(expr))
         vlog_mark_port_var(vlog_value(expr));
      break;
   case V_CONCAT:
      {
         const int nparams = vlog_params(expr);
         for (int i = 0; i < nparams; i++)
            vlog_mark_port_var(vlog_param(expr, i));
      }
      break;
   default:
      break;
   }
}

static bool vlog_is_interconnect(vlog_node_t d);

static void vlog_check_alias_operand(vlog_node_t expr, bool *has_ic,
                                     bool *has_non_ic)
{
   switch (vlog_kind(expr)) {
   case V_CONCAT:
      {
         const int nparams = vlog_params(expr);
         for (int i = 0; i < nparams; i++)
            vlog_check_alias_operand(vlog_param(expr, i), has_ic, has_non_ic);
      }
      return;
   case V_BIT_SELECT:
   case V_PART_SELECT:
      vlog_check_alias_operand(vlog_value(expr), has_ic, has_non_ic);
      return;
   case V_REF:
      if (vlog_has_ref(expr)) {
         vlog_node_t d = vlog_ref(expr);
         if (vlog_kind(d) == V_PORT_DECL && vlog_has_ref(d))
            d = vlog_ref(d);
         if (vlog_kind(d) == V_VAR_DECL) {
            if (vlog_flags(d) & VLOG_F_USERNET)
               error_at(vlog_loc(expr),
                        "sorry, net alias of user-defined nettype %pQ is "
                        "not supported", vlog_ident(d));
            else
               error_at(vlog_loc(expr),
                        "net alias operand %pQ must be a net",
                        vlog_ident(d));
         }
         else if (vlog_kind(d) == V_NET_DECL && vlog_has_type(d)
                  && vlog_kind(vlog_type(d)) == V_TYPE_DECL
                  && (vlog_flags(vlog_type(d)) & VLOG_F_NETTYPE))
            error_at(vlog_loc(expr),
                     "sorry, net alias of user-defined nettype %pQ is "
                     "not supported", vlog_ident(d));
         else if (vlog_kind(d) == V_NET_DECL || vlog_kind(d) == V_PORT_DECL) {
            if (vlog_is_interconnect(d))
               *has_ic = true;
            else
               *has_non_ic = true;
         }
      }
      return;
   default:
      error_at(vlog_loc(expr), "net alias operand must be a net");
      return;
   }
}

static bool in_net_alias = false;

static void vlog_check_gate_inst(vlog_node_t v)
{
   if (vlog_subkind(v) == V_GATE_ALIAS) {
      vlog_node_t lhs = vlog_target(v);
      vlog_node_t rhs = vlog_param(v, 0);
      const bool prev = in_net_alias;
      in_net_alias = true;
      vlog_check_expr(lhs);
      vlog_check_expr(rhs);
      in_net_alias = prev;

      bool has_ic = false, has_non_ic = false;
      vlog_check_alias_operand(lhs, &has_ic, &has_non_ic);
      vlog_check_alias_operand(rhs, &has_ic, &has_non_ic);
      if (has_ic && has_non_ic)
         error_at(vlog_loc(v), "cannot mix interconnect and regular nets in "
                  "a net alias");
      return;
   }

   if (in_interface)
      error_at(vlog_loc(v), "cannot instantiate a gate primitive inside an "
               "interface");

   const int nparams = vlog_params(v);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(v, i);
      if (vlog_kind(p) != V_DIMENSION)
         vlog_check_expr(p);
   }

   if (vlog_has_target(v))
      vlog_mark_port_var(vlog_target(v));
}

static void vlog_check_inst_list(vlog_node_t v)
{
   const int nparams = vlog_params(v);
   for (int i = 0; i < nparams; i++)
      vlog_check(vlog_param(v, i));

   vlog_check_stmts(v);
}

static void vlog_check_mod_inst(vlog_node_t v)
{
   const int nparams = vlog_params(v);
   for (int i = 0; i < nparams; i++)
      vlog_check(vlog_param(v, i));
}

static vlog_node_t interconnect_ok = NULL;

static void vlog_check_port_conn(vlog_node_t v)
{
   if (!vlog_has_value(v))
      return;

   // An interconnect can be connected whole or by a select
   vlog_node_t root = vlog_value(v);
   while (vlog_kind(root) == V_BIT_SELECT || vlog_kind(root) == V_PART_SELECT)
      root = vlog_value(root);

   interconnect_ok = root;
   vlog_check_expr(vlog_value(v));
   interconnect_ok = NULL;

   vlog_mark_port_var(vlog_value(v));
}

static void vlog_check_param_assign(vlog_node_t v)
{
   if (!vlog_has_value(v))
      return;

   vlog_node_t value = vlog_value(v);
   if (vlog_kind(value) == V_DELAY_CONTROL) {
      // Delay of a UDP instance written without parentheses
      vlog_check_expr(vlog_value(value));
      const int nparams = vlog_params(value);
      for (int i = 0; i < nparams; i++)
         vlog_check_expr(vlog_param(value, i));
   }
   else if (!is_data_type(value))
      vlog_check_expr(value);
}

static void vlog_check_enum_name(vlog_node_t v)
{
   if (vlog_has_value(v))
      vlog_check_expr(vlog_value(v));
}

static void vlog_check_wait(vlog_node_t v)
{
   if (in_final)
      error_at(vlog_loc(v), "a wait statement inside a final block is illegal "
               "as final procedures must not block");

   // A named event has no value to wait for: use its triggered property
   // (15.5.3)
   if (vlog_has_value(v)) {
      vlog_node_t cond = vlog_value(v);
      type_mask_t mask = vlog_check_expr(cond);
      vlog_node_t type = vlog_get_type(cond);
      if (type != NULL && vlog_kind(type) == V_DATA_TYPE
          && vlog_subkind(type) == DT_EVENT)
         error_at(vlog_loc(cond), "the condition of a wait statement cannot "
                  "be a named event");
      else if (!(mask & TM_ERROR)) {
         const bool bad_dt = type != NULL && vlog_kind(type) == V_DATA_TYPE
            && (vlog_subkind(type) == DT_DYNARRAY
                || vlog_subkind(type) == DT_QUEUE
                || vlog_subkind(type) == DT_ASSOC);
         if (vlog_unpacked_dims(cond) > 0 || bad_dt
             || vlog_is_unpacked_struct_type(type) || mask == TM_VOID)
            error_at(vlog_loc(cond), "wait statement condition is not "
                     "convertible to a boolean predicate");
      }
   }

   vlog_check_stmts(v);
}

static type_mask_t vlog_check_mod_ref(vlog_node_t v)
{
   if (vlog_has_ref(v)) {
      vlog_node_t inst = vlog_ref(v);
      if (vlog_kind(inst) != V_MOD_INST && vlog_kind(inst) != V_IFACE_PORT) {
         error_at(vlog_loc(v), "prefix of hierarchical identifier is not an "
                  "instance");
         return TM_ERROR;
      }
   }

   return TM_INTEGRAL;
}

static type_mask_t vlog_check_hier_ref(vlog_node_t v)
{
   const type_mask_t mask = vlog_check_expr(vlog_value(v));

   // An instance of an interface used as a value
   if (vlog_has_ident(v) && vlog_ident(v) == ident_new("$self"))
      return TM(DT_VIRTUAL) | TM_CLASS;

   if (vlog_kind(vlog_value(v)) == V_MOD_REF && vlog_has_ref(vlog_value(v))) {
      vlog_node_t mr = vlog_value(v);
      vlog_node_t d = vlog_ref(mr);
      if ((vlog_kind(d) == V_MOD_INST || vlog_kind(d) == V_IFACE_PORT)
          && vlog_ranges(d) > vlog_params(mr))
         error_at(vlog_loc(v), "instance array %pQ must be indexed before "
                  "selecting member %pQ", vlog_ident(mr), vlog_ident(v));
   }

   if (!vlog_has_ref(v))
      return ~TM_CONST;   // Not known until elaboration

   return mask;
}

static type_mask_t vlog_check_member_ref(vlog_node_t v)
{
   vlog_check_expr(vlog_value(v));

   if (vlog_virtual_pending(v)) {
      // The interface may be declared later
      vlog_node_t decl = vlog_virtual_decl_or_null(v);
      return decl != NULL ? get_type_mask(decl) : ~TM_CONST;
   }
   else if (!vlog_has_ref(v)) {
      if (!vlog_virtual_chain(vlog_value(v)) && !vlog_typeparam_pending(v)
          && error_count() > 0)
         return TM_ERROR;   // Reported by the lookup

      // The structure may be known only when the interface is declared
      // or the reference may be in an inactive generate branch
      return ~TM_CONST;
   }

   vlog_node_t mdecl = vlog_member_decl(v);
   if (mdecl != NULL
       && (vlog_kind(mdecl) == V_VAR_DECL || vlog_kind(mdecl) == V_FUNC_DECL
           || vlog_kind(mdecl) == V_TASK_DECL || vlog_kind(mdecl) == V_TYPE_DECL)
       && (vlog_flags(mdecl) & (VLOG_F_LOCAL | VLOG_F_PROTECTED))) {
      vlog_node_t obj_type = vlog_get_type(vlog_value(v));
      if (obj_type != NULL && vlog_kind(obj_type) == V_CLASS_DECL) {
         vlog_node_t owner = vlog_class_member_owner(obj_type, mdecl);
         if (owner != NULL && !vlog_can_access_member(owner, mdecl))
            error_at(vlog_loc(v), "%pQ is a %s member of class %pQ",
                     vlog_ident(mdecl),
                     (vlog_flags(mdecl) & VLOG_F_LOCAL) ? "local" : "protected",
                     vlog_ident(owner));
      }
   }

   return get_type_mask(mdecl);
}

static bool vlog_is_interconnect(vlog_node_t d)
{
   switch (vlog_kind(d)) {
   case V_NET_DECL:
   case V_PORT_DECL:
      {
         if (!vlog_has_type(d))
            return false;
         vlog_node_t t = vlog_type(d);
         return vlog_kind(t) == V_DATA_TYPE && (vlog_flags(t) & VLOG_F_USERNET);
      }
   default:
      return false;
   }
}

static type_mask_t vlog_check_ref(vlog_node_t v)
{
   if (v != interconnect_ok && !in_net_alias && vlog_has_ref(v)
       && vlog_is_interconnect(vlog_ref(v)))
      error_at(vlog_loc(v), "interconnect '%s' can only be used in a port "
               "connection", istr(vlog_ident(v)));

   if (!vlog_has_ref(v))
      return TM_ERROR;   // The lookup failed and was reported

   if (vlog_kind(vlog_ref(v)) == V_LOCAL_DECL
       && (vlog_flags(vlog_ref(v)) & VLOG_F_FORWARD))
      return TM_INTEGRAL | TM(DT_STRING);

   if (vlog_kind(vlog_ref(v)) == V_SVA_DECL) {
      // The parser instantiates properties and sequences where they are
      // used; a reference that is left over has a form it did not expect
      error_at(vlog_loc(v), "sorry, a property or sequence named through "
               "a package scope is not supported");
      return TM_ERROR;
   }

   vlog_node_t decl = vlog_ref(v);
   if (vlog_kind(decl) == V_VAR_DECL
       && (vlog_flags(decl) & (VLOG_F_LOCAL | VLOG_F_PROTECTED))) {
      if ((vlog_flags(decl) & VLOG_F_STATIC) && vlog_has_ref(decl)
          && vlog_kind(vlog_ref(decl)) == V_CLASS_DECL) {
         if (!vlog_can_access_member(vlog_ref(decl), decl))
            error_at(vlog_loc(v), "%pQ is a %s member of class %pQ",
                     vlog_ident(decl),
                     (vlog_flags(decl) & VLOG_F_LOCAL) ? "local" : "protected",
                     vlog_ident(vlog_ref(decl)));
      }
      else if (in_constraint > 0 && (vlog_flags(decl) & VLOG_F_PROPERTY)
               && !vlog_decl_visible_in_stack(decl)) {
         error_at(vlog_loc(v), "%pQ is a %s member and cannot be accessed here",
                  vlog_ident(decl),
                  (vlog_flags(decl) & VLOG_F_LOCAL) ? "local" : "protected");
      }
   }

   return get_type_mask(decl);
}

static bool vlog_is_unpacked(vlog_node_t v)
{
   // An array with unpacked dimensions of a type that cannot be indexed

   vlog_node_t value = vlog_value(v);
   if (vlog_kind(value) != V_REF && vlog_kind(value) != V_MEMBER_REF)
      return false;
   else if (!vlog_has_ref(value))
      return false;

   vlog_node_t decl = vlog_kind(value) == V_MEMBER_REF
      ? vlog_member_decl(value) : vlog_ref(value);
   switch (vlog_kind(decl)) {
   case V_PORT_DECL:
   case V_VAR_DECL:
   case V_LOCAL_DECL:
   case V_TF_PORT_DECL:
   case V_NET_DECL:
   case V_PARAM_DECL:
   case V_LOCALPARAM:
      return vlog_ranges(decl) > 0;
   default:
      return false;
   }
}

static type_mask_t vlog_check_index(vlog_node_t v)
{
   type_mask_t tmask = vlog_check_expr(vlog_value(v));
   if (tmask == TM_ERROR)
      return TM_ERROR;
   else if (!(tmask & (TM_INTEGRAL | TM_ARRAY)) && !vlog_is_unpacked(v)) {
      error_at(vlog_loc(v), "value of type '%s' cannot be indexed",
               type_mask_str(tmask));
      return TM_ERROR;
   }

   return tmask;
}

static bool vlog_is_string_literal(vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_STRING:
      return true;
   case V_COND_EXPR:
      return vlog_is_string_literal(vlog_left(v))
         && vlog_is_string_literal(vlog_right(v));
   default:
      return false;
   }
}

static void vlog_check_assoc_key(vlog_node_t aty, vlog_node_t expr,
                                 type_mask_t mask, const char *what)
{
   if (mask == TM_ERROR)
      return;

   vlog_node_t key = vlog_assoc_key(aty);
   if (in_constraint > 0 && key != NULL) {
      const type_mask_t kmask = get_type_mask(key);
      if (kmask != TM_ERROR && !(kmask & (TM_INTEGRAL | TM(DT_STRING)))) {
         diag_t *d = diag_new(DIAG_ERROR, vlog_loc(expr));
         diag_printf(d, "associative array %s in a constraint must have an "
                     "integral or string type", what);
         diag_hint(d, vlog_loc(expr), "have '%s'", type_mask_str(kmask));
         diag_emit(d);
         return;
      }
   }

   if (key != NULL && vlog_kind(key) == V_DATA_TYPE
       && vlog_subkind(key) == DT_STRING) {
      if (!(mask & TM(DT_STRING)) && !vlog_is_string_literal(expr)
          && !(opt_get_int(OPT_RELAXED) && (mask & TM_INTEGRAL)))
         error_at(vlog_loc(expr), "%s of an associative array with a string "
                  "index must have type string", what);
   }
   else if (key != NULL && vlog_kind(key) == V_CLASS_DECL) {
      vlog_node_t et = vlog_get_type(expr);
      if (vlog_kind(expr) != V_NULL
          && (et == NULL || vlog_kind(et) != V_CLASS_DECL))
         error_at(vlog_loc(expr), "%s of an associative array with a class "
                  "index must be a class handle", what);
   }
   else if (key != NULL && vlog_kind(key) == V_DATA_TYPE
            && (vlog_subkind(key) == DT_CHANDLE
                || vlog_subkind(key) == DT_EVENT
                || vlog_subkind(key) == DT_VIRTUAL)) {
      if (vlog_kind(expr) != V_NULL && !(mask & TM(vlog_subkind(key))))
         error_at(vlog_loc(expr), "%s of an associative array does not match "
                  "index type", what);
   }
   else if (key != NULL && vlog_kind(key) == V_STRUCT_DECL
            && !(vlog_flags(key) & VLOG_F_PACKED)) {
      if (vlog_get_type(expr) != key)
         error_at(vlog_loc(expr), "%s of an associative array with a "
                  "structure index must have the same structure type", what);
   }
   else if (key != NULL && vlog_kind(key) == V_DATA_TYPE
            && (vlog_subkind(key) == DT_DYNARRAY
                || vlog_subkind(key) == DT_QUEUE)) {
      if (!(mask & (TM(DT_DYNARRAY) | TM(DT_QUEUE)))
          && vlog_unpacked_dims(expr) == 0
          && vlog_kind(expr) != V_PATTERN_EXPR)
         error_at(vlog_loc(expr), "%s of an associative array with an array "
                  "index must be an unpacked array", what);
   }
   else if (!(mask & TM_INTEGRAL))
      error_at(vlog_loc(expr), "%s of an associative array with an integral "
               "index must have an integral type", what);
}

static void vlog_check_assoc_indices(vlog_node_t v)
{
   vlog_node_t value = vlog_value(v);
   vlog_node_t t = vlog_get_type(value);

   int skip = 0;
   if ((vlog_kind(value) == V_REF || vlog_kind(value) == V_MEMBER_REF)
       && vlog_has_ref(value)) {
      vlog_node_t decl = vlog_ref(value);
      switch (vlog_kind(decl)) {
      case V_VAR_DECL:
      case V_LOCAL_DECL:
      case V_NET_DECL:
      case V_PORT_DECL:
      case V_TF_PORT_DECL:
         skip = vlog_ranges(decl);
         break;
      default:
         break;
      }
   }

   const int nparams = vlog_params(v);
   for (int i = skip; t != NULL && i < nparams; i++) {
      if (vlog_kind(t) != V_DATA_TYPE)
         break;

      switch (vlog_subkind(t)) {
      case DT_ASSOC:
         vlog_check_assoc_key(t, vlog_param(v, i),
                              vlog_check_expr(vlog_param(v, i)), "index");
         t = vlog_get_type(vlog_type(t));
         continue;
      case DT_DYNARRAY:
      case DT_QUEUE:
         t = vlog_get_type(vlog_type(t));
         continue;
      default:
         break;
      }
      break;
   }
}

static int vlog_select_chain(vlog_node_t v, vlog_node_t *base)
{
   // The number of indices applied to a variable by nested selects

   int count = 0;
   for (;;) {
      switch (vlog_kind(v)) {
      case V_BIT_SELECT:
         count += vlog_params(v);
         v = vlog_value(v);
         continue;
      case V_PART_SELECT:
         count++;
         v = vlog_value(v);
         continue;
      default:
         *base = v;
         return count;
      }
   }
}

static int vlog_known_dimensions(vlog_node_t base)
{
   // The number of dimensions of a variable of a simple type that can be
   // selected from, or -1 if not known

   if (vlog_kind(base) != V_REF || !vlog_has_ref(base))
      return -1;

   vlog_node_t decl = vlog_ref(base);
   switch (vlog_kind(decl)) {
   case V_VAR_DECL:
   case V_NET_DECL:
   case V_PORT_DECL:
   case V_TF_PORT_DECL:
   case V_LOCAL_DECL:
      break;
   default:
      return -1;
   }

   // A port may be declared again with its dimensions as a net or variable
   if ((vlog_kind(decl) == V_PORT_DECL || vlog_kind(decl) == V_TF_PORT_DECL)
       && vlog_has_ref(decl))
      return -1;

   if (!vlog_has_type(decl) || vlog_kind(vlog_type(decl)) != V_DATA_TYPE)
      return -1;

   vlog_node_t type = vlog_type(decl);
   if (vlog_has_type(type))
      return -1;

   int dims = vlog_ranges(type);
   switch (vlog_subkind(type)) {
   case DT_LOGIC:
   case DT_BIT:
   case DT_IMPLICIT:
      break;
   case DT_BYTE:
   case DT_SHORTINT:
   case DT_INT:
   case DT_LONGINT:
   case DT_INTEGER:
   case DT_TIME:
      dims = MAX(dims, 1);
      break;
   default:
      return -1;
   }

   return dims + vlog_ranges(decl);
}

static void vlog_check_select_count(vlog_node_t v)
{
   // A variable has no more indices than it has dimensions (11.5.1)

   vlog_node_t base;
   const int count = vlog_select_chain(v, &base);

   const int dims = vlog_known_dimensions(base);
   if (dims < 0 || count <= dims)
      return;

   // Only report the first select that is too many
   const int own = vlog_kind(v) == V_BIT_SELECT ? vlog_params(v) : 1;
   if (count - own > dims)
      return;

   if (dims == 0)
      error_at(vlog_loc(v), "cannot select a bit or part of %pQ which is a "
               "scalar", vlog_ident(base));
   else
      error_at(vlog_loc(v), "too many selects for %pQ which has only %d "
               "dimension%s", vlog_ident(base), dims, dims == 1 ? "" : "s");
}

static void vlog_dollar_cb(vlog_node_t v, void *ctx)
{
   *(bool *)ctx = true;
}

static type_mask_t vlog_check_bit_select(vlog_node_t v)
{
   vlog_node_t vtype = vlog_get_type(vlog_value(v));
   const bool is_darray = vtype != NULL && vlog_kind(vtype) == V_DATA_TYPE
      && vlog_subkind(vtype) == DT_DYNARRAY;

   const int nparams = vlog_params(v);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(v, i);
      const type_mask_t pmask = vlog_check_expr(p);
      vlog_node_t base = p;
      while (vlog_kind(base) == V_PART_SELECT || vlog_kind(base) == V_BIT_SELECT)
         base = vlog_value(base);

      if (pmask != TM_ERROR && (pmask & TM_REAL) && !(pmask & TM_INTEGRAL)
          && !(vlog_kind(base) == V_HIER_REF && !vlog_has_ref(base)))
         error_at(vlog_loc(p), "index expression cannot have real type");

      if (is_darray && i == 0) {
         bool has_dollar = false;
         vlog_visit_only(p, vlog_dollar_cb, &has_dollar, V_DOLLAR);
         if (has_dollar)
            error_at(vlog_loc(p), "'$' index is only allowed for queues");
      }
   }

   vlog_check_assoc_indices(v);
   vlog_check_select_count(v);

   const type_mask_t tmask = vlog_check_index(v);

   if (tmask != TM_ERROR && vtype != NULL && vlog_kind(vtype) == V_DATA_TYPE
       && vlog_subkind(vtype) == DT_STRING)
      return TM(DT_BYTE);   // One character of the string

   vlog_node_t etype = vlog_select_type(v);
   if (tmask != TM_ERROR && etype != NULL)
      return get_type_mask(etype);

   if (tmask != TM_ERROR && vtype != NULL && vlog_kind(vtype) == V_DATA_TYPE
       && vlog_has_type(vtype) && vlog_params(v) > 1) {
      // A bit of an element of a dynamic array, queue or associative array
      switch (vlog_subkind(vtype)) {
      case DT_DYNARRAY:
      case DT_QUEUE:
      case DT_ASSOC:
         {
            vlog_node_t elem = vlog_get_type(vlog_type(vtype));
            if (elem != NULL && vlog_kind(elem) == V_DATA_TYPE) {
               const type_mask_t emask = get_type_mask(elem);
               if (emask & TM_INTEGRAL)
                  return emask;
            }
         }
         break;
      default:
         break;
      }
   }

   return tmask;
}

static vlog_node_t vlog_select_dim(vlog_node_t v, int skip)
{
   switch (vlog_kind(v)) {
   case V_BIT_SELECT:
      return vlog_select_dim(vlog_value(v), skip + vlog_params(v));
   case V_REF:
   case V_MEMBER_REF:
      {
         vlog_node_t decl = vlog_has_ref(v) ? vlog_ref(v) : NULL;
         if (decl == NULL)
            return NULL;

         switch (vlog_kind(decl)) {
         case V_VAR_DECL:
         case V_NET_DECL:
         case V_PORT_DECL:
         case V_LOCAL_DECL:
         case V_TF_PORT_DECL:
         case V_PARAM_DECL:
         case V_LOCALPARAM:
            break;
         default:
            return NULL;
         }

         const int nu = vlog_ranges(decl);
         if (skip < nu)
            return vlog_range(decl, skip);
         skip -= nu;

         if (!vlog_has_type(decl))
            return NULL;

         vlog_node_t dt = vlog_get_type(vlog_type(decl));
         while (dt != NULL && vlog_kind(dt) == V_DATA_TYPE) {
            if (vlog_subkind(dt) == DT_DYNARRAY || vlog_subkind(dt) == DT_QUEUE
                || vlog_subkind(dt) == DT_ASSOC
                || vlog_subkind(dt) == DT_STRING) {
               const int np = vlog_ranges(dt);
               if (skip == 0)
                  return np > 0 ? vlog_range(dt, 0) : NULL;
               skip--;
               dt = vlog_has_type(dt) ? vlog_get_type(vlog_type(dt)) : NULL;
               continue;
            }
            const int np = vlog_ranges(dt);
            if (skip < np)
               return vlog_range(dt, skip);
            skip -= np;
            dt = vlog_has_type(dt) ? vlog_get_type(vlog_type(dt)) : NULL;
         }
         return NULL;
      }
   default:
      return NULL;
   }
}

static bool vlog_expr_has_param(vlog_node_t v, int depth)
{
   if (v == NULL || depth > 32)
      return false;

   switch (vlog_kind(v)) {
   case V_PARAM_DECL:
   case V_GENVAR_DECL:
      return true;
   case V_LOCALPARAM:
      return vlog_has_value(v) && vlog_expr_has_param(vlog_value(v), depth + 1);
   case V_REF:
   case V_HIER_REF:
      return vlog_has_ref(v) && vlog_expr_has_param(vlog_ref(v), depth + 1);
   case V_BINARY:
      return vlog_expr_has_param(vlog_left(v), depth + 1)
         || vlog_expr_has_param(vlog_right(v), depth + 1);
   case V_UNARY:
   case V_CAST:
      return vlog_has_value(v) && vlog_expr_has_param(vlog_value(v), depth + 1);
   case V_COND_EXPR:
      return vlog_expr_has_param(vlog_value(v), depth + 1)
         || vlog_expr_has_param(vlog_left(v), depth + 1)
         || vlog_expr_has_param(vlog_right(v), depth + 1);
   case V_MIN_TYP_MAX:
      return vlog_expr_has_param(vlog_left(v), depth + 1)
         || vlog_expr_has_param(vlog_value(v), depth + 1)
         || vlog_expr_has_param(vlog_right(v), depth + 1);
   case V_SYS_FCALL:
   case V_USER_FCALL:
   case V_CONCAT:
      {
         if (vlog_kind(v) == V_CONCAT && vlog_has_value(v)
             && vlog_expr_has_param(vlog_value(v), depth + 1))
            return true;
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++) {
            if (vlog_expr_has_param(vlog_param(v, i), depth + 1))
               return true;
         }
         return false;
      }
   case V_BIT_SELECT:
      {
         if (vlog_expr_has_param(vlog_value(v), depth + 1))
            return true;
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++) {
            if (vlog_expr_has_param(vlog_param(v, i), depth + 1))
               return true;
         }
         return false;
      }
   case V_PART_SELECT:
      return vlog_expr_has_param(vlog_value(v), depth + 1)
         || vlog_expr_has_param(vlog_left(v), depth + 1)
         || vlog_expr_has_param(vlog_right(v), depth + 1);
   case V_MEMBER_REF:
      return vlog_expr_has_param(vlog_value(v), depth + 1)
         || (vlog_has_ref(v) && vlog_expr_has_param(vlog_ref(v), depth + 1));
   default:
      return false;
   }
}

static type_mask_t vlog_check_part_select(vlog_node_t v)
{
   if (vlog_subkind(v) == V_RANGE_CONST) {
      vlog_node_t left = vlog_left(v);
      vlog_check_expr(left);
   }

   vlog_node_t right = vlog_right(v);
   vlog_check_expr(right);

   vlog_check_select_count(v);

   const type_mask_t mask = vlog_check_index(v);

   vlog_node_t btype = vlog_get_type(vlog_value(v));
   if (btype != NULL && vlog_kind(btype) == V_DATA_TYPE
       && vlog_subkind(btype) == DT_STRING
       && vlog_unpacked_dims(vlog_value(v)) == 0)
      error_at(vlog_loc(v), "cannot take a part-select of a string");

   if (vlog_subkind(v) == V_RANGE_CONST && in_generate == 0) {
      int64_t sl, sr, dl, dr;
      if (!vlog_expr_has_param(vlog_left(v), 0)
          && !vlog_expr_has_param(vlog_right(v), 0)
          && vlog_get_const(vlog_left(v), &sl)
          && vlog_get_const(vlog_right(v), &sr) && sl != sr) {
         vlog_node_t dim = vlog_select_dim(vlog_value(v), 0);
         if (dim != NULL && !vlog_expr_has_param(vlog_left(dim), 0)
             && !vlog_expr_has_param(vlog_right(dim), 0)
             && vlog_bounds(dim, &dl, &dr) && dl != dr
             && (sl > sr) != (dl > dr)) {
            if (vlog_subkind(dim) == V_DIM_UNPACKED
                && (vlog_flags(dim) & VLOG_F_SIZE_DIM)) {
               // A slice of an unpacked array declared with a size [N]
               // is taken in declared element order
               vlog_node_t tmp = vlog_left(v);
               vlog_set_left(v, vlog_right(v));
               vlog_set_right(v, tmp);
            }
            else
               error_at(vlog_loc(v), "part-select direction "
                        "[%"PRIi64":%"PRIi64"] does not match declared "
                        "range [%"PRIi64":%"PRIi64"]", sl, sr, dl, dr);
         }
      }
   }

   return mask;
}

static bool vlog_check_callee(vlog_node_t v)
{
   vlog_node_t func = vlog_ref(v);
   if (vlog_kind(func) != V_FUNC_DECL) {
      diag_t *d = diag_new(DIAG_ERROR, vlog_loc(v));
      diag_printf(d, "'%s' is not a function", istr(vlog_ident(func)));
      diag_hint(d, vlog_loc(func), "'%s' declared here",
                istr(vlog_ident(func)));
      diag_emit(d);
      return false;
   }

   return true;
}

static type_mask_t vlog_check_user_fcall(vlog_node_t v)
{
   if (!vlog_check_callee(v))
      return TM_ERROR;

   vlog_node_t func = vlog_ref(v);

   if (in_sva_expr) {
      const int nports = vlog_ports(func);
      for (int i = 0; i < nports; i++) {
         switch (vlog_subkind(vlog_port(func, i))) {
         case V_PORT_OUTPUT:
         case V_PORT_INOUT:
            error_at(vlog_loc(v), "function '%s' with an output argument "
                     "cannot be called in a sequence or property expression",
                     istr(vlog_ident(func)));
            i = nports;
            break;
         case V_PORT_REF:
            error_at(vlog_loc(v), "function '%s' with a ref argument cannot "
                     "be called in a sequence or property expression",
                     istr(vlog_ident(func)));
            i = nports;
            break;
         default:
            break;
         }
      }
   }

   if (in_static_method && vlog_has_ref(func)
       && vlog_kind(vlog_ref(func)) == V_CLASS_DECL
       && !(vlog_flags(func) & VLOG_F_STATIC)) {
      diag_t *d = diag_new(DIAG_ERROR, vlog_loc(v));
      diag_printf(d, "cannot call non-static method %pQ from a static method",
                  vlog_ident(func));
      diag_hint(d, vlog_loc(func), "declared here");
      diag_emit(d);
   }

   if (vlog_kind(func) == V_FUNC_DECL && !vlog_has_type(func)
       && !(vlog_flags(func) & VLOG_F_LET) && v != void_call_target) {
      error_at(vlog_loc(v), "void function %pQ cannot be called in an "
               "expression", vlog_ident(func));
      return TM_ERROR;
   }

   vlog_check_call_args(v, func);

   type_mask_t tmask = get_type_mask(func);

   // Per IEEE 1800-2023 section 11.2.1, a user-defined function call is a
   // constant expression when all its arguments are constant expressions.
   // Check if every actual parameter is constant.
   const int nparams = vlog_params(v);
   bool all_const = nparams > 0;
   for (int i = 0; i < nparams && all_const; i++) {
      type_mask_t pmask = vlog_check_expr(vlog_param(v, i));
      if (!(pmask & TM_CONST))
         all_const = false;
   }

   if (all_const)
      tmask |= TM_CONST;

   return tmask;
}

static vlog_node_t zero_repl_ok = NULL;

static void vlog_check_replication(vlog_node_t v)
{
   // The replication constant must not be negative, x or z and a zero
   // replication can only be an operand of a larger concatenation
   // (11.4.12.1)

   vlog_node_t repeat = vlog_value(v);

   int64_t count;
   if (vlog_kind(repeat) == V_NUMBER && !number_is_defined(vlog_number(repeat)))
      error_at(vlog_loc(repeat), "the replication constant cannot have an "
               "unknown value");
   else if (vlog_stable_const(repeat, &count)) {
      if (count < 0)
         error_at(vlog_loc(repeat), "the replication constant cannot be "
                  "negative");
      else if (count == 0 && v != zero_repl_ok)
         error_at(vlog_loc(v), "a replication with a constant of zero can "
                  "only be an operand of a concatenation with another "
                  "operand");
      else if (count > (1 << 24))
         error_at(vlog_loc(repeat), "replication multiplier %"PRIi64
                  " exceeds maximum vector width", count);
   }
}

static type_mask_t vlog_check_concat(vlog_node_t v)
{
   const bool real_ok = allow_real_concat && !vlog_has_value(v);
   allow_real_concat = false;

   if (vlog_has_value(v)) {
      vlog_node_t repeat = vlog_value(v);
      vlog_check_expr(repeat);
      vlog_check_replication(v);
   }

   type_mask_t mask = TM_ANY;
   const int nparams = vlog_params(v);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(v, i);
      zero_repl_ok = (nparams > 1 && !vlog_has_value(v)) ? p : NULL;
      type_mask_t pmask = vlog_check_expr(p);
      zero_repl_ok = NULL;
      if (pmask != TM_ERROR) {
         if (!real_ok && (pmask & TM_REAL) && !(pmask & TM_INTEGRAL))
            error_at(vlog_loc(p), "real operand is not allowed in "
                     "concatenation");
         else if ((pmask & TM(DT_EVENT)) && !(pmask & TM_INTEGRAL))
            error_at(vlog_loc(p), "event operand is not allowed in "
                     "concatenation");
      }
      mask &= pmask;
   }

   return TM(DT_LOGIC) | mask;
}

static type_mask_t vlog_check_event(vlog_node_t v)
{
   const type_mask_t mask = vlog_check_expr(vlog_value(v));

   if (mask != TM_ERROR && (mask & TM(DT_CHANDLE)) && !(mask & TM_INTEGRAL))
      error_at(vlog_loc(v), "chandle cannot be used in an event expression");

   switch (vlog_subkind(v)) {
   case V_EVENT_POSEDGE:
   case V_EVENT_NEGEDGE:
   case V_EVENT_EDGE:
      if (mask != TM_ERROR && (mask & TM_REAL) && !(mask & TM_INTEGRAL))
         error_at(vlog_loc(v), "an edge event control cannot be used with a "
                  "real value");
      else if (mask != TM_ERROR && (mask & TM(DT_EVENT))
               && !(mask & TM_INTEGRAL))
         error_at(vlog_loc(v), "an edge event control cannot be used with a "
                  "named event");
      break;
   default:
      break;
   }

   return TM(DT_LOGIC);
}

static bool vlog_aggregate_has_real(vlog_node_t type, int depth)
{
   // A real or shortreal anywhere in a structure or union

   if (type == NULL || depth > 16)
      return false;

   switch (vlog_kind(type)) {
   case V_TYPE_DECL:
      return vlog_has_type(type)
         && vlog_aggregate_has_real(vlog_type(type), depth + 1);
   case V_STRUCT_DECL:
   case V_UNION_DECL:
      {
         const int ndecls = vlog_decls(type);
         for (int i = 0; i < ndecls; i++) {
            vlog_node_t d = vlog_decl(type, i);
            if (vlog_kind(d) == V_VAR_DECL && (vlog_flags(d) & VLOG_F_REALVIEW))
               return true;
            if (vlog_has_type(d)
                && vlog_aggregate_has_real(vlog_type(d), depth + 1))
               return true;
         }
         return false;
      }
   case V_DATA_TYPE:
      switch (vlog_subkind(type)) {
      case DT_REAL:
      case DT_SHORTREAL:
      case DT_REALTIME:
         return depth > 0;
      case DT_QUEUE:
      case DT_DYNARRAY:
      case DT_ASSOC:
         return depth > 0 && vlog_has_type(type)
            && vlog_aggregate_has_real(vlog_type(type), depth + 1);
      default:
         return false;
      }
   default:
      return false;
   }
}

static type_mask_t vlog_check_binary(vlog_node_t v)
{
   vlog_node_t left = vlog_left(v);
   vlog_node_t right = vlog_right(v);

   type_mask_t lmask = vlog_check_expr(left);
   type_mask_t rmask = vlog_check_expr(right);

   switch (vlog_subkind(v)) {
   case V_BINARY_NAND:
   case V_BINARY_NOR:
      {
         // These are only reduction operators (11.4.9)
         // Only a warning as it is a common extension
         diag_t *d = diag_new(DIAG_WARN, vlog_loc(v));
         diag_printf(d, "'%s' is a unary reduction operator and not a binary "
                     "operator", vlog_subkind(v) == V_BINARY_NAND
                     ? "~&" : "~|");
         diag_hint(d, NULL, "write ~(a %s b) instead",
                   vlog_subkind(v) == V_BINARY_NAND ? "&" : "|");
         diag_emit(d);
      }
      break;
   default:
      break;
   }

   vlog_node_t ltype = vlog_get_type(left);
   vlog_node_t rtype = vlog_get_type(right);
   if (vlog_is_assoc_type(ltype) || vlog_is_assoc_type(rtype)) {
      const vlog_binary_t op = vlog_subkind(v);
      if ((op == V_BINARY_LOG_EQ || op == V_BINARY_LOG_NEQ
           || op == V_BINARY_CASE_EQ || op == V_BINARY_CASE_NEQ)
          && vlog_is_assoc_type(ltype) && vlog_is_assoc_type(rtype)
          && vlog_same_assoc_type(ltype, rtype))
         return TM(DT_BIT);
      error_at(vlog_loc(v), "operator cannot be applied to an associative "
               "array");
      return TM_ERROR;
   }

   if ((lmask & TM_REAL) && (rmask & TM_REAL)) {
      // real, shortreal and realtime operands mix freely (6.12)
      lmask |= TM_REAL;
      rmask |= TM_REAL;
   }

   if ((lmask & TM_REAL) && (rmask & TM_INTEGRAL))
      rmask |= TM_REAL;

   if ((rmask & TM_REAL) && (lmask & TM_INTEGRAL))
      lmask |= TM_REAL;

   if ((lmask & TM_INTEGRAL) && (rmask & TM_INTEGRAL)) {
      lmask |= TM_INTEGRAL;
      rmask |= TM_INTEGRAL;
   }

   const vlog_binary_t binop = vlog_subkind(v);
   if ((binop == V_BINARY_LOG_EQ || binop == V_BINARY_LOG_NEQ
        || binop == V_BINARY_CASE_EQ || binop == V_BINARY_CASE_NEQ)
       && vlog_kind(left) == V_HIER_REF
       && vlog_ident(left) == ident_new("$self")
       && vlog_kind(right) == V_HIER_REF
       && vlog_ident(right) == ident_new("$self")) {
      error_at(vlog_loc(v), "cannot compare two interface instances directly; "
               "at least one operand must be a virtual interface");
      return TM_ERROR;
   }
   if ((binop == V_BINARY_LOG_AND || binop == V_BINARY_LOG_OR)
       && ((lmask | rmask) & TM_CLASS)) {
      // A class handle is true when it is not null
      const type_mask_t truth = TM_INTEGRAL | TM_REAL | TM_CLASS | TM_CONST;
      if ((lmask & truth) && (rmask & truth))
         return TM(DT_LOGIC);
   }

   // See table 11-1 in 1800-2023 section 11.3 for allowed operand types
   type_mask_t allow = TM_ANY, result = lmask & rmask;
   switch (vlog_subkind(v)) {
   case V_BINARY_PLUS:
   case V_BINARY_MINUS:
   case V_BINARY_TIMES:
   case V_BINARY_DIVIDE:
   case V_BINARY_EXP:
   case V_BINARY_LOG_OR:
   case V_BINARY_LOG_AND:
      allow = TM_INTEGRAL | TM_REAL | TM_CONST;
      break;
   case V_BINARY_MOD:
   case V_BINARY_OR:
   case V_BINARY_AND:
   case V_BINARY_XOR:
   case V_BINARY_XNOR:
   case V_BINARY_NAND:
   case V_BINARY_NOR:
   case V_BINARY_SHIFT_LL:
   case V_BINARY_SHIFT_RL:
   case V_BINARY_SHIFT_LA:
   case V_BINARY_SHIFT_RA:
      allow = TM_INTEGRAL | TM_CONST;
      break;
   case V_BINARY_CASE_EQ:
   case V_BINARY_CASE_NEQ:
      allow = TM_ANY & ~TM_REAL;
      result = TM(DT_BIT) | (lmask & rmask & TM_CONST);
      break;
   case V_BINARY_WILD_EQ:
   case V_BINARY_WILD_NEQ:
      allow = TM_INTEGRAL | TM(DT_STRING) | TM_CONST;
      result = TM(DT_LOGIC);
      break;
   }

   // $sformatf and $typename carry TM_INTEGRAL so they can be assigned to
   // packed vectors, but their string result is illegal in arithmetic,
   // bitwise, shift and logical operators
   switch (binop) {
   case V_BINARY_LOG_EQ:
   case V_BINARY_LOG_NEQ:
   case V_BINARY_CASE_EQ:
   case V_BINARY_CASE_NEQ:
   case V_BINARY_WILD_EQ:
   case V_BINARY_WILD_NEQ:
   case V_BINARY_LT:
   case V_BINARY_LEQ:
   case V_BINARY_GT:
   case V_BINARY_GEQ:
      break;
   default:
      if (vlog_kind(left) == V_SYS_FCALL
          && (vlog_is_sformatf(vlog_ident(left))
              || vlog_ident(left) == ident_new("$typename")))
         lmask &= ~TM_INTEGRAL;
      if (vlog_kind(right) == V_SYS_FCALL
          && (vlog_is_sformatf(vlog_ident(right))
              || vlog_ident(right) == ident_new("$typename")))
         rmask &= ~TM_INTEGRAL;
      break;
   }

   if (lmask & rmask & allow) {
      // Handles of related classes can be compared in either direction
      vlog_node_t lt = vlog_get_type(left), rt = vlog_get_type(right);
      const bool related = lt != NULL && rt != NULL
         && vlog_kind(lt) == V_CLASS_DECL && vlog_kind(rt) == V_CLASS_DECL
         && (vlog_class_derives(lt, rt) || vlog_class_derives(rt, lt));

      if (!related)
         vlog_check_same_type(left, lmask, right, rmask);

      // Comparing strings, arrays or class handles gives a single bit
      if (result & TM_ARRAY && !(result & TM(DT_LOGIC)))
         result = TM(DT_BIT);
      else if (result & TM_CLASS)
         result = TM(DT_BIT);

      if ((binop == V_BINARY_CASE_EQ || binop == V_BINARY_CASE_NEQ)
          && (vlog_aggregate_has_real(lt, 0)
              || vlog_aggregate_has_real(rt, 0))) {
         // Case equality is not defined for real operands (table 11-1)
         // nor so for the real members of an aggregate (11.4.5)
         diag_t *d = pedantic_diag(vlog_loc(v));
         if (d != NULL) {
            diag_printf(d, "case equality is not allowed on an aggregate "
                        "with a real member");
            diag_hint(d, vlog_loc(v), "use %s instead",
                      binop == V_BINARY_CASE_EQ ? "==" : "!=");
            diag_emit(d);
         }
      }

      switch (binop) {
      case V_BINARY_LT:
      case V_BINARY_LEQ:
      case V_BINARY_GT:
      case V_BINARY_GEQ:
      case V_BINARY_LOG_EQ:
      case V_BINARY_LOG_NEQ:
      case V_BINARY_LOG_AND:
      case V_BINARY_LOG_OR:
         // The result of a relational, equality or logical operator is a
         // 1-bit integral value whatever the operand types (11.4.4,
         // 11.4.5, 11.4.7)
         if (!(result & TM_INTEGRAL))
            result = TM(DT_LOGIC) | (result & TM_CONST);
         break;
      default:
         break;
      }

      return result;
   }

   bool string_compare = false;
   if (!((lmask | rmask) & ~(TM(DT_STRING) | TM_INTEGRAL | TM_CONST))
       && ((lmask & TM(DT_STRING)) || (rmask & TM(DT_STRING)))) {
      switch (binop) {
      case V_BINARY_LOG_EQ:
      case V_BINARY_LOG_NEQ:
      case V_BINARY_CASE_EQ:
      case V_BINARY_CASE_NEQ:
      case V_BINARY_LT:
      case V_BINARY_LEQ:
      case V_BINARY_GT:
      case V_BINARY_GEQ:
         string_compare = true;
         break;
      default:
         break;
      }
   }

   if (relaxed_rules() && string_compare) {
      // Not allowed by table 11-1 but a character compared with a string is
      // converted to a string like in an assignment to a string (6.16)
      diag_t *w = diag_new(DIAG_WARN, vlog_loc(v));
      diag_printf(w, "comparison of an integral value with a string "
                  "converts it to a string");
      diag_emit(w);
      return TM(DT_BIT);
   }

   diag_t *d = diag_new(DIAG_ERROR, vlog_loc(v));
   diag_printf(d, "invalid operands for binary expression");
   diag_hint(d, vlog_loc(v), "have '%s' and '%s'", type_mask_str(lmask),
             type_mask_str(rmask));
   if (string_compare)
      diag_hint_relaxable(d);
   diag_emit(d);

   return TM_ERROR;
}

static type_mask_t vlog_check_unary(vlog_node_t v)
{
   type_mask_t tmask = vlog_check_expr(vlog_value(v));

   // See table 11-1 in 1800-2023 section 11.3 for allowed operand types
   type_mask_t allow = TM_ANY, result = tmask;
   switch (vlog_subkind(v)) {
   case V_UNARY_BITNEG:
   case V_UNARY_AND:
   case V_UNARY_OR:
   case V_UNARY_NAND:
   case V_UNARY_NOR:
   case V_UNARY_XOR:
   case V_UNARY_XNOR:
      allow = TM_INTEGRAL | TM_CONST;
      break;
   case V_UNARY_IDENTITY:
   case V_UNARY_NEG:
      allow = TM_INTEGRAL | TM_REAL | TM_CONST;
      break;
   case V_UNARY_NOT:
      allow = TM_INTEGRAL | TM_REAL | TM_CONST | TM_CLASS;
      if (tmask == TM_CLASS)
         result = TM_INTEGRAL;
      break;
   }

   if (tmask == TM_ERROR)
      return TM_ERROR;
   else if (tmask & allow)
      return result;

   diag_t *d = diag_new(DIAG_ERROR, vlog_loc(v));
   diag_printf(d, "invalid operands for unary expression");
   diag_hint(d, vlog_loc(v), "have '%s'", type_mask_str(tmask));
   diag_emit(d);

   return TM_ERROR;
}

static type_mask_t vlog_check_cond_expr(vlog_node_t v)
{
   type_mask_t vmask = vlog_check_expr(vlog_value(v));

   type_mask_t lmask = vlog_check_expr(vlog_left(v));
   type_mask_t rmask = vlog_check_expr(vlog_right(v));

   const type_mask_t common = lmask & rmask;
   if ((common & TM_CLASS) && !(common & TM_INTEGRAL))
      return TM_CLASS;   // Both could be integral if the types are not known
   else if ((common & TM_STRUCT) && !(common & TM_INTEGRAL))
      return TM_STRUCT;
   else if ((common & TM_UNION) && !(common & TM_INTEGRAL))
      return TM_UNION;
   else if ((common & TM(DT_STRING)) && !(common & TM_CONST))
      return TM(DT_STRING);
   else if (common & TM(DT_STRING)) {
      // Constant strings such as literals can be used as integral too
      return (common & (TM_INTEGRAL | TM(DT_STRING)))
         | (vmask & lmask & rmask & TM_CONST);
   }
   else if ((common & TM_ARRAY) && !(common & TM_INTEGRAL)) {
      // Both operands are unpacked arrays of the same type (11.4.11)
      return common & TM_ARRAY;
   }

   return TM_INTEGRAL | (vmask & lmask & rmask & TM_CONST);
}

static type_mask_t vlog_check_cast_call(vlog_node_t v)
{
   // $cast ( singular_variable_lvalue , singular_expression )

   const int nparams = vlog_params(v);
   if (nparams != 2) {
      error_at(vlog_loc(v), "$cast expects 2 arguments but has %d", nparams);
      return TM_ERROR;
   }

   vlog_node_t dest = vlog_param(v, 0), src = vlog_param(v, 1);
   const type_mask_t dmask = vlog_check_expr(dest);
   const type_mask_t smask = vlog_check_expr(src);

   vlog_check_variable_lvalue(dest, dest);

   if (dmask == TM_ERROR || smask == TM_ERROR)
      return TM(DT_INT);

   if (dmask & TM_CLASS) {
      // Casting between unrelated classes is allowed and simply fails
      if (!(smask & TM_CLASS))
         error_at(vlog_loc(src), "the source of $cast to a class handle must "
                  "be a class handle");
   }
   else if (smask & TM_CLASS)
      error_at(vlog_loc(src), "a class handle can only be cast to a class "
               "handle");
   else if (dmask == TM(DT_STRING) && (smask & (TM_INTEGRAL | TM(DT_STRING))))
      ;   // Converted as string'() does (6.24.2)
   else if ((dmask & TM_ARRAY) || (smask & TM_ARRAY))
      error_at(vlog_loc(dest), "sorry, $cast to or from this type is not "
               "supported");
   else if ((dmask & (TM_STRUCT | TM_UNION)) || (smask & (TM_STRUCT | TM_UNION)))
      error_at(vlog_loc(dest), "sorry, $cast to or from this type is not "
               "supported");

   return TM(DT_INT);
}

static bool vlog_is_type_query(vlog_node_t v)
{
   // $bits and the array query functions

   if (vlog_params(v) < 1)
      return false;
   else if (vlog_subkind(v) == V_SYSTF_BITS)
      return true;
   else if (vlog_subkind(v) != V_SYSTF_NONE)
      return false;

   static const char *const names[] = {
      "$size", "$left", "$right", "$low", "$high", "$increment",
      "$dimensions", "$unpacked_dimensions",
   };

   ident_t id = vlog_ident(v);
   for (int i = 0; i < ARRAY_LEN(names); i++) {
      if (id == ident_new(names[i]))
         return true;
   }

   return false;
}

static bool vlog_is_scope_name(vlog_node_t d)
{
   switch (vlog_kind(d)) {
   case V_MODULE:
   case V_PROGRAM:
   case V_PACKAGE:
   case V_MOD_INST:
   case V_INST_LIST:
   case V_INST_BODY:
   case V_GEN_BLOCK:
   case V_PRIMITIVE:
      return true;
   default:
      return false;
   }
}

static bool vlog_has_unpacked_union(vlog_node_t type, int depth)
{
   if (type == NULL || depth > 16)
      return false;

   switch (vlog_kind(type)) {
   case V_TYPE_DECL:
      return vlog_has_type(type)
         && vlog_has_unpacked_union(vlog_type(type), depth + 1);
   case V_UNION_DECL:
      return !(vlog_flags(type) & VLOG_F_PACKED);
   case V_STRUCT_DECL:
      {
         const int ndecls = vlog_decls(type);
         for (int i = 0; i < ndecls; i++) {
            vlog_node_t d = vlog_decl(type, i);
            if (vlog_has_type(d)
                && vlog_has_unpacked_union(vlog_type(d), depth + 1))
               return true;
         }
         return false;
      }
   case V_DATA_TYPE:
      switch (vlog_subkind(type)) {
      case DT_QUEUE:
      case DT_DYNARRAY:
      case DT_ASSOC:
         return vlog_has_type(type)
            && vlog_has_unpacked_union(vlog_type(type), depth + 1);
      default:
         return false;
      }
   default:
      return false;
   }
}

static bool vlog_check_countdrivers_target(vlog_node_t arg)
{
   if (vlog_kind(arg) == V_PART_SELECT || vlog_kind(arg) == V_MEMBER_REF)
      return false;

   int idx_count = 0;
   vlog_node_t base = arg;
   while (vlog_kind(base) == V_BIT_SELECT) {
      idx_count += vlog_params(base);
      base = vlog_value(base);
   }

   if (vlog_kind(base) != V_REF || !vlog_has_ref(base))
      return false;

   vlog_node_t d = vlog_ref(base);
   if (vlog_kind(d) == V_PORT_DECL && vlog_has_ref(d))
      d = vlog_ref(d);
   if (vlog_kind(d) != V_NET_DECL)
      return false;

   const int udims = vlog_unpacked_dims(base);
   if (idx_count < udims)
      return false;

   int pdims = 0;
   if (vlog_has_type(d)) {
      vlog_node_t dt = vlog_get_type(vlog_type(d));
      if (dt != NULL && vlog_kind(dt) == V_DATA_TYPE)
         pdims = vlog_ranges(dt);
      else if (dt != NULL && (vlog_kind(dt) == V_STRUCT_DECL
                              || vlog_kind(dt) == V_UNION_DECL))
         pdims = 1;
   }
   return (idx_count - udims) == pdims;
}

static type_mask_t vlog_check_sys_fcall(vlog_node_t v)
{
   ident_t id = vlog_ident(v);
   const int nparams = vlog_params(v);
   if (id == ident_new("$cast"))
      return vlog_check_cast_call(v);
   else if (id == ident_new("$__wait_order")) {
      if (in_final)
         error_at(vlog_loc(v), "wait_order inside a final block is illegal "
                  "as final procedures must not block");
      else if (in_function)
         error_at(vlog_loc(v), "statements that pass time are not allowed in a "
                  "function");
      else if (in_always_ff || in_always_comb)
         error_at(vlog_loc(v), "%s procedures cannot have blocking timing "
                  "controls", in_always_ff ? "always_ff" : "always_comb");
      else if (in_checker_initial)
         error_at(vlog_loc(v), "timing control is not allowed in an initial "
                  "procedure inside a checker");

      for (int i = 0; i < nparams; i++) {
         vlog_node_t arg = vlog_param(v, i);
         const type_mask_t amask = vlog_check_expr(arg);
         if (amask == TM_ERROR)
            continue;
         vlog_node_t base = arg;
         while (vlog_kind(base) == V_BIT_SELECT
                || vlog_kind(base) == V_PART_SELECT)
            base = vlog_value(base);
         if ((vlog_kind(base) == V_HIER_REF || vlog_kind(base) == V_MEMBER_REF)
             && !vlog_has_ref(base))
            continue;   // Hierarchical or virtual ref resolved at elaboration
         vlog_node_t type = vlog_get_type(arg);
         if (type != NULL && vlog_kind(type) == V_TYPE_DECL
             && !vlog_has_type(type))
            continue;   // Unbound type parameter resolved at elaboration
         if (vlog_unpacked_dims(arg) > 0 || type == NULL
             || vlog_kind(type) != V_DATA_TYPE
             || vlog_subkind(type) != DT_EVENT)
            error_at(vlog_loc(arg),
                     "argument to wait_order must be a named event");
      }
      return TM_INTEGRAL;
   }
   else if (id == ident_new("$isunbounded")) {
      if (nparams != 1)
         error_at(vlog_loc(v), "$isunbounded requires 1 argument but have %d",
                  nparams);
   }
   else if (id == ident_new("$countdrivers")) {
      if (nparams >= 1) {
         vlog_node_t arg0 = vlog_param(v, 0);
         if (!vlog_check_countdrivers_target(arg0))
            error_at(vlog_loc(arg0), "first argument of $countdrivers must be "
                     "a scalar net or bit-select of a net");
      }
      if (nparams >= 2 && (in_non_proc || in_sva_expr))
         error_at(vlog_loc(v), "cannot call $countdrivers with output "
                  "arguments outside a procedural context");
   }
   else if (id == ident_new("$random") || strncmp(istr(id), "$dist_", 6) == 0) {
      if (nparams >= 1) {
         vlog_node_t seed = vlog_param(v, 0);
         vlog_check_variable_lvalue(seed, seed);
         if (in_non_proc || in_sva_expr)
            error_at(vlog_loc(v), "cannot call %pQ with seed argument outside "
                     "a procedural context", id);
      }
   }
   else if ((in_non_proc || in_sva_expr)
            && (((id == ident_new("$ferror") || id == ident_new("$fgets")
                  || id == ident_new("$fread") || id == ident_new("$ungetc")
                  || id == ident_new("$value$plusargs")) && nparams >= 2)
                || ((id == ident_new("$sscanf") || id == ident_new("$fscanf"))
                    && nparams >= 3))) {
      error_at(vlog_loc(v), "cannot call %pQ with output arguments outside a "
               "procedural context", id);
   }
   else if (id == ident_new("$fread") && nparams >= 1) {
      vlog_node_t dst = vlog_param(v, 0);
      vlog_node_t dt = vlog_get_type(dst);
      if (dt != NULL
          && (vlog_kind(dt) == V_STRUCT_DECL || vlog_kind(dt) == V_UNION_DECL)
          && !(vlog_flags(dt) & VLOG_F_PACKED))
         error_at(vlog_loc(dst), "$fread target cannot be an unpacked struct "
                  "or union");
   }
   else if (id == ident_new("$coverage_control") && nparams >= 4) {
      vlog_node_t arg3 = vlog_param(v, 3);
      if (vlog_kind(arg3) != V_STRING && vlog_kind(arg3) != V_MOD_REF
          && vlog_kind(arg3) != V_HIER_REF) {
         vlog_node_t dt = vlog_get_type(arg3);
         const bool is_str = dt != NULL && vlog_kind(dt) == V_DATA_TYPE
            && vlog_subkind(dt) == DT_STRING;
         const bool is_scope = vlog_kind(arg3) == V_REF && vlog_has_ref(arg3)
            && vlog_is_scope_name(vlog_ref(arg3));
         if (!is_str && !is_scope)
            error_at(vlog_loc(arg3), "fourth argument of $coverage_control "
                     "must be a string or hierarchy scope");
      }
   }
   else if (id == ident_new("$sampled") && nparams == 1)
      return vlog_check_expr(vlog_param(v, 0)) & ~TM_CONST;
   else if (id == ident_new("$process_self"))
      return TM(DT_PROCESS) | TM_CLASS;
   else if (id == ident_new("$signed") || id == ident_new("$unsigned")
            || id == ident_new("$itor") || id == ident_new("$bitstoreal")
            || id == ident_new("$bitstoshortreal") || id == ident_new("$rtoi")
            || id == ident_new("$realtobits")
            || id == ident_new("$shortrealtobits")) {
      const bool allow_real = id == ident_new("$rtoi")
         || id == ident_new("$itor")
         || id == ident_new("$realtobits")
         || id == ident_new("$shortrealtobits");
      const bool ret_real = id == ident_new("$itor")
         || id == ident_new("$bitstoreal")
         || id == ident_new("$bitstoshortreal");
      const int nparams = vlog_params(v);
      type_mask_t mask = TM_CONST;
      if (nparams != 1) {
         error_at(vlog_loc(v), "%pQ requires 1 argument but have %d",
                  id, nparams);
         for (int i = 0; i < nparams; i++)
            (void)vlog_check_expr(vlog_param(v, i));
         return TM_ERROR;
      }
      vlog_node_t arg = vlog_param(v, 0);
      const type_mask_t amask = vlog_check_expr(arg);
      mask &= amask;
      const type_mask_t want = allow_real ? (TM_REAL | TM_INTEGRAL)
                                          : TM_INTEGRAL;
      if (amask != TM_ERROR
          && (vlog_unpacked_dims(arg) > 0 || !(amask & want))) {
         error_at(vlog_loc(arg), "argument to %pQ must be %s expression",
                  id, allow_real ? "a real or integral" : "an integral");
         return TM_ERROR;
      }
      return (ret_real ? TM_REAL : TM_INTEGRAL) | (TM_CONST & mask);
   }
   else if (id == ident_new("$countbits") || id == ident_new("$countones")
            || id == ident_new("$onehot") || id == ident_new("$onehot0")
            || id == ident_new("$isunknown")) {
      const int nparams = vlog_params(v);
      for (int i = 0; i < nparams; i++) {
         vlog_node_t arg = vlog_param(v, i);
         const type_mask_t amask = vlog_check_expr(arg);
         if (i == 0 && amask != TM_ERROR) {
            const bool is_unpacked = vlog_unpacked_dims(arg) > 0;
            if (is_unpacked || !(amask & TM_INTEGRAL))
               error_at(vlog_loc(arg), "argument to %pQ must be a bit vector",
                        id);
         }
      }
      return TM_INTEGRAL;
   }

   if (vlog_is_type_query(v)) {
      // The argument is an expression or a data type (20.6.2, 20.7)
      vlog_node_t arg = vlog_param(v, 0);
      if (vlog_kind(arg) == V_REF && vlog_has_ref(arg)
          && vlog_is_scope_name(vlog_ref(arg))) {
         error_at(vlog_loc(arg), "argument of %pQ must be an expression or a "
                  "data type but %pQ is the name of a scope", id,
                  vlog_ident(arg));
         return TM_ERROR;
      }
      else if (vlog_kind(arg) == V_HIER_REF
               && vlog_ident(arg) == ident_new("$self")) {
         vlog_node_t mr = vlog_value(arg);
         if (mr != NULL && vlog_kind(mr) == V_MOD_REF && vlog_has_ref(mr)) {
            vlog_node_t d = vlog_ref(mr);
            if ((vlog_kind(d) == V_MOD_INST || vlog_kind(d) == V_IFACE_PORT)
                && (vlog_ranges(d) == 0 || vlog_has_value(mr))) {
               error_at(vlog_loc(arg), "argument of %pQ cannot be a scalar or "
                        "hierarchical instance", id);
               return TM_ERROR;
            }
         }
      }

      if (vlog_subkind(v) == V_SYSTF_BITS) {
         vlog_node_t bt = vlog_get_type(arg);
         if (bt != NULL && (vlog_has_unpacked_union(bt, 0)
                            || vlog_aggregate_has_real(bt, 0))) {
            error_at(vlog_loc(arg), "argument to $bits must be a bit-stream "
                     "type");
            return TM_ERROR;
         }
      }
   }

   type_mask_t mask = vlog_check_systf_params(v);
   vlog_check_format_call(v);
   vlog_check_scanf_call(v);

   // These return a string which can also be assigned to an integral
   if (vlog_is_sformatf(vlog_ident(v))
       || vlog_ident(v) == ident_new("$typename"))
      return TM_INTEGRAL | TM(DT_STRING);

   // See 1800-2023 section 11.2.1 for list of constant system functions
   switch (vlog_subkind(v)) {
   case V_SYSTF_CLOG2:
   case V_SYSTF_SIGNED:
   case V_SYSTF_UNSIGNED:
   case V_SYSTF_RTOI:
   case V_SYSTF_FLOOR:
      return TM_INTEGRAL | (TM_CONST & mask);
   case V_SYSTF_SQRT:
   case V_SYSTF_CEIL:
   case V_SYSTF_MATH:
      return TM_REAL | (TM_CONST & mask);
   default:
      return TM_INTEGRAL;
   }
}

static void vlog_check_ctor_args(vlog_node_t v, vlog_node_t class)
{
   // A class without a constructor has one which takes no arguments

   vlog_check_arg_order(v);

   const int nparams = vlog_params(v);
   for (int i = 0; i < nparams; i++) {
      if (vlog_kind(vlog_param(v, i)) == V_NAMED_ARG)
         return;
   }

   vlog_node_t ctor = NULL;
   const int ndecls = vlog_decls(class);
   for (int i = 0; i < ndecls && ctor == NULL; i++) {
      vlog_node_t d = vlog_decl(class, i);
      if (vlog_kind(d) == V_CONSTRUCTOR)
         ctor = d;
   }

   const int nports = ctor != NULL ? vlog_params(ctor) : 0;

   int minargs = 0;
   for (int i = 0; i < nports; i++) {
      if (!vlog_has_value(vlog_param(ctor, i)))
         minargs = i + 1;
   }

   if (nparams > nports || nparams < minargs) {
      diag_t *d = diag_new(DIAG_ERROR, vlog_loc(v));
      diag_printf(d, "constructor of class %pQ expects %s%d argument%s but "
                  "have %d", vlog_ident(class),
                  minargs < nports ? "at most " : "", nports,
                  nports != 1 ? "s" : "", nparams);
      if (ctor != NULL)
         diag_hint(d, vlog_loc(ctor), "constructor declared here");
      diag_emit(d);
   }
}

static type_mask_t vlog_check_class_new(vlog_node_t v)
{
   const int nparams = vlog_params(v);
   for (int i = 0; i < nparams; i++)
      vlog_check_expr(vlog_param(v, i));

   if (vlog_has_value(v)) {
      // The operand of a shallow copy is an object handle (8.12)
      vlog_node_t src = vlog_value(v);
      (void)vlog_check_expr(src);
      vlog_node_t ref = vlog_kind(src) == V_REF && vlog_has_ref(src)
         ? vlog_ref(src) : NULL;
      if (ref != NULL && (vlog_kind(ref) == V_CLASS_DECL
                          || vlog_kind(ref) == V_TYPE_DECL)) {
         diag_t *d = diag_new(DIAG_ERROR, vlog_loc(src));
         diag_printf(d, "%pQ is a type but new must be followed by an "
                     "object handle to copy or by constructor arguments",
                     vlog_ident(ref));
         diag_hint(d, NULL, "the class of the new object is the type of "
                   "the target, or use %s::new", istr(vlog_ident(ref)));
         diag_emit(d);
         return TM_ERROR;
      }
   }

   if (vlog_has_type(v) && vlog_kind(vlog_type(v)) == V_DATA_TYPE
       && vlog_subkind(vlog_type(v)) == DT_PROCESS) {
      error_at(vlog_loc(v), "a process cannot be created with new");
      return TM_ERROR;
   }

   if (vlog_has_type(v) && vlog_kind(vlog_type(v)) == V_DATA_TYPE)
      return get_type_mask(vlog_type(v));   // Mailbox

   if (vlog_has_type(v)) {
      vlog_node_t class = vlog_get_type(vlog_type(v));
      if (class != NULL && vlog_kind(class) == V_CLASS_DECL
          && (vlog_flags(class) & VLOG_F_VIRTUAL) && !vlog_has_value(v))
         error_at(vlog_loc(v), "cannot create an instance of %s class %pQ",
                  (vlog_flags(class) & VLOG_F_INTERFACE) ? "interface"
                  : "virtual", vlog_ident(class));
      else if (class != NULL && vlog_kind(class) == V_CLASS_DECL
               && !vlog_has_value(v)) {
         vlog_check_ctor_args(v, class);
         vlog_node_t ctor_owner = NULL;
         vlog_node_t ctor = vlog_find_class_ctor(class, &ctor_owner);
         if (ctor != NULL && !vlog_can_access_member(ctor_owner, ctor))
            error_at(vlog_loc(v), "cannot create instance of class %pQ because "
                     "its constructor is declared '%s'", vlog_ident(class),
                     (vlog_flags(ctor) & VLOG_F_LOCAL) ? "local" : "protected");
      }
   }

   return TM_CLASS;
}

static type_mask_t vlog_check_pattern_expr_ex(vlog_node_t v, bool sized_dyn);

static type_mask_t vlog_check_dynamic_new(vlog_node_t v)
{
   vlog_check_expr(vlog_left(v));

   if (vlog_has_value(v)) {
      vlog_node_t init = vlog_value(v);
      if (vlog_kind(init) == V_PATTERN_EXPR)
         vlog_check_pattern_expr_ex(init, true);
      else
         vlog_check_expr(init);
   }

   return get_type_mask(vlog_type(v));
}

static type_mask_t vlog_check_op_assign(vlog_node_t v)
{
   vlog_node_t target = vlog_target(v);
   type_mask_t tmask = vlog_check_expr(target);

   vlog_check_variable_lvalue(target, target);

   vlog_node_t val = vlog_value(v);
   type_mask_t rmask = vlog_check_expr(val);

   if (vlog_subkind(v) != V_ASSIGN_EQUALS && tmask != TM_ERROR
       && rmask != TM_ERROR) {
      if (vlog_unpacked_dims(target) > 0 || vlog_unpacked_dims(val) > 0)
         error_at(vlog_loc(v), "compound assignment cannot be used with an "
                  "unpacked array");

      switch (vlog_subkind(v)) {
      case V_ASSIGN_MOD:
      case V_ASSIGN_AND:
      case V_ASSIGN_OR:
      case V_ASSIGN_XOR:
      case V_ASSIGN_SHIFT_LL:
      case V_ASSIGN_SHIFT_RL:
      case V_ASSIGN_SHIFT_LA:
      case V_ASSIGN_SHIFT_RA:
         if (((tmask & TM_REAL) && !(tmask & TM_INTEGRAL))
             || ((rmask & TM_REAL) && !(rmask & TM_INTEGRAL)))
            error_at(vlog_loc(v), "invalid real operand to compound "
                     "assignment");
         break;
      default:
         break;
      }
   }

   vlog_node_t ttype = vlog_get_type(target);
   if (ttype != NULL && vlog_kind(ttype) == V_ENUM_DECL) {
      if (vlog_subkind(v) != V_ASSIGN_EQUALS)
         error_at(vlog_loc(v), "an arithmetic assignment cannot be used with "
                  "a variable of enumeration type");
      else
         vlog_check_enum_value(target, val);
   }

   return tmask;
}

static type_mask_t vlog_check_prefix_postfix(vlog_node_t v)
{
   vlog_node_t target = vlog_target(v);
   type_mask_t tmask = vlog_check_expr(target);

   vlog_check_variable_lvalue(target, target);

   return tmask;
}

static type_mask_t vlog_check_min_typ_max(vlog_node_t v)
{
   vlog_check_expr(vlog_left(v));
   vlog_check_expr(vlog_right(v));
   return vlog_check_expr(vlog_value(v));
}

static type_mask_t vlog_check_pattern_expr_ex(vlog_node_t v, bool sized_dyn)
{
   if (!vlog_has_type(v)) {
      if (error_count() == 0) {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++) {
            vlog_node_t item = vlog_param(v, i);
            if (vlog_kind(item) == V_PATTERN_ITEM && vlog_has_right(item))
               (void)vlog_check_expr(vlog_right(item));
         }
         return TM_ANY;
      }
      return TM_ERROR;
   }

   vlog_node_t type = vlog_type(v);
   const bool deferred_tp = vlog_uses_typeparam(type);
   vlog_node_t bt = vlog_get_type(type);
   const bool assoc = vlog_is_assoc_type(bt);
   const bool unsized_arr = !deferred_tp && !sized_dyn && bt != NULL
      && vlog_kind(bt) == V_DATA_TYPE
      && (vlog_subkind(bt) == DT_QUEUE
          || (vlog_subkind(bt) == DT_DYNARRAY && vlog_ranges(bt) == 0));
   const bool is_struct = bt != NULL
      && (vlog_kind(bt) == V_STRUCT_DECL || vlog_kind(bt) == V_UNION_DECL);

   bool seen_pos = false, seen_keyed = false, seen_default = false;
   const int nparams = vlog_params(v);
   int64_t total_items = 0;
   const int64_t max_items = 1 << 24;
   for (int i = 0; i < nparams; i++) {
      vlog_node_t item = vlog_param(v, i);
      if (vlog_kind(item) != V_PATTERN_ITEM)
         continue;

      const int subk = vlog_subkind(item);
      if (subk == 1) {
         if (seen_default)
            error_at(vlog_loc(item), "duplicate default item in assignment "
                     "pattern");
         seen_default = true;
      }
      else if (subk == 3)
         seen_keyed = true;
      else if (subk == 2) {
         seen_pos = true;
         if (vlog_has_left(item)) {
            vlog_node_t count = vlog_left(item);
            const type_mask_t cmask = vlog_check_expr(count);
            vlog_node_t cnode = count;
            for (int depth = 0; depth < 8 && vlog_kind(cnode) == V_REF
                    && vlog_has_ref(cnode)
                    && (vlog_kind(vlog_ref(cnode)) == V_LOCALPARAM
                        || vlog_kind(vlog_ref(cnode)) == V_PARAM_DECL)
                    && vlog_has_value(vlog_ref(cnode)); depth++)
               cnode = vlog_value(vlog_ref(cnode));

            int64_t rep;
            if (cmask != TM_ERROR && !(cmask & TM_CONST))
               error_at(vlog_loc(count), "assignment pattern replication count "
                        "must be a constant expression");
            else if (vlog_kind(cnode) == V_NUMBER
                     && !number_is_defined(vlog_number(cnode)))
               error_at(vlog_loc(count), "assignment pattern replication count "
                        "must not contain x or z");
            else if (vlog_get_const(count, &rep)) {
               if (rep <= 0)
                  error_at(vlog_loc(count), "assignment pattern replication "
                           "count must be positive");
               else if (rep > max_items)
                  error_at(vlog_loc(count), "assignment pattern replication "
                           "count %"PRIi64" exceeds maximum of %"PRIi64,
                           rep, max_items);
               else if (vlog_has_right(item)) {
                  const int64_t inner = vlog_params(vlog_right(item));
                  if (inner > 0 && rep > (max_items - total_items) / inner) {
                     error_at(vlog_loc(item), "assignment pattern has too many "
                              "elements");
                     total_items = max_items + 1;
                  }
                  else
                     total_items += rep * inner;
               }
            }
         }
      }
      else {
         if (total_items < max_items)
            total_items++;
         else if (total_items == max_items) {
            error_at(vlog_loc(item), "assignment pattern has too many elements");
            total_items = max_items + 1;
         }

         if (subk == 0) {
            if (vlog_has_left(item)) {
               seen_keyed = true;
               if (!assoc) {
                  vlog_node_t key = vlog_left(item);
                  bool is_field = false;
                  if ((is_struct || deferred_tp) && vlog_kind(key) == V_REF) {
                     if (!vlog_has_ref(key))
                        is_field = true;
                     else if (is_struct) {
                        vlog_node_t ref = vlog_ref(key);
                        const int ndecls = vlog_decls(bt);
                        for (int j = 0; j < ndecls; j++) {
                           if (vlog_decl(bt, j) == ref) {
                              is_field = true;
                              break;
                           }
                        }
                     }
                  }

                  if (!is_field) {
                     const type_mask_t kmask = vlog_check_expr(key);
                     if (kmask != TM_ERROR && !(kmask & TM_CONST))
                        error_at(vlog_loc(key), "array assignment pattern key must "
                                 "be a constant expression");
                     else if (kmask != TM_ERROR && !(kmask & TM_INTEGRAL))
                        error_at(vlog_loc(key), "array assignment pattern key must "
                                 "be an integral constant expression");
                  }
               }
            }
            else
               seen_pos = true;
         }
      }

      if (vlog_has_right(item)) {
         vlog_node_t rhs = vlog_right(item);
         if (subk == 2 && vlog_kind(rhs) == V_PATTERN_EXPR) {
            const int nr = vlog_params(rhs);
            for (int j = 0; j < nr; j++) {
               vlog_node_t ri = vlog_param(rhs, j);
               if (vlog_has_right(ri)
                   && vlog_kind(vlog_right(ri)) == V_PATTERN_EXPR)
                  (void)vlog_check_pattern_expr_ex(vlog_right(ri), false);
            }
         }
         else if (vlog_kind(rhs) == V_PATTERN_EXPR)
            (void)vlog_check_pattern_expr_ex(rhs, false);
      }
   }

   if (seen_pos && seen_keyed)
      error_at(vlog_loc(v), "cannot mix positional and keyed items in "
               "assignment pattern");
   else if (unsized_arr && seen_default && !seen_keyed)
      error_at(vlog_loc(v), "default item without an index key is not allowed "
               "in a dynamic array or queue assignment pattern");

   return deferred_tp ? ~TM_CONST : get_type_mask(type);
}

static type_mask_t vlog_check_pattern_expr(vlog_node_t v)
{
   return vlog_check_pattern_expr_ex(v, false);
}

static bool vlog_sem_is_subclass(vlog_node_t c, vlog_node_t base)
{
   for (;; c = vlog_ref(c)) {
      if (c == base)
         return true;
      else if (vlog_ident(c) == vlog_ident(base)
               && ident_runtil(vlog_ident(c), '$') != vlog_ident(c))
         return true;   // Same specialisation declared in another scope

      const unsigned nifaces = vlog_class_ifaces(c);
      for (unsigned i = 0; i < nifaces; i++) {
         if (vlog_sem_is_subclass(vlog_class_iface(c, i), base))
            return true;
      }

      if (!vlog_has_ref(c))
         return false;
   }
}

static type_mask_t vlog_check_cast(vlog_node_t v)
{
   if (vlog_subkind(v) == V_CAST_TYPEREF)
      return TM(DT_INT);
   else if (vlog_subkind(v) == V_CAST_TYPE) {
      vlog_node_t val = vlog_value(v);
      const type_mask_t smask = vlog_check_expr(val);
      const type_mask_t dmask = get_type_mask(vlog_type(v));
      if ((dmask & TM_REAL) && smask != TM_ERROR) {
         const bool is_unpacked = vlog_unpacked_dims(val) > 0;
         if (is_unpacked || !(smask & (TM_INTEGRAL | TM_REAL)))
            error_at(vlog_loc(v), "cannot cast %s to '%s'",
                     is_unpacked ? "an unpacked array" : type_mask_str(smask),
                     type_mask_str(dmask));
      }
      else if (smask != TM_ERROR && dmask != TM_ERROR) {
         vlog_node_t dt = vlog_get_type(vlog_type(v));
         vlog_node_t st = vlog_get_type(val);
         const bool dest_cls = dt != NULL && vlog_kind(dt) == V_CLASS_DECL;
         const bool src_cls = st != NULL && vlog_kind(st) == V_CLASS_DECL;
         if (dest_cls) {
            if (vlog_kind(val) == V_NULL)
               ;
            else if (!src_cls) {
               if (!(smask & TM_CLASS))
                  error_at(vlog_loc(v), "cannot cast %s to class %pQ",
                           type_mask_str(smask), vlog_ident(dt));
            }
            else if (!vlog_sem_is_subclass(st, dt))
               error_at(vlog_loc(v), "cannot statically cast class %pQ to "
                        "incompatible class %pQ",
                        vlog_ident(st), vlog_ident(dt));
         }
         else if (src_cls && vlog_kind(val) != V_NULL)
            error_at(vlog_loc(v), "cannot cast class %pQ to '%s'",
                     vlog_ident(st), type_mask_str(dmask));
      }
      return dmask;
   }

   vlog_node_t width = vlog_left(v);
   const type_mask_t wmask = vlog_check_expr(width);

   // The width of a size cast must be positive (6.24.1)
   int64_t size;
   if (vlog_stable_const(width, &size) && size <= 0)
      error_at(vlog_loc(width), "the width of a size cast must be positive "
               "but is %"PRIi64, size);

   const type_mask_t vmask = vlog_check_expr(vlog_value(v));
   if (vmask == TM_ERROR)
      return TM_ERROR;

   if ((vlog_subkind(v) == V_CAST_WIDTH || vlog_subkind(v) == V_CAST_SIGN)
       && ((!(vmask & (TM_INTEGRAL | TM_REAL)))
           || vlog_unpacked_dims(vlog_value(v)) > 0))
      error_at(vlog_loc(v), "cannot change width or signedness of "
               "non-integral expression");

   return TM_INTEGRAL | (wmask & vmask & TM_CONST);
}

static void vlog_check_cons_items(vlog_node_t v);

static void vlog_check_integral(vlog_node_t v, const char *what)
{
   const type_mask_t tmask = vlog_check_expr(v);
   if (tmask == TM_ERROR || (tmask & TM_INTEGRAL))
      return;

   diag_t *d = diag_new(DIAG_ERROR, vlog_loc(v));
   diag_printf(d, "%s must have an integral type", what);
   diag_hint(d, vlog_loc(v), "have '%s'", type_mask_str(tmask));
   diag_emit(d);
}

static vlog_node_t vlog_real_operand(vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_BINARY:
      if (vlog_is_real(vlog_left(v)))
         return vlog_left(v);
      else if (vlog_is_real(vlog_right(v)))
         return vlog_right(v);
      else {
         vlog_node_t r = vlog_real_operand(vlog_left(v));
         return r ?: vlog_real_operand(vlog_right(v));
      }
   case V_UNARY:
      if (vlog_is_real(vlog_value(v)))
         return vlog_value(v);
      return vlog_real_operand(vlog_value(v));
   default:
      return NULL;
   }
}

static void vlog_check_cons_integral(vlog_node_t v, const char *what)
{
   // Constraint expressions may only use integral operands (18.3)
   const type_mask_t tmask = vlog_check_expr(v);
   if (tmask == TM_ERROR)
      return;

   vlog_node_t real = vlog_is_real(v) ? v : vlog_real_operand(v);
   if (real != NULL) {
      // Real operands are allowed since IEEE 1800-2023
      diag_t *d = diag_new(DIAG_ERROR, vlog_loc(v));
      diag_printf(d, "sorry, real operands in a %s are not supported", what);
      diag_hint(d, vlog_loc(real), "operand has type 'real'");
      diag_emit(d);
   }
   else if (!(tmask & TM_INTEGRAL)) {
      diag_t *d = diag_new(DIAG_ERROR, vlog_loc(v));
      diag_printf(d, "%s must have an integral type", what);
      diag_hint(d, vlog_loc(v), "have '%s'", type_mask_str(tmask));
      diag_emit(d);
   }
}

static type_mask_t vlog_check_inside(vlog_node_t v)
{
   // A real or string value is compared with each item
   const type_mask_t vmask = vlog_check_expr(vlog_value(v));
   const type_mask_t scalar = TM_REAL | TM(DT_STRING);
   bool is_scalar = vmask != TM_ERROR && !(vmask & TM_INTEGRAL)
      && (vmask & scalar);

   // A class handle is compared with handles or arrays of them
   bool is_handle = vmask != TM_ERROR && !(vmask & TM_INTEGRAL)
      && (vmask & TM_CLASS) && !(vmask & scalar);
   const int nparams = vlog_params(v);
   type_mask_t *masks LOCAL = xcalloc_array(nparams + 1, sizeof(type_mask_t));
   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(v, i);
      if (vlog_kind(p) == V_INSIDE_RANGE)
         is_handle = false;
      else {
         masks[i] = vlog_check_expr(p);
         is_handle = is_handle && (masks[i] == TM_ERROR
            || (masks[i] & (TM_CLASS | TM(DT_DYNARRAY) | TM(DT_QUEUE))));
      }
   }

   is_scalar |= is_handle;

   if (vmask != TM_ERROR && !is_scalar && !(vmask & TM_INTEGRAL)) {
      diag_t *d = diag_new(DIAG_ERROR, vlog_loc(vlog_value(v)));
      diag_printf(d, "expression before inside must have an integral type");
      diag_hint(d, vlog_loc(vlog_value(v)), "have '%s'", type_mask_str(vmask));
      diag_emit(d);
   }

   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(v, i);
      if (vlog_kind(p) == V_INSIDE_RANGE) {
         if (is_scalar) {
            vlog_check_expr(vlog_left(p));
            vlog_check_expr(vlog_right(p));
         }
         else {
            const type_mask_t lm = vlog_check_expr(vlog_left(p));
            const type_mask_t rm = vlog_check_expr(vlog_right(p));
            if (lm != TM_ERROR && !(lm & (TM_INTEGRAL | TM_REAL)))
               vlog_check_integral(vlog_left(p), "range bound");
            if (rm != TM_ERROR && !(rm & (TM_INTEGRAL | TM_REAL)))
               vlog_check_integral(vlog_right(p), "range bound");
         }
         continue;
      }

      const type_mask_t tmask = masks[i];
      if (tmask != TM_ERROR && !is_scalar
          && !(tmask & (TM_INTEGRAL | TM(DT_DYNARRAY) | TM(DT_QUEUE)))) {
         diag_t *d = diag_new(DIAG_ERROR, vlog_loc(p));
         diag_printf(d, "inside set item must be integral or an array");
         diag_hint(d, vlog_loc(p), "have '%s'", type_mask_str(tmask));
         diag_emit(d);
      }
   }

   return TM(DT_BIT);
}

static void vlog_find_randc_cb(vlog_node_t v, void *ctx)
{
   switch (vlog_kind(v)) {
   case V_REF:
   case V_MEMBER_REF:
      if (vlog_has_ref(v)) {
         vlog_node_t decl = vlog_ref(v);
         if (vlog_kind(decl) == V_VAR_DECL && (vlog_flags(decl) & VLOG_F_RANDC))
            *(vlog_node_t *)ctx = decl;
      }
      break;
   default:
      break;
   }
}

static void vlog_check_no_randc(vlog_node_t expr, const char *what)
{
   vlog_node_t randc = NULL;
   vlog_visit(expr, vlog_find_randc_cb, &randc);

   if (randc != NULL)
      error_at(vlog_loc(expr), "randc variable %pQ cannot be used %s",
               vlog_ident(randc), what);
}

static void vlog_check_pattern(vlog_node_t v)
{
   switch (vlog_subkind(v)) {
   case V_PAT_CONST:
      (void)vlog_check_expr(vlog_value(v));
      break;
   case V_PAT_TAGGED:
   case V_PAT_STRUCT:
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            vlog_check_pattern(vlog_param(v, i));
      }
      break;
   default:
      break;
   }
}

static type_mask_t vlog_check_dist(vlog_node_t v)
{
   vlog_check_integral(vlog_value(v), "expression before dist");
   vlog_check_no_randc(vlog_value(v), "in a dist constraint");

   const int nparams = vlog_params(v);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(v, i);
      vlog_check_integral(vlog_left(p), "dist value");
      if (vlog_has_right(p))
         vlog_check_integral(vlog_right(p), "dist range bound");
      vlog_check_integral(vlog_delay(p), "dist weight");
   }

   return TM(DT_BIT);
}

static vlog_node_t active_randomize_call = NULL;

static bool vlog_is_randomize_arg(vlog_node_t decl)
{
   if (active_randomize_call == NULL)
      return false;
   const int nparams = vlog_params(active_randomize_call);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(active_randomize_call, i);
      if (vlog_kind(p) == V_REF && vlog_has_ref(p) && vlog_ref(p) == decl)
         return true;
   }
   return false;
}

static void vlog_check_rand_target(vlog_node_t e, const char *what,
                                   bool allow_randc)
{
   if (e == NULL)
      return;

   switch (vlog_kind(e)) {
   case V_CONCAT:
      for (int i = 0; i < vlog_params(e); i++)
         vlog_check_rand_target(vlog_param(e, i), what, allow_randc);
      return;
   case V_BIT_SELECT:
   case V_PART_SELECT:
      vlog_check_rand_target(vlog_value(e), what, allow_randc);
      return;
   case V_METHOD_CALL:
      if (vlog_subkind(e) == V_METHOD_SIZE) {
         vlog_check_rand_target(vlog_value(e), what, allow_randc);
         return;
      }
      break;
   case V_REF:
      if (vlog_has_ref(e)) {
         vlog_node_t d = vlog_ref(e);
         if (vlog_kind(d) == V_VAR_DECL) {
            const vlog_flags_t rmask = allow_randc
               ? (VLOG_F_RAND | VLOG_F_RANDC) : VLOG_F_RAND;
            vlog_node_t dt = vlog_get_type(d);
            if (!(vlog_flags(d) & rmask) && !vlog_is_randomize_arg(d))
               error_at(vlog_loc(e), "target %pQ of '%s' constraint must be "
                        "a random variable", vlog_ident(d), what);
            else if (dt != NULL && vlog_kind(dt) == V_CLASS_DECL)
               error_at(vlog_loc(e), "target %pQ of '%s' constraint cannot be "
                        "a class handle", vlog_ident(d), what);
            return;
         }
      }
      return;
   case V_MEMBER_REF:
      {
         if (vlog_kind(vlog_value(e)) == V_THIS
             && (vlog_flags(vlog_value(e)) & VLOG_F_CALLER)) {
            error_at(vlog_loc(e), "target of '%s' constraint must be a "
                     "random variable", what);
            return;
         }
         vlog_node_t mdecl = vlog_member_decl(e);
         vlog_node_t ptype = vlog_get_type(vlog_value(e));
         if (mdecl != NULL && vlog_kind(mdecl) == V_VAR_DECL && ptype != NULL
             && vlog_kind(ptype) == V_CLASS_DECL) {
            const vlog_flags_t rmask = allow_randc
               ? (VLOG_F_RAND | VLOG_F_RANDC) : VLOG_F_RAND;
            if (!(vlog_flags(mdecl) & rmask) && !vlog_is_randomize_arg(mdecl))
               error_at(vlog_loc(e), "target %pQ of '%s' constraint must "
                        "be a random variable", vlog_ident(mdecl), what);
            return;
         }
         vlog_check_rand_target(vlog_value(e), what, allow_randc);
         return;
      }
   default:
      break;
   }
}

static void vlog_check_cons_no_string(vlog_node_t e)
{
   if (e == NULL)
      return;

   switch (vlog_kind(e)) {
   case V_REF:
   case V_MEMBER_REF:
      {
         if (vlog_kind(e) == V_REF && vlog_has_ref(e)
             && vlog_kind(vlog_ref(e)) == V_LOCAL_DECL)
            break;
         vlog_node_t dt = vlog_get_type(e);
         if (dt != NULL && vlog_kind(dt) == V_DATA_TYPE
             && vlog_subkind(dt) == DT_STRING)
            error_at(vlog_loc(e), "'string' type is not allowed in a "
                     "constraint expression");
      }
      break;
   case V_BINARY:
      vlog_check_cons_no_string(vlog_left(e));
      vlog_check_cons_no_string(vlog_right(e));
      break;
   case V_UNARY:
      vlog_check_cons_no_string(vlog_value(e));
      break;
   case V_COND_EXPR:
      vlog_check_cons_no_string(vlog_value(e));
      vlog_check_cons_no_string(vlog_left(e));
      vlog_check_cons_no_string(vlog_right(e));
      break;
   case V_BIT_SELECT:
      {
         vlog_node_t base = vlog_value(e);
         vlog_check_cons_no_string(base);
         vlog_node_t bt = vlog_get_type(base);
         const bool is_assoc = bt != NULL && vlog_kind(bt) == V_DATA_TYPE
            && vlog_subkind(bt) == DT_ASSOC;
         if (!is_assoc) {
            for (int i = 0; i < vlog_params(e); i++)
               vlog_check_cons_no_string(vlog_param(e, i));
         }
      }
      break;
   case V_INSIDE_RANGE:
      vlog_check_cons_no_string(vlog_left(e));
      vlog_check_cons_no_string(vlog_right(e));
      break;
   default:
      break;
   }
}

static void vlog_check_cons_unique(vlog_node_t v)
{
   const int nparams = vlog_params(v);
   bool have_shape = false;
   unsigned first_bits = 0;
   bool first_signed = false, first_4state = false;

   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(v, i);
      (void)vlog_check_expr(p);

      if (vlog_kind(p) == V_NUMBER || vlog_kind(p) == V_REAL
          || vlog_kind(p) == V_STRING) {
         error_at(vlog_loc(p), "unique constraint item must be a variable");
         continue;
      }
      if (vlog_kind(p) == V_REF && vlog_has_ref(p)) {
         vlog_kind_t rk = vlog_kind(vlog_ref(p));
         if (rk == V_PARAM_DECL || rk == V_LOCALPARAM || rk == V_ENUM_NAME) {
            error_at(vlog_loc(p), "unique constraint cannot contain constant "
                     "%pQ", vlog_ident(vlog_ref(p)));
            continue;
         }
      }

      unsigned bits = 0;
      bool is_signed = false, is_4state = false;
      if (vlog_kind(p) == V_PART_SELECT) {
         bits = vlog_width(p);
         is_signed = false;
         is_4state = vlog_is_four_state(p);
      }
      else {
         vlog_node_t et = vlog_get_type(p);
         while (et != NULL && vlog_kind(et) == V_DATA_TYPE
                && (vlog_subkind(et) == DT_DYNARRAY
                    || vlog_subkind(et) == DT_QUEUE
                    || vlog_subkind(et) == DT_ASSOC)
                && vlog_has_type(et))
            et = vlog_get_type(vlog_type(et));

         if (et != NULL && !vlog_uses_typeparam(et)
             && vlog_known_before_elab(et)) {
            const type_mask_t tm = get_type_mask(et);
            if (tm & TM_INTEGRAL) {
               if (vlog_kind(p) == V_BIT_SELECT) {
                  bits = vlog_width(p);
                  is_signed = vlog_is_signed(p);
                  is_4state = vlog_is_four_state(p);
               }
               else {
                  bits = vlog_size(et);
                  is_signed = vlog_is_signed(et);
                  is_4state = vlog_is_four_state(et);
               }
            }
         }
      }

      if (bits > 0) {
         if (!have_shape) {
            have_shape = true;
            first_bits = bits;
            first_signed = is_signed;
            first_4state = is_4state;
         }
         else if (bits != first_bits || is_signed != first_signed
                  || is_4state != first_4state) {
            error_at(vlog_loc(p), "items in a unique constraint must have "
                     "equivalent types");
         }
      }
   }
}

static void vlog_check_cons_item(vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_CONS_EXPR:
      if (vlog_flags(v) & VLOG_F_DISABLE) {
         vlog_node_t value = vlog_value(v);
         (void)vlog_check_expr(value);

         switch (vlog_kind(value)) {
         case V_REF:
         case V_MEMBER_REF:
         case V_BIT_SELECT:
            vlog_check_rand_target(value, "disable soft", true);
            break;
         case V_METHOD_CALL:
            if (vlog_subkind(value) == V_METHOD_SIZE) {
               vlog_check_rand_target(value, "disable soft", true);
               break;
            }
            // Fall-through
         default:
            error_at(vlog_loc(value), "the operand of disable soft must be "
                     "a random variable");
            break;
         }
         break;
      }

      vlog_check_cons_integral(vlog_value(v), "constraint expression");
      vlog_check_cons_no_string(vlog_value(v));
      if ((vlog_flags(v) & VLOG_F_SOFT) && vlog_kind(vlog_value(v)) == V_DIST)
         error_at(vlog_loc(v), "soft constraint cannot be used with dist");
      else if (vlog_flags(v) & VLOG_F_SOFT)
         vlog_check_no_randc(vlog_value(v), "in a soft constraint");
      break;
   case V_CONS_IMPLY:
      vlog_check_cons_integral(vlog_value(v), "implication condition");
      vlog_check_cons_no_string(vlog_value(v));
      vlog_check_cons_items(v);
      break;
   case V_CONS_IF:
      vlog_check_cons_integral(vlog_value(v), "condition");
      vlog_check_cons_no_string(vlog_value(v));
      vlog_check_cons_item(vlog_left(v));
      if (vlog_has_right(v))
         vlog_check_cons_item(vlog_right(v));
      break;
   case V_CONS_BLOCK:
      vlog_check_cons_items(v);
      break;
   case V_CONS_FOREACH:
      (void)vlog_check_expr(vlog_value(v));
      {
         const int ndecls = vlog_decls(v);
         for (int i = 0; i < ndecls; i++) {
            vlog_node_t d = vlog_decl(v, i);
            if (vlog_has_type(d)) {
               const type_mask_t kmask = get_type_mask(vlog_type(d));
               if (kmask != TM_ERROR
                   && !(kmask & (TM_INTEGRAL | TM(DT_STRING)))) {
                  diag_t *dg = diag_new(DIAG_ERROR, vlog_loc(d));
                  diag_printf(dg, "foreach loop variable %pQ in a constraint "
                              "must have an integral or string type",
                              vlog_ident(d));
                  diag_hint(dg, vlog_loc(d), "have '%s'",
                            type_mask_str(kmask));
                  diag_emit(dg);
               }
            }
         }
      }
      vlog_check_cons_items(v);
      break;
   case V_CONS_UNIQUE:
      vlog_check_cons_unique(v);
      break;
   case V_CONS_SOLVE:
      (void)vlog_check_expr(vlog_left(v));
      (void)vlog_check_expr(vlog_right(v));
      vlog_check_no_randc(vlog_left(v), "in a solve before constraint");
      vlog_check_no_randc(vlog_right(v), "in a solve before constraint");
      for (int side = 0; side < 2; side++) {
         vlog_node_t t = side == 0 ? vlog_left(v) : vlog_right(v);
         vlog_node_t items[1] = { t };
         int nitems = 1;
         if (vlog_kind(t) == V_CONCAT)
            nitems = vlog_params(t);
         for (int i = 0; i < nitems; i++) {
            vlog_node_t e = vlog_kind(t) == V_CONCAT ? vlog_param(t, i) : items[0];
            if (vlog_kind(e) == V_MEMBER_REF && vlog_kind(vlog_value(e)) == V_THIS
                && (vlog_flags(vlog_value(e)) & VLOG_F_CALLER))
               error_at(vlog_loc(e), "target of 'solve before' constraint "
                        "must be a random variable");
            else if (vlog_kind(e) == V_REF && vlog_has_ref(e)) {
               vlog_node_t d = vlog_ref(e);
               vlog_node_t dt = vlog_kind(d) == V_VAR_DECL ? vlog_get_type(d) : NULL;
               if (dt != NULL && vlog_kind(dt) == V_CLASS_DECL)
                  error_at(vlog_loc(e), "target %pQ of 'solve before' constraint "
                           "cannot be a class handle", vlog_ident(d));
            }
         }
      }
      break;
   default:
      CANNOT_HANDLE(v);
   }
}

static void vlog_check_cons_items(vlog_node_t v)
{
   in_constraint++;
   const int nstmts = vlog_stmts(v);
   for (int i = 0; i < nstmts; i++)
      vlog_check_cons_item(vlog_stmt(v, i));
   in_constraint--;
}

static void vlog_check_randomize_args(vlog_node_t v)
{
   const int nparams = vlog_params(v);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(v, i);
      if (vlog_kind(p) == V_NULL)
         continue;

      (void)vlog_check_expr(p);
      vlog_check_variable_lvalue(p, p);
   }
}

static type_mask_t vlog_check_std_randomize(vlog_node_t v)
{
   vlog_check_randomize_args(v);
   vlog_node_t prev = active_randomize_call;
   active_randomize_call = v;
   vlog_check_cons_items(v);
   active_randomize_call = prev;
   return TM(DT_INT);
}

static void vlog_check_process_method(vlog_node_t v)
{
   switch ((vlog_method_t)vlog_subkind(v)) {
   case V_METHOD_PROC_STATUS:
   case V_METHOD_PROC_KILL:
   case V_METHOD_PROC_AWAIT:
   case V_METHOD_PROC_SUSPEND:
   case V_METHOD_PROC_RESUME:
      if (vlog_params(v) != 0)
         error_at(vlog_loc(v), "method %pQ of process expects no arguments "
                  "but has %d", vlog_ident(v), vlog_params(v));
      break;
   default:
      break;
   }
}

static void vlog_check_string_method(vlog_node_t v)
{
   int want;
   switch ((vlog_method_t)vlog_subkind(v)) {
   case V_METHOD_STR_LEN:
   case V_METHOD_STR_TOUPPER:
   case V_METHOD_STR_TOLOWER:
   case V_METHOD_STR_ATOI:
   case V_METHOD_STR_ATOHEX:
   case V_METHOD_STR_ATOOCT:
   case V_METHOD_STR_ATOBIN:
   case V_METHOD_STR_ATOREAL:
      want = 0;
      break;
   case V_METHOD_STR_GETC:
   case V_METHOD_STR_COMPARE:
   case V_METHOD_STR_ICOMPARE:
   case V_METHOD_STR_ITOA:
   case V_METHOD_STR_HEXTOA:
   case V_METHOD_STR_OCTTOA:
   case V_METHOD_STR_BINTOA:
   case V_METHOD_STR_REALTOA:
      want = 1;
      break;
   case V_METHOD_STR_PUTC:
   case V_METHOD_STR_SUBSTR:
      want = 2;
      break;
   default:
      return;
   }

   if (vlog_params(v) != want)
      error_at(vlog_loc(v), "method %pQ of a string expects %d argument%s "
               "but has %d", vlog_ident(v), want, want == 1 ? "" : "s",
               vlog_params(v));
}

static void vlog_check_queue_method(vlog_node_t v)
{
   vlog_node_t qty = vlog_get_type(vlog_value(v));
   if (qty == NULL || vlog_kind(qty) != V_DATA_TYPE
       || vlog_subkind(qty) != DT_QUEUE)
      return;

   int min_args, max_args;
   switch ((vlog_method_t)vlog_subkind(v)) {
   case V_METHOD_SIZE:
   case V_METHOD_POP_FRONT:
   case V_METHOD_POP_BACK:
      min_args = max_args = 0;
      break;
   case V_METHOD_PUSH_FRONT:
   case V_METHOD_PUSH_BACK:
      min_args = max_args = 1;
      break;
   case V_METHOD_ARR_INSERT:
      min_args = max_args = 2;
      break;
   case V_METHOD_DELETE:
      min_args = 0;
      max_args = 1;
      break;
   default:
      return;
   }

   const int nparams = vlog_params(v);
   if (nparams < min_args || nparams > max_args) {
      if (min_args == max_args)
         error_at(vlog_loc(v), "method %pQ of a queue expects %d argument%s "
                  "but has %d", vlog_ident(v), min_args,
                  min_args == 1 ? "" : "s", nparams);
      else
         error_at(vlog_loc(v), "method %pQ of a queue expects at most %d "
                  "argument%s but has %d", vlog_ident(v), max_args,
                  max_args == 1 ? "" : "s", nparams);
   }
}

static void vlog_check_assoc_method(vlog_node_t v)
{
   vlog_node_t aty = vlog_get_type(vlog_value(v));
   if (aty == NULL || vlog_kind(aty) != V_DATA_TYPE
       || vlog_subkind(aty) != DT_ASSOC)
      return;

   const int nparams = vlog_params(v);
   int want_min = 0, want_max = 0;
   bool output = false;

   switch ((vlog_method_t)vlog_subkind(v)) {
   case V_METHOD_SIZE:
      break;
   case V_METHOD_DELETE:
      want_max = 1;
      break;
   case V_METHOD_ASSOC_EXISTS:
      want_min = want_max = 1;
      break;
   case V_METHOD_ASSOC_FIRST:
   case V_METHOD_ASSOC_LAST:
   case V_METHOD_ASSOC_NEXT:
   case V_METHOD_ASSOC_PREV:
      want_min = want_max = 1;
      output = true;
      break;
   default:
      return;
   }

   if (nparams < want_min || nparams > want_max) {
      error_at(vlog_loc(v), "method %pQ of an associative array expects %d "
               "argument%s but has %d", vlog_ident(v), want_max,
               want_max == 1 ? "" : "s", nparams);
      return;
   }

   if (output && (in_non_proc || in_sva_expr)) {
      error_at(vlog_loc(v), "cannot call method %pQ with output argument "
               "outside a procedural context", vlog_ident(v));
      return;
   }

   if (nparams == 0 || vlog_kind(vlog_param(v, 0)) == V_EMPTY)
      return;

   vlog_node_t arg = vlog_param(v, 0);
   const type_mask_t mask = vlog_check_expr(arg);

   if (output) {
      vlog_check_variable_lvalue(arg, arg);
      if (vlog_assoc_key(aty) == NULL && !(mask & TM_INTEGRAL))
         error_at(vlog_loc(arg), "argument must have an integral type");
      else
         vlog_check_assoc_key(aty, arg, mask, "argument");
   }
   else
      vlog_check_assoc_key(aty, arg, mask, "argument");
}

static void vlog_check_enum_method(vlog_node_t v)
{
   int max_args;
   switch ((vlog_method_t)vlog_subkind(v)) {
   case V_METHOD_ENUM_FIRST:
   case V_METHOD_ENUM_LAST:
   case V_METHOD_ENUM_NUM:
   case V_METHOD_ENUM_NAME:
      max_args = 0;
      break;
   case V_METHOD_ENUM_NEXT:
   case V_METHOD_ENUM_PREV:
      max_args = 1;
      break;
   default:
      return;
   }

   const int nparams = vlog_params(v);
   if (nparams > max_args)
      error_at(vlog_loc(v), "enum method %pQ expects at most %d argument%s "
               "but has %d", vlog_ident(v), max_args,
               max_args == 1 ? "" : "s", nparams);
}

static void vlog_check_array_method(vlog_node_t v)
{
   const vlog_method_t m = vlog_subkind(v);
   switch (m) {
   case V_METHOD_ARR_REVERSE:
   case V_METHOD_ARR_SHUFFLE:
      if (vlog_params(v) != 0)
         error_at(vlog_loc(v), "array method %pQ expects no arguments "
                  "but has %d", vlog_ident(v), vlog_params(v));
      return;
   case V_METHOD_ARR_SUM:
   case V_METHOD_ARR_PRODUCT:
   case V_METHOD_ARR_AND:
   case V_METHOD_ARR_OR:
   case V_METHOD_ARR_XOR:
   case V_METHOD_ARR_SORT:
   case V_METHOD_ARR_RSORT:
   case V_METHOD_ARR_MIN:
   case V_METHOD_ARR_MAX:
   case V_METHOD_ARR_UNIQUE:
   case V_METHOD_ARR_UNIQUE_INDEX:
   case V_METHOD_ARR_FIND:
   case V_METHOD_ARR_FIND_INDEX:
   case V_METHOD_ARR_FIND_FIRST:
   case V_METHOD_ARR_FIND_FIRST_INDEX:
   case V_METHOD_ARR_FIND_LAST:
   case V_METHOD_ARR_FIND_LAST_INDEX:
      break;
   default:
      return;
   }

   vlog_node_t arr_type = vlog_get_type(vlog_value(v));
   vlog_node_t elem_type = arr_type;
   if (arr_type != NULL && vlog_kind(arr_type) == V_DATA_TYPE
       && (vlog_subkind(arr_type) == DT_DYNARRAY
           || vlog_subkind(arr_type) == DT_QUEUE
           || vlog_subkind(arr_type) == DT_ASSOC)
       && vlog_has_type(arr_type))
      elem_type = vlog_get_type(vlog_type(arr_type));

   vlog_node_t with_expr = vlog_stmts(v) >= 3 ? vlog_stmt(v, 2) : NULL;
   const bool is_wild_assoc = vlog_is_assoc_type(arr_type)
      && vlog_assoc_key(arr_type) == NULL;

   switch (m) {
   case V_METHOD_ARR_FIND:
   case V_METHOD_ARR_FIND_INDEX:
   case V_METHOD_ARR_FIND_FIRST:
   case V_METHOD_ARR_FIND_FIRST_INDEX:
   case V_METHOD_ARR_FIND_LAST:
   case V_METHOD_ARR_FIND_LAST_INDEX:
      if (with_expr == NULL)
         error_at(vlog_loc(v), "array locator method %pQ requires a 'with' "
                  "clause", vlog_ident(v));
      if (is_wild_assoc && m != V_METHOD_ARR_FIND
          && m != V_METHOD_ARR_FIND_FIRST && m != V_METHOD_ARR_FIND_LAST)
         error_at(vlog_loc(v), "array method %pQ cannot be called on an "
                  "associative array with wildcard index type", vlog_ident(v));
      break;
   case V_METHOD_ARR_UNIQUE_INDEX:
      if (is_wild_assoc)
         error_at(vlog_loc(v), "array method %pQ cannot be called on an "
                  "associative array with wildcard index type", vlog_ident(v));
      break;
   case V_METHOD_ARR_SUM:
   case V_METHOD_ARR_PRODUCT:
   case V_METHOD_ARR_AND:
   case V_METHOD_ARR_OR:
   case V_METHOD_ARR_XOR:
      {
         const type_mask_t allow = (m == V_METHOD_ARR_SUM
                                    || m == V_METHOD_ARR_PRODUCT)
            ? (TM_INTEGRAL | TM_REAL) : TM_INTEGRAL;
         if (with_expr != NULL) {
            type_mask_t wm = vlog_check_expr(with_expr);
            if (wm != TM_ERROR && (!(wm & allow)
                                   || vlog_unpacked_dims(with_expr) > 0))
               error_at(vlog_loc(with_expr), "array reduction method %pQ "
                        "requires %s expression", vlog_ident(v),
                        (allow & TM_REAL) ? "a numeric" : "an integral");
         }
         else if (elem_type != NULL && !(get_type_mask(elem_type) & allow))
            error_at(vlog_loc(v), "array reduction method %pQ requires an "
                     "unpacked array of %s values", vlog_ident(v),
                     (allow & TM_REAL) ? "numeric" : "integral");
      }
      break;
   case V_METHOD_ARR_SORT:
   case V_METHOD_ARR_RSORT:
   case V_METHOD_ARR_MIN:
   case V_METHOD_ARR_MAX:
      if (with_expr != NULL) {
         type_mask_t wm = vlog_check_expr(with_expr);
         vlog_node_t wt = vlog_get_type(with_expr);
         if (wm != TM_ERROR
             && (vlog_unpacked_dims(with_expr) > 0
                 || vlog_is_unpacked_struct_type(wt)
                 || !(wm & (TM_INTEGRAL | TM_REAL | TM(DT_STRING)))))
            error_at(vlog_loc(with_expr), "array method %pQ requires a "
                     "comparable expression", vlog_ident(v));
      }
      else if (elem_type != NULL) {
         type_mask_t em = get_type_mask(elem_type);
         if (vlog_is_unpacked_struct_type(elem_type)
             || !(em & (TM_INTEGRAL | TM_REAL | TM(DT_STRING))))
            error_at(vlog_loc(v), "array method %pQ requires an unpacked array "
                     "of comparable values", vlog_ident(v));
      }
      break;
   default:
      break;
   }
}

static type_mask_t vlog_check_expr(vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_BINARY:
      return vlog_check_binary(v);
   case V_UNARY:
      return vlog_check_unary(v);
   case V_COND_EXPR:
      return vlog_check_cond_expr(v);
   case V_MIN_TYP_MAX:
      return vlog_check_min_typ_max(v);
   case V_SYS_FCALL:
      return vlog_check_sys_fcall(v);
   case V_USER_FCALL:
      return vlog_check_user_fcall(v);
   case V_REF:
      return vlog_check_ref(v);
   case V_MOD_REF:
      return vlog_check_mod_ref(v);
   case V_HIER_REF:
      return vlog_check_hier_ref(v);
   case V_MEMBER_REF:
      return vlog_check_member_ref(v);
   case V_BIT_SELECT:
      return vlog_check_bit_select(v);
   case V_PART_SELECT:
      return vlog_check_part_select(v);
   case V_EVENT:
      return vlog_check_event(v);
   case V_CLASS_NEW:
      return vlog_check_class_new(v);
   case V_DYNAMIC_NEW:
      return vlog_check_dynamic_new(v);
   case V_CONCAT:
      return vlog_check_concat(v);
   case V_PREFIX:
   case V_POSTFIX:
      return vlog_check_prefix_postfix(v);
   case V_OP_ASSIGN:
      return vlog_check_op_assign(v);
   case V_STREAM:
      {
         if (vlog_has_value(v)) {
            vlog_node_t val = vlog_value(v);
            if (vlog_kind(val) == V_DATA_TYPE)
               vlog_check_data_type(val);
            else if (vlog_kind(val) == V_TYPE_DECL) {
               if (vlog_has_type(val))
                  vlog_check_type(val);
            }
            else
               vlog_check_expr(val);
         }

         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            vlog_check_expr(vlog_param(v, i));

         return TM_INTEGRAL;
      }
   case V_PATTERN_EXPR:
      return vlog_check_pattern_expr(v);
   case V_CAST:
      return vlog_check_cast(v);
   case V_INSIDE:
      return vlog_check_inside(v);
   case V_DIST:
      return vlog_check_dist(v);
   case V_MATCHES:
      (void)vlog_check_expr(vlog_value(v));
      vlog_check_pattern(vlog_left(v));
      return TM(DT_BIT);
   case V_STD_RANDOMIZE:
      return vlog_check_std_randomize(v);
   case V_NUMBER:
   case V_STRENGTH:
      return TM_INTEGRAL | TM_CONST;
   case V_REAL:
      return TM_REAL | TM_CONST;
   case V_STRING:
      return TM(DT_LOGIC) | TM(DT_STRING) | TM_CONST;
   case V_NAMED_ARG:
      if (vlog_has_value(v))
         return vlog_check_expr(vlog_value(v));
      return TM_ANY;
   case V_EMPTY:
      return TM_EMPTY;
   case V_NULL:
      return TM_CLASS | TM_CONST;
   case V_THIS:
      if (in_static_method)
         error_at(vlog_loc(v), "'this' cannot be referenced in a static "
                  "method or static property initializer");
      return TM_CLASS;
   case V_DOLLAR:
      return TM(DT_INT);
   case V_METHOD_CALL:
      {
         switch (vlog_subkind(v)) {
         case V_METHOD_RANDOMIZE:
            vlog_check_randomize_args(v);
            {
               vlog_node_t prev = active_randomize_call;
               active_randomize_call = v;
               vlog_check_cons_items(v);
               active_randomize_call = prev;
            }
            return TM(DT_INT);
         case V_METHOD_RAND_MODE:
         case V_METHOD_CONSTRAINT_MODE:
            vlog_check_params(v);
            return TM(DT_INT);
         default:
            break;
         }

         const bool is_user_meth = (vlog_subkind(v) == V_METHOD_USER
                                    || vlog_subkind(v) == V_METHOD_CLASS)
            && vlog_has_ref(v)
            && (vlog_kind(vlog_ref(v)) == V_FUNC_DECL
                || vlog_kind(vlog_ref(v)) == V_TASK_DECL);

         if (is_user_meth && vlog_kind(vlog_ref(v)) == V_TASK_DECL
             && v != stmt_method_call)
            error_at(vlog_loc(v), "task %pQ cannot be called in an "
                     "expression", vlog_ident(v));
         else if (is_user_meth && vlog_kind(vlog_ref(v)) == V_FUNC_DECL
                  && !vlog_has_type(vlog_ref(v))
                  && v != stmt_method_call && v != void_call_target)
            error_at(vlog_loc(v), "void function %pQ cannot be called in an "
                     "expression", vlog_ident(v));

         vlog_check_assoc_method(v);
         vlog_check_process_method(v);
         vlog_check_string_method(v);
         vlog_check_queue_method(v);
         vlog_check_enum_method(v);
         vlog_check_array_method(v);

         if (is_user_meth)
            vlog_check_call_args(v, vlog_ref(v));
         else {
            const bool is_builtin = vlog_subkind(v) != V_METHOD_USER
               && vlog_subkind(v) != V_METHOD_CLASS
               && vlog_subkind(v) != V_METHOD_NOP;
            const int nparams = vlog_params(v);
            for (int i = 0; i < nparams; i++) {
               vlog_node_t p = vlog_param(v, i);
               if (is_builtin && vlog_kind(p) == V_NAMED_ARG)
                  error_at(vlog_loc(p), "named argument is not allowed in "
                           "built-in method %pQ", vlog_ident(v));
               else if (is_builtin && vlog_kind(p) == V_EMPTY)
                  error_at(vlog_loc(p), "empty argument is not allowed in "
                           "built-in method %pQ", vlog_ident(v));
               else if (vlog_kind(p) != V_EMPTY)
                  (void)vlog_check_expr(p);
            }
         }

         vlog_node_t type = vlog_get_type(v);
         if (type != NULL)
            return get_type_mask(type);
         else if (vlog_kind(vlog_value(v)) == V_HIER_REF
                  || vlog_subkind(v) == V_METHOD_CLASS)
            return ~TM_CONST;   // Not known until elaboration
         else
            return TM_INTEGRAL;
      }
   default:
      CANNOT_HANDLE(v);
   }
}

static void vlog_check_tcheck_event(vlog_node_t v)
{
   assert(vlog_kind(v) == V_TCHECK_EVENT);

   vlog_node_t val = vlog_param(v, 0);
   vlog_node_t cond = (vlog_params(v) > 1) ? vlog_param(v, 1) : NULL;

   if (vlog_kind(val) == V_EVENT)
      val = vlog_value(val);

   // A bit or part select names the bits that are watched
   while (vlog_kind(val) == V_BIT_SELECT || vlog_kind(val) == V_PART_SELECT)
      val = vlog_value(val);

   assert(vlog_kind(val) == V_REF);
   vlog_node_t ref = vlog_ref(val);
   vlog_kind_t ref_kind = vlog_kind(ref);

   switch (ref_kind) {
   case V_PORT_DECL:
   case V_VAR_DECL:
   case V_NET_DECL:
      {
         type_mask_t tm = get_type_mask(ref);
         if (tm != TM_ERROR && !(tm & TM_INTEGRAL))
            error_at(vlog_loc(val), "specify timing check terminal %pQ must "
                     "have an integral type", vlog_ident(val));
      }
      break;
   default:
      {
         diag_t *d = diag_new(DIAG_ERROR, vlog_loc(val));
         diag_printf(d, "invalid specify terminal descriptor kind: %s",
                     vlog_kind_str(ref_kind));
         diag_emit(d);
      }
   }

   if (cond != NULL)
      vlog_check_expr(cond);
}

static void vlog_check_tcheck_limit(vlog_node_t limit)
{
   type_mask_t tmask = vlog_check_expr(limit);

   if ((tmask & TM_CONST) == 0) {
      diag_t *d = diag_new(DIAG_ERROR, vlog_loc(limit));
      diag_printf(d, "not a constant expression");
      diag_hint(d, vlog_loc(limit), "have '%s'", type_mask_str(tmask));
      diag_emit(d);
   }
}

static void vlog_check_tcheck_edge(vlog_node_t event)
{
   // The data event of $width and $period is derived from the reference
   // event which must therefore be an edge (1800-2017 31.4.4, 31.4.5)

   vlog_node_t ev = vlog_param(event, 0);
   if (vlog_kind(ev) != V_EVENT || vlog_subkind(ev) == V_EVENT_LEVEL) {
      diag_t *d = diag_new(DIAG_ERROR, vlog_loc(event));
      diag_printf(d, "the reference event of this timing check must be an "
                  "edge specification");
      diag_emit(d);
   }
}

static void vlog_check_tcheck(vlog_node_t v)
{
   vlog_tcheck_kind_t kind = vlog_subkind(v);

   // Events, then limits, the rest are delayed signals or the notifier
   int nevents, nlimits;
   switch (kind) {
   case V_TCHECK_SETUP:
   case V_TCHECK_HOLD:
   case V_TCHECK_RECOVERY:
   case V_TCHECK_REMOVAL:
   case V_TCHECK_SKEW:
      nevents = 2, nlimits = 1;
      break;
   case V_TCHECK_SETUPHOLD:
   case V_TCHECK_RECREM:
      nevents = 2, nlimits = 2;
      break;
   case V_TCHECK_WIDTH:
      nevents = 1, nlimits = 2;   // Limit and threshold
      vlog_check_tcheck_edge(vlog_param(v, 0));
      break;
   case V_TCHECK_PERIOD:
      nevents = 1, nlimits = 1;
      vlog_check_tcheck_edge(vlog_param(v, 0));
      break;
   default:
      return;
   }

   for (int i = 0; i < nevents; i++)
      vlog_check_tcheck_event(vlog_param(v, i));

   for (int i = 0; i < nlimits; i++)
      vlog_check_tcheck_limit(vlog_param(v, nevents + i));

   // Timestamp and timecheck conditions of negative timing checks
   if (vlog_has_left(v))
      (void)vlog_check_expr(vlog_left(v));
   if (vlog_has_right(v))
      (void)vlog_check_expr(vlog_right(v));
}

static void vlog_check_path_const(vlog_node_t e)
{
   type_mask_t tmask = vlog_check_expr(e);

   if ((tmask & TM_CONST) == 0) {
      diag_t *d = diag_new(DIAG_ERROR, vlog_loc(e));
      diag_printf(d, "not a constant expression");
      diag_hint(d, vlog_loc(e), "have '%s'", type_mask_str(tmask));
      diag_emit(d);
   }
}

static void vlog_check_path_terminal(vlog_node_t v)
{
   vlog_node_t root = v;
   while (vlog_kind(root) == V_BIT_SELECT || vlog_kind(root) == V_PART_SELECT)
      root = vlog_value(root);

   if (vlog_kind(root) != V_REF || !vlog_has_ref(root))
      return;   // Already reported

   vlog_node_t ref = vlog_ref(root);
   switch (vlog_kind(ref)) {
   case V_PORT_DECL:
   case V_VAR_DECL:
   case V_NET_DECL:
      break;
   default:
      {
         diag_t *d = diag_new(DIAG_ERROR, vlog_loc(root));
         diag_printf(d, "invalid specify terminal descriptor kind: %s",
                     vlog_kind_str(vlog_kind(ref)));
         diag_emit(d);
         return;
      }
   }
}

static void vlog_path_cond_param_cb(vlog_node_t v, void *ctx)
{
   if (vlog_kind(v) == V_REF && vlog_has_ref(v)) {
      vlog_node_t d = vlog_ref(v);
      if (vlog_kind(d) == V_PARAM_DECL
          || (vlog_kind(d) == V_LOCALPARAM
              && !(vlog_flags(d) & VLOG_F_SPECPARAM)))
         error_at(vlog_loc(v), "cannot refer to parameter %pQ in a "
                  "state-dependent path condition", vlog_ident(v));
   }
}

static void vlog_check_path(vlog_node_t v)
{
   const int nin = vlog_params(v);
   for (int i = 0; i < nin; i++)
      vlog_check_path_terminal(vlog_param(v, i));

   const int nout = vlog_decls(v);
   for (int i = 0; i < nout; i++)
      vlog_check_path_terminal(vlog_decl(v, i));

   if (vlog_has_value(v)) {
      (void)vlog_check_expr(vlog_value(v));
      vlog_visit_only(vlog_value(v), vlog_path_cond_param_cb, NULL, V_REF);
   }

   const int ndelays = vlog_stmts(v);
   for (int i = 0; i < ndelays; i++)
      vlog_check_path_const(vlog_stmt(v, i));

   if (vlog_subkind(v) & V_PATH_PULSE)
      return;

   switch (ndelays) {
   case 1:
   case 2:
   case 3:
   case 6:
   case 12:
      break;
   default:
      error_at(vlog_loc(v), "a module path delay must have 1, 2, 3, 6 or 12 "
               "values but %d %s given", ndelays,
               ndelays == 1 ? "was" : "were");
      break;
   }
}

static void vlog_check_specify(vlog_node_t v)
{
   const int n_stmts = vlog_stmts(v);

   for (int i = 0; i < n_stmts; i++) {
      vlog_node_t stmt = vlog_stmt(v, i);

      switch (vlog_kind(stmt)) {
      case V_TCHECK:
         vlog_check_tcheck(stmt);
         break;
      case V_PATH:
         vlog_check_path(stmt);
         break;
      default:
         break;
      }
   }
}

static bool vlog_same_result(vlog_node_t a, vlog_node_t b)
{
   if (vlog_kind(a) != V_FUNC_DECL)
      return true;
   else if (vlog_has_type(a) != vlog_has_type(b))
      return false;
   else if (!vlog_has_type(a))
      return true;

   vlog_node_t ta = vlog_get_type(a), tb = vlog_get_type(b);
   if (ta == NULL || tb == NULL)
      return true;

   if (vlog_kind(ta) == V_CLASS_DECL && vlog_kind(tb) == V_CLASS_DECL)
      return vlog_class_derives(ta, tb);

   return get_type_mask(ta) == get_type_mask(tb)
      && vlog_eval_size(ta) == vlog_eval_size(tb)
      && vlog_is_signed(ta) == vlog_is_signed(tb);
}

typedef struct {
   ident_t     name;
   vlog_node_t decl;
} vlog_vis_name_t;

static void vlog_collect_names(vlog_node_t class, vlog_vis_name_t *names,
                               int *count, int max)
{
   // Names of types and parameters which are visible in an interface class
   // either because it declares them or inherits them

   const int ndecls = vlog_decls(class);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(class, i);
      if (vlog_kind(d) != V_TYPE_DECL && vlog_kind(d) != V_LOCALPARAM
          && vlog_kind(d) != V_PARAM_DECL)
         continue;
      else if (vlog_ident(d) == ident_new("$implements"))
         continue;

      bool seen = false;
      for (int j = 0; j < *count; j++)
         seen |= names[j].name == vlog_ident(d);

      if (!seen && *count < max)
         names[(*count)++] = (vlog_vis_name_t){ vlog_ident(d), d };
   }

   const unsigned nifaces = vlog_class_ifaces(class);
   for (unsigned i = 0; i < nifaces; i++)
      vlog_collect_names(vlog_class_iface(class, i), names, count, max);
}

static void vlog_check_iface_conflicts(vlog_node_t v)
{
   // A name which is inherited from more than one interface class must be
   // declared again if it is not the same declaration

   const unsigned nifaces = vlog_class_ifaces(v);
   if (nifaces < 2)
      return;

   vlog_vis_name_t own[64];
   int nown = 0;
   const int ndecls = vlog_decls(v);
   for (int i = 0; i < ndecls && nown < ARRAY_LEN(own); i++) {
      vlog_node_t d = vlog_decl(v, i);
      if (vlog_kind(d) == V_TYPE_DECL || vlog_kind(d) == V_LOCALPARAM
          || vlog_kind(d) == V_PARAM_DECL)
         own[nown++] = (vlog_vis_name_t){ vlog_ident(d), d };
   }

   for (unsigned i = 0; i < nifaces; i++) {
      vlog_vis_name_t a[64];
      int na = 0;
      vlog_collect_names(vlog_class_iface(v, i), a, &na, ARRAY_LEN(a));

      for (unsigned j = i + 1; j < nifaces; j++) {
         vlog_vis_name_t b[64];
         int nb = 0;
         vlog_collect_names(vlog_class_iface(v, j), b, &nb, ARRAY_LEN(b));

         for (int x = 0; x < na; x++) {
            for (int y = 0; y < nb; y++) {
               if (a[x].name != b[y].name || a[x].decl == b[y].decl)
                  continue;

               bool resolved = false;
               for (int z = 0; z < nown; z++)
                  resolved |= own[z].name == a[x].name;

               if (!resolved)
                  error_at(vlog_loc(v), "the name %pQ must be defined in %pQ "
                           "due to having conflicting visibility in multiple "
                           "base classes", a[x].name, vlog_ident(v));
            }
         }
      }
   }
}

static void vlog_check_iface_methods(vlog_node_t class, vlog_node_t iface)
{
   // Every method of an interface class, and of those it extends, must be
   // implemented by a class which implements it

   const int ndecls = vlog_decls(iface);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(iface, i);
      if (vlog_kind(d) != V_FUNC_DECL && vlog_kind(d) != V_TASK_DECL)
         continue;

      vlog_node_t impl = vlog_class_member(class, vlog_ident(d));
      if (impl == NULL || vlog_kind(impl) != vlog_kind(d)
          || (vlog_flags(impl) & VLOG_F_PURE)) {
         diag_t *dg = diag_new(DIAG_ERROR, vlog_loc(class));
         diag_printf(dg, "class %pQ does not implement method %pQ of "
                     "interface class %pQ", vlog_ident(class), vlog_ident(d),
                     vlog_ident(iface));
         diag_hint(dg, vlog_loc(d), "declared here");
         diag_emit(dg);
      }
      else if (vlog_ports(impl) != vlog_ports(d)) {
         diag_t *dg = diag_new(DIAG_ERROR, vlog_loc(impl));
         diag_printf(dg, "method %pQ has a different number of arguments than "
                     "in interface class %pQ", vlog_ident(d),
                     vlog_ident(iface));
         diag_hint(dg, vlog_loc(d), "declared here");
         diag_emit(dg);
      }
      else if (!vlog_same_result(impl, d)) {
         diag_t *dg = diag_new(DIAG_ERROR, vlog_loc(impl));
         diag_printf(dg, "method %pQ has a different return type than in "
                     "interface class %pQ", vlog_ident(d), vlog_ident(iface));
         diag_hint(dg, vlog_loc(d), "declared here");
         diag_emit(dg);
      }
   }

   const unsigned nifaces = vlog_class_ifaces(iface);
   for (unsigned i = 0; i < nifaces; i++)
      vlog_check_iface_methods(class, vlog_class_iface(iface, i));
}

static void vlog_find_return_cb(vlog_node_t v, void *context)
{
   if (vlog_kind(v) == V_RETURN)
      *(bool *)context = true;
}

static void vlog_check_fork_ref_cb(vlog_node_t v, void *ctx)
{
   if (vlog_kind(v) == V_REF && vlog_has_ref(v)) {
      vlog_node_t d = vlog_ref(v);
      if (vlog_kind(d) == V_TF_PORT_DECL && vlog_subkind(d) == V_PORT_REF
          && !(vlog_flags(d) & VLOG_F_STATIC))
         error_at(vlog_loc(v), "cannot reference non-static ref argument %pQ "
                  "inside fork...join_none", vlog_ident(d));
   }
}

static bool vlog_method_is_virtual_in_ancestors(vlog_node_t cls, ident_t name)
{
   for (vlog_node_t c = cls; c != NULL; ) {
      const int nbase = vlog_decls(c);
      for (int i = 0; i < nbase; i++) {
         vlog_node_t b = vlog_decl(c, i);
         if ((vlog_kind(b) == V_FUNC_DECL || vlog_kind(b) == V_TASK_DECL)
             && vlog_ident(b) == name
             && (vlog_flags(b) & (VLOG_F_VIRTUAL | VLOG_F_PURE)))
            return true;
      }
      c = vlog_has_ref(c) ? vlog_ref(c) : NULL;
   }
   return false;
}

static void vlog_check_virtual_override(vlog_node_t class, vlog_node_t d)
{
   // A method which overrides a virtual method must have the same
   // number of arguments, argument names and directions and return type

   for (vlog_node_t c = class; vlog_has_ref(c); ) {
      c = vlog_ref(c);

      const int nbase = vlog_decls(c);
      for (int i = 0; i < nbase; i++) {
         vlog_node_t b = vlog_decl(c, i);
         if (vlog_ident(b) != vlog_ident(d))
            continue;
         else if (vlog_kind(b) != V_FUNC_DECL && vlog_kind(b) != V_TASK_DECL)
            continue;

         if (vlog_flags(b) & VLOG_F_OVERRIDE_FINAL) {
            diag_t *dg = diag_new(DIAG_ERROR, vlog_loc(d));
            diag_printf(dg, "cannot override final method %pQ of "
                        "superclass %pQ", vlog_ident(d), vlog_ident(c));
            diag_hint(dg, vlog_loc(b), "declared final here");
            diag_emit(dg);
            return;
         }

         if (vlog_flags(d) & VLOG_F_OVERRIDE_INITIAL) {
            diag_t *dg = diag_new(DIAG_ERROR, vlog_loc(d));
            diag_printf(dg, "method %pQ with :initial specifier cannot "
                        "override method in superclass %pQ",
                        vlog_ident(d), vlog_ident(c));
            diag_hint(dg, vlog_loc(b), "superclass method declared here");
            diag_emit(dg);
            return;
         }

         if (!(vlog_flags(b) & (VLOG_F_VIRTUAL | VLOG_F_PURE))
             && !vlog_method_is_virtual_in_ancestors(c, vlog_ident(d)))
            return;

         if ((vlog_flags(d) & (VLOG_F_LOCAL | VLOG_F_PROTECTED))
             != (vlog_flags(b) & (VLOG_F_LOCAL | VLOG_F_PROTECTED))) {
            diag_t *dg = diag_new(relaxed_rules() ? DIAG_WARN : DIAG_ERROR,
                                  vlog_loc(d));
            diag_printf(dg, "virtual method %pQ visibility does not match "
                        "superclass %pQ", vlog_ident(d), vlog_ident(c));
            diag_hint(dg, vlog_loc(b), "declared here");
            diag_emit(dg);
            if (!relaxed_rules())
               return;
         }
         else if (vlog_kind(b) != vlog_kind(d)) {
            diag_t *dg = diag_new(DIAG_ERROR, vlog_loc(d));
            diag_printf(dg, "%s %pQ in class %pQ cannot override %s in "
                        "superclass %pQ",
                        vlog_kind(d) == V_TASK_DECL ? "task" : "function",
                        vlog_ident(d), vlog_ident(class),
                        vlog_kind(b) == V_TASK_DECL ? "task" : "function",
                        vlog_ident(c));
            diag_hint(dg, vlog_loc(b), "declared here");
            diag_emit(dg);
            return;
         }

         if (vlog_ports(b) != vlog_ports(d) || !vlog_same_result(d, b)) {
            diag_t *dg = diag_new(DIAG_ERROR, vlog_loc(d));
            diag_printf(dg, "virtual method %pQ has a different number of "
                        "arguments or return type than the method in class "
                        "%pQ", vlog_ident(d), vlog_ident(c));
            diag_hint(dg, vlog_loc(b), "declared here");
            diag_emit(dg);
            return;
         }

         const int nports = vlog_ports(d);
         for (int j = 0; j < nports; j++) {
            vlog_node_t pd = vlog_port(d, j), pb = vlog_port(b, j);
            if (vlog_ident(pd) != vlog_ident(pb)) {
               diag_t *dg = diag_new(DIAG_ERROR, vlog_loc(pd));
               diag_printf(dg, "argument name %pQ for virtual method %pQ in "
                           "class %pQ does not match the argument name %pQ in "
                           "superclass %pQ", vlog_ident(pd), vlog_ident(d),
                           vlog_ident(class), vlog_ident(pb), vlog_ident(c));
               diag_hint(dg, vlog_loc(pb), "declared here");
               diag_emit(dg);
            }
            else if (get_type_mask(vlog_type(pd))
                     != get_type_mask(vlog_type(pb))) {
               diag_t *dg = diag_new(DIAG_ERROR, vlog_loc(pd));
               diag_printf(dg, "type of argument %pQ of virtual method %pQ in "
                           "class %pQ does not match the type of the argument "
                           "in superclass %pQ", vlog_ident(pd), vlog_ident(d),
                           vlog_ident(class), vlog_ident(c));
               diag_hint(dg, vlog_loc(pb), "declared here");
               diag_emit(dg);
            }
            else if (vlog_subkind(pd) != vlog_subkind(pb)) {
               diag_t *dg = diag_new(DIAG_ERROR, vlog_loc(pd));
               diag_printf(dg, "direction of argument %pQ for virtual method "
                           "%pQ in class %pQ does not match the direction in "
                           "superclass %pQ", vlog_ident(pd), vlog_ident(d),
                           vlog_ident(class), vlog_ident(c));
               diag_hint(dg, vlog_loc(pb), "declared here");
               diag_emit(dg);
            }
         }

         return;
      }
   }

   if (vlog_flags(d) & VLOG_F_OVERRIDE_EXTENDS)
      error_at(vlog_loc(d), "method %pQ with :extends specifier does not "
               "override any superclass method", vlog_ident(d));
}

static void vlog_check_class_protos(vlog_node_t v)
{
   // Prototypes must be defined in the same scope as the class and a pure
   // constraint is implemented by a class derived from the one declaring it

   if (vlog_has_ref(v) && (vlog_flags(vlog_ref(v)) & VLOG_F_FINAL_CLASS)) {
      diag_t *dg = diag_new(DIAG_ERROR, vlog_loc(v));
      diag_printf(dg, "class %pQ cannot extend final class %pQ",
                  vlog_ident(v), vlog_ident(vlog_ref(v)));
      diag_hint(dg, vlog_loc(vlog_ref(v)), "declared final here");
      diag_emit(dg);
   }

   if (vlog_has_ref(v) && !(vlog_flags(v) & VLOG_F_INTERFACE)) {
      vlog_node_t base = vlog_ref(v);
      vlog_node_t bowner = NULL;
      vlog_node_t bctor = vlog_find_class_ctor(base, &bowner);
      if (bctor != NULL) {
         if ((vlog_flags(bctor) & VLOG_F_LOCAL)
             && !vlog_can_access_member(bowner, bctor)) {
            diag_t *dg = diag_new(DIAG_ERROR, vlog_loc(v));
            diag_printf(dg, "class %pQ cannot extend class %pQ because its "
                        "constructor is declared 'local'",
                        vlog_ident(v), vlog_ident(base));
            diag_hint(dg, vlog_loc(bctor), "constructor declared here");
            diag_emit(dg);
         }

         int req_args = 0;
         const int nbparams = vlog_params(bctor);
         for (int j = 0; j < nbparams; j++) {
            if (!vlog_has_value(vlog_param(bctor, j)))
               req_args++;
         }

         vlog_node_t my_ctor = NULL, super_call = NULL;
         const int nd = vlog_decls(v);
         for (int j = 0; j < nd; j++) {
            if (vlog_kind(vlog_decl(v, j)) == V_CONSTRUCTOR) {
               my_ctor = vlog_decl(v, j);
               break;
            }
         }
         if (my_ctor != NULL) {
            const int nstmts = vlog_stmts(my_ctor);
            for (int j = 0; j < nstmts; j++) {
               if (vlog_kind(vlog_stmt(my_ctor, j)) == V_SUPER_CALL) {
                  super_call = vlog_stmt(my_ctor, j);
                  break;
               }
            }
         }

         const int ext_args = vlog_params(v);
         if (ext_args > 0 && super_call != NULL)
            error_at(vlog_loc(super_call), "class %pQ cannot specify both "
                     "'extends' constructor arguments and 'super.new'",
                     vlog_ident(v));
         else if (req_args > 0 && ext_args == 0 && super_call == NULL)
            error_at(vlog_loc(v), "class %pQ must provide arguments for base "
                     "class %pQ constructor via 'super.new' or the 'extends' "
                     "clause", vlog_ident(v), vlog_ident(base));
         else if (ext_args > 0 && ext_args < req_args)
            error_at(vlog_loc(v), "too few arguments in 'extends' clause for "
                     "base class %pQ constructor", vlog_ident(base));
         else if (super_call != NULL && vlog_params(super_call) < req_args)
            error_at(vlog_loc(super_call), "too few arguments in 'super.new' "
                     "for base class %pQ constructor", vlog_ident(base));
      }
   }

   const int ndecls = vlog_decls(v);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(v, i);
      switch (vlog_kind(d)) {
      case V_FUNC_DECL:
      case V_TASK_DECL:
      case V_CONSTRUCTOR:
      case V_CONSTRAINT:
         break;
      default:
         continue;
      }

      static const char *const builtin[] = {
         "randomize", "rand_mode", "constraint_mode", "srandom",
         "get_randstate", "set_randstate",
      };

      if (vlog_kind(d) != V_CONSTRAINT) {
         for (int j = 0; j < ARRAY_LEN(builtin); j++) {
            if (vlog_ident(d) == ident_new(builtin[j]))
               error_at(vlog_loc(d), "built-in method %pQ cannot be "
                        "overridden", vlog_ident(d));
         }

         if (vlog_ident(d) == ident_new("pre_randomize")
             || vlog_ident(d) == ident_new("post_randomize")) {
            const bool bad_rand_cb = (vlog_flags(v) & VLOG_F_INTERFACE)
               || vlog_kind(d) != V_FUNC_DECL || vlog_has_type(d)
               || vlog_ports(d) != 0
               || (vlog_flags(d) & (VLOG_F_LOCAL | VLOG_F_PROTECTED
                                    | VLOG_F_STATIC | VLOG_F_PURE));
            if (bad_rand_cb)
               error_at(vlog_loc(d), "override for %pQ must be a public "
                        "non-static void function with no arguments",
                        vlog_ident(d));
         }
      }

      if (vlog_kind(d) == V_FUNC_DECL || vlog_kind(d) == V_TASK_DECL)
         vlog_check_virtual_override(v, d);

      if ((vlog_kind(d) == V_FUNC_DECL || vlog_kind(d) == V_TASK_DECL)
          && (vlog_flags(d) & VLOG_F_PURE)
          && !(vlog_flags(v) & VLOG_F_VIRTUAL))
         error_at(vlog_loc(d), "a pure virtual method can only be declared "
                  "in a virtual class");

      if (vlog_flags(d) & VLOG_F_EXTERN) {
         // The block of an implicit prototype is empty if it is not defined
         const bool implicit = vlog_kind(d) == V_CONSTRAINT
            && (vlog_flags(d) & VLOG_F_IMPLICIT);

         diag_t *dg = diag_new(implicit ? DIAG_WARN : DIAG_ERROR, vlog_loc(d));
         diag_printf(dg, "%s %pQ of class %pQ is declared %s but is "
                     "never defined", vlog_kind(d) == V_CONSTRAINT
                     ? "constraint" : "method", vlog_ident(d), vlog_ident(v),
                     implicit ? "without a block" : "extern");
         diag_hint(dg, vlog_loc(d), "declared here");
         diag_emit(dg);
      }
      else if (vlog_kind(d) == V_CONSTRAINT && (vlog_flags(d) & VLOG_F_PURE)
               && !(vlog_flags(v) & VLOG_F_VIRTUAL))
         error_at(vlog_loc(d), "a pure constraint can only be declared in a "
                  "virtual class");
   }

   if (vlog_flags(v) & VLOG_F_VIRTUAL)
      return;

   for (vlog_node_t c = v; vlog_has_ref(c); ) {
      c = vlog_ref(c);

      const int nbase = vlog_decls(c);
      for (int i = 0; i < nbase; i++) {
         vlog_node_t d = vlog_decl(c, i);
         if ((vlog_kind(d) != V_CONSTRAINT && vlog_kind(d) != V_FUNC_DECL
              && vlog_kind(d) != V_TASK_DECL)
             || !(vlog_flags(d) & VLOG_F_PURE))
            continue;

         vlog_node_t impl = vlog_class_member(v, vlog_ident(d));
         if (impl == NULL || (vlog_flags(impl) & VLOG_F_PURE)) {
            if (impl != NULL && impl != d)
               continue;

            diag_t *dg = diag_new(DIAG_ERROR, vlog_loc(v));
            diag_printf(dg, "class %pQ does not implement the pure %s %pQ",
                        vlog_ident(v),
                        vlog_kind(d) == V_CONSTRAINT ? "constraint"
                        : "virtual method", vlog_ident(d));
            diag_hint(dg, vlog_loc(d), "declared here");
            diag_emit(dg);
         }
      }
   }
}

static void vlog_check_class(vlog_node_t v)
{
   const bool was_in_interface = in_interface;
   in_interface = false;
   APUSH(class_stack, v);
   vlog_check_arg_order(v);
   const int ndecls = vlog_decls(v);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(v, i);
      if (vlog_kind(d) == V_VAR_DECL && (vlog_flags(d) & VLOG_F_STATIC)) {
         const bool was_in_static = in_static_method;
         in_static_method = true;
         vlog_check(d);
         in_static_method = was_in_static;
      }
      else
         vlog_check(d);
   }
   vlog_check_class_protos(v);
   vlog_check_iface_conflicts(v);
   APOP(class_stack);
   in_interface = was_in_interface;

   // An abstract class need not implement everything
   if (vlog_flags(v) & VLOG_F_VIRTUAL)
      return;

   for (vlog_node_t c = v;; c = vlog_ref(c)) {
      const unsigned nifaces = vlog_class_ifaces(c);
      for (unsigned i = 0; i < nifaces; i++)
         vlog_check_iface_methods(v, vlog_class_iface(c, i));

      if (!vlog_has_ref(c))
         break;
   }
}

void vlog_check(vlog_node_t v)
{
   check_depth++;

   switch (vlog_kind(v)) {
   case V_MODULE:
      {
         const bool was_sv = in_sv_unit;
         const bool was_iface = in_interface;
         const bool was_checker = in_checker;
         in_sv_unit = !!(vlog_flags(v) & (VLOG_F_SYSTEMVERILOG
                                          | VLOG_F_INTERFACE
                                          | VLOG_F_CHECKER));
         in_interface = !!(vlog_flags(v) & VLOG_F_INTERFACE);
         in_checker = !!(vlog_flags(v) & VLOG_F_CHECKER);
         if (vlog_flags(v) & VLOG_F_INTERFACE) {
            const int ndecls = vlog_decls(v);
            for (int i = 0; i < ndecls; i++) {
               vlog_node_t d = vlog_decl(v, i);
               if (vlog_kind(d) == V_VAR_DECL)
                  vlog_set_flags(d, VLOG_F_PORT_VAR);
            }
         }
         vlog_check_module(v);
         in_sv_unit = was_sv;
         in_interface = was_iface;
         in_checker = was_checker;
      }
      break;
   case V_PACKAGE:
   case V_NAMESPACE:
      {
         const bool was_sv = in_sv_unit;
         in_sv_unit = true;
         vlog_check_decls(v);
         in_sv_unit = was_sv;
      }
      break;
   case V_BIND:
      vlog_check_stmts(v);
      break;
   case V_CONFIG:
      break;
   case V_CLASS_DECL:
      vlog_check_class(v);
      break;
   case V_NET_DECL:
      vlog_check_net_decl(v);
      break;
   case V_VAR_DECL:
   case V_LOCAL_DECL:
      vlog_check_var_decl(v);
      break;
   case V_PORT_DECL:
   case V_TF_PORT_DECL:
      vlog_check_port_decl(v);
      break;
   case V_MODPORT:
   case V_MODPORT_PORT:
   case V_IFACE_PORT:
      break;
   case V_PARAM_DECL:
      vlog_check_param_decl(v);
      break;
   case V_LOCALPARAM:
      vlog_check_localparam(v);
      break;
   case V_GENVAR_DECL:
      vlog_check_genvar_decl(v);
      break;
   case V_TYPE_DECL:
      vlog_check_type_decl(v);
      break;
   case V_ENUM_DECL:
      vlog_check_enum_decl(v);
      break;
   case V_STRUCT_DECL:
      vlog_check_struct_decl(v);
      break;
   case V_UNION_DECL:
      vlog_check_union_decl(v);
      break;
   case V_ENUM_NAME:
      vlog_check_enum_name(v);
      break;
   case V_ALWAYS:
      {
         // The process made for a procedural continuous assignment repeats
         // a statement that is also checked where it was written
         const bool saved = in_pca_process;
         const bool was_comb = in_always_comb;
         const bool was_ff = in_always_ff;
         in_pca_process = vlog_has_ident(v)
            && strncmp(istr(vlog_ident(v)), "$pca_always", 11) == 0;
         const bool is_dassert = vlog_has_ident(v)
            && strncmp(istr(vlog_ident(v)), "$dassert", 8) == 0;
         vlog_check_always_blocks(v);
         if (vlog_subkind(v) == V_ALWAYS_FF && !in_pca_process
             && vlog_stmts(v) == 1
             && vlog_kind(vlog_stmt(v, 0)) == V_TIMING) {
            vlog_node_t top_t = vlog_stmt(v, 0);
            vlog_check(vlog_value(top_t));
            in_always_ff = true;
            vlog_check_stmts(top_t);
            in_always_ff = was_ff;
         }
         else {
            if (!in_pca_process && !is_dassert
                && (vlog_subkind(v) == V_ALWAYS_COMB
                    || vlog_subkind(v) == V_ALWAYS_LATCH))
               in_always_comb = true;
            vlog_check_stmts(v);
            in_always_comb = was_comb;
         }
         in_pca_process = saved;
      }
      break;
   case V_INITIAL:
      {
         const bool was_ci = in_checker_initial;
         if (in_checker)
            in_checker_initial = true;
         vlog_check_stmts(v);
         in_checker_initial = was_ci;
      }
      break;
   case V_FOREVER:
      if (in_checker_initial)
         error_at(vlog_loc(v), "forever statement is not allowed in an "
                  "initial procedure inside a checker");
      loop_depth++;
      vlog_check_stmts(v);
      loop_depth--;
      break;
   case V_FINAL:
      {
         // A final procedure can only contain what a function can (9.2.3)
         const bool was_in_function = in_function;
         in_final = in_function = true;
         vlog_check_stmts(v);
         in_final = false;
         in_function = was_in_function;
      }
      break;
   case V_SEQ_BLOCK:
   case V_PROGRAM:
      vlog_check_decls(v);
      vlog_check_stmts(v);
      break;
   case V_GEN_BLOCK:
      in_generate++;
      vlog_check_decls(v);
      vlog_check_stmts(v);
      in_generate--;
      break;
   case V_CONSTRUCTOR:
      {
         vlog_check_decls(v);

         // The call of the constructor of the base class is first (8.15)
         const int nstmts = vlog_stmts(v);
         for (int i = 1; i < nstmts; i++) {
            vlog_node_t s = vlog_stmt(v, i);
            if (vlog_kind(s) == V_SUPER_CALL)
               error_at(vlog_loc(s), "super.new must be the first statement "
                        "in the constructor");
         }

         const bool was_in_function = in_function;
         const bool was_in_ctor = in_constructor;
         in_function = true;
         in_constructor = true;
         vlog_check_stmts(v);
         in_function = was_in_function;
         in_constructor = was_in_ctor;
      }
      break;
   case V_INST_LIST:
      vlog_check_inst_list(v);
      break;
   case V_MOD_INST:
      vlog_check_mod_inst(v);
      break;
   case V_PORT_CONN:
      vlog_check_port_conn(v);
      break;
   case V_PARAM_ASSIGN:
      vlog_check_param_assign(v);
      break;
   case V_FUNC_DECL:
      vlog_check_func_decl(v);
      break;
   case V_TASK_DECL:
      vlog_check_task_decl(v);
      break;
   case V_TIMING:
      vlog_check_timing(v);
      break;
   case V_IF:
      vlog_check_if(v);
      break;
   case V_IF_GENERATE:
      vlog_check_if_generate(v);
      break;
   case V_COND:
      vlog_check_cond(v);
      break;
   case V_CASE:
      vlog_check_case(v);
      break;
   case V_FOR_LOOP:
      loop_depth++;
      vlog_check_for_loop(v);
      loop_depth--;
      break;
   case V_FOR_GENERATE:
      in_generate++;
      vlog_check_for_loop(v);
      in_generate--;
      break;
   case V_FOREACH:
      vlog_check_expr(vlog_value(v));
      loop_depth++;
      vlog_check_stmts(v);
      loop_depth--;
      break;
   case V_REPEAT:
      vlog_check_repeat(v);
      break;
   case V_WHILE:
   case V_DO_WHILE:
      vlog_check_while(v);
      break;
   case V_BASSIGN:
      vlog_check_bassign(v);
      break;
   case V_NBASSIGN:
      vlog_check_nbassign(v);
      break;
   case V_RETURN:
      vlog_check_return(v);
      break;
   case V_SYS_TCALL:
      vlog_check_sys_tcall(v);
      break;
   case V_USER_TCALL:
      vlog_check_user_tcall(v);
      break;
   case V_SUPER_CALL:
      vlog_check_super_call(v);
      break;
   case V_VOID_CALL:
      {
         vlog_node_t prev = void_call_target;
         void_call_target = vlog_value(v);
         vlog_check_expr(vlog_value(v));
         void_call_target = prev;
      }
      break;
   case V_EVENT_CONTROL:
      vlog_check_event_control(v);
      break;
   case V_DELAY_CONTROL:
      vlog_check_delay_control(v);
      break;
   case V_GATE_INST:
      vlog_check_gate_inst(v);
      break;
   case V_ASSIGN:
      vlog_check_assign(v);
      break;
   case V_FORCE:
      vlog_check_force(v);
      break;
   case V_RELEASE:
      vlog_check_release(v);
      break;
   case V_OP_ASSIGN:
      vlog_check_op_assign(v);
      break;
   case V_PREFIX:
   case V_POSTFIX:
      vlog_check_prefix_postfix(v);
      break;
   case V_DEASSIGN:
      vlog_check_deassign(v);
      break;
   case V_PRIMITIVE:
      vlog_check_primitive(v);
      break;
   case V_DATA_TYPE:
      vlog_check_data_type(v);
      break;
   case V_DIMENSION:
      vlog_check_dimension(v);
      break;
   case V_WAIT:
      vlog_check_wait(v);
      break;
   case V_SPECIFY:
      vlog_check_specify(v);
      break;
   case V_IMPORT_DECL:
   case V_DPI_EXPORT:
   case V_DISABLE:
      break;
   case V_LOOP_JUMP:
      if (loop_depth == 0)
         error_at(vlog_loc(v), "'%s' statement can only be used inside a loop",
                  vlog_subkind(v) == V_JUMP_BREAK ? "break" : "continue");
      break;
   case V_ASSERT:
   case V_ASSUME:
   case V_COVER:
      vlog_check_assertion(v);
      break;
   case V_SVA_OP:
      vlog_check_sva_op(v);
      break;
   case V_SVA_DECL:
      vlog_check_sva_decl(v);
      break;
   case V_PROP_SPEC:
      vlog_check_prop_spec(v);
      break;
   case V_FORK_CTRL:
      if (in_function && vlog_subkind(v) == V_FORK_WAIT)
         error_at(vlog_loc(v), "wait fork cannot be used in a function as "
                  "functions must not block");
      break;
   case V_FORK:
      {
         const bool blocks = vlog_subkind(v) != V_FORK_JOIN_NONE;
         if (in_function && blocks)
            error_at(vlog_loc(v), "fork in a function must use join_none as "
                     "functions must not block");

         vlog_check_decls(v);

         bool found_return = false;
         vlog_visit(v, vlog_find_return_cb, &found_return);
         if (found_return)
            error_at(vlog_loc(v), "a return statement is not allowed inside "
                     "a fork block");

         if (vlog_subkind(v) == V_FORK_JOIN_NONE) {
            // IEEE 1800-2017 13.5.2: non-static ref arguments may appear in
            // fork block_item_declaration initializers, not in forked stmts
            const int nstmts = vlog_stmts(v);
            for (int i = 0; i < nstmts; i++)
               vlog_visit_only(vlog_stmt(v, i), vlog_check_fork_ref_cb,
                               NULL, V_REF);
         }

         // The statements of a fork run in their own processes
         const bool was_in_function = in_function;
         const unsigned was_loop_depth = loop_depth;
         in_function = false;
         loop_depth = 0;
         vlog_check_stmts(v);
         in_function = was_in_function;
         loop_depth = was_loop_depth;
      }
      break;
   case V_METHOD_CALL:
      stmt_method_call = v;
      (void)vlog_check_expr(v);
      if ((vlog_subkind(v) == V_METHOD_USER
           || vlog_subkind(v) == V_METHOD_CLASS) && vlog_has_ref(v))
         vlog_check_discarded(v, vlog_ref(v));
      break;
   case V_MEMBER_REF:
   case V_STD_RANDOMIZE:
      (void)vlog_check_expr(v);
      break;
   case V_CONSTRAINT:
      vlog_check_cons_items(v);
      break;
   case V_RANDCASE:
      vlog_check_stmts(v);
      break;
   case V_RANDCASE_ITEM:
      vlog_check_integral(vlog_value(v), "randcase weight");
      vlog_check_stmts(v);
      break;
   case V_EVENT_TRIGGER:
      {
         vlog_node_t value = vlog_value(v);
         if (vlog_check_expr(value)) {
            vlog_node_t type = vlog_get_type(value);
            if (type != NULL && vlog_kind(type) == V_DATA_TYPE
                && vlog_subkind(type) != DT_EVENT)
               error_at(vlog_loc(value), "'%s' is not an event",
                        istr(vlog_ident(v)));
            else if (vlog_subkind(v) == 1) {
               if (vlog_nba_target_is_automatic(value))
                  error_at(vlog_loc(value), "a non-blocking event trigger "
                           "cannot target an automatic variable");
               else if (vlog_nba_target_is_dynamic_elem(value))
                  error_at(vlog_loc(value), "a non-blocking event trigger "
                           "cannot target an element of a dynamically sized "
                           "array");
            }
         }
      }
      break;
   case V_DEFPARAM:
      vlog_check_defparam(v);
      break;
   default:
      CANNOT_HANDLE(v);
   }

   if (--check_depth == 0 && const_funcs.count > 0)
      vlog_resolve_const_funcs();
}

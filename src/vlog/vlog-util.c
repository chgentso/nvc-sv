//
//  Copyright (C) 2024-2026 Nick Gasson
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
#include "ident.h"
#include "hash.h"
#include "diag.h"
#include "lib.h"
#include "option.h"
#include "thread.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-number.h"
#include "vlog/vlog-phase.h"
#include "vlog/vlog-sparse.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <string.h>
#include <inttypes.h>

static bool vlog_is_from_bind(vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_NET_DECL:
   case V_INST_LIST:
   case V_HIER_REF:
      return !!(vlog_flags(v) & VLOG_F_FROM_BIND);
   default:
      return false;
   }
}

const loc_t *vlog_unit_protect_loc(vlog_node_t v)
{
   if (v == NULL)
      return NULL;
   const loc_t *loc = vlog_loc(v);
   if (loc_is_protected(loc))
      return loc;

   switch (vlog_kind(v)) {
   case V_MODULE:
   case V_INST_BODY:
   case V_PROGRAM:
      for (int i = 0; i < vlog_ports(v); i++) {
         vlog_node_t p = vlog_port(v, i);
         if (vlog_is_from_bind(p))
            continue;
         loc = vlog_loc(p);
         if (loc_is_protected(loc))
            return loc;
      }
      // Fall through
   case V_PACKAGE:
   case V_CLASS_DECL:
   case V_GEN_BLOCK:
      for (int i = 0; i < vlog_decls(v); i++) {
         vlog_node_t d = vlog_decl(v, i);
         if (vlog_is_from_bind(d))
            continue;
         loc = vlog_loc(d);
         if (loc_is_protected(loc))
            return loc;
      }
      if (vlog_kind(v) != V_CLASS_DECL && vlog_kind(v) != V_PACKAGE) {
         for (int i = 0; i < vlog_stmts(v); i++) {
            vlog_node_t s = vlog_stmt(v, i);
            if (vlog_is_from_bind(s))
               continue;
            if (vlog_kind(s) == V_GEN_BLOCK) {
               loc = vlog_unit_protect_loc(s);
               if (loc != NULL)
                  return loc;
            }
            else {
               loc = vlog_loc(s);
               if (loc_is_protected(loc))
                  return loc;
            }
         }
      }
      break;
   default:
      break;
   }
   return NULL;
}

bool vlog_is_net(vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_REF:
   case V_HIER_REF:
      return vlog_has_ref(v) ? vlog_is_net(vlog_ref(v)) : false;
   case V_PORT_DECL:
      return vlog_has_ref(v) ? vlog_is_net(vlog_ref(v)) : true;
   case V_NET_DECL:
      return true;
   case V_BIT_SELECT:
   case V_PART_SELECT:
      return vlog_is_net(vlog_value(v));
   case V_CONCAT:
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++) {
            if (!vlog_is_net(vlog_param(v, i)))
               return false;
         }
         return true;
      }
   default:
      return false;
   }
}

vlog_node_t vlog_gate_dimension(vlog_node_t gate)
{
   const int nparams = vlog_params(gate);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(gate, i);
      if (vlog_kind(p) == V_DIMENSION)
         return p;
   }

   return NULL;
}

unsigned vlog_dimensions(vlog_node_t v)
{
   return vlog_ranges(vlog_type(v)) + vlog_ranges(v);
}

static vlog_node_t vlog_param_pattern(vlog_node_t v)
{
   // The assignment pattern which is the value of a parameter

   if (vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return NULL;

   vlog_node_t decl = vlog_ref(v);
   if (vlog_kind(decl) != V_LOCALPARAM && vlog_kind(decl) != V_PARAM_DECL)
      return NULL;
   else if (!vlog_has_value(decl) || vlog_kind(vlog_value(decl)) != V_PATTERN_EXPR)
      return NULL;

   return decl;
}

static vlog_node_t vlog_const_element(vlog_node_t v)
{
   // The expression of an element of a parameter array, or of a member of
   // a structure in a parameter, where the index is constant

   switch (vlog_kind(v)) {
   case V_BIT_SELECT:
      {
         if (vlog_params(v) != 1)
            return NULL;

         vlog_node_t decl = vlog_param_pattern(vlog_value(v));
         if (decl == NULL || vlog_ranges(decl) != 1)
            return NULL;

         int64_t index, left, right;
         if (!vlog_get_const(vlog_param(v, 0), &index)
             || !vlog_bounds(vlog_range(decl, 0), &left, &right))
            return NULL;

         vlog_node_t pattern = vlog_value(decl);
         const int64_t pos = left <= right ? index - left : left - index;
         if (pos < 0 || pos >= vlog_params(pattern))
            return NULL;

         vlog_node_t item = vlog_param(pattern, pos);
         if (vlog_subkind(item) != 0 || vlog_has_left(item))
            return NULL;

         return vlog_right(item);
      }
   case V_MEMBER_REF:
      {
         if (!vlog_has_ref(v))
            return NULL;

         vlog_node_t val = vlog_value(v);
         vlog_node_t decl = vlog_param_pattern(val);
         vlog_node_t base = decl != NULL ? vlog_value(decl)
            : vlog_const_element(val);
         if (base == NULL || vlog_kind(base) != V_PATTERN_EXPR)
            return NULL;

         vlog_node_t member = vlog_ref(v);
         const int nitems = vlog_params(base);
         for (int i = 0; i < nitems; i++) {
            vlog_node_t item = vlog_param(base, i);
            if (vlog_has_left(item) && vlog_kind(vlog_left(item)) == V_REF
                && vlog_has_ref(vlog_left(item))
                && vlog_ref(vlog_left(item)) == member)
               return vlog_right(item);
         }

         // Positional items follow the order of the members
         vlog_node_t st = vlog_get_type(vlog_value(v));
         if (st == NULL || vlog_kind(st) != V_STRUCT_DECL
             || vlog_decls(st) != nitems)
            return NULL;

         for (int i = 0; i < nitems; i++) {
            vlog_node_t item = vlog_param(base, i);
            if (vlog_decl(st, i) == member && vlog_subkind(item) == 0
                && !vlog_has_left(item))
               return vlog_right(item);
         }

         return NULL;
      }
   default:
      return NULL;
   }
}

vlog_node_t vlog_mtm_select(vlog_node_t v)
{
   // The minimum, typical or maximum of a min:typ:max expression is
   // chosen by the tool (1800-2017 11.11), here by --delay

   assert(vlog_kind(v) == V_MIN_TYP_MAX);

   switch (opt_get_int(OPT_DELAY_SELECT)) {
   case 1:  return vlog_left(v);
   case 2:  return vlog_right(v);
   default: return vlog_value(v);
   }
}

bool vlog_get_const(vlog_node_t v, int64_t *value)
{
   if (v == NULL)
      return false;

   switch (vlog_kind(v)) {
   case V_BIT_SELECT:
   case V_MEMBER_REF:
      {
         vlog_node_t e = vlog_const_element(v);
         return e != NULL && vlog_get_const(e, value);
      }
   case V_NUMBER:
      {
         number_t n = vlog_number(v);
         if (number_is_defined(n)) {
            *value = number_integer(n);
            return true;
         }
         else
            return false;
      }
   case V_REF:
      return vlog_has_ref(v) && vlog_get_const(vlog_ref(v), value);
   case V_MIN_TYP_MAX:
      return vlog_get_const(vlog_mtm_select(v), value);
   case V_LOCALPARAM:
   case V_PARAM_DECL:
      return vlog_has_value(v) && vlog_get_const(vlog_value(v), value);
   case V_ENUM_NAME:
      {
         if (!vlog_has_value(v) || !vlog_get_const(vlog_value(v), value))
            return false;

         // A value such as W'(4) folded before it was converted to the
         // base type is signed but the name has the unsigned base type
         vlog_node_t num = vlog_value(v);
         if (*value < 0 && vlog_kind(num) == V_NUMBER && vlog_has_type(v)
             && number_signed(vlog_number(num))) {
            vlog_node_t etype = vlog_type(v);
            vlog_node_t base = vlog_has_type(etype)
               ? vlog_get_type(vlog_type(etype)) : NULL;
            const unsigned width = number_width(vlog_number(num));
            if (base != NULL && vlog_kind(base) == V_DATA_TYPE
                && !vlog_is_signed(base) && width < 64)
               *value &= (INT64_C(1) << width) - 1;
         }
         return true;
      }
   case V_CONCAT:
      if (vlog_params(v) == 1 && !vlog_has_value(v))
         return vlog_get_const(vlog_param(v, 0), value);
      else
         return false;
   case V_UNARY:
      if (vlog_subkind(v) == V_UNARY_NEG
          && vlog_get_const(vlog_value(v), value)) {
         *value = -*value;
         return true;
      }
      else
         return false;
   default:
      return false;
   }
}

int64_t vlog_must_be_const(vlog_node_t v)
{
   int64_t value;
   if (vlog_get_const(v, &value))
      return value;

   fatal_at(vlog_loc(v), "expression is not constant");
}

bool vlog_is_const(vlog_node_t v)
{
   if (v == NULL)
      return false;

   switch (vlog_kind(v)) {
   case V_BIT_SELECT:
   case V_MEMBER_REF:
      {
         vlog_node_t e = vlog_const_element(v);
         return e != NULL && vlog_is_const(e);
      }
   case V_NUMBER:
      return true;
   case V_REF:
      return vlog_has_ref(v) && vlog_is_const(vlog_ref(v));
   case V_LOCALPARAM:
   case V_PARAM_DECL:
      return vlog_has_value(v) && vlog_is_const(vlog_value(v));
   case V_ENUM_NAME:
      return vlog_has_value(v) && vlog_is_const(vlog_value(v));
   case V_CONCAT:
      if (vlog_params(v) == 1 && !vlog_has_value(v))
         return vlog_is_const(vlog_param(v, 0));
      return false;
   default:
      return false;
   }
}

bool vlog_is_up(vlog_node_t v)
{
   assert(vlog_kind(v) == V_DIMENSION);

   int64_t left, right;
   vlog_bounds(v, &left, &right);

   return left < right;
}

static void vlog_overridable_cb(vlog_node_t v, void *context)
{
   int *depth = context;

   if (*depth < 0 || !vlog_has_ref(v)) {
      *depth = -1;
      return;
   }

   vlog_node_t decl = vlog_ref(v);
   switch (vlog_kind(decl)) {
   case V_LOCALPARAM:
      if (*depth < 16 && vlog_has_value(decl)) {
         (*depth)++;
         vlog_visit_only(vlog_value(decl), vlog_overridable_cb, context,
                         V_REF);
         if (*depth >= 0)
            (*depth)--;
      }
      else
         *depth = -1;
      break;
   case V_ENUM_NAME:
      break;
   default:
      // A parameter which an instance may override, a genvar, ...
      *depth = -1;
      break;
   }
}

bool vlog_known_before_elab(vlog_node_t v)
{
   // True if no name in V is a parameter an instance may override, or a
   // local parameter computed from one: [N] with N a parameter has the
   // size of the value the instance gives N

   int depth = 0;
   vlog_visit_only(v, vlog_overridable_cb, &depth, V_REF);
   return depth >= 0;
}

bool vlog_range_bound(vlog_node_t v, int64_t *value)
{
   // Constant bound of an array before parameters have been folded

   if (vlog_kind(v) == V_BINARY && (vlog_subkind(v) == V_BINARY_MINUS
                                    || vlog_subkind(v) == V_BINARY_PLUS)) {
      int64_t l, r;
      if (!vlog_range_bound(vlog_left(v), &l)
          || !vlog_range_bound(vlog_right(v), &r))
         return false;

      *value = vlog_subkind(v) == V_BINARY_MINUS ? l - r : l + r;
      return true;
   }

   return vlog_get_const(v, value);
}

bool vlog_bounds(vlog_node_t v, int64_t *left, int64_t *right)
{
   if (vlog_kind(v) == V_DIMENSION && vlog_subkind(v) == V_DIM_UNSIZED) {
      // An open array or an error such as [] for a port has no bounds
      *left = *right = 0;
      return false;
   }

   bool is_defined = true;
   is_defined &= vlog_get_const(vlog_left(v), left);
   is_defined &= vlog_get_const(vlog_right(v), right);
   return is_defined;
}

bool vlog_is_real(vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_REAL:
      return true;
   case V_BINARY:
      switch (vlog_subkind(v)) {
      case V_BINARY_PLUS:
      case V_BINARY_MINUS:
      case V_BINARY_TIMES:
      case V_BINARY_DIVIDE:
      case V_BINARY_EXP:
         return vlog_is_real(vlog_left(v)) || vlog_is_real(vlog_right(v));
      default:
         return false;
      }
   case V_UNARY:
      switch (vlog_subkind(v)) {
      case V_UNARY_IDENTITY:
      case V_UNARY_NEG:
         return vlog_is_real(vlog_value(v));
      default:
         return false;
      }
   case V_COND_EXPR:
      return vlog_is_real(vlog_left(v)) || vlog_is_real(vlog_right(v));
   case V_MIN_TYP_MAX:
      return vlog_is_real(vlog_value(v));
   default:
      {
         vlog_node_t type = vlog_get_type(v);
         if (type == NULL || vlog_kind(type) != V_DATA_TYPE)
            return false;

         switch (vlog_subkind(type)) {
         case DT_REAL:
         case DT_SHORTREAL:
         case DT_REALTIME:
            return true;
         default:
            return false;
         }
      }
   }
}

bool vlog_is_fixed_unpacked(vlog_node_t decl)
{
   switch (vlog_kind(decl)) {
   case V_VAR_DECL:
   case V_NET_DECL:
   case V_PORT_DECL:
   case V_TF_PORT_DECL:
   case V_LOCAL_DECL:
   case V_PARAM_DECL:
   case V_LOCALPARAM:
      return vlog_ranges(decl) > 0
         && vlog_subkind(vlog_range(decl, 0)) == V_DIM_UNPACKED;
   default:
      return false;
   }
}

unsigned vlog_tag_bits(vlog_node_t v)
{
   assert(vlog_kind(v) == V_UNION_DECL);

   // The tag of a packed tagged union is held above the largest member
   return MAX(1, ilog2(vlog_decls(v)));
}

bool vlog_is_two_state(vlog_node_t type)
{
   // A packed structure is two-state if every member is

   switch (vlog_kind(type)) {
   case V_TYPE_DECL:
      return vlog_is_two_state(vlog_type(type));
   case V_DATA_TYPE:
      switch (vlog_subkind(type)) {
      case DT_BIT:
      case DT_INT:
      case DT_SHORTINT:
      case DT_LONGINT:
      case DT_BYTE:
         return true;
      default:
         return false;
      }
   case V_UNION_DECL:
      {
         if (!(vlog_flags(type) & VLOG_F_PACKED)
             || (vlog_flags(type) & VLOG_F_TAGGED))
            return false;

         const int ndecls = vlog_decls(type);
         for (int i = 0; i < ndecls; i++) {
            if (!vlog_is_two_state(vlog_type(vlog_decl(type, i))))
               return false;
         }

         return ndecls > 0;
      }
   case V_STRUCT_DECL:
      {
         if (!(vlog_flags(type) & VLOG_F_PACKED))
            return false;

         const int ndecls = vlog_decls(type);
         for (int i = 0; i < ndecls; i++) {
            if (!vlog_is_two_state(vlog_type(vlog_decl(type, i))))
               return false;
         }

         return ndecls > 0;
      }
   default:
      return false;
   }
}

static bool type_is_four_state(vlog_node_t type)
{
   if (type == NULL)
      return true;
   else if (vlog_kind(type) == V_ENUM_DECL)
      return !vlog_has_type(type) ? false
         : type_is_four_state(vlog_get_type(vlog_type(type)));
   return !vlog_is_two_state(type);
}

bool vlog_sampled_value_call(vlog_node_t v)
{
   // The sampled value functions that return the type of their argument
   // (16.9.3)
   if (vlog_params(v) == 0)
      return false;

   ident_t id = vlog_ident(v);
   return id == ident_new("$past") || id == ident_new("$sampled");
}

bool vlog_sampled_bool_call(vlog_node_t v)
{
   // The sampled value functions that return a single bit (16.9.3)
   if (vlog_params(v) == 0)
      return false;

   ident_t id = vlog_ident(v);
   return id == ident_new("$rose") || id == ident_new("$fell")
      || id == ident_new("$stable") || id == ident_new("$changed");
}

bool vlog_is_four_state(vlog_node_t v)
{
   // An operation is four-state if any of its operands is (11.8.1)

   switch (vlog_kind(v)) {
   case V_NUMBER:
      return !number_is_defined(vlog_number(v));
   case V_STRING:
   case V_REAL:
      return false;
   case V_UNARY:
      return vlog_is_four_state(vlog_value(v));
   case V_BINARY:
      return vlog_is_four_state(vlog_left(v))
         || vlog_is_four_state(vlog_right(v));
   case V_COND_EXPR:
      return vlog_is_four_state(vlog_value(v))
         || vlog_is_four_state(vlog_left(v))
         || vlog_is_four_state(vlog_right(v));
   case V_CONCAT:
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++) {
            if (vlog_is_four_state(vlog_param(v, i)))
               return true;
         }
         return false;
      }
   case V_MIN_TYP_MAX:
      return vlog_is_four_state(vlog_value(v));
   case V_OP_ASSIGN:
   case V_PREFIX:
   case V_POSTFIX:
      return vlog_is_four_state(vlog_target(v));
   case V_PART_SELECT:
      return vlog_is_four_state(vlog_value(v));
   case V_BIT_SELECT:
      {
         vlog_node_t etype = vlog_select_type(v);
         if (etype != NULL)
            return type_is_four_state(etype);
         return vlog_is_four_state(vlog_value(v));
      }
   case V_CAST:
      switch (vlog_subkind(v)) {
      case V_CAST_TYPE:
         return type_is_four_state(vlog_get_type(vlog_type(v)));
      case V_CAST_WIDTH:
         return vlog_is_four_state(vlog_value(v));
      default:
         return true;
      }
   case V_SYS_FCALL:
      switch (vlog_subkind(v)) {
      case V_SYSTF_SIGNED:
      case V_SYSTF_UNSIGNED:
         return vlog_is_four_state(vlog_param(v, 0));
      default:
         if (vlog_sampled_value_call(v))
            return vlog_is_four_state(vlog_param(v, 0));
         {
            // Declared to return int, int unsigned or bit (18.13, 20.9)
            static const char *const names[] = {
               "$urandom", "$urandom_range", "$countbits", "$countones",
               "$onehot", "$onehot0", "$isunknown",
            };

            for (int i = 0; i < ARRAY_LEN(names); i++) {
               if (vlog_ident(v) == ident_new(names[i]))
                  return false;
            }

            return true;
         }
      }
   case V_METHOD_CALL:
      {
         vlog_node_t type = vlog_get_type(v);
         if (type != NULL)
            return type_is_four_state(type);

         switch (vlog_subkind(v)) {
         case V_METHOD_USER:
         case V_METHOD_CLASS:
            return true;
         default:
            return false;   // Built-in methods returning int
         }
      }
   default:
      {
         vlog_node_t type = vlog_get_type(v);
         return type == NULL || type_is_four_state(type);
      }
   }
}

static bool vlog_type_has_static_shape(vlog_node_t type)
{
   if (type == NULL)
      return false;

   switch (vlog_kind(type)) {
   case V_TYPE_DECL:
   case V_ENUM_DECL:
      return vlog_has_type(type) && vlog_type_has_static_shape(vlog_type(type));
   case V_STRUCT_DECL:
   case V_UNION_DECL:
      {
         const int ndecls = vlog_decls(type);
         for (int i = 0; i < ndecls; i++) {
            vlog_node_t m = vlog_decl(type, i);
            if (!vlog_has_type(m) || !vlog_type_has_static_shape(vlog_type(m)))
               return false;
            const int nranges = vlog_ranges(m);
            for (int j = 0; j < nranges; j++) {
               if (vlog_subkind(vlog_range(m, j)) == V_DIM_UNSIZED)
                  return false;
            }
         }
         return true;
      }
   case V_DATA_TYPE:
      if (vlog_subkind(type) == DT_DYNARRAY && vlog_ranges(type) > 0)
         return vlog_has_type(type)
            && vlog_type_has_static_shape(vlog_type(type));
      return !vlog_is_dynamic_type(type);
   default:
      return !vlog_is_dynamic_type(type);
   }
}

bool vlog_has_static_shape(vlog_node_t v)
{
   // The dimensions of a variable do not depend on its value

   switch (vlog_kind(v)) {
   case V_NUMBER:
   case V_REAL:
      return true;
   case V_REF:
      if (vlog_has_ref(v)) {
         vlog_node_t d = vlog_ref(v);
         return vlog_kind(d) == V_LOCALPARAM || vlog_kind(d) == V_PARAM_DECL
            || (is_data_type(d)
                ? vlog_type_has_static_shape(d)
                : vlog_has_type(d) && vlog_type_has_static_shape(vlog_type(d)));
      }
      return false;
   case V_HIER_REF:
      if (vlog_has_ref(v)) {
         vlog_node_t d = vlog_ref(v);
         return vlog_kind(d) == V_LOCALPARAM || vlog_kind(d) == V_PARAM_DECL
            || (vlog_has_type(d) && vlog_type_has_static_shape(vlog_type(d)));
      }
      return true;
   case V_MEMBER_REF:
      {
         if (!vlog_has_ref(v)
             && (vlog_typeparam_pending(v) || vlog_virtual_chain(vlog_value(v))))
            return true;
         vlog_node_t type = vlog_get_type(v);
         return type != NULL && vlog_type_has_static_shape(type);
      }
   case V_BIT_SELECT:
      {
         vlog_node_t type = vlog_get_type(v);
         return vlog_has_static_shape(vlog_value(v))
            && (type != NULL ? vlog_type_has_static_shape(type) : true);
      }
   case V_PART_SELECT:
      return vlog_has_static_shape(vlog_value(v)) && vlog_size(v) != 0;
   case V_CONCAT:
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++) {
            if (!vlog_has_static_shape(vlog_param(v, i)))
               return false;
         }

         return true;
      }
   case V_CAST:
      if (vlog_subkind(v) == V_CAST_TYPEREF || vlog_subkind(v) == V_CAST_TYPE)
         return vlog_type_has_static_shape(vlog_type(v));
      else
         return vlog_width(v) != 0;
   case V_SYS_FCALL:
      if (vlog_sampled_value_call(v))
         return vlog_has_static_shape(vlog_param(v, 0));
      else if (vlog_sampled_bool_call(v))
         return true;
      return false;
   default:
      return false;
   }
}

static inline uint64_t sat_mul_u64(uint64_t a, uint64_t b)
{
   if (a == 0 || b == 0)
      return 0;
   if (a > UINT64_MAX / b)
      return UINT64_MAX;
   return a * b;
}

static inline uint64_t sat_add_u64(uint64_t a, uint64_t b)
{
   if (a > UINT64_MAX - b)
      return UINT64_MAX;
   return a + b;
}

uint64_t vlog_size64(vlog_node_t v)
{
   if (v == NULL)
      return 0;

   switch (vlog_kind(v)) {
   case V_DATA_TYPE:
   case V_VAR_DECL:
   case V_NET_DECL:
   case V_PORT_DECL:
   case V_TF_PORT_DECL:
   case V_LOCAL_DECL:
   case V_PARAM_DECL:
   case V_LOCALPARAM:
      {
         uint64_t size = 1;

         const int nranges = vlog_ranges(v);
         for (int i = 0; i < nranges; i++)
            size = sat_mul_u64(size, vlog_size64(vlog_range(v, i)));

         // Packed array of structures
         if (vlog_kind(v) == V_DATA_TYPE && vlog_has_type(v)
             && !vlog_is_dynamic_type(v))
            size = sat_mul_u64(size, vlog_size64(vlog_type(v)));

         return size;
      }
   case V_FUNC_DECL:
   case V_ENUM_NAME:
      return 1;  // No unpacked dimensions
   case V_PART_SELECT:
      if (vlog_subkind(v) != V_RANGE_CONST) {
         int64_t width;
         if (vlog_get_const(vlog_right(v), &width) && width > 0)
            return (uint64_t)width;
         else
            return 0;  // Undefined
      }
      // Fall-through
   case V_DIMENSION:
      {
         if (vlog_subkind(v) == V_DIM_UNSIZED
             || vlog_subkind(v) == V_DIM_ASSOC)
            return 0;   // Unknown

         int64_t left, right;
         if (!vlog_bounds(v, &left, &right))
            return 0;  // Undefined

         const uint64_t span = left < right
            ? (uint64_t)right - (uint64_t)left
            : (uint64_t)left - (uint64_t)right;
         return span == UINT64_MAX ? UINT64_MAX : span + 1;
      }
   case V_TYPE_DECL:
   case V_ENUM_DECL:
      return vlog_size64(vlog_type(v));
   case V_REF:
      if (vlog_has_ref(v))
         return vlog_size64(vlog_ref(v));
      CANNOT_HANDLE(v);
   case V_UNION_DECL:
      if (vlog_flags(v) & VLOG_F_PACKED) {
         uint64_t width = 0;
         const bool tagged = !!(vlog_flags(v) & VLOG_F_TAGGED);

         const int ndecls = vlog_decls(v);
         for (int i = 0; i < ndecls; i++) {
            vlog_node_t d = vlog_decl(v, i);
            if (tagged && (vlog_flags(d) & VLOG_F_VOID))
               continue;
            width = MAX(width, vlog_size64(vlog_type(d)));
         }

         if (tagged)
            width = sat_add_u64(width, vlog_tag_bits(v));

         return width;
      }
      else
         return 0;  // Undefined
   case V_STRUCT_DECL:
      if (vlog_flags(v) & VLOG_F_PACKED) {
         uint64_t width = 0;

         const int ndecls = vlog_decls(v);
         for (int i = 0; i < ndecls; i++)
            width = sat_add_u64(width, vlog_size64(vlog_type(vlog_decl(v, i))));

         return width;
      }
      else
         return 0;  // Undefined
   case V_CLASS_DECL:
      return 0;  // Undefined
   default:
      CANNOT_HANDLE(v);
   }
}

unsigned vlog_size(vlog_node_t v)
{
   // Saturate so that a huge declaration is rejected by the caller
   // rather than wrapping around
   const uint64_t size = vlog_size64(v);
   return MIN(size, UINT32_MAX);
}

static bool accept_interface(object_t *obj)
{
   vlog_node_t v = vlog_from_object(obj);
   return v != NULL && vlog_kind(v) == V_MODULE
      && (vlog_flags(v) & VLOG_F_INTERFACE);
}

vlog_node_t vlog_find_interface(ident_t name)
{
   LOCAL_TEXT_BUF tb = tb_new();
   tb_istr(tb, name);
   tb_upcase(tb);

   lib_t work = lib_work();
   ident_t qual = ident_prefix(lib_name(work), ident_new(tb_get(tb)), '.');
   object_t *obj = lib_get_generic(work, qual, NULL);
   if (obj == NULL) {
      // The interface may be in another library on the search path
      lib_t where;
      obj = lib_search_generic(ident_new(tb_get(tb)), accept_interface,
                               &where);
   }

   return obj != NULL ? vlog_from_object(obj) : NULL;
}

vlog_node_t vlog_virtual_iface(vlog_node_t type)
{
   // The interface of a virtual interface type, which may be declared
   // after the type is used

   assert(vlog_kind(type) == V_DATA_TYPE && vlog_subkind(type) == DT_VIRTUAL);

   if (vlog_has_ref(type))
      return vlog_ref(type);

   return vlog_find_interface(vlog_ident(type));
}

bool vlog_virtual_pending(vlog_node_t v)
{
   // The prefix has a virtual interface type whose interface was not
   // declared when the reference was parsed

   if (vlog_has_ref(v))
      return false;

   vlog_node_t type = vlog_get_type(vlog_value(v));
   return type != NULL && vlog_kind(type) == V_DATA_TYPE
      && vlog_subkind(type) == DT_VIRTUAL;
}

bool vlog_uses_typeparam(vlog_node_t type)
{
   while (type != NULL) {
      if (vlog_kind(type) == V_TYPE_DECL) {
         if (vlog_flags(type) & VLOG_F_TYPEPARAM)
            return true;
         type = vlog_has_type(type) ? vlog_type(type) : NULL;
      }
      else if (vlog_kind(type) == V_DATA_TYPE && vlog_has_type(type))
         type = vlog_type(type);
      else
         break;
   }

   return false;
}

bool vlog_typeparam_pending(vlog_node_t v)
{
   // The prefix is an object whose type is a type parameter so the fields
   // it has are not known until the instance is elaborated

   if (vlog_kind(v) != V_MEMBER_REF || vlog_has_ref(v))
      return false;

   for (vlog_node_t p = vlog_value(v); ; p = vlog_value(p)) {
      switch (vlog_kind(p)) {
      case V_BIT_SELECT:
      case V_PART_SELECT:
         continue;
      case V_MEMBER_REF:
         {
            // A member of a virtual interface is resolved via the interface's
            // specialised type (lookup_member / vlog_member_decl), never via
            // module-instantiation elaboration in vlog-inst.c.
            vlog_node_t pt = vlog_get_type(vlog_value(p));
            if (pt != NULL && vlog_kind(pt) == V_DATA_TYPE
                && vlog_subkind(pt) == DT_VIRTUAL)
               return false;
         }
         if (vlog_has_ref(p)) {
            vlog_node_t d = vlog_ref(p);
            switch (vlog_kind(d)) {
            case V_VAR_DECL:
            case V_NET_DECL:
            case V_PORT_DECL:
            case V_PARAM_DECL:
            case V_LOCALPARAM:
            case V_LOCAL_DECL:
            case V_TF_PORT_DECL:
               if (vlog_has_type(d) && vlog_uses_typeparam(vlog_type(d)))
                  return true;
               break;
            default:
               break;
            }
         }
         continue;
      case V_REF:
         if (!vlog_has_ref(p))
            return false;
         {
            vlog_node_t d = vlog_ref(p);
            switch (vlog_kind(d)) {
            case V_VAR_DECL:
            case V_NET_DECL:
            case V_PORT_DECL:
            case V_PARAM_DECL:
            case V_LOCALPARAM:
            case V_LOCAL_DECL:
            case V_TF_PORT_DECL:
               return vlog_has_type(d) && vlog_uses_typeparam(vlog_type(d));
            default:
               return false;
            }
         }
      default:
         return false;
      }
   }
}

bool vlog_type_matches_restrict(unsigned r, vlog_node_t dt)
{
   r &= VLOG_F_RESTRICT_MASK;
   if (r == 0 || dt == NULL)
      return true;

   vlog_node_t bt = vlog_get_type(dt);
   if (bt == NULL)
      return true;

   if (r & VLOG_F_RESTRICT_ENUM)
      return vlog_kind(bt) == V_ENUM_DECL;
   if (r & VLOG_F_RESTRICT_STRUCT)
      return vlog_kind(bt) == V_STRUCT_DECL;
   if (r & VLOG_F_RESTRICT_UNION)
      return vlog_kind(bt) == V_UNION_DECL;
   if (r & VLOG_F_RESTRICT_CLASS)
      return vlog_kind(bt) == V_CLASS_DECL
         && !(vlog_flags(bt) & VLOG_F_INTERFACE);
   if (r & VLOG_F_RESTRICT_IFACE)
      return vlog_kind(bt) == V_CLASS_DECL
         && (vlog_flags(bt) & VLOG_F_INTERFACE);
   return true;
}

const char *vlog_type_restrict_str(unsigned r)
{
   if (r & VLOG_F_RESTRICT_ENUM)   return "enum";
   if (r & VLOG_F_RESTRICT_STRUCT) return "struct";
   if (r & VLOG_F_RESTRICT_UNION)  return "union";
   if (r & VLOG_F_RESTRICT_CLASS)  return "class";
   if (r & VLOG_F_RESTRICT_IFACE)  return "interface class";
   return "type";
}

bool vlog_virtual_chain(vlog_node_t v)
{
   // A selection from a member of a virtual interface whose interface was
   // not declared when the reference was parsed, possibly through elements
   // and members of structures: nothing is known of its type until then

   switch (vlog_kind(v)) {
   case V_BIT_SELECT:
   case V_PART_SELECT:
      return vlog_virtual_chain(vlog_value(v));
   case V_MEMBER_REF:
      if (vlog_has_ref(v))
         return false;
      return vlog_virtual_pending(v) || vlog_typeparam_pending(v)
         || vlog_virtual_chain(vlog_value(v));
   default:
      return false;
   }
}

static vlog_node_t virtual_joined(vlog_node_t iface, ident_t id,
                                  vlog_node_t *field)
{
   // The member of an interface and its field for a joined name member$field

   const char *dollar = strchr(istr(id), '$');
   if (dollar == NULL || dollar == istr(id))
      return NULL;

   ident_t first = ident_new_n(istr(id), dollar - istr(id));
   ident_t second = ident_new(dollar + 1);

   const int ndecls = vlog_decls(iface);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(iface, i);
      switch (vlog_kind(d)) {
      case V_PORT_DECL:
      case V_NET_DECL:
      case V_VAR_DECL:
         break;
      default:
         continue;
      }

      if (vlog_ident(d) != first)
         continue;

      vlog_node_t type = vlog_get_type(d);
      if (type == NULL || (vlog_kind(type) != V_STRUCT_DECL
                           && vlog_kind(type) != V_UNION_DECL))
         return NULL;

      const int nfields = vlog_decls(type);
      for (int j = 0; j < nfields; j++) {
         vlog_node_t f = vlog_decl(type, j);
         if (vlog_has_ident(f) && vlog_ident(f) == second) {
            *field = f;
            return d;
         }
      }

      return NULL;
   }

   return NULL;
}

vlog_node_t vlog_virtual_joined_base(vlog_node_t v)
{
   // For a member of a virtual interface selected as member.field the
   // member of the interface, otherwise NULL

   if (vlog_kind(v) != V_MEMBER_REF || !vlog_virtual_pending(v))
      return NULL;

   vlog_node_t iface = vlog_virtual_iface(vlog_get_type(vlog_value(v)));
   if (iface == NULL)
      return NULL;

   ident_t id = vlog_ident(v);
   if (strchr(istr(id), '$') == NULL)
      return NULL;

   // A modport or clocking block name takes precedence
   const char *dollar = strchr(istr(id), '$');
   ident_t mp = ident_new_n(istr(id), dollar - istr(id));
   for (int i = 0; i < vlog_decls(iface); i++) {
      vlog_node_t d = vlog_decl(iface, i);
      if (vlog_kind(d) == V_MODPORT && vlog_ident(d) == mp)
         return NULL;
   }

   vlog_node_t field;
   return virtual_joined(iface, id, &field);
}

static vlog_node_t virtual_find_decl(vlog_node_t v)
{
   assert(vlog_kind(v) == V_MEMBER_REF || vlog_kind(v) == V_METHOD_CALL);

   static hash_t *cache = NULL;
   static nvc_lock_t cache_lock = 0;

   {
      SCOPED_LOCK(cache_lock);
      if (cache == NULL)
         cache = hash_new(16);

      vlog_node_t decl = hash_get(cache, v);
      if (decl != NULL)
         return decl;
   }

   vlog_node_t iface = vlog_virtual_iface(vlog_get_type(vlog_value(v)));
   if (iface == NULL)
      return NULL;

   // A clocking block on its own is its event and a name through a
   // modport is the name of the member
   ident_t id = vlog_ident(v), alt = NULL;
   const char *dollar = strchr(istr(id), '$');
   if (dollar == NULL)
      alt = ident_sprintf("%s$ev", istr(id));
   else if (dollar != istr(id)) {
      const int nmp = vlog_decls(iface);
      ident_t mp = ident_new_n(istr(id), dollar - istr(id));
      for (int i = 0; i < nmp; i++) {
         vlog_node_t d = vlog_decl(iface, i);
         if (vlog_kind(d) == V_MODPORT && vlog_ident(d) == mp)
            alt = ident_new(dollar + 1);
      }
   }

   const bool method = vlog_kind(v) == V_METHOD_CALL;
   const int ndecls = vlog_decls(iface);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(iface, i);
      switch (vlog_kind(d)) {
      case V_FUNC_DECL:
      case V_TASK_DECL:
         if (!method)
            continue;
         break;
      case V_PORT_DECL:
      case V_NET_DECL:
      case V_VAR_DECL:
         if (method)
            continue;
         break;
      default:
         continue;
      }

      if (vlog_ident(d) == id || (alt != NULL && vlog_ident(d) == alt)) {
         SCOPED_LOCK(cache_lock);
         hash_put(cache, v, d);
         return d;
      }
   }

   // The parser joined `vif.name.field` into one name as it could not tell
   // a modport or clocking block from a member of a structure: if the first
   // name is a member of the interface with a structure type then this is
   // the field of that member
   vlog_node_t field;
   if (!method && virtual_joined(iface, id, &field) != NULL) {
      SCOPED_LOCK(cache_lock);
      hash_put(cache, v, field);
      return field;
   }

   return NULL;
}

static vlog_node_t chain_member_decl(vlog_node_t v)
{
   // A member of a structure selected from a member of a virtual interface

   if (!vlog_virtual_chain(vlog_value(v)))
      return NULL;

   vlog_node_t type = vlog_get_type(vlog_value(v));
   if (type == NULL || (vlog_kind(type) != V_STRUCT_DECL
                        && vlog_kind(type) != V_UNION_DECL))
      return NULL;

   ident_t id = vlog_ident(v);
   const int ndecls = vlog_decls(type);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(type, i);
      if (vlog_has_ident(d) && vlog_ident(d) == id)
         return d;
   }

   return NULL;
}

static vlog_node_t member_decl_or_null(vlog_node_t v)
{
   if (vlog_has_ref(v))
      return vlog_member_decl(v);
   else if (vlog_virtual_pending(v))
      return virtual_find_decl(v);
   else
      return chain_member_decl(v);
}

vlog_node_t vlog_virtual_decl_or_null(vlog_node_t v)
{
   assert(vlog_virtual_pending(v));
   return virtual_find_decl(v);
}

vlog_node_t vlog_virtual_decl(vlog_node_t v)
{
   // The declaration of a member or method of a virtual interface whose
   // type was not known when the reference was parsed

   assert(vlog_virtual_pending(v));

   vlog_node_t decl = virtual_find_decl(v);
   if (decl != NULL)
      return decl;

   vlog_node_t type = vlog_get_type(vlog_value(v));
   vlog_node_t iface = vlog_virtual_iface(type);
   if (iface == NULL)
      fatal_at(vlog_loc(type), "no interface named %pQ", vlog_ident(type));

   fatal_at(vlog_loc(v), "interface %pQ has no %s named %pQ",
            vlog_ident2(iface),
            vlog_kind(v) == V_METHOD_CALL ? "method" : "member",
            vlog_ident(v));
}

vlog_node_t vlog_method_decl(vlog_node_t v)
{
   // The subroutine called by a method of a class or virtual interface

   assert(vlog_kind(v) == V_METHOD_CALL && vlog_subkind(v) == V_METHOD_CLASS);

   return vlog_has_ref(v) ? vlog_ref(v) : vlog_virtual_decl(v);
}

vlog_node_t vlog_member_decl(vlog_node_t v)
{
   // A member of a virtual interface is declared by the interface with
   // parameters whose values are not known until it is specialised

   assert(vlog_kind(v) == V_MEMBER_REF);

   vlog_node_t decl;
   if (vlog_has_ref(v))
      decl = vlog_ref(v);
   else if (vlog_virtual_pending(v))
      decl = vlog_virtual_decl(v);
   else {
      decl = chain_member_decl(v);
      if (decl == NULL)
         fatal_at(vlog_loc(v), "cannot find member %pQ of the element of a "
                  "virtual interface member", vlog_ident(v));
      return decl;
   }

   switch (vlog_kind(decl)) {
   case V_NET_DECL:
   case V_VAR_DECL:
   case V_PORT_DECL:
      break;
   default:
      return decl;
   }

   vlog_node_t type = vlog_get_type(vlog_value(v));
   if (type != NULL && (vlog_kind(type) == V_STRUCT_DECL
                        || vlog_kind(type) == V_UNION_DECL)) {
      // The type of the prefix may be that of a parameter of a virtual
      // interface with a value other than the default used when the name
      // was looked up
      const int nfields = vlog_decls(type);
      for (int i = 0; i < nfields; i++) {
         if (vlog_decl(type, i) == decl)
            return decl;
      }

      for (int i = 0; i < nfields; i++) {
         vlog_node_t d = vlog_decl(type, i);
         if (vlog_has_ident(d) && vlog_ident(d) == vlog_ident(decl))
            return d;
      }

      return decl;
   }

   if (type == NULL || vlog_kind(type) != V_DATA_TYPE
       || vlog_subkind(type) != DT_VIRTUAL)
      return decl;

   vlog_node_t spec = vlog_virtual_spec(type);
   if (spec == NULL)
      return decl;

   const int ndecls = vlog_decls(spec);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(spec, i);
      if (vlog_has_ident(d) && vlog_ident(d) == vlog_ident(decl))
         return d;
   }

   return decl;
}

bool vlog_is_scan_target(vlog_node_t call, int n)
{
   // A variable which $fscanf, $sscanf or $value$plusargs assigns an
   // integral value to

   static ident_t fscanf_i, sscanf_i, plusargs_i;
   INIT_ONCE({
         fscanf_i = ident_new("$fscanf");
         sscanf_i = ident_new("$sscanf");
         plusargs_i = ident_new("$value$plusargs");
      });

   if (vlog_kind(call) != V_SYS_FCALL && vlog_kind(call) != V_SYS_TCALL)
      return false;

   ident_t id = vlog_ident(call);
   if (id == plusargs_i) {
      if (n != 1)
         return false;
   }
   else if ((id != fscanf_i && id != sscanf_i) || n < 2)
      return false;

   vlog_node_t p = vlog_param(call, n);
   switch (vlog_kind(p)) {
   case V_REF:
   case V_HIER_REF:
   case V_MEMBER_REF:
   case V_BIT_SELECT:
      break;
   default:
      return false;
   }

   if (vlog_is_real(p))
      return true;

   const unsigned width = vlog_width(p);
   return width > 0 && width <= 64;
}

unsigned vlog_packed_offset(vlog_node_t type, vlog_node_t member)
{
   assert(vlog_flags(type) & VLOG_F_PACKED);

   if (vlog_kind(type) == V_UNION_DECL) {
      // Members of a union are right justified, below the tag if it has one
      return vlog_size(type) - vlog_size(vlog_type(member));
   }

   unsigned offset = 0;

   const int ndecls = vlog_decls(type);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(type, i);
      if (d == member)
         return offset;

      offset += vlog_size(vlog_type(d));
   }

   should_not_reach_here();
}

unsigned vlog_width(vlog_node_t v)
{
   if (v == NULL)
      return 0;   // Undefined

   switch (vlog_kind(v)) {
   case V_NUMBER:
   case V_STRING:
      return number_width(vlog_number(v));
   case V_REAL:
   case V_CLASS_DECL:
   case V_NULL:
      return 0;  // Undefined
   case V_MEMBER_REF:
      {
         vlog_node_t decl = member_decl_or_null(v);
         return decl != NULL ? vlog_width(decl) : 1;
      }
   case V_REF:
   case V_USER_FCALL:
      if (!vlog_has_ref(v))
         return 0;   // Not declared: an error was reported
      return vlog_width(vlog_ref(v));
   case V_PORT_DECL:
   case V_VAR_DECL:
   case V_NET_DECL:
   case V_TF_PORT_DECL:
   case V_PARAM_DECL:
   case V_LOCALPARAM:
   case V_FUNC_DECL:
      return vlog_has_type(v) ? vlog_size(vlog_type(v)) : 0;
   case V_GENVAR_DECL:
   case V_ENUM_NAME:
   case V_ENUM_DECL:
   case V_LOCAL_DECL:
      return vlog_size(vlog_type(v));
   case V_HIER_REF:
      if (vlog_has_ref(v))
         return vlog_width(vlog_ref(v));
      else
         fatal_at(vlog_loc(v), "unbound hierarchical reference");
   case V_THIS:
      return 0;
   case V_PATTERN_EXPR:
      return vlog_has_type(v) ? vlog_size(vlog_get_type(v)) : 1;
   case V_DOLLAR:
   case V_STD_RANDOMIZE:
      return 32;
   case V_INSIDE:
   case V_DIST:
   case V_MATCHES:
      return 1;
   case V_METHOD_CALL:
      {
         vlog_node_t type = vlog_get_type(v);
         if (type != NULL)
            return vlog_size(type);
         else if (vlog_kind(vlog_value(v)) == V_HIER_REF
                  && vlog_has_ref(vlog_value(v)))
            return vlog_width(vlog_ref(vlog_value(v)));
         return 32;
      }
   case V_BIT_SELECT:
      {
         vlog_node_t etype = vlog_select_type(v);
         if (etype != NULL)
            return vlog_size(etype);

         vlog_node_t value = vlog_value(v);

         vlog_node_t vtype = vlog_get_type(value);
         if (vtype != NULL && vlog_kind(vtype) == V_DATA_TYPE
             && vlog_subkind(vtype) == DT_STRING)
            return 8;   // One character
         const int nparams = vlog_params(v);

         if (vtype != NULL && vlog_kind(vtype) == V_DATA_TYPE
             && vlog_has_type(vtype) && nparams > 1) {
            switch (vlog_subkind(vtype)) {
            case DT_DYNARRAY:
            case DT_QUEUE:
            case DT_ASSOC:
               {
                  // Selects within an element of the container
                  vlog_node_t elem = vlog_get_type(vlog_type(vtype));
                  if (elem != NULL && vlog_kind(elem) == V_DATA_TYPE) {
                     unsigned ew = vlog_size(elem);
                     const int nr = MIN(nparams - 1, vlog_ranges(elem));
                     for (int i = 0; i < nr; i++)
                        ew /= vlog_size(vlog_range(elem, i));
                     return ew;
                  }
               }
               break;
            default:
               break;
            }
         }

         unsigned width = vlog_width(value);

         for (int i = 0; i < nparams && width > 0; i++)
         {
            // The width of the value excludes its unpacked dimensions
            vlog_node_t dim = vlog_get_dim(value, i);
            if (dim == NULL)
               width = 1;
            else if (vlog_subkind(dim) == V_DIM_PACKED)
               width /= MAX(1, vlog_size(dim));
         }

         return width;
      }
   case V_PART_SELECT:
      {
         vlog_node_t value = vlog_value(v);
         const unsigned count = vlog_size(v);
         vlog_node_t dim = vlog_get_dim(value, 0);
         if (dim != NULL && vlog_subkind(dim) == V_DIM_PACKED) {
            const unsigned dimsz = vlog_size(dim);
            const unsigned total = vlog_width(value);
            if (dimsz > 0 && total >= dimsz && total % dimsz == 0)
               return count * (total / dimsz);
         }
         return count;
      }
   case V_CONCAT:
      {
         unsigned width = 0;

         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            width += vlog_width(vlog_param(v, i));

         if (vlog_has_value(v)) {
            int64_t repeat;
            if (vlog_get_const(vlog_value(v), &repeat))
               width *= MAX(0, repeat);
            else
               return 0;  // Undefined
         }

         return width;
      }
   case V_COND_EXPR:
      return MAX(vlog_width(vlog_left(v)), vlog_width(vlog_right(v)));
   case V_OP_ASSIGN:
   case V_PREFIX:
   case V_POSTFIX:
      return vlog_width(vlog_target(v));
   case V_STREAM:
      {
         unsigned width = 0;
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            width += vlog_width(vlog_param(v, i));
         return width;
      }
   case V_MIN_TYP_MAX:
      return vlog_width(vlog_value(v));
   case V_UNARY:
      switch (vlog_subkind(v)) {
      case V_UNARY_BITNEG:
      case V_UNARY_IDENTITY:
      case V_UNARY_NEG:
         return vlog_width(vlog_value(v));
      case V_UNARY_NOT:
      case V_UNARY_AND:
      case V_UNARY_OR:
      case V_UNARY_NAND:
      case V_UNARY_NOR:
      case V_UNARY_XOR:
      case V_UNARY_XNOR:
         return 1;
      default:
         CANNOT_HANDLE(v);
      }
   case V_BINARY:
      switch (vlog_subkind(v)) {
      case V_BINARY_PLUS:
      case V_BINARY_MINUS:
      case V_BINARY_TIMES:
      case V_BINARY_DIVIDE:
      case V_BINARY_MOD:
      case V_BINARY_EXP:
      case V_BINARY_OR:
      case V_BINARY_AND:
      case V_BINARY_XOR:
      case V_BINARY_XNOR:
      case V_BINARY_NAND:
      case V_BINARY_NOR:
         return MAX(vlog_width(vlog_left(v)), vlog_width(vlog_right(v)));
      case V_BINARY_SHIFT_LL:
      case V_BINARY_SHIFT_RL:
      case V_BINARY_SHIFT_LA:
      case V_BINARY_SHIFT_RA:
         return vlog_width(vlog_left(v));
      case V_BINARY_LOG_OR:
      case V_BINARY_LOG_AND:
      case V_BINARY_LT:
      case V_BINARY_LEQ:
      case V_BINARY_GT:
      case V_BINARY_GEQ:
      case V_BINARY_LOG_EQ:
      case V_BINARY_LOG_NEQ:
      case V_BINARY_CASE_EQ:
      case V_BINARY_CASE_NEQ:
      case V_BINARY_WILD_EQ:
      case V_BINARY_WILD_NEQ:
         return 1;
      default:
         CANNOT_HANDLE(v);
      }
   case V_SYS_FCALL:
      switch (vlog_subkind(v)) {
      case V_SYSTF_UNSIGNED:
      case V_SYSTF_SIGNED:
         return vlog_params(v) > 0 ? vlog_width(vlog_param(v, 0)) : 0;
      default:
         if (vlog_sampled_value_call(v))
            return vlog_width(vlog_param(v, 0));   // Type of the expression
         else if (vlog_sampled_bool_call(v))
            return 1;
         if (vlog_ident(v) == ident_new("$onehot")
             || vlog_ident(v) == ident_new("$onehot0")
             || vlog_ident(v) == ident_new("$isunknown")
             || vlog_ident(v) == ident_new("$isunbounded"))
            return 1;
         return 32;  // TODO: call VPI
      }
   case V_CAST:
      if (vlog_subkind(v) == V_CAST_TYPEREF)
         return 32;
      else if (vlog_subkind(v) == V_CAST_TYPE) {
         vlog_node_t ct = vlog_get_type(vlog_type(v));
         return ct != NULL ? vlog_size(ct) : 0;
      }
      {
         assert(vlog_subkind(v) == V_CAST_WIDTH);

         int64_t width;
         if (vlog_get_const(vlog_left(v), &width))
            return width;
         else
            return 0;  // Undefined
      }
   default:
      CANNOT_HANDLE(v);
   }
}

bool vlog_is_sformatf(ident_t id)
{
   // $sformatf or the forms of it with another default radix which
   // implement $swriteb, $swriteo and $swriteh

   return id == ident_new("$sformatf") || id == ident_new("$__swriteb")
      || id == ident_new("$__swriteo") || id == ident_new("$__swriteh");
}

bool vlog_is_signed(vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_NUMBER:
      return number_signed(vlog_number(v));
   case V_VAR_DECL:
   case V_NET_DECL:
   case V_PORT_DECL:
   case V_TF_PORT_DECL:
   case V_LOCALPARAM:
   case V_LOCAL_DECL:
   case V_GENVAR_DECL:
      return vlog_is_signed(vlog_type(v));
   case V_FUNC_DECL:
      return vlog_has_type(v) && vlog_is_signed(vlog_type(v));
   case V_MEMBER_REF:
      {
         vlog_node_t decl = member_decl_or_null(v);
         return decl != NULL && vlog_is_signed(decl);
      }
   case V_REF:
   case V_HIER_REF:
   case V_USER_FCALL:
      return vlog_has_ref(v) && vlog_is_signed(vlog_ref(v));
   case V_STD_RANDOMIZE:
   case V_DOLLAR:
      return true;
   case V_METHOD_CALL:
      {
         vlog_node_t type = vlog_get_type(v);
         if (type != NULL)
            return vlog_is_signed(type);
         else if (vlog_kind(vlog_value(v)) == V_HIER_REF
                  && vlog_has_ref(vlog_value(v)))
            return vlog_is_signed(vlog_ref(vlog_value(v)));
         return true;
      }
   case V_CAST:
      if (vlog_subkind(v) == V_CAST_TYPEREF)
         return false;
      else if (vlog_subkind(v) == V_CAST_TYPE)
         return vlog_is_signed(vlog_get_type(vlog_type(v)));
      return vlog_is_signed(vlog_value(v));
   case V_BIT_SELECT:
      {
         vlog_node_t etype = vlog_select_type(v);
         return etype != NULL && vlog_is_signed(etype);
      }
   case V_PART_SELECT:
      return false;
   case V_UNARY:
      switch (vlog_subkind(v)) {
      case V_UNARY_BITNEG:
      case V_UNARY_IDENTITY:
      case V_UNARY_NEG:
         return vlog_is_signed(vlog_value(v));
      default:
         return false;   // Logical and reduction results are unsigned
      }
   case V_BINARY:
      switch (vlog_subkind(v)) {
      case V_BINARY_LOG_OR:
      case V_BINARY_LOG_AND:
      case V_BINARY_LT:
      case V_BINARY_LEQ:
      case V_BINARY_GT:
      case V_BINARY_GEQ:
      case V_BINARY_LOG_EQ:
      case V_BINARY_LOG_NEQ:
      case V_BINARY_CASE_EQ:
      case V_BINARY_CASE_NEQ:
      case V_BINARY_WILD_EQ:
      case V_BINARY_WILD_NEQ:
         return false;   // Relational and equality results are unsigned
      case V_BINARY_SHIFT_LL:
      case V_BINARY_SHIFT_RL:
      case V_BINARY_SHIFT_LA:
      case V_BINARY_SHIFT_RA:
      case V_BINARY_EXP:
         return vlog_is_signed(vlog_left(v));
      default:
         return vlog_is_signed(vlog_left(v)) && vlog_is_signed(vlog_right(v));
      }
   case V_COND_EXPR:
      return vlog_is_signed(vlog_left(v)) && vlog_is_signed(vlog_right(v));
   case V_OP_ASSIGN:
   case V_PREFIX:
   case V_POSTFIX:
      return vlog_is_signed(vlog_target(v));
   case V_STREAM:
      return false;
   case V_SYS_FCALL:
      switch (vlog_subkind(v)) {
      case V_SYSTF_SIGNED:   return true;
      case V_SYSTF_UNSIGNED: return false;
      default:
         if (vlog_sampled_value_call(v))
            return vlog_is_signed(vlog_param(v, 0));
         else if (vlog_sampled_bool_call(v))
            return false;
         {
            static const char *const names[] = {
               "$random", "$dist_uniform", "$dist_normal", "$dist_exponential",
               "$dist_poisson", "$dist_chi_square", "$dist_t", "$dist_erlang",
               "$countbits", "$countones", "$ftell", "$fgetc", "$fputc", "$ferror",
               "$fseek", "$test$plusargs", "$value$plusargs", "$dimensions",
               "$unpacked_dimensions", "$left", "$right", "$low", "$high",
               "$increment", "$size", "$rtoi", "$clog2", "$bits", "$fopen",
               "$fscanf", "$sscanf", "$fgets", "$fread", "$feof", "$ungetc",
               "$countdrivers", "$random", "$timeunit", "$timeprecision",
            };

            for (int i = 0; i < ARRAY_LEN(names); i++) {
               if (vlog_ident(v) == ident_new(names[i]))
                  return true;
            }

            return false;
         }
      }
   case V_MIN_TYP_MAX:
      return vlog_is_signed(vlog_value(v));
   case V_DATA_TYPE:
   case V_STRUCT_DECL:
   case V_UNION_DECL:
      return !!(vlog_flags(v) & VLOG_F_SIGNED);
   case V_TYPE_DECL:
      return vlog_is_signed(vlog_type(v));
   case V_ENUM_DECL:
      return vlog_has_type(v) ? vlog_is_signed(vlog_type(v)) : true;
   default:
      return false;
   }
}

int vlog_open_dims(vlog_node_t port, vlog_node_t *elem)
{
   // Number of unsized unpacked dimensions of a formal argument and the
   // type of the elements

   vlog_node_t type = vlog_type(port);
   int ndims = 0;
   while (vlog_kind(type) == V_DATA_TYPE && vlog_subkind(type) == DT_DYNARRAY
          && vlog_ranges(type) == 0 && vlog_has_type(type)) {
      ndims++;
      type = vlog_type(type);
   }

   if (elem != NULL)
      *elem = type;

   return ndims;
}

bool vlog_has_open_packed(vlog_node_t type)
{
   while (vlog_kind(type) == V_TYPE_DECL && vlog_has_type(type))
      type = vlog_type(type);

   if (vlog_kind(type) != V_DATA_TYPE)
      return false;

   const int nranges = vlog_ranges(type);
   for (int i = 0; i < nranges; i++) {
      vlog_node_t r = vlog_range(type, i);
      if (vlog_subkind(r) == V_DIM_UNSIZED && (vlog_flags(r) & VLOG_F_OPEN_PACKED))
         return true;
   }

   return false;
}

bool vlog_is_open_array(vlog_node_t port)
{
   // A formal argument of a DPI import with an unsized dimension

   vlog_node_t elem;
   return vlog_open_dims(port, &elem) > 0 || vlog_has_open_packed(elem);
}

bool vlog_is_unsized(vlog_node_t v)
{
   const int nranges = vlog_ranges(v);
   for (int i = 0; i < nranges; i++) {
      if (vlog_subkind(vlog_range(v, i)) == V_DIM_UNSIZED)
         return true;
   }

   return false;
}

bool is_top_level(vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_MODULE:
   case V_PRIMITIVE:
   case V_INST_BODY:
   case V_PACKAGE:
   case V_PROGRAM:
   case V_NAMESPACE:
   case V_BIND:
   case V_CONFIG:
      return true;
   default:
      return false;
   }
}

bool is_data_type(vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_DATA_TYPE:
   case V_ENUM_DECL:
   case V_STRUCT_DECL:
   case V_UNION_DECL:
   case V_TYPE_DECL:
   case V_CLASS_DECL:
      return true;
   default:
      return false;
   }
}

bool is_implicit_data_type(vlog_node_t v)
{
   return vlog_kind(v) == V_DATA_TYPE && vlog_subkind(v) == DT_IMPLICIT;
}

bool vlog_is_const_arith(vlog_node_t v)
{
   // A constant index may be computed from parameters and genvars

   switch (vlog_kind(v)) {
   case V_REF:
      if (vlog_has_ref(v)) {
         // The genvar of a generate block shared by the iterations of a
         // loop and the local parameters computed from it are only known
         // when the iteration is created but cannot change after that
         vlog_node_t d = vlog_ref(v);
         if (vlog_kind(d) == V_GENVAR_DECL)
            return true;
         else if (vlog_kind(d) == V_LOCALPARAM && vlog_has_value(d)
                  && vlog_ranges(d) == 0 && !vlog_is_const(d))
            return vlog_is_const_arith(vlog_value(d));
      }
      return vlog_is_const(v);
   case V_BINARY:
      switch (vlog_subkind(v)) {
      case V_BINARY_PLUS:
      case V_BINARY_MINUS:
      case V_BINARY_TIMES:
      case V_BINARY_DIVIDE:
      case V_BINARY_MOD:
      case V_BINARY_SHIFT_LL:
      case V_BINARY_SHIFT_RL:
      case V_BINARY_SHIFT_LA:
      case V_BINARY_SHIFT_RA:
      case V_BINARY_EXP:
      case V_BINARY_AND:
      case V_BINARY_OR:
      case V_BINARY_XOR:
      case V_BINARY_LOG_EQ:
      case V_BINARY_LOG_NEQ:
      case V_BINARY_LOG_OR:
      case V_BINARY_LOG_AND:
      case V_BINARY_LT:
      case V_BINARY_GT:
      case V_BINARY_LEQ:
      case V_BINARY_GEQ:
         return vlog_is_const_arith(vlog_left(v))
            && vlog_is_const_arith(vlog_right(v));
      default:
         return false;
      }
   case V_UNARY:
      switch (vlog_subkind(v)) {
      case V_UNARY_NEG:
      case V_UNARY_IDENTITY:
      case V_UNARY_NOT:
      case V_UNARY_BITNEG:
         return vlog_is_const_arith(vlog_value(v));
      default:
         return false;
      }
   case V_COND_EXPR:
      return vlog_is_const_arith(vlog_value(v))
         && vlog_is_const_arith(vlog_left(v))
         && vlog_is_const_arith(vlog_right(v));
   case V_SYS_FCALL:
      switch (vlog_subkind(v)) {
      case V_SYSTF_CLOG2:
      case V_SYSTF_SIGNED:
      case V_SYSTF_UNSIGNED:
         {
            const int nparams = vlog_params(v);
            for (int i = 0; i < nparams; i++) {
               if (!vlog_is_const_arith(vlog_param(v, i)))
                  return false;
            }
            return nparams > 0;
         }
      case V_SYSTF_BITS:
         if (vlog_params(v) == 1) {
            vlog_node_t arg = vlog_param(v, 0);
            return is_data_type(arg) || vlog_is_const_arith(arg);
         }
         return false;
      default:
         return false;
      }
   case V_BIT_SELECT:
      {
         if (!vlog_is_const_arith(vlog_value(v)))
            return false;
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++) {
            if (!vlog_is_const_arith(vlog_param(v, i)))
               return false;
         }
         return true;
      }
   case V_PART_SELECT:
      return vlog_is_const_arith(vlog_value(v))
         && vlog_is_const_arith(vlog_left(v))
         && vlog_is_const_arith(vlog_right(v));
   case V_MEMBER_REF:
      return vlog_is_const_arith(vlog_value(v)) || vlog_is_const(v);
   case V_CAST:
      return vlog_is_const_arith(vlog_value(v));
   default:
      return vlog_is_const(v);
   }
}

vlog_node_t vlog_longest_static_prefix(vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_HIER_REF:
      if (!vlog_has_ref(v))
         return v;
      // Fall-through
   case V_REF:
      switch (vlog_kind(vlog_ref(v))) {
      case V_PARAM_DECL:
      case V_LOCALPARAM:
      case V_LOCAL_DECL:
      case V_ENUM_NAME:
      case V_GENVAR_DECL:   // Of a generate block shared by iterations
      case V_CLASS_DECL:
      case V_FUNC_DECL:
      case V_TASK_DECL:
         return NULL;
      default:
         return v;
      }
   case V_BIT_SELECT:
      {
         vlog_node_t value = vlog_value(v);
         vlog_node_t prefix = vlog_longest_static_prefix(value);

         if (prefix != value)
            return prefix;

         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++) {
            if (!vlog_is_const_arith(vlog_param(v, i)))
               return prefix;
         }

         return v;
      }
   case V_PART_SELECT:
      {
         vlog_node_t value = vlog_value(v);
         vlog_node_t prefix = vlog_longest_static_prefix(value);

         if (prefix != value)
            return prefix;

         if (!vlog_is_const_arith(vlog_left(v)))
            return prefix;

         return v;
      }
   case V_MEMBER_REF:
      {
         vlog_node_t value = vlog_value(v);
         vlog_node_t prefix = vlog_longest_static_prefix(value);

         if (prefix != value)
            return prefix;

         return v;
      }
   case V_NUMBER:
   case V_STRING:
   case V_REAL:
   case V_BINARY:
   case V_UNARY:
   case V_COND_EXPR:
   case V_CONCAT:
   case V_STREAM:
   case V_CAST:
   case V_USER_FCALL:
   case V_SYS_FCALL:
   case V_METHOD_CALL:
      return NULL;   // A value which is not part of any variable or net
   default:
      fatal_at(vlog_loc(v), "cannot calculate longest static prefix");
   }
}

bool vlog_equal_node(vlog_node_t a, vlog_node_t b)
{
   if (a == b)
      return true;

   const vlog_kind_t kind = vlog_kind(a);
   if (kind != vlog_kind(b))
      return false;

   switch (kind) {
   case V_NUMBER:
      {
         number_t an = vlog_number(a);
         number_t bn = vlog_number(b);

         return number_equal(an, bn);
      }
   case V_BINARY:
      return vlog_subkind(a) == vlog_subkind(b)
         && vlog_equal_node(vlog_left(a), vlog_left(b))
         && vlog_equal_node(vlog_right(a), vlog_right(b));
   case V_REF:
      if (!vlog_has_ref(a) || !vlog_has_ref(b))
         return true;   // Suppress cascading errors
      else
         return vlog_ref(a) == vlog_ref(b);
   case V_PARAM_ASSIGN:
      {
         // TODO: should handle parameter assignment in different order
         ident_t ia = vlog_has_ident(a) ? vlog_ident(a) : NULL;
         ident_t ib = vlog_has_ident(b) ? vlog_ident(b) : NULL;
         if (ia != ib)
            return false;

         vlog_node_t va = vlog_has_value(a) ? vlog_value(a) : NULL;
         vlog_node_t vb = vlog_has_value(b) ? vlog_value(b) : NULL;
         if (va == NULL && vb == NULL)
            return true;
         else if (va == NULL || vb == NULL)
            return false;
         else
            return vlog_equal_node(va, vb);
      }
   default:
      return false;
   }
}

uint32_t vlog_hash_node(vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_NUMBER:
      return number_hash(vlog_number(v));
   case V_REF:
      return vlog_hash_node(vlog_ref(v));
   case V_PARAM_ASSIGN:
      {
         uint32_t h = 0;
         if (vlog_has_value(v))
            h ^= vlog_hash_node(vlog_value(v));
         if (vlog_has_ident(v))
            h ^= ident_hash(vlog_ident(v));
         return h;
      }
   default:
      return mix_bits_64((uintptr_t)v);
   }
}

static bool vlog_is_iface_decl(vlog_node_t d, ident_t impl_id)
{
   // An interface class which is implemented, or extended by an interface
   // class, is kept as a type declaration with a reserved name

   return vlog_kind(d) == V_TYPE_DECL && vlog_ident(d) == impl_id;
}

unsigned vlog_class_ifaces(vlog_node_t class)
{
   ident_t impl_id = ident_new("$implements");
   unsigned count = 0;
   const int ndecls = vlog_decls(class);
   for (int i = 0; i < ndecls; i++) {
      if (vlog_is_iface_decl(vlog_decl(class, i), impl_id))
         count++;
   }

   return count;
}

vlog_node_t vlog_class_iface(vlog_node_t class, unsigned n)
{
   ident_t impl_id = ident_new("$implements");
   const int ndecls = vlog_decls(class);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(class, i);
      if (vlog_is_iface_decl(d, impl_id) && n-- == 0)
         return vlog_type(d);
   }

   return NULL;
}

bool vlog_class_derives(vlog_node_t c, vlog_node_t base)
{
   // True if c is the same class as base or is derived from it by
   // extending a class or implementing an interface class

   for (;; c = vlog_ref(c)) {
      // The same specialisation may be declared in two scopes
      if (c == base || vlog_ident(c) == vlog_ident(base))
         return true;

      const unsigned nifaces = vlog_class_ifaces(c);
      for (unsigned i = 0; i < nifaces; i++) {
         if (vlog_class_derives(vlog_class_iface(c, i), base))
            return true;
      }

      if (!vlog_has_ref(c))
         return false;
   }
}

vlog_node_t vlog_class_prop_enum(vlog_node_t class, vlog_node_t prop)
{
   // The enumeration given in the type of a property of the class, whose
   // names are visible in the class and its derived classes (the names of
   // a typedef are found through the declaration of the type)

   if (vlog_kind(prop) != V_VAR_DECL || !vlog_has_type(prop))
      return NULL;

   vlog_node_t et = vlog_get_type(vlog_type(prop));
   if (et == NULL || vlog_kind(et) != V_ENUM_DECL)
      return NULL;

   // Only one written in the declaration of the property
   const loc_t *pl = vlog_loc(prop), *el = vlog_loc(et);
   if (pl->file_ref != el->file_ref || pl->first_line < el->first_line
       || pl->first_line > el->first_line + el->line_delta + 1)
      return NULL;

   const int ndecls = vlog_decls(class);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(class, i);
      if (vlog_kind(d) == V_TYPE_DECL && vlog_type(d) == et)
         return NULL;
   }

   return et;
}

vlog_node_t vlog_class_member(vlog_node_t class, ident_t id)
{
   for (vlog_node_t c = class;; c = vlog_ref(c)) {
      const int ndecls = vlog_decls(c);
      for (int i = 0; i < ndecls; i++) {
         vlog_node_t d = vlog_decl(c, i);
         switch (vlog_kind(d)) {
         case V_VAR_DECL:
         case V_FUNC_DECL:
         case V_TASK_DECL:
         case V_CONSTRAINT:
            if (vlog_ident(d) == id)
               return d;
            break;
         default:
            break;
         }
      }

      // An interface class inherits the methods of those it extends
      if (vlog_flags(c) & VLOG_F_INTERFACE) {
         const unsigned nifaces = vlog_class_ifaces(c);
         for (unsigned i = 0; i < nifaces; i++) {
            vlog_node_t m = vlog_class_member(vlog_class_iface(c, i), id);
            if (m != NULL)
               return m;
         }
      }

      if (!vlog_has_ref(c))
         return NULL;
   }
}

bool vlog_needs_polling(vlog_node_t v)
{
   // An event expression can only use a trigger if it depends on nothing
   // but signals: other state must be checked again as the simulation runs

   switch (vlog_kind(v)) {
   case V_NUMBER:
   case V_STRING:
   case V_REAL:
   case V_DOLLAR:
      return false;
   case V_REF:
   case V_HIER_REF:
      if (!vlog_has_ref(v))
         return false;
      else {
         vlog_node_t d = vlog_ref(v);
         if (vlog_kind(d) == V_VAR_DECL && (vlog_flags(d) & VLOG_F_VHDL_PATH)) {
            // The signal selected by a variable index can change
            for (vlog_node_t it = vlog_value(d); ; it = vlog_value(it)) {
               const int nparams = vlog_params(it);
               for (int i = 0; i < nparams; i++) {
                  if (!vlog_is_const(vlog_param(it, i)))
                     return true;
               }

               if (!vlog_has_value(it))
                  break;
            }

            return false;
         }

         switch (vlog_kind(d)) {
         case V_NET_DECL:
         case V_PORT_DECL:
         case V_PARAM_DECL:
         case V_LOCALPARAM:
         case V_ENUM_NAME:
         case V_GENVAR_DECL:
            return false;
         case V_VAR_DECL:
            // Package/$unit variables and class static variables are memory
            // rather than signals; module/generate static locals are signals
            return (vlog_flags(d) & VLOG_F_PROPERTY)
               || vlog_is_dynamic_type(vlog_type(d))
               || vlog_sparse_is(d)
               || vlog_has_ident2(d)
               || ((vlog_flags(d) & VLOG_F_STATIC)
                   && !(vlog_flags(d) & VLOG_F_SIGNAL_STATIC));
         default:
            return true;
         }
      }
   case V_MEMBER_REF:
      {
         vlog_node_t type = vlog_get_type(vlog_value(v));
         if (type == NULL || vlog_is_dynamic_type(type))
            return true;

         return vlog_needs_polling(vlog_value(v));
      }
   case V_BIT_SELECT:
      {
         if (vlog_needs_polling(vlog_value(v)))
            return true;

         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++) {
            if (vlog_needs_polling(vlog_param(v, i)))
               return true;
         }

         return false;
      }
   case V_PART_SELECT:
      return vlog_needs_polling(vlog_value(v))
         || vlog_needs_polling(vlog_left(v))
         || vlog_needs_polling(vlog_right(v));
   case V_BINARY:
      return vlog_needs_polling(vlog_left(v))
         || vlog_needs_polling(vlog_right(v));
   case V_UNARY:
   case V_CAST:
      return vlog_needs_polling(vlog_value(v));
   case V_INSIDE:
      {
         if (vlog_needs_polling(vlog_value(v)))
            return true;

         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++) {
            if (vlog_needs_polling(vlog_param(v, i)))
               return true;
         }

         return false;
      }
   case V_INSIDE_RANGE:
      return vlog_needs_polling(vlog_left(v))
         || vlog_needs_polling(vlog_right(v));
   case V_COND_EXPR:
      return vlog_needs_polling(vlog_value(v))
         || vlog_needs_polling(vlog_left(v))
         || vlog_needs_polling(vlog_right(v));
   case V_CONCAT:
   case V_SYS_FCALL:
      {
         const int nparams = vlog_params(v);
         if (nparams == 0)
            return true;

         for (int i = 0; i < nparams; i++) {
            if (vlog_needs_polling(vlog_param(v, i)))
               return true;
         }

         return false;
      }
   default:
      return true;
   }
}

bool vlog_is_dynamic_type(vlog_node_t type)
{
   // Types which have no representation as a signal

   if (type == NULL)
      return false;   // A bit or part select has no declared type

   switch (vlog_kind(type)) {
   case V_TYPE_DECL:
   case V_ENUM_DECL:
      return vlog_is_dynamic_type(vlog_type(type));
   case V_CLASS_DECL:
      return true;
   case V_STRUCT_DECL:
   case V_UNION_DECL:
      return !(vlog_flags(type) & VLOG_F_PACKED);
   case V_DATA_TYPE:
      switch (vlog_subkind(type)) {
      case DT_STRING:
      case DT_DYNARRAY:
      case DT_QUEUE:
      case DT_ASSOC:
      case DT_MAILBOX:
      case DT_SEMAPHORE:
      case DT_PROCESS:
      case DT_CHANDLE:
      case DT_VIRTUAL:
      case DT_EVENT:
         return true;
      default:
         return false;
      }
   default:
      return false;
   }
}

static vlog_node_t select_type(vlog_node_t v, bool synth)
{
   // Type of a selected element of a dynamic or packed array.  When SYNTH
   // is set the element of a packed vector which has several dimensions is
   // given a data type of its own.

   vlog_node_t value = vlog_value(v);
   vlog_node_t type;
   if (synth && vlog_kind(value) == V_BIT_SELECT)
      type = select_type(value, true);
   else
      type = vlog_get_type(value);
   if (type == NULL)
      return NULL;

   int nparams = vlog_params(v);

   // Fixed unpacked dimensions of the declaration come first
   switch (vlog_kind(value)) {
   case V_REF:
   case V_HIER_REF:
   case V_MEMBER_REF:
      if (vlog_kind(value) == V_MEMBER_REF ? member_decl_or_null(value) != NULL
          : vlog_has_ref(value)) {
         vlog_node_t decl = vlog_kind(value) == V_MEMBER_REF
            ? vlog_member_decl(value) : vlog_ref(value);
         switch (vlog_kind(decl)) {
         case V_VAR_DECL:
         case V_LOCAL_DECL:
         case V_NET_DECL:
         case V_PORT_DECL:
         case V_TF_PORT_DECL:
         case V_PARAM_DECL:
         case V_LOCALPARAM:
            nparams -= vlog_ranges(decl);
            break;
         default:
            break;
         }
      }
      break;
   default:
      break;
   }

   for (; nparams > 0; nparams--) {
      if (vlog_kind(type) != V_DATA_TYPE)
         return NULL;

      switch (vlog_subkind(type)) {
      case DT_DYNARRAY:
      case DT_QUEUE:
      case DT_ASSOC:
         type = vlog_get_type(vlog_type(type));
         break;
      default:
         if (vlog_has_type(type)) {
            // Packed array of a non-vector element
            const int ranges = vlog_ranges(type);
            if (nparams >= ranges) {
               nparams -= ranges - 1;
               type = vlog_get_type(vlog_type(type));
            }
            else if (synth) {
               vlog_node_t elem = vlog_new(V_DATA_TYPE);
               vlog_set_subkind(elem, vlog_subkind(type));
               vlog_set_loc(elem, vlog_loc(type));
               vlog_set_type(elem, vlog_type(type));

               for (int i = nparams; i < ranges; i++)
                  vlog_add_range(elem, vlog_range(type, i));

               return elem;
            }
            else
               return NULL;
         }
         else if (synth && vlog_ranges(type) >= nparams) {
            // Remove the dimensions that have been selected
            vlog_node_t elem = vlog_new(V_DATA_TYPE);
            vlog_set_subkind(elem, vlog_subkind(type));
            vlog_set_loc(elem, vlog_loc(type));
            vlog_set_flags(elem, vlog_flags(type) & VLOG_F_SIGNED);

            const int nranges = vlog_ranges(type);
            for (int i = nparams; i < nranges; i++)
               vlog_add_range(elem, vlog_range(type, i));

            return elem;
         }
         else
            return NULL;
         break;
      }
   }

   return type;
}

vlog_node_t vlog_select_type(vlog_node_t v)
{
   return select_type(v, false);
}

vlog_node_t vlog_select_type_packed(vlog_node_t v)
{
   return select_type(v, true);
}

typedef struct {
   vlog_node_t decl;
   vlog_node_t type;
} type_override_t;

static __thread type_override_t type_overrides[32];
static __thread int ntype_overrides = 0;

void vlog_push_type_override(vlog_node_t decl, vlog_node_t type)
{
   assert(ntype_overrides < ARRAY_LEN(type_overrides));
   type_overrides[ntype_overrides++] = (type_override_t) { decl, type };
}

void vlog_pop_type_override(void)
{
   assert(ntype_overrides > 0);
   ntype_overrides--;
}

static vlog_node_t resolve_virtual_typeparam(vlog_node_t vtype,
                                             vlog_node_t iface,
                                             vlog_node_t tp)
{
   if (iface == NULL)
      return NULL;

   int pidx = -1, nth = 0;
   const int ndecls = vlog_decls(iface);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(iface, i);
      if (vlog_kind(d) == V_PARAM_DECL
          || (vlog_kind(d) == V_TYPE_DECL
              && (vlog_flags(d) & VLOG_F_TYPEPARAM))) {
         if (d == tp || vlog_ident(d) == vlog_ident(tp)) {
            pidx = nth;
            break;
         }
         nth++;
      }
   }

   const int nparams = vlog_params(vtype);
   if (pidx >= 0 && pidx < nparams) {
      vlog_node_t p = vlog_param(vtype, pidx);
      if (!vlog_has_ident(p))
         return vlog_has_value(p) ? vlog_value(p) : NULL;
   }

   ident_t id = vlog_ident(tp);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(vtype, i);
      if (vlog_has_ident(p) && vlog_ident(p) == id)
         return vlog_has_value(p) ? vlog_value(p) : NULL;
   }

   return NULL;
}

vlog_node_t vlog_get_type(vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_STRUCT_DECL:
   case V_UNION_DECL:
   case V_ENUM_DECL:
   case V_DATA_TYPE:
   case V_CLASS_DECL:
      return v;
   case V_LOCAL_DECL:
      if (vlog_flags(v) & VLOG_F_FORWARD) {
         for (int i = ntype_overrides - 1; i >= 0; i--) {
            if (type_overrides[i].decl == v)
               return vlog_get_type(type_overrides[i].type);
         }
      }
      return vlog_get_type(vlog_type(v));
   case V_VAR_DECL:
   case V_NET_DECL:
   case V_PARAM_DECL:
   case V_LOCALPARAM:
   case V_ENUM_NAME:
      return vlog_get_type(vlog_type(v));
   case V_PORT_DECL:
   case V_TF_PORT_DECL:
      if (vlog_has_ref(v)) {
         vlog_node_t pt = vlog_type(v);
         if (is_implicit_data_type(pt) && vlog_ranges(pt) == 0)
            return vlog_get_type(vlog_ref(v));
      }
      return vlog_get_type(vlog_type(v));
   case V_TYPE_DECL:
      return vlog_has_type(v) ? vlog_get_type(vlog_type(v)) : NULL;
   case V_CLASS_NEW:
   case V_DYNAMIC_NEW:
      // The class of a new expression assigned to a hierarchical name
      // is not known until that is bound
      return vlog_has_type(v) ? vlog_get_type(vlog_type(v)) : NULL;
   case V_MEMBER_REF:
      {
         vlog_node_t decl = member_decl_or_null(v);
         if (decl == NULL)
            return NULL;

         switch (vlog_kind(decl)) {
         case V_VAR_DECL:
         case V_NET_DECL:
         case V_PORT_DECL:
         case V_PARAM_DECL:
         case V_LOCALPARAM:
         case V_TF_PORT_DECL:
         case V_FUNC_DECL:
         case V_TYPE_DECL:
            if (vlog_has_type(decl)) {
               vlog_node_t dt = vlog_type(decl);
               while (vlog_kind(dt) == V_TYPE_DECL
                      && !(vlog_flags(dt) & VLOG_F_TYPEPARAM)
                      && vlog_has_type(dt))
                  dt = vlog_type(dt);

               if (vlog_kind(dt) == V_TYPE_DECL
                   && (vlog_flags(dt) & VLOG_F_TYPEPARAM)) {
                  vlog_node_t base_t = vlog_get_type(vlog_value(v));
                  if (base_t != NULL && vlog_kind(base_t) == V_DATA_TYPE
                      && vlog_subkind(base_t) == DT_VIRTUAL
                      && vlog_params(base_t) > 0) {
                     vlog_node_t iface = vlog_virtual_iface(base_t);
                     vlog_node_t ovr = resolve_virtual_typeparam(base_t, iface, dt);
                     if (ovr != NULL)
                        return vlog_get_type(ovr);
                  }
               }
            }
            break;
         default:
            break;
         }
         return vlog_get_type(decl);
      }
   case V_REF:
   case V_USER_FCALL:
      if (vlog_has_ref(v))
         return vlog_get_type(vlog_ref(v));
      else
         return NULL;
   case V_FUNC_DECL:
      return vlog_has_type(v) ? vlog_get_type(vlog_type(v)) : NULL;
   case V_METHOD_CALL:
      switch (vlog_subkind(v)) {
      case V_METHOD_USER:
      case V_METHOD_CLASS:
         {
            vlog_node_t decl = NULL;
            if (vlog_has_ref(v))
               decl = vlog_ref(v);
            else if (vlog_virtual_pending(v))
               decl = virtual_find_decl(v);
            else if (vlog_kind(vlog_value(v)) == V_HIER_REF
                     && vlog_has_ref(vlog_value(v)))
               decl = vlog_ref(vlog_value(v));   // Bound by elaboration

            if (decl != NULL && vlog_kind(decl) == V_FUNC_DECL)
               return vlog_get_type(decl);
            return NULL;
         }
      case V_METHOD_POP_BACK:
      case V_METHOD_POP_FRONT:
         {
            vlog_node_t q = vlog_get_type(vlog_value(v));
            return q ? vlog_get_type(vlog_type(q)) : NULL;
         }
      case V_METHOD_ENUM_FIRST:
      case V_METHOD_ENUM_LAST:
      case V_METHOD_ENUM_NEXT:
      case V_METHOD_ENUM_PREV:
         return vlog_get_type(vlog_value(v));
      case V_METHOD_STR_TOUPPER:
      case V_METHOD_STR_TOLOWER:
      case V_METHOD_STR_SUBSTR:
      case V_METHOD_STR_ATOREAL:
      case V_METHOD_STR_GETC:
      case V_METHOD_ARR_SUM:
      case V_METHOD_ARR_PRODUCT:
      case V_METHOD_ARR_AND:
      case V_METHOD_ARR_OR:
      case V_METHOD_ARR_XOR:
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
      case V_METHOD_ARR_MAP:
      case V_METHOD_RANDSTATE_GET:
      case V_METHOD_EVENT_TRIGGERED:
      case V_METHOD_ENUM_NAME:
         return vlog_has_ref(v) ? vlog_ref(v) : NULL;
      default:
         return NULL;
      }
   case V_CAST:
      if (vlog_subkind(v) == V_CAST_TYPE) {
         vlog_node_t type = vlog_get_type(vlog_type(v));
         if (type != NULL && (vlog_kind(type) == V_ENUM_DECL
                              || vlog_kind(type) == V_STRUCT_DECL
                              || vlog_kind(type) == V_UNION_DECL
                              || vlog_kind(type) == V_CLASS_DECL
                              || (vlog_kind(type) == V_DATA_TYPE
                                  && (vlog_subkind(type) == DT_QUEUE
                                      || vlog_subkind(type) == DT_DYNARRAY
                                      || vlog_subkind(type) == DT_ASSOC
                                      || vlog_subkind(type) == DT_STRING))))
            return type;
      }
      return NULL;
   case V_BIT_SELECT:
      return vlog_select_type(v);
   case V_PART_SELECT:
      {
         // Slice of a queue is a queue
         vlog_node_t type = vlog_get_type(vlog_value(v));
         if (type != NULL && vlog_kind(type) == V_DATA_TYPE
             && vlog_subkind(type) == DT_QUEUE)
            return type;
         return NULL;
      }
   case V_THIS:
      return vlog_has_type(v) ? vlog_type(v) : NULL;
   case V_SYS_FCALL:
      if (vlog_sampled_value_call(v))
         return vlog_get_type(vlog_param(v, 0));
      return NULL;
   case V_COND_EXPR:
      {
         // Only of interest when the operands are not integral
         vlog_node_t type = vlog_get_type(vlog_left(v));
         if (type == NULL)
            type = vlog_get_type(vlog_right(v));
         if (type != NULL && (vlog_kind(type) == V_STRUCT_DECL
                              || vlog_kind(type) == V_UNION_DECL)
             && (vlog_flags(type) & VLOG_F_PACKED)
             && (vlog_get_type(vlog_left(v)) != type
                 || vlog_get_type(vlog_right(v)) != type))
            return NULL;   // An integral vector of the larger width (11.6.1)
         if (type != NULL && (vlog_kind(type) == V_CLASS_DECL
                              || vlog_kind(type) == V_STRUCT_DECL
                              || vlog_kind(type) == V_UNION_DECL
                              || (vlog_kind(type) == V_DATA_TYPE
                                  && (vlog_subkind(type) == DT_STRING
                                      || vlog_subkind(type) == DT_DYNARRAY
                                      || vlog_subkind(type) == DT_QUEUE))))
            return type;
         return NULL;
      }
   case V_HIER_REF:
      if (vlog_has_ref(v) && vlog_kind(vlog_ref(v)) != V_FUNC_DECL
          && vlog_kind(vlog_ref(v)) != V_TASK_DECL)
         return vlog_get_type(vlog_ref(v));
      return NULL;
   case V_MOD_INST:
      return NULL;
   case V_NULL:
   case V_PATTERN_EXPR:
      if (vlog_has_type(v))
         return vlog_get_type(vlog_type(v));
      else
         return NULL;
   default:
      return NULL;
   }
}

vlog_node_t vlog_scope_member(vlog_node_t scope, ident_t id)
{
   // Declaration of a name in a package or class which is referenced with
   // the scope resolution operator

   for (vlog_node_t s = scope;; s = vlog_ref(s)) {
      const int ndecls = vlog_decls(s);
      for (int i = 0; i < ndecls; i++) {
         vlog_node_t d = vlog_decl(s, i);
         switch (vlog_kind(d)) {
         case V_IMPORT_DECL:
         case V_CONSTRUCTOR:
            break;
         default:
            if (vlog_has_ident(d) && vlog_ident(d) == id)
               return d;
            break;
         }
      }

      // The names of an enumeration are declared in the enclosing scope
      for (int i = 0; i < ndecls; i++) {
         vlog_node_t d = vlog_decl(s, i), e = NULL;
         if (vlog_kind(d) == V_IMPORT_DECL && (vlog_flags(d) & VLOG_F_EXPORT)
             && vlog_kind(s) == V_PACKAGE) {
            if (vlog_has_ident(d) && vlog_ident(d) != id)
               continue;

            if (vlog_has_ref(d)) {
               vlog_node_t m = vlog_scope_member(vlog_ref(d), id);
               if (m != NULL)
                  return m;
            }
            else {
               for (int j = 0; j < ndecls; j++) {
                  vlog_node_t imp = vlog_decl(s, j);
                  if (vlog_kind(imp) != V_IMPORT_DECL
                      || (vlog_flags(imp) & VLOG_F_EXPORT)
                      || !vlog_has_ref(imp))
                     continue;

                  vlog_node_t m = vlog_scope_member(vlog_ref(imp), id);
                  if (m != NULL)
                     return m;
               }
            }
         }
         else if (vlog_kind(d) == V_TYPE_DECL && vlog_has_type(d))
            e = vlog_get_type(vlog_type(d));
         else if (vlog_kind(d) == V_VAR_DECL && vlog_has_type(d))
            e = vlog_get_type(vlog_type(d));

         if (e == NULL || vlog_kind(e) != V_ENUM_DECL)
            continue;

         const int nnames = vlog_decls(e);
         for (int j = 0; j < nnames; j++) {
            vlog_node_t n = vlog_decl(e, j);
            if (vlog_ident(n) == id)
               return n;
         }
      }

      if (vlog_kind(s) != V_CLASS_DECL || !vlog_has_ref(s))
         return NULL;
   }
}

vlog_node_t vlog_assoc_key(vlog_node_t type)
{
   // Index type of an associative array or NULL for a wildcard index

   assert(vlog_kind(type) == V_DATA_TYPE && vlog_subkind(type) == DT_ASSOC);

   return vlog_has_ref(type) ? vlog_get_type(vlog_ref(type)) : NULL;
}

static vlog_node_t vlog_dim_of_type(vlog_node_t dt, int n)
{
   // A packed structure has no declared dimension: it is selected from
   // as though declared [size-1:0]
   if (dt == NULL || vlog_kind(dt) == V_STRUCT_DECL
       || vlog_kind(dt) == V_UNION_DECL)
      return NULL;

   if (vlog_kind(dt) == V_ENUM_DECL) {
      // The dimensions of the base type follow those of the enumeration
      const int nranges = vlog_ranges(dt);
      if (n < nranges)
         return vlog_range(dt, n);

      vlog_node_t base = vlog_type(dt);
      return n - nranges < (int)vlog_ranges(base)
         ? vlog_range(base, n - nranges) : NULL;
   }

   // A scalar or an implicit type has fewer dimensions than selects
   const int nranges = vlog_ranges(dt);
   if (n < nranges)
      return vlog_range(dt, n);

   if (vlog_kind(dt) == V_DATA_TYPE && vlog_has_type(dt))
      return vlog_dim_of_type(vlog_get_type(vlog_type(dt)), n - nranges);

   return NULL;
}

vlog_node_t vlog_get_dim(vlog_node_t v, int n)
{
   switch (vlog_kind(v)) {
   case V_REF:
   case V_MEMBER_REF:
   case V_HIER_REF:
      {
         vlog_node_t decl = vlog_kind(v) == V_MEMBER_REF
            ? vlog_member_decl(v) : vlog_ref(v);
         vlog_node_t dt = vlog_get_type(vlog_type(decl));

         switch (vlog_kind(decl)) {
         case V_NET_DECL:
         case V_VAR_DECL:
         case V_PORT_DECL:
         case V_TF_PORT_DECL:
         case V_LOCAL_DECL:
         case V_PARAM_DECL:
         case V_LOCALPARAM:
            {
               const int nunpacked = vlog_ranges(decl);
               if (n < nunpacked)
                  return vlog_range(decl, n);

               // Each level of dynamic array, queue or associative array
               // takes one of the indices
               int k = n - nunpacked;
               while (k > 0 && dt != NULL && vlog_kind(dt) == V_DATA_TYPE
                      && (vlog_subkind(dt) == DT_DYNARRAY
                          || vlog_subkind(dt) == DT_QUEUE
                          || vlog_subkind(dt) == DT_ASSOC)) {
                  dt = vlog_get_type(vlog_type(dt));
                  k--;
               }

               return vlog_dim_of_type(dt, k);
            }
         default:
            return vlog_dim_of_type(dt, n);
         }
      }
   case V_USER_FCALL:
   case V_METHOD_CALL:
   case V_PATTERN_EXPR:
   case V_CAST:
      return vlog_dim_of_type(vlog_get_type(v), n);
   case V_BIT_SELECT:
      return vlog_get_dim(vlog_value(v), vlog_params(v) + n);
   case V_CONCAT:
   case V_BINARY:
   case V_UNARY:
   case V_COND_EXPR:
   case V_NUMBER:
   case V_SYS_FCALL:
   case V_STREAM:
      return NULL;
   default:
      CANNOT_HANDLE(v);
   }
}

static tree_t vlog_unwrap_component(tree_t b)
{
   // The block for a VHDL component instance contains the bound entity

   if (tree_decls(b) > 0 && tree_kind(tree_decl(b, 0)) == T_HIER
       && tree_subkind(tree_decl(b, 0)) == T_COMPONENT && tree_stmts(b) == 1
       && tree_kind(tree_stmt(b, 0)) == T_BLOCK)
      return tree_stmt(b, 0);

   return b;
}

tree_t vlog_hier_vhdl_port(tree_t b, ident_t id)
{
   // The ports of a generated shim or Verilog module are not VHDL objects

   if (tree_decls(b) == 0)
      return NULL;

   tree_t h = tree_decl(b, 0);
   if (tree_kind(h) != T_HIER || tree_subkind(h) != T_ARCH)
      return NULL;

   const int nports = tree_ports(b);
   for (int i = 0; i < nports; i++) {
      tree_t p = tree_port(b, i);
      if (tree_kind(p) == T_PORT_DECL && ident_casecmp(tree_ident(p), id))
         return p;
   }

   return NULL;
}

tree_t vlog_hier_target_block(tree_t b, ident_t id)
{
   // The target may be inside the VHDL entity below a generated shim

   if (vlog_hier_vhdl_port(b, id) != NULL)
      return b;

   const int ndecls = tree_decls(b);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(b, i);
      switch (tree_kind(d)) {
      case T_SIGNAL_DECL:
         if (ident_casecmp(tree_ident(d), id))
            return b;
         break;
      case T_VERILOG:
         {
            vlog_node_t vd = tree_vlog(d);
            if (vlog_kind(vd) != V_PORT_MAP && vlog_has_ident(vd)
                && vlog_ident(vd) == id)
               return b;
         }
         break;
      default:
         break;
      }
   }

   if (tree_stmts(b) == 1 && tree_kind(tree_stmt(b, 0)) == T_BLOCK)
      return vlog_hier_target_block(tree_stmt(b, 0), id);

   return b;
}

tree_t vlog_iface_port_target(tree_t b, vlog_node_t port, ident_t id)
{
   // The instance of an interface connected to a port of this block

   const int ndecls = tree_decls(b);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(b, i);
      if (tree_kind(d) != T_VERILOG)
         continue;

      vlog_node_t vd = tree_vlog(d);
      if (vlog_kind(vd) != V_IFACE_PORT)
         continue;
      else if (port != NULL && id != NULL && vd == port) {
         // An element of an array of ports
         if (tree_ident(d) == id)
            return tree_has_ref(d) ? tree_ref(d) : NULL;
      }
      else if (port != NULL ? vd == port
                            : (tree_ident(d) == id || vlog_ident(vd) == id))
         return tree_has_ref(d) ? tree_ref(d) : NULL;
   }

   return NULL;
}

typedef struct {
   unsigned  indexed;   // Statements of the block already entered
   hash_t   *map;       // Lower case name to first child block
} child_index_t;

static __thread hash_t *child_indexes = NULL;

tree_t vlog_block_find_child(tree_t b, ident_t id)
{
   // The first child block with this name, ignoring case.  A block of a
   // large generate loop has thousands of children and every hierarchical
   // name from a descendant looks the same name up, so those blocks get a
   // hash index which is extended as more children are added.

   const unsigned nstmts = tree_stmts(b);
   if (nstmts < 32) {
      for (unsigned i = 0; i < nstmts; i++) {
         tree_t s = tree_stmt(b, i);
         if (tree_kind(s) == T_BLOCK && ident_casecmp(tree_ident(s), id))
            return s;
      }

      return NULL;
   }

   if (child_indexes == NULL)
      child_indexes = hash_new(64);

   child_index_t *ci = hash_get(child_indexes, b);
   if (ci == NULL) {
      ci = xcalloc(sizeof(child_index_t));
      ci->map = hash_new(nstmts * 2);
      hash_put(child_indexes, b, ci);
   }

   for (; ci->indexed < nstmts; ci->indexed++) {
      tree_t s = tree_stmt(b, ci->indexed);
      if (tree_kind(s) != T_BLOCK)
         continue;

      ident_t key = ident_downcase(tree_ident(s));
      if (hash_get(ci->map, key) == NULL)
         hash_put(ci->map, key, s);
   }

   return hash_get(ci->map, ident_downcase(id));
}

static bool vlog_block_has_child(tree_t b, ident_t id)
{
   return tree_kind(b) == T_BLOCK && vlog_block_find_child(b, id) != NULL;
}

static bool vlog_block_has_modport(tree_t b, ident_t id)
{
   if (tree_decls(b) == 0)
      return false;

   tree_t h = tree_decl(b, 0);
   if (tree_kind(h) != T_HIER || !tree_has_ref(h)
       || tree_kind(tree_ref(h)) != T_VERILOG)
      return false;

   vlog_node_t body = tree_vlog(tree_ref(h));
   if (!(vlog_flags(body) & VLOG_F_INTERFACE))
      return false;

   const int ndecls = vlog_decls(body);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(body, i);
      if (vlog_kind(d) == V_MODPORT && vlog_ident(d) == id)
         return true;
   }

   return false;
}

bool vlog_get_const_index(vlog_node_t v, int64_t *value)
{
   // The index of an instance array or generate block is folded here as
   // the expression may not have been simplified yet

   if (vlog_kind(v) == V_BINARY) {
      int64_t l, r;
      if (!vlog_get_const_index(vlog_left(v), &l)
          || !vlog_get_const_index(vlog_right(v), &r))
         return false;

      switch (vlog_subkind(v)) {
      case V_BINARY_PLUS:
         *value = l + r;
         return true;
      case V_BINARY_MINUS:
         *value = l - r;
         return true;
      case V_BINARY_TIMES:
         *value = l * r;
         return true;
      case V_BINARY_DIVIDE:
         *value = r != 0 ? l / r : 0;
         return r != 0;
      case V_BINARY_MOD:
         *value = r != 0 ? l % r : 0;
         return r != 0;
      default:
         return false;
      }
   }

   return vlog_get_const(v, value);
}

ident_t vlog_mod_ref_name(vlog_node_t v)
{
   // The name of an element of an instance array includes the index

   assert(vlog_kind(v) == V_MOD_REF);

   if (vlog_params(v) == 0)
      return vlog_ident(v);

   LOCAL_TEXT_BUF tb = tb_new();
   tb_cat(tb, istr(vlog_ident(v)));

   const int nparams = vlog_params(v);
   for (int i = 0; i < nparams; i++) {
      int64_t index;
      if (!vlog_get_const_index(vlog_param(v, i), &index)) {
         error_at(vlog_loc(v), "nonconstant index into instance array %pQ",
                  vlog_ident(v));
         return vlog_ident(v);
      }

      tb_printf(tb, "[%"PRIi64"]", index);
   }

   return ident_new(tb_get(tb));
}

bool vlog_block_is_named(tree_t b, ident_t name)
{
   if (ident_casecmp(tree_ident(b), name))
      return true;

   if (tree_decls(b) == 0)
      return false;

   tree_t h = tree_decl(b, 0);
   if (tree_kind(h) != T_HIER || !tree_has_ref(h)
       || tree_kind(tree_ref(h)) != T_VERILOG)
      return false;

   vlog_node_t body = tree_vlog(tree_ref(h));
   if (!vlog_has_ident2(body))
      return false;

   const char *mod = istr(vlog_ident2(body));
   const char *dot = strrchr(mod, '.');
   return ident_casecmp(ident_new(dot ? dot + 1 : mod), name);
}

static __thread tree_t mod_ref_alias = NULL;
static __thread ident_t mod_ref_alias_id = NULL;

void vlog_set_mod_ref_alias(ident_t id, tree_t block)
{
   mod_ref_alias_id = id;
   mod_ref_alias = block;
}

tree_t vlog_walk_mod_refs(vlog_node_t v, tree_t where)
{
   assert(vlog_kind(v) == V_MOD_REF);

   if (vlog_has_value(v)) {
      if ((where = vlog_walk_mod_refs(vlog_value(v), where)) == NULL)
         return NULL;
   }
   else if (!vlog_has_ref(v)) {
      if (mod_ref_alias != NULL && vlog_mod_ref_name(v) == mod_ref_alias_id)
         return mod_ref_alias;

      if (tree_kind(where) != T_ELAB
          && !vlog_block_has_child(where, vlog_mod_ref_name(v))) {
         where = tree_container(where);
         assert(tree_kind(where) == T_ELAB);
      }
   }
   else if (vlog_kind(vlog_ref(v)) == V_IFACE_PORT) {
      assert(tree_kind(where) == T_BLOCK);

      vlog_node_t port = vlog_ref(v);
      tree_t target = vlog_iface_port_target(
         where, port, vlog_ranges(port) > 0 ? vlog_mod_ref_name(v) : NULL);
      if (target == NULL)
         error_at(vlog_loc(v), "interface port %pQ is not connected",
                  vlog_ident(v));

      return target;
   }
   else {
      assert(vlog_kind(vlog_ref(v)) == V_MOD_INST);
      assert(tree_kind(where) == T_BLOCK);
   }

   ident_t id = vlog_mod_ref_name(v);

   // An element of a VHDL for-generate has the index in parentheses
   ident_t alt = id;
   if (vlog_params(v) > 0) {
      int64_t index;
      if (vlog_get_const(vlog_param(v, 0), &index))
         alt = ident_sprintf("%s(%"PRIi64")", istr(vlog_ident(v)), index);
   }

   tree_t child = vlog_block_find_child(where, id);
   if (child == NULL && alt != id)
      child = vlog_block_find_child(where, alt);
   if (child != NULL)
      return vlog_unwrap_component(child);

   // A VHDL entity instantiated from Verilog is one level down in the shim
   if (tree_stmts(where) == 1 && tree_kind(tree_stmt(where, 0)) == T_BLOCK) {
      tree_t inner = tree_stmt(where, 0);
      child = vlog_block_find_child(inner, id);
      if (child == NULL && alt != id)
         child = vlog_block_find_child(inner, alt);
      if (child != NULL)
         return vlog_unwrap_component(child);
   }

   if (tree_kind(where) == T_BLOCK) {
      // The name of a modport selects the same objects as the interface
      if (vlog_block_has_modport(where, id))
         return where;

      tree_t target = vlog_iface_port_target(where, NULL, id);
      if (target != NULL)
         return target;
   }

   diag_t *d = diag_new(DIAG_ERROR, vlog_loc(v));
   diag_printf(d, "cannot find %pQ in hierarchical identifier", id);

   if (!vlog_has_value(v) && !vlog_has_ref(v)) {
      // The first name of a path that is a module nobody instantiated
      LOCAL_TEXT_BUF tb = tb_new();
      tb_istr(tb, id);
      tb_upcase(tb);

      lib_t work = lib_work();
      ident_t qual = ident_prefix(lib_name(work), ident_new(tb_get(tb)), '.');
      object_t *obj = lib_get_generic(work, qual, NULL);
      if (obj != NULL && vlog_from_object(obj) != NULL)
         diag_hint(d, NULL, "module %s exists in library %s but is not part "
                   "of the design: add it as a top-level unit", istr(id),
                   istr(lib_name(work)));
   }

   diag_emit(d);
   return NULL;
}

static int design_precision = -1;

void vlog_set_design_precision(int log10)
{
   design_precision = log10;
}

int vlog_design_precision(void)
{
   return design_precision;
}

int64_t vlog_time_quantum(unsigned log10)
{
   int64_t quantum = 1;
   for (unsigned i = 0; i < log10; i++)
      quantum *= 10;

   return quantum;
}

int64_t vlog_time_resolve(int64_t ival)
{
   // A module without a timescale uses the default time unit and
   // precision of 1ns/1ns.  IEEE 1800-2017 3.14.2.3 leaves the default
   // to the implementation.  nvc picks 1ns so that a delay such as #10
   // has a plausible magnitude for digital logic and matches the unit
   // most often written in VHDL, and a precision of 1ns keeps such
   // delays integral

   if (VLOG_TIME_LOG10(ival) != VLOG_TIME_UNSCALED)
      return ival;

   const int64_t high = ival & (~((INT64_C(1) << 59) - 1)
                                | VLOG_IVAL_SV_STD_MASK);
   return high | VLOG_TIME_ENCODE(vlog_time_quantum(VLOG_DEFAULT_LOG10),
                                  VLOG_DEFAULT_LOG10);
}

int64_t vlog_time_literal(int64_t fs)
{
   // Value of a time literal in an expression where there is no timescale

   const int64_t unit =
      VLOG_TIME_UNIT(vlog_time_resolve(VLOG_TIME_ENCODE(1, VLOG_TIME_UNSCALED)));
   return (fs + unit / 2) / unit;
}

int64_t vlog_round_time(int64_t fs, unsigned log10)
{
   // Round to the nearest multiple of the quantum with ties rounding up

   const int64_t quantum = vlog_time_quantum(log10);
   return (fs + quantum / 2) / quantum * quantum;
}

typedef struct {
   vlog_node_t  subr;
   vlog_node_t *actuals;
   int          nbound;
} bind_default_t;

static bool bind_default_pred(vlog_node_t v, void *ctx)
{
   return vlog_kind(v) == V_REF && vlog_has_ref(v)
      && vlog_kind(vlog_ref(v)) == V_TF_PORT_DECL;
}

static vlog_node_t bind_default_cb(vlog_node_t v, void *ctx)
{
   const bind_default_t *b = ctx;
   if (vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return v;

   for (int j = 0; j < b->nbound; j++) {
      if (vlog_ident(vlog_ref(v)) == vlog_ident(vlog_port(b->subr, j))
          && b->actuals[j] != NULL)
         return b->actuals[j];
   }

   return v;
}

vlog_node_t vlog_bind_default(vlog_node_t subr, vlog_node_t value,
                              vlog_node_t *actuals, int nbound)
{
   // The default value of an argument can use the arguments before it

   if (nbound == 0)
      return value;

   bind_default_t b = { .subr = subr, .actuals = actuals, .nbound = nbound };
   if (vlog_kind(value) == V_REF)
      return bind_default_cb(value, &b);

   vlog_node_t copy = vlog_copy(value, bind_default_pred, NULL);
   return vlog_rewrite(copy, NULL, bind_default_cb, &b);
}

int64_t vlog_label_hash(ident_t name)
{
   uint64_t hash = UINT64_C(14695981039346656037);
   for (const char *p = istr(name); *p != '\0'; p++)
      hash = (hash ^ (uint8_t)*p) * UINT64_C(1099511628211);
   return hash;
}

bool vlog_nettype_is_flat(vlog_node_t type)
{
   // A structure whose members are all integral or all real can be held
   // in a signal

   vlog_node_t st = vlog_get_type(type);
   if (st == NULL || vlog_kind(st) != V_STRUCT_DECL
       || (vlog_flags(st) & VLOG_F_PACKED))
      return false;

   int nreal = 0, nint = 0;
   const int ndecls = vlog_decls(st);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(st, i);
      if (vlog_kind(d) != V_VAR_DECL || vlog_ranges(d) > 0)
         return false;

      vlog_node_t mt = vlog_get_type(vlog_type(d));
      if (mt == NULL)
         return false;
      else if (vlog_kind(mt) == V_DATA_TYPE
               && (vlog_subkind(mt) == DT_REAL
                   || vlog_subkind(mt) == DT_SHORTREAL
                   || vlog_subkind(mt) == DT_REALTIME))
         nreal++;
      else if (vlog_is_dynamic_type(mt))
         return false;
      else
         nint++;
   }

   return ndecls > 0 && (nreal == 0 || nint == 0);
}

typedef struct {
   unsigned  found;
   unsigned  in_call;
   hset_t   *seen_funcs;
} vlog_unique_scan_t;

static void vlog_unique_scan_cb(vlog_node_t v, void *ctx)
{
   vlog_unique_scan_t *sc = ctx;
   if (sc->found & VLOG_UNIQ_CALLED)
      return;

   switch (vlog_kind(v)) {
   case V_IF:
   case V_CASE:
      if (vlog_flags(v) & (VLOG_F_UNIQUE | VLOG_F_UNIQUE0 | VLOG_F_PRIORITY))
         sc->found |= sc->in_call ? VLOG_UNIQ_CALLED : VLOG_UNIQ_DIRECT;
      break;
   case V_USER_FCALL:
   case V_USER_TCALL:
      if (vlog_has_ref(v)) {
         vlog_node_t decl = vlog_ref(v);
         if (sc->seen_funcs == NULL)
            sc->seen_funcs = hset_new(8);
         if (!hset_contains(sc->seen_funcs, decl)) {
            hset_insert(sc->seen_funcs, decl);
            sc->in_call++;
            vlog_visit(decl, vlog_unique_scan_cb, sc);
            sc->in_call--;
         }
      }
      break;
   default:
      break;
   }
}

unsigned vlog_stmt_unique_kind(vlog_node_t v)
{
   vlog_unique_scan_t sc = {};
   vlog_visit(v, vlog_unique_scan_cb, &sc);
   if (sc.seen_funcs != NULL)
      hset_free(sc.seen_funcs);
   return sc.found;
}

static void vlog_time0_body_cb(vlog_node_t v, void *ctx)
{
   switch (vlog_kind(v)) {
   case V_TIMING:
   case V_DELAY_CONTROL:
   case V_EVENT_CONTROL:
   case V_WAIT:
   case V_FORK:
   case V_FORK_CTRL:
   case V_USER_TCALL:
   case V_METHOD_CALL:
   case V_EVENT_TRIGGER:
   case V_PROP_SPEC:
      *(bool *)ctx = false;
      break;
   case V_SYS_FCALL:
      if (vlog_ident(v) == ident_new("$__wait_order"))
         *(bool *)ctx = false;
      break;
   default:
      break;
   }
}

bool vlog_always_time0_2state(vlog_node_t v)
{
   // With --2state-time0: a plain always block waiting on a list of level
   // events, with no other timing control, runs once at time zero when it
   // is simulated two-state.  Its inputs start at 0 rather than x, so the
   // change from x that wakes it in four-state never happens
   if (vlog_kind(v) != V_ALWAYS || vlog_subkind(v) != V_ALWAYS_PLAIN
       || vlog_stmts(v) != 1)
      return false;

   if (vlog_has_ident(v) && istr(vlog_ident(v))[0] == '$')
      return false;   // $postponed helpers and the like

   vlog_node_t timing = vlog_stmt(v, 0);
   if (vlog_kind(timing) != V_TIMING)
      return false;

   vlog_node_t ctrl = vlog_value(timing);
   if (vlog_kind(ctrl) != V_EVENT_CONTROL)
      return false;

   const int nparams = vlog_params(ctrl);
   if (nparams == 0)
      return false;

   for (int i = 0; i < nparams; i++) {
      vlog_node_t e = vlog_param(ctrl, i);
      if (vlog_kind(e) != V_EVENT || vlog_subkind(e) != V_EVENT_LEVEL
          || vlog_has_left(e))   // Edge or iff
         return false;

      vlog_node_t value = vlog_value(e);
      if (vlog_needs_polling(value))
         return false;

      vlog_node_t type = vlog_get_type(value);
      if (type != NULL && vlog_kind(type) == V_DATA_TYPE
          && vlog_subkind(type) == DT_EVENT)
         return false;   // Named event
   }

   bool ok = true;
   const int nbody = vlog_stmts(timing);
   for (int i = 0; i < nbody && ok; i++)
      vlog_visit(vlog_stmt(timing, i), vlog_time0_body_cb, &ok);

   return ok;
}

bool vlog_two_state_time0(void)
{
   return opt_get_int(OPT_TWO_STATE_TIME0)
      && opt_get_int(OPT_TWO_STATE) != TWO_STATE_OFF;
}

static bool vlog_config_path_match(const char *path, const char *pattern)
{
   // True if the instance clause path PATH matches PATTERN, where "[*]"
   // matches any index

   while (*pattern != '\0') {
      if (strncmp(pattern, "[*]", 3) == 0) {
         if (*path++ != '[')
            return false;
         while (*path != ']' && *path != '\0')
            path++;
         if (*path++ != ']')
            return false;
         pattern += 3;
      }
      else if (*path++ != *pattern++)
         return false;
   }

   return *path == '\0';
}

static bool vlog_config_path_prefix_match(const char *path,
                                          const char *pattern)
{
   // True if PATH matches a proper dot-separated prefix of PATTERN,
   // where "[*]" in PATTERN matches any "[...]" index in PATH

   while (*path != '\0') {
      if (strncmp(pattern, "[*]", 3) == 0) {
         if (*path++ != '[')
            return false;
         while (*path != ']' && *path != '\0')
            path++;
         if (*path++ != ']')
            return false;
         pattern += 3;
      }
      else if (*pattern == '\0' || *path++ != *pattern++)
         return false;
   }

   return *pattern == '.';
}

bool vlog_config_rule_has_liblist(vlog_node_t r)
{
   if (r == NULL)
      return false;
   const int n = vlog_params(r);
   if (n == 0)
      return false;
   vlog_node_t p0 = vlog_param(r, 0);
   return vlog_kind(p0) == V_CONFIG_RULE
      && (vlog_subkind(p0) == V_CONFIG_LIB
          || vlog_subkind(p0) == V_CONFIG_LIB_EMPTY);
}

bool vlog_config_rule_is_empty_liblist(vlog_node_t r)
{
   return r != NULL && vlog_params(r) > 0
      && vlog_kind(vlog_param(r, 0)) == V_CONFIG_RULE
      && vlog_subkind(vlog_param(r, 0)) == V_CONFIG_LIB_EMPTY;
}

vlog_node_t vlog_config_default_liblist(vlog_node_t config)
{
   vlog_node_t drule = NULL;
   const int nrules = vlog_stmts(config);
   for (int i = 0; i < nrules; i++) {
      vlog_node_t r = vlog_stmt(config, i);
      if (vlog_subkind(r) == V_CONFIG_DEFAULT
          && vlog_config_rule_has_liblist(r))
         drule = r;
   }
   return drule;
}

vlog_node_t vlog_config_effective_liblist(vlog_node_t config, ident_t path,
                                          ident_t cell,
                                          vlog_node_t inherited_liblist)
{
   vlog_node_t ilib = NULL, clib = NULL;
   const int nrules = vlog_stmts(config);
   for (int i = 0; i < nrules; i++) {
      vlog_node_t r = vlog_stmt(config, i);
      if (!vlog_config_rule_has_liblist(r))
         continue;

      switch (vlog_subkind(r)) {
      case V_CONFIG_INSTANCE:
         if (path != NULL && vlog_ident(r) == path)
            ilib = r;
         break;
      case V_CONFIG_CELL:
         if (cell != NULL && vlog_ident(r) == cell)
            clib = r;
         break;
      default:
         break;
      }
   }

   return ilib ?: clib ?: inherited_liblist;
}

static vlog_node_t vlog_config_resolve_liblist(vlog_node_t lib_rule,
                                               ident_t cell,
                                               vlog_find_cell_fn_t find,
                                               void *ctx)
{
   if (lib_rule == NULL || vlog_config_rule_is_empty_liblist(lib_rule))
      return (*find)(cell, ctx);

   const int n = vlog_params(lib_rule);
   for (int i = 0; i < n; i++) {
      ident_t lib = vlog_ident(vlog_param(lib_rule, i));
      vlog_node_t m = (*find)(ident_prefix(lib, cell, '.'), ctx);
      if (m != NULL)
         return m;
   }

   return NULL;
}

static bool vlog_config_cell_matches(vlog_node_t r, ident_t cell,
                                     ident_t cur_lib)
{
   const char *rstr = istr(vlog_ident(r)), *dot = strchr(rstr, '.');
   ident_t rcell = dot != NULL ? ident_new(dot + 1) : vlog_ident(r);
   if (rcell != cell)
      return false;

   if (dot == NULL)
      return true;

   if (cur_lib == NULL)
      return false;

   char *lname LOCAL = xstrndup(rstr, dot - rstr);
   ident_t rlib = ident_new(lname);
   if (ident_casecmp(rlib, well_known(W_WORK)))
      rlib = lib_name(lib_work());

   return ident_casecmp(rlib, cur_lib);
}

static vlog_node_t vlog_config_resolve_cell_use(vlog_node_t config,
                                                ident_t cell,
                                                vlog_node_t eff_lib,
                                                vlog_find_cell_fn_t find,
                                                void *ctx)
{
   vlog_node_t lib_mod = vlog_config_resolve_liblist(eff_lib, cell, find, ctx);
   ident_t cur_lib = lib_mod != NULL ? ident_until(vlog_ident(lib_mod), '.') : NULL;

   vlog_node_t cuse = NULL;
   const int nrules = vlog_stmts(config);
   for (int i = 0; i < nrules; i++) {
      vlog_node_t r = vlog_stmt(config, i);
      if (vlog_subkind(r) == V_CONFIG_CELL && !vlog_config_rule_has_liblist(r)
          && vlog_has_ident2(r) && vlog_config_cell_matches(r, cell, cur_lib))
         cuse = r;
   }

   if (cuse != NULL)
      return (*find)(vlog_ident2(cuse), ctx);

   return lib_mod;
}

static vlog_node_t vlog_config_bound_mod(vlog_node_t config, ident_t cell,
                                         vlog_node_t inherited_liblist,
                                         vlog_node_t cell_lib,
                                         size_t body_plen,
                                         const char *pattern,
                                         vlog_find_cell_fn_t find, void *ctx)
{
   // The module an instance at PATTERN is bound to, respecting IEEE 1800-2017
   // 33.4 separate tracking of `use` and `liblist` clauses and precedence
   // (instance > cell > inherited > default), or NULL when instance clauses
   // for paths PATTERN matches bind them to different modules

   const char *wild = strstr(pattern, "[*]");
   const bool exact = wild == NULL;
   const size_t plen = strlen(pattern);
   const size_t wild_off = exact ? plen : (size_t)(wild - pattern);
   ident_t path = exact ? ident_new(pattern) : NULL;

   vlog_node_t inst_use = NULL, inst_lib = NULL, anc_lib = NULL;
   size_t anc_len = 0;
   const int nrules = vlog_stmts(config);
   for (int i = 0; i < nrules; i++) {
      vlog_node_t r = vlog_stmt(config, i);
      if (vlog_subkind(r) != V_CONFIG_INSTANCE)
         continue;

      const char *rstr = istr(vlog_ident(r));
      const size_t rlen = strlen(rstr);

      if (exact && vlog_ident(r) == path) {
         if (vlog_config_rule_has_liblist(r))
            inst_lib = r;
         else if (vlog_has_ident2(r))
            inst_use = r;
      }
      else if (vlog_config_rule_has_liblist(r)
               && rlen > body_plen && rlen < wild_off && rlen >= anc_len
               && strncmp(pattern, rstr, rlen) == 0 && pattern[rlen] == '.') {
         // Ancestor liblist rule inside body before any "[*]" applies uniformly
         anc_lib = r;
         anc_len = rlen;
      }
   }

   vlog_node_t eff_lib = inst_lib ?: cell_lib ?: anc_lib ?: inherited_liblist;
   vlog_node_t base_mod = inst_use != NULL
      ? (*find)(vlog_ident2(inst_use), ctx)
      : vlog_config_resolve_cell_use(config, cell, eff_lib, find, ctx);

   if (exact)
      return base_mod;

   // For shared for-generate patterns ("...[*]..."), check whether any
   // instance rule targeting specific iteration(s) binds them differently
   for (int i = 0; i < nrules; i++) {
      vlog_node_t r = vlog_stmt(config, i);
      if (vlog_subkind(r) != V_CONFIG_INSTANCE)
         continue;

      const char *rstr = istr(vlog_ident(r));
      const size_t rlen = strlen(rstr);

      if (vlog_config_path_match(rstr, pattern)) {
         vlog_node_t rm = base_mod;
         if (vlog_has_ident2(r))
            rm = (*find)(vlog_ident2(r), ctx);
         else if (vlog_config_rule_has_liblist(r))
            rm = vlog_config_resolve_cell_use(config, cell, r, find, ctx);
         if (rm != base_mod)
            return NULL;
      }
      else if (rlen >= wild_off && vlog_config_rule_has_liblist(r)
               && vlog_config_path_prefix_match(rstr, pattern)) {
         vlog_node_t it_lib = cell_lib ?: r;
         vlog_node_t rm = vlog_config_resolve_cell_use(config, cell, it_lib,
                                                       find, ctx);
         if (rm != base_mod)
            return NULL;
      }
   }

   return base_mod;
}

typedef struct {
   vlog_node_t          config;
   vlog_node_t          list;     // List whose module is wanted
   vlog_node_t          inst;     // Instance of it, or NULL for all
   ident_t              cell;     // Unqualified cell name
   vlog_node_t          inherited_liblist;
   vlog_node_t          cell_lib;
   size_t               body_plen;
   bool                 same;     // Lists with the same instances match
   unsigned             nfound;
   vlog_node_t          result;
   bool                 ambiguous;
   text_buf_t          *tb;
   vlog_find_cell_fn_t  find;
   void                *ctx;
} config_walk_t;

static bool vlog_config_same_list(vlog_node_t a, vlog_node_t b)
{
   // The island analysis may ask about a copy of a list in a for-generate
   // loop made for one iteration
   if (vlog_ident(a) != vlog_ident(b))
      return false;

   const int ninsts = vlog_stmts(a);
   if (vlog_stmts(b) != ninsts)
      return false;

   for (int i = 0; i < ninsts; i++) {
      if (vlog_ident(vlog_stmt(a, i)) != vlog_ident(vlog_stmt(b, i)))
         return false;
   }

   return true;
}

static void vlog_config_walk_list(config_walk_t *w, vlog_node_t s)
{
   // The instances of S are at the path in W->tb: merge the modules they
   // are bound to into W->result

   w->nfound++;

   if (tb_len(w->tb) > 0)
      tb_append(w->tb, '.');

   const size_t len = tb_len(w->tb);
   const int ninsts = vlog_stmts(s);
   for (int j = 0; j < ninsts && !w->ambiguous; j++) {
      ident_t name = vlog_ident(vlog_stmt(s, j));
      if (w->inst != NULL && name != vlog_ident(w->inst))
         continue;

      tb_trim(w->tb, len);
      tb_istr(w->tb, name);

      vlog_node_t m = vlog_config_bound_mod(w->config, w->cell,
                                            w->inherited_liblist, w->cell_lib,
                                            w->body_plen, tb_get(w->tb),
                                            w->find, w->ctx);
      if (m == NULL || (w->result != NULL && m != w->result))
         w->ambiguous = true;
      else
         w->result = m;
   }
}

static void vlog_config_walk(config_walk_t *w, vlog_node_t container)
{
   // Find the list in CONTAINER, also in its generate constructs whose
   // blocks continue the path of its instances in elab_config_bind.  The
   // blocks of a for-generate loop are named by "[*]" for any index

   const size_t len = tb_len(w->tb);
   const int nstmts = vlog_stmts(container);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(container, i);
      switch (vlog_kind(s)) {
      case V_INST_LIST:
         if (s == w->list
             || (w->same && vlog_config_same_list(s, w->list))) {
            vlog_config_walk_list(w, s);
            tb_trim(w->tb, len);
         }
         break;
      case V_GEN_BLOCK:
         if (len > 0)
            tb_append(w->tb, '.');
         tb_istr(w->tb, vlog_ident(s));
         vlog_config_walk(w, s);
         tb_trim(w->tb, len);
         break;
      case V_IF_GENERATE:
         {
            const int nconds = vlog_conds(s);
            for (int j = 0; j < nconds; j++)
               vlog_config_walk(w, vlog_cond(s, j));
         }
         break;
      case V_FOR_GENERATE:
         {
            vlog_node_t blk = vlog_stmt(s, 0);
            if (len > 0)
               tb_append(w->tb, '.');
            tb_printf(w->tb, "%s[*]", istr(vlog_ident(blk)));
            vlog_config_walk(w, blk);
            tb_trim(w->tb, len);
         }
         break;
      default:
         break;
      }
   }
}

vlog_node_t vlog_config_inst_mod(vlog_node_t config, vlog_node_t body,
                                 ident_t path, vlog_node_t inherited_liblist,
                                 vlog_node_t list, vlog_node_t inst,
                                 vlog_find_cell_fn_t find, void *ctx)
{
   // The module configuration CONFIG binds instance INST of LIST to, or
   // with INST NULL every instance of it (33.4), or NULL when they are
   // bound to different modules.  LIST is in BODY, also in a generate
   // construct of it, and the instances of BODY are at PATH (NULL for none)
   // with active inherited liblist INHERITED_LIBLIST as elab_config_bind
   // forms it.  Without BODY, or when LIST is not found there, any instance
   // clause which may bind one of them to another module gives NULL

   ident_t cell = vlog_ident(list);

   vlog_node_t cell_lib = NULL;
   const int nrules = vlog_stmts(config);
   for (int i = 0; i < nrules; i++) {
      vlog_node_t r = vlog_stmt(config, i);
      if (vlog_subkind(r) == V_CONFIG_CELL && vlog_config_rule_has_liblist(r)
          && vlog_ident(r) == cell)
         cell_lib = r;
   }

   if (body != NULL) {
      LOCAL_TEXT_BUF tb = tb_new();
      size_t body_plen = 0;
      if (path != NULL) {
         tb_istr(tb, path);

         // A generate body shared by the iterations of a loop is analysed
         // for all of them
         const size_t len = tb_len(tb);
         if ((vlog_flags(body) & VLOG_F_GEN_SHARED) && len > 0
             && tb_get(tb)[len - 1] == ']') {
            const char *open = strrchr(tb_get(tb), '[');
            tb_trim(tb, open - tb_get(tb));
            tb_cat(tb, "[*]");
         }
         body_plen = tb_len(tb);
      }

      config_walk_t w = {
         .config            = config,
         .list              = list,
         .inst              = inst,
         .cell              = cell,
         .inherited_liblist = inherited_liblist,
         .cell_lib          = cell_lib,
         .body_plen         = body_plen,
         .tb                = tb,
         .find              = find,
         .ctx               = ctx,
      };
      vlog_config_walk(&w, body);

      if (w.nfound == 0) {
         // Each list which may be the one copied must agree
         w.same = true;
         vlog_config_walk(&w, body);
      }

      if (w.nfound > 0)
         return w.ambiguous ? NULL : w.result;
   }

   vlog_node_t base_lib = cell_lib ?: inherited_liblist
      ?: vlog_config_default_liblist(config);
   vlog_node_t mod = vlog_config_resolve_cell_use(config, cell, base_lib,
                                                  find, ctx);
   if (mod == NULL)
      return NULL;

   const int ninsts = vlog_stmts(list);
   for (int i = 0; i < nrules; i++) {
      vlog_node_t r = vlog_stmt(config, i);
      if (vlog_subkind(r) != V_CONFIG_INSTANCE)
         continue;

      const bool has_use = !vlog_config_rule_has_liblist(r)
         && vlog_has_ident2(r);
      const bool has_lib = vlog_config_rule_has_liblist(r);
      if (!has_use && !has_lib)
         continue;

      if (has_lib) {
         // Without a path, an instance liblist could apply to an ancestor or
         // to one of these instances directly
         vlog_node_t rm = vlog_config_resolve_cell_use(config, cell, r,
                                                       find, ctx);
         if (rm != mod)
            return NULL;
         continue;
      }

      const char *rpath = istr(vlog_ident(r)), *dot = strrchr(rpath, '.');
      ident_t last = dot != NULL ? ident_new(dot + 1) : vlog_ident(r);

      for (int j = 0; j < ninsts; j++) {
         vlog_node_t sj = vlog_stmt(list, j);
         if (inst != NULL && sj != inst)
            continue;
         else if (vlog_ident(sj) == last
                  && (*find)(vlog_ident2(r), ctx) != mod)
            return NULL;
      }
   }

   return mod;
}

bool vlog_config_has_inst_rules(vlog_node_t config, ident_t path)
{
   // True if an instance clause of CONFIG names an instance below the one
   // at PATH, or gives a liblist on PATH or an ancestor of PATH, so the
   // modules of the instances of its body depend on the path

   const char *pstr = istr(path);
   const size_t plen = strlen(pstr);

   const int nrules = vlog_stmts(config);
   for (int i = 0; i < nrules; i++) {
      vlog_node_t r = vlog_stmt(config, i);
      if (vlog_subkind(r) != V_CONFIG_INSTANCE)
         continue;

      const char *rstr = istr(vlog_ident(r));
      const size_t rlen = strlen(rstr);
      if (rlen > plen && strncmp(rstr, pstr, plen) == 0 && rstr[plen] == '.')
         return true;
      if (vlog_config_rule_has_liblist(r)) {
         if (rlen == plen && strcmp(rstr, pstr) == 0)
            return true;
         if (rlen < plen && strncmp(pstr, rstr, rlen) == 0 && pstr[rlen] == '.')
            return true;
      }
   }

   return false;
}

bool vlog_unpacked_count64(vlog_node_t decl, uint64_t *count,
                           uint64_t *elem_bits)
{
   // Total element count and element bit width of a fixed-size unpacked
   // array, computed in 64 bits (saturating on overflow)

   if (decl == NULL || !vlog_is_fixed_unpacked(decl) || !vlog_has_type(decl))
      return false;

   const uint64_t ebits = vlog_size64(vlog_type(decl));
   if (ebits == 0)
      return false;

   uint64_t nelems = 1;
   const int nranges = vlog_ranges(decl);
   for (int i = 0; i < nranges; i++) {
      vlog_node_t r = vlog_range(decl, i);
      if (vlog_subkind(r) != V_DIM_UNPACKED)
         return false;

      const uint64_t dlen = vlog_size64(r);
      if (dlen == 0)
         return false;

      nelems = sat_mul_u64(nelems, dlen);
   }

   if (count != NULL)
      *count = nelems;
   if (elem_bits != NULL)
      *elem_bits = ebits;
   return true;
}

bool vlog_unpacked_size(vlog_node_t decl, uint64_t *length, uint64_t *bits)
{
   // The number of elements of the first dimension and of bits in all of
   // a Verilog unpacked array of a fixed size

   const int nranges = vlog_ranges(decl);
   if (nranges == 0 || !vlog_has_type(decl))
      return false;

   uint64_t count = vlog_size64(vlog_type(decl));
   if (count == 0 || count > UINT32_MAX)
      return false;

   for (int i = 0; i < nranges; i++) {
      vlog_node_t r = vlog_range(decl, i);
      if (vlog_subkind(r) != V_DIM_UNPACKED)
         return false;

      const uint64_t dlen = vlog_size64(r);
      if (dlen == 0)
         return false;

      if (i == 0)
         *length = dlen;
      count = sat_mul_u64(count, dlen);
      if (count > UINT32_MAX)
         return false;
   }

   *bits = count;
   return true;
}

static bool vlog_const_zero(vlog_node_t v, int depth)
{
   // A literal, or a parameter with a literal value, that is zero

   if (depth > 8)
      return false;

   switch (vlog_kind(v)) {
   case V_NUMBER:
      return number_is_defined(vlog_number(v))
         && number_integer(vlog_number(v)) == 0;
   case V_REAL:
      return vlog_dval(v) == 0.0;
   case V_MIN_TYP_MAX:
      return vlog_const_zero(vlog_left(v), depth + 1)
         && vlog_const_zero(vlog_value(v), depth + 1)
         && vlog_const_zero(vlog_right(v), depth + 1);
   case V_REF:
      if (!vlog_has_ref(v))
         return false;
      else {
         vlog_node_t d = vlog_ref(v);
         return (vlog_kind(d) == V_LOCALPARAM || vlog_kind(d) == V_PARAM_DECL)
            && !(vlog_flags(d) & VLOG_F_RUNTIME_PARAM)
            && vlog_has_value(d) && vlog_const_zero(vlog_value(d), depth + 1);
      }
   default:
      return false;
   }
}

bool vlog_path_inert(vlog_node_t v)
{
   // A module path whose delays are all constant zero changes nothing:
   // the output follows the logic of the module (30.6)

   assert(vlog_kind(v) == V_PATH);

   const int ndelays = vlog_stmts(v);
   for (int i = 0; i < ndelays; i++) {
      if (!vlog_const_zero(vlog_stmt(v, i), 0))
         return false;
   }

   return ndelays > 0;
}

static bool vlog_const_positive(vlog_node_t v, int depth)
{
   if (depth > 8)
      return false;

   switch (vlog_kind(v)) {
   case V_NUMBER:
      return number_is_defined(vlog_number(v))
         && number_integer(vlog_number(v)) > 0;
   case V_REAL:
      return vlog_dval(v) > 0.0;
   case V_MIN_TYP_MAX:
      switch (opt_get_int(OPT_DELAY_SELECT)) {
      case 1:  return vlog_const_positive(vlog_left(v), depth + 1);
      case 2:  return vlog_const_positive(vlog_right(v), depth + 1);
      default: return vlog_const_positive(vlog_value(v), depth + 1);
      }
   case V_REF:
      if (!vlog_has_ref(v))
         return false;
      else {
         vlog_node_t d = vlog_ref(v);
         return (vlog_kind(d) == V_LOCALPARAM || vlog_kind(d) == V_PARAM_DECL)
            && !(vlog_flags(d) & VLOG_F_RUNTIME_PARAM)
            && vlog_has_value(d)
            && vlog_const_positive(vlog_value(d), depth + 1);
      }
   default:
      return false;
   }
}

bool vlog_path_all_positive(vlog_node_t v)
{
   assert(vlog_kind(v) == V_PATH);

   const int ndelays = vlog_stmts(v);
   if (ndelays == 0)
      return false;

   for (int i = 0; i < ndelays; i++) {
      if (!vlog_const_positive(vlog_stmt(v, i), 0))
         return false;
   }

   return true;
}

bool vlog_tcheck_inert(vlog_node_t v)
{
   // A timing check with a limit of zero never reports: the interval the
   // violation lies in is empty (1800-2017 31.3)

   assert(vlog_kind(v) == V_TCHECK);

   switch (vlog_subkind(v)) {
   case V_TCHECK_SETUP:
   case V_TCHECK_HOLD:
   case V_TCHECK_RECOVERY:
   case V_TCHECK_REMOVAL:
      return vlog_params(v) >= 3 && vlog_const_zero(vlog_param(v, 2), 0);
   case V_TCHECK_SETUPHOLD:
   case V_TCHECK_RECREM:
      return vlog_params(v) >= 4 && vlog_const_zero(vlog_param(v, 2), 0)
         && vlog_const_zero(vlog_param(v, 3), 0);
   case V_TCHECK_WIDTH:
   case V_TCHECK_PERIOD:
      // Every width is at least a zero limit
      return vlog_params(v) >= 2 && vlog_const_zero(vlog_param(v, 1), 0);
   default:
      return false;
   }
}

bool vlog_dly_solve(const vlog_dly_check_t *checks, unsigned nchecks,
                    const bool *delayable, unsigned nsigs, double *delay)
{
   // Relaxation: a signal must be delayed to at least the delay of the
   // other signal less the limit

   for (unsigned i = 0; i < nsigs; i++)
      delay[i] = 0.0;

   for (unsigned iter = 0; iter <= nsigs + 1; iter++) {
      bool changed = false;

      for (unsigned i = 0; i < nchecks; i++) {
         const vlog_dly_check_t *c = &(checks[i]);
         if (!c->known || c->ref < 0 || c->data < 0)
            continue;

         // delay[ref] >= delay[data] - setup
         // delay[data] >= delay[ref] - hold
         const int to[2] = { c->ref, c->data };
         const int from[2] = { c->data, c->ref };
         const double limit[2] = { c->setup, c->hold };
         for (int k = 0; k < 2; k++) {
            const double want = delay[from[k]] - limit[k];
            if (want > delay[to[k]] + 1e-12) {
               if (!delayable[to[k]])
                  goto fail;
               delay[to[k]] = want;
               changed = true;
            }
         }
      }

      if (!changed)
         return true;
   }

 fail:
   for (unsigned i = 0; i < nsigs; i++)
      delay[i] = 0.0;
   return false;
}

static bool vlog_sva_expr_eq(vlog_node_t a, vlog_node_t b)
{
   if (a == b)
      return true;
   if (a == NULL || b == NULL || vlog_kind(a) != vlog_kind(b))
      return false;

   switch (vlog_kind(a)) {
   case V_REF:
   case V_MOD_REF:
      if (vlog_has_ref(a) && vlog_has_ref(b))
         return vlog_ref(a) == vlog_ref(b);
      return vlog_has_ident(a) && vlog_has_ident(b)
         && vlog_ident(a) == vlog_ident(b);
   case V_HIER_REF:
      if (vlog_has_ref(a) && vlog_has_ref(b))
         return vlog_ref(a) == vlog_ref(b);
      return vlog_ident(a) == vlog_ident(b)
         && vlog_sva_expr_eq(vlog_has_value(a) ? vlog_value(a) : NULL,
                             vlog_has_value(b) ? vlog_value(b) : NULL);
   case V_NUMBER:
      return number_equal(vlog_number(a), vlog_number(b));
   case V_BIT_SELECT:
      if (!vlog_sva_expr_eq(vlog_value(a), vlog_value(b))
          || vlog_params(a) != vlog_params(b))
         return false;
      for (int i = 0; i < vlog_params(a); i++) {
         if (!vlog_sva_expr_eq(vlog_param(a, i), vlog_param(b, i)))
            return false;
      }
      return true;
   case V_UNARY:
      return vlog_subkind(a) == vlog_subkind(b)
         && vlog_sva_expr_eq(vlog_value(a), vlog_value(b));
   case V_BINARY:
      return vlog_subkind(a) == vlog_subkind(b)
         && vlog_sva_expr_eq(vlog_left(a), vlog_left(b))
         && vlog_sva_expr_eq(vlog_right(a), vlog_right(b));
   default:
      return false;
   }
}

bool vlog_sva_clock_eq(vlog_node_t a, vlog_node_t b)
{
   if (a == b)
      return true;
   if (a == NULL || b == NULL
       || vlog_kind(a) != V_EVENT_CONTROL
       || vlog_kind(b) != V_EVENT_CONTROL)
      return false;

   const int np = vlog_params(a);
   if (np != vlog_params(b))
      return false;

   for (int i = 0; i < np; i++) {
      vlog_node_t ea = vlog_param(a, i), eb = vlog_param(b, i);
      if (vlog_kind(ea) != V_EVENT || vlog_kind(eb) != V_EVENT)
         return false;
      if (vlog_subkind(ea) != vlog_subkind(eb))
         return false;
      if (vlog_has_left(ea) != vlog_has_left(eb))
         return false;
      if (vlog_has_left(ea) && !vlog_sva_expr_eq(vlog_left(ea), vlog_left(eb)))
         return false;
      if (!vlog_sva_expr_eq(vlog_value(ea), vlog_value(eb)))
         return false;
   }

   return true;
}

int vlog_sva_find_clock(vlog_node_t ev, vlog_node_t *clks, int nclks)
{
   for (int i = 0; i < nclks; i++) {
      if (vlog_sva_clock_eq(ev, clks[i]))
         return i;
   }
   return -1;
}

typedef struct {
   vlog_node_t *clks;
   int          nclks;
   int          max_clks;
} sva_clk_collect_t;

static void vlog_sva_collect_cb(vlog_node_t v, void *ctx)
{
   sva_clk_collect_t *c = ctx;
   if (vlog_kind(v) != V_SVA_OP || vlog_subkind(v) != V_SVA_CLOCKED)
      return;
   if (!vlog_has_value(v))
      return;
   vlog_node_t ev = vlog_value(v);
   if (vlog_sva_find_clock(ev, c->clks, c->nclks) < 0 && c->nclks < c->max_clks)
      c->clks[c->nclks++] = ev;
}

int vlog_sva_collect_clocks(vlog_node_t spec, vlog_node_t *clks, int max_clks)
{
   sva_clk_collect_t c = { .clks = clks, .nclks = 0, .max_clks = max_clks };
   if (vlog_has_target(spec) && max_clks > 0)
      c.clks[c.nclks++] = vlog_target(spec);
   vlog_visit(vlog_value(spec), vlog_sva_collect_cb, &c);
   return c.nclks;
}

static bool util_eval_const_num(vlog_node_t v, number_t *out, int depth)
{
   if (v == NULL || depth > 16)
      return false;

   switch (vlog_kind(v)) {
   case V_NUMBER:
      if (vlog_flags(v) & VLOG_F_FILL)
         return false;
      *out = vlog_number(v);
      return true;
   case V_STRING:
      *out = vlog_number(v);
      return true;
   case V_REF:
      if (!vlog_has_ref(v))
         return false;
      {
         vlog_node_t d = vlog_ref(v);
         if ((vlog_kind(d) == V_PARAM_DECL || vlog_kind(d) == V_LOCALPARAM)
             && !(vlog_flags(d) & VLOG_F_RUNTIME_PARAM)
             && vlog_ranges(d) == 0
             && !vlog_is_real(d)
             && vlog_has_value(d)) {
            if (!util_eval_const_num(vlog_value(d), out, depth + 1))
               return false;
            vlog_node_t vt = vlog_has_type(d) ? vlog_type(d) : NULL;
            vlog_node_t dt = vlog_get_type(d);
            if (dt != NULL && !type_is_four_state(dt)
                && !number_is_defined(*out))
               return false;
            if (vt != NULL
                && (!is_implicit_data_type(vt) || vlog_ranges(vt) > 0)) {
               const bool is_str = dt != NULL && vlog_kind(dt) == V_DATA_TYPE
                  && vlog_subkind(dt) == DT_STRING;
               if (!is_str) {
                  const unsigned dw = vlog_width(d);
                  const unsigned nw = number_width(*out);
                  const bool ns = number_signed(*out);
                  if (nw > dw || ns != vlog_is_signed(d) || (ns && nw != dw))
                     return false;
               }
            }
            else if (vt != NULL) {
               const vlog_flags_t sign =
                  vlog_flags(vt) & (VLOG_F_SIGNED | VLOG_F_UNSIGNED);
               if (sign != 0
                   && number_signed(*out) != !!(sign & VLOG_F_SIGNED))
                  return false;
            }
            return true;
         }
      }
      return false;
   default:
      return false;
   }
}

static bool util_num_truth(number_t n, bool *is_true)
{
   if (!number_is_defined(n))
      return false;
   const unsigned nw = (number_width(n) + 63u) / 64u;
   for (unsigned i = 0; i < nw; i++) {
      uint64_t a = 0, b = 0;
      number_word(n, i, &a, &b);
      if (a != 0) {
         *is_true = true;
         return true;
      }
   }
   *is_true = false;
   return true;
}

static bool util_num_eq_bits(number_t a, number_t b, bool case_eq, bool *eq)
{
   if (!case_eq && (!number_is_defined(a) || !number_is_defined(b)))
      return false;
   const unsigned wa = number_width(a);
   const unsigned wb = number_width(b);
   if (case_eq && (number_signed(a) || number_signed(b)) && wa != wb)
      return false;

   const unsigned w = MAX(wa, wb);
   const bool sext = number_signed(a) && number_signed(b);
   const unsigned nw = (w + 63u) / 64u;
   const unsigned nwa = (wa + 63u) / 64u;
   const unsigned nwb = (wb + 63u) / 64u;

   uint64_t a_ext_a = 0, a_ext_b = 0;
   if (sext && wa > 0) {
      const vlog_logic_t msb = number_bit(a, wa - 1u);
      a_ext_a = (msb == LOGIC_1 || msb == LOGIC_X) ? ~UINT64_C(0) : 0;
      a_ext_b = (msb == LOGIC_X || msb == LOGIC_Z) ? ~UINT64_C(0) : 0;
   }
   uint64_t b_ext_a = 0, b_ext_b = 0;
   if (sext && wb > 0) {
      const vlog_logic_t msb = number_bit(b, wb - 1u);
      b_ext_a = (msb == LOGIC_1 || msb == LOGIC_X) ? ~UINT64_C(0) : 0;
      b_ext_b = (msb == LOGIC_X || msb == LOGIC_Z) ? ~UINT64_C(0) : 0;
   }

   for (unsigned i = 0; i < nw; i++) {
      uint64_t aa = a_ext_a, ab = a_ext_b;
      if (i < nwa) {
         number_word(a, i, &aa, &ab);
         if ((i + 1u) * 64u > wa) {
            const unsigned rem = wa & 63u;
            if (rem > 0) {
               const uint64_t mask = (UINT64_C(1) << rem) - 1u;
               aa = (aa & mask) | (a_ext_a & ~mask);
               ab = (ab & mask) | (a_ext_b & ~mask);
            }
         }
      }
      uint64_t ba = b_ext_a, bb = b_ext_b;
      if (i < nwb) {
         number_word(b, i, &ba, &bb);
         if ((i + 1u) * 64u > wb) {
            const unsigned rem = wb & 63u;
            if (rem > 0) {
               const uint64_t mask = (UINT64_C(1) << rem) - 1u;
               ba = (ba & mask) | (b_ext_a & ~mask);
               bb = (bb & mask) | (b_ext_b & ~mask);
            }
         }
      }
      if (aa != ba || ab != bb) {
         *eq = false;
         return true;
      }
   }
   *eq = true;
   return true;
}

static bool util_eval_const_truth(vlog_node_t expr, bool *is_true, int depth)
{
   if (expr == NULL || depth > 16)
      return false;

   number_t n;
   if (util_eval_const_num(expr, &n, depth))
      return util_num_truth(n, is_true);

   switch (vlog_kind(expr)) {
   case V_UNARY:
      if (vlog_subkind(expr) == V_UNARY_NOT) {
         bool t = false;
         if (util_eval_const_truth(vlog_value(expr), &t, depth + 1)) {
            *is_true = !t;
            return true;
         }
      }
      return false;
   case V_BINARY:
      {
         const vlog_binary_t op = vlog_subkind(expr);
         if (op == V_BINARY_LOG_EQ || op == V_BINARY_LOG_NEQ
             || op == V_BINARY_CASE_EQ || op == V_BINARY_CASE_NEQ) {
            number_t la, ra;
            bool eq = false;
            const bool is_case =
               (op == V_BINARY_CASE_EQ || op == V_BINARY_CASE_NEQ);
            if (util_eval_const_num(vlog_left(expr), &la, depth + 1)
                && util_eval_const_num(vlog_right(expr), &ra, depth + 1)
                && util_num_eq_bits(la, ra, is_case, &eq)) {
               *is_true = (op == V_BINARY_LOG_NEQ || op == V_BINARY_CASE_NEQ)
                  ? !eq : eq;
               return true;
            }
            return false;
         }
         if (op == V_BINARY_LOG_AND) {
            bool lt = false, rt = false;
            const bool lk = util_eval_const_truth(vlog_left(expr), &lt,
                                                  depth + 1);
            if (!lk)
               return false;
            if (!lt) {
               *is_true = false;
               return true;
            }
            if (!util_eval_const_truth(vlog_right(expr), &rt, depth + 1))
               return false;
            *is_true = rt;
            return true;
         }
         if (op == V_BINARY_LOG_OR) {
            bool lt = false, rt = false;
            const bool lk = util_eval_const_truth(vlog_left(expr), &lt,
                                                  depth + 1);
            if (!lk)
               return false;
            if (lt) {
               *is_true = true;
               return true;
            }
            if (!util_eval_const_truth(vlog_right(expr), &rt, depth + 1))
               return false;
            *is_true = rt;
            return true;
         }
      }
      return false;
   default:
      return false;
   }
}

bool vlog_eval_const_num(vlog_node_t expr, number_t *out)
{
   return util_eval_const_num(expr, out, 0);
}

bool vlog_eval_const_truth(vlog_node_t expr, bool *is_true)
{
   return util_eval_const_truth(expr, is_true, 0);
}

static bool is_single_bit_z(vlog_node_t v)
{
   number_t n;
   if (!util_eval_const_num(v, &n, 0))
      return false;
   return number_width(n) == 1 && number_bit(n, 0) == LOGIC_Z;
}

static bool is_single_bit_01(vlog_node_t v, unsigned *bit_out,
                             bool require_1bit)
{
   number_t n;
   if (!util_eval_const_num(v, &n, 0) || !number_is_defined(n))
      return false;
   if (require_1bit && number_width(n) != 1)
      return false;
   const unsigned nw = (number_width(n) + 63u) / 64u;
   uint64_t a0 = 0, b0 = 0;
   if (nw > 0)
      number_word(n, 0, &a0, &b0);
   if (a0 > 1u)
      return false;
   for (unsigned i = 1; i < nw; i++) {
      uint64_t ai = 0, bi = 0;
      number_word(n, i, &ai, &bi);
      if (ai != 0)
         return false;
   }
   *bit_out = (unsigned)(a0 & 1u);
   return true;
}

static bool is_ref_to(vlog_node_t v, vlog_node_t decl)
{
   return v != NULL && vlog_kind(v) == V_REF && vlog_has_ref(v)
      && vlog_ref(v) == decl;
}

static bool is_func_ret_ref(vlog_node_t v, vlog_node_t fn)
{
   if (v == NULL || vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return false;
   vlog_node_t d = vlog_ref(v);
   if (d == fn)
      return true;
   return vlog_kind(d) == V_VAR_DECL && vlog_ident(d) == vlog_ident(fn);
}

// Match pure 1-input 1-bit pull-down / pull-up function body:
//   fn = (x === 1'bz) ? 1'b0 : x;   (or 1'b1 for pull-up, or !== swapped)
static unsigned match_pull_func(vlog_node_t fn)
{
   if (fn == NULL || vlog_kind(fn) != V_FUNC_DECL)
      return VLOG_LINK_XF_NONE;
   if (vlog_ports(fn) != 1 || vlog_width(fn) != 1)
      return VLOG_LINK_XF_NONE;

   vlog_node_t port = vlog_port(fn, 0);
   if ((vlog_kind(port) != V_TF_PORT_DECL && vlog_kind(port) != V_PORT_DECL)
       || vlog_subkind(port) != V_PORT_INPUT
       || vlog_width(port) != 1)
      return VLOG_LINK_XF_NONE;

   if (!vlog_has_type(fn) || !vlog_has_type(port)
       || !type_is_four_state(vlog_get_type(fn))
       || !type_is_four_state(vlog_get_type(port)))
      return VLOG_LINK_XF_NONE;

   const int ndecls = vlog_decls(fn);
   for (int i = 0; i < ndecls; i++) {
      if (vlog_has_value(vlog_decl(fn, i)))
         return VLOG_LINK_XF_NONE;
   }

   if (vlog_stmts(fn) != 1)
      return VLOG_LINK_XF_NONE;
   vlog_node_t st = vlog_stmt(fn, 0);
   while (vlog_kind(st) == V_SEQ_BLOCK) {
      if (vlog_decls(st) > 0 || vlog_stmts(st) != 1)
         return VLOG_LINK_XF_NONE;
      st = vlog_stmt(st, 0);
   }

   vlog_node_t rhs = NULL;
   if (vlog_kind(st) == V_BASSIGN && !vlog_has_delay(st)
       && is_func_ret_ref(vlog_target(st), fn))
      rhs = vlog_value(st);
   else if (vlog_kind(st) == V_RETURN && vlog_has_value(st))
      rhs = vlog_value(st);
   else
      return VLOG_LINK_XF_NONE;

   if (rhs == NULL || vlog_kind(rhs) != V_COND_EXPR)
      return VLOG_LINK_XF_NONE;

   vlog_node_t cond = vlog_value(rhs);
   if (vlog_kind(cond) != V_BINARY)
      return VLOG_LINK_XF_NONE;

   const vlog_binary_t op = vlog_subkind(cond);
   if (op != V_BINARY_CASE_EQ && op != V_BINARY_CASE_NEQ)
      return VLOG_LINK_XF_NONE;

   const bool match_lr = is_ref_to(vlog_left(cond), port)
      && is_single_bit_z(vlog_right(cond));
   const bool match_rl = is_single_bit_z(vlog_left(cond))
      && is_ref_to(vlog_right(cond), port);
   if (!match_lr && !match_rl)
      return VLOG_LINK_XF_NONE;

   vlog_node_t t_arm = vlog_left(rhs);
   vlog_node_t f_arm = vlog_right(rhs);
   vlog_node_t z_arm = (op == V_BINARY_CASE_EQ) ? t_arm : f_arm;
   vlog_node_t d_arm = (op == V_BINARY_CASE_EQ) ? f_arm : t_arm;

   if (!is_ref_to(d_arm, port))
      return VLOG_LINK_XF_NONE;

   unsigned zbit = 0;
   if (!is_single_bit_01(z_arm, &zbit, false))
      return VLOG_LINK_XF_NONE;

   return zbit ? VLOG_LINK_XF_PU : VLOG_LINK_XF_PD;
}

vlog_node_t vlog_unwrap_port_link_xform_ex(vlog_node_t expr,
                                           unsigned *xform_out,
                                           bool allow_wide_xor_const)
{
   unsigned xf = VLOG_LINK_XF_NONE;
   vlog_node_t cur = expr;

   while (cur != NULL) {
      if (vlog_kind(cur) == V_BINARY && vlog_subkind(cur) == V_BINARY_XOR) {
         if (xf != VLOG_LINK_XF_NONE)
            return NULL;
         if (!allow_wide_xor_const && vlog_width(cur) != 1)
            return NULL;
         unsigned cbit = 0;
         if (is_single_bit_01(vlog_right(cur), &cbit, !allow_wide_xor_const))
            cur = vlog_left(cur);
         else if (is_single_bit_01(vlog_left(cur), &cbit,
                                   !allow_wide_xor_const))
            cur = vlog_right(cur);
         else
            return NULL;
         if (vlog_width(cur) != 1)
            return NULL;
         xf |= cbit ? VLOG_LINK_XF_XOR1 : VLOG_LINK_XF_XOR0;
         continue;
      }
      if (vlog_kind(cur) == V_USER_FCALL && vlog_params(cur) == 1
          && vlog_has_ref(cur)) {
         if (xf & (VLOG_LINK_XF_PD | VLOG_LINK_XF_PU))
            return NULL;
         if (vlog_width(cur) != 1)
            return NULL;
         const unsigned pxf = match_pull_func(vlog_ref(cur));
         if (pxf == VLOG_LINK_XF_NONE)
            return NULL;
         xf |= pxf;
         cur = vlog_param(cur, 0);
         if (cur == NULL || vlog_width(cur) != 1)
            return NULL;
         continue;
      }
      break;
   }

   if (xf == VLOG_LINK_XF_NONE || cur == NULL || vlog_width(cur) != 1)
      return NULL;

   if (xform_out != NULL)
      *xform_out = xf;
   return cur;
}

vlog_node_t vlog_unwrap_port_link_xform(vlog_node_t expr, unsigned *xform_out)
{
   return vlog_unwrap_port_link_xform_ex(expr, xform_out, false);
}

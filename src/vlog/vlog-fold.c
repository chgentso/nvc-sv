//
//  Copyright (C) 2026 Nick Gasson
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
#include "jit/jit.h"
#include "mir/mir-node.h"
#include "mir/mir-unit.h"
#include "printf.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-number.h"
#include "vlog/vlog-phase.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdlib.h>

typedef struct {
   vlog_node_t func;
   unsigned    later;
   unsigned    call_later;
} fold_saved_t;

typedef struct {
   mir_context_t  *mir;
   jit_t          *jit;
   vlog_node_t     mod;
   vlog_node_t     func;
   vlog_node_t     nonconst;
   hset_t         *funcdeps;
   unsigned        later;
   unsigned        call_later;
   bool            retry;
   bool            defer_typeparams;
   unsigned        gen_depth;
   unsigned        in_proc;
   unsigned        stmt_folds;
   unsigned        always_start_folds;
   A(fold_saved_t) stack;
   A(vlog_node_t)  pending_funcs;
} fold_ctx_t;

typedef enum {
   FOLD_CONST,
   FOLD_POSSIBLE,
   FOLD_LATER,
   FOLD_NON_CONST,
} fold_state_t;

static bool is_array_query(vlog_node_t v)
{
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

static bool is_const_sysfunc_name(ident_t id)
{
   // Conversion, bit-vector, and unbounded query constant system functions
   // (IEEE 1800-2023 11.2.1, 20.5, 20.6.3, 20.9)
   static const char *const names[] = {
      "$isunbounded", "$itor", "$bitstoreal", "$realtobits",
      "$bitstoshortreal", "$shortrealtobits",
      "$countbits", "$countones", "$onehot", "$onehot0", "$isunknown",
   };

   for (int i = 0; i < ARRAY_LEN(names); i++) {
      if (id == ident_new(names[i]))
         return true;
   }

   return false;
}

static fold_state_t get_fold_state(vlog_node_t v, fold_ctx_t *ctx);

static fold_state_t get_ranges_state(vlog_node_t v, fold_ctx_t *ctx)
{
   fold_state_t state = FOLD_CONST;
   const int nranges = vlog_ranges(v);
   for (int i = 0; i < nranges; i++) {
      vlog_node_t r = vlog_range(v, i);
      if (vlog_subkind(r) == V_DIM_UNSIZED || !vlog_has_left(r))
         continue;

      state = MAX(state, get_fold_state(vlog_left(r), ctx));
      if (vlog_has_right(r))
         state = MAX(state, get_fold_state(vlog_right(r), ctx));
   }

   return state;
}

static fold_state_t get_type_state(vlog_node_t t, fold_ctx_t *ctx)
{
   // A dimension of a type which depends on a parameter that is not known
   // until the design is elaborated makes the size of the type unknown

   fold_state_t state = FOLD_CONST;
   switch (vlog_kind(t)) {
   case V_DATA_TYPE:
      if (vlog_subkind(t) == DT_IMPLICIT
          && (vlog_params(t) == 1 || (vlog_has_ident(t) && vlog_has_type(t)))) {
         ctx->later++;
         return FOLD_LATER;
      }
      state = get_ranges_state(t, ctx);
      if (vlog_has_type(t))
         state = MAX(state, get_type_state(vlog_type(t), ctx));
      break;
   case V_TYPE_DECL:
      if (ctx->defer_typeparams && (vlog_flags(t) & VLOG_F_TYPEPARAM)) {
         ctx->later++;
         return FOLD_LATER;
      }
      // Fall-through
   case V_ENUM_DECL:
      if (vlog_has_type(t))
         state = get_type_state(vlog_type(t), ctx);
      break;
   case V_STRUCT_DECL:
   case V_UNION_DECL:
      {
         const int ndecls = vlog_decls(t);
         for (int i = 0; i < ndecls; i++) {
            vlog_node_t m = vlog_decl(t, i);
            state = MAX(state, get_ranges_state(m, ctx));
            if (vlog_has_type(m))
               state = MAX(state, get_type_state(vlog_type(m), ctx));
         }
      }
      break;
   default:
      break;
   }

   return state;
}

static fold_state_t get_shape_state(vlog_node_t arg, fold_ctx_t *ctx)
{
   switch (vlog_kind(arg)) {
   case V_REF:
   case V_HIER_REF:
      if (!vlog_has_ref(arg)) {
         ctx->later++;
         return FOLD_LATER;
      }
      {
         vlog_node_t d = vlog_ref(arg);
         fold_state_t state = FOLD_POSSIBLE;
         switch (vlog_kind(d)) {
         case V_TYPE_DECL:
         case V_STRUCT_DECL:
         case V_UNION_DECL:
            state = MAX(state, get_type_state(d, ctx));
            break;
         case V_PARAM_DECL:
         case V_LOCALPARAM:
            if (vlog_has_type(d) && vlog_ranges(d) == 0
                && is_implicit_data_type(vlog_type(d))
                && vlog_ranges(vlog_type(d)) == 0
                && !(vlog_kind(d) == V_LOCALPARAM && vlog_has_value(d)
                     && vlog_kind(vlog_value(d)) == V_DOLLAR)) {
               ctx->later++;
               return FOLD_LATER;
            }
            // Fall-through
         case V_VAR_DECL:
         case V_NET_DECL:
         case V_PORT_DECL:
            if (vlog_has_type(d))
               state = MAX(state, get_type_state(vlog_type(d), ctx));
            state = MAX(state, get_ranges_state(d, ctx));
            break;
         default:
            break;
         }
         return state;
      }
   case V_MEMBER_REF:
      {
         if (!vlog_has_ref(arg)) {
            ctx->later++;
            return FOLD_LATER;
         }
         vlog_node_t type = vlog_get_type(arg);
         fold_state_t state = FOLD_POSSIBLE;
         if (type != NULL)
            state = MAX(state, get_type_state(type, ctx));
         state = MAX(state, get_ranges_state(vlog_ref(arg), ctx));
         return state;
      }
   case V_BIT_SELECT:
   case V_PART_SELECT:
      return get_shape_state(vlog_value(arg), ctx);
   case V_CONCAT:
      {
         fold_state_t state = FOLD_POSSIBLE;
         const int nparams = vlog_params(arg);
         for (int i = 0; i < nparams; i++)
            state = MAX(state, get_shape_state(vlog_param(arg, i), ctx));
         return state;
      }
   case V_CAST:
      if (vlog_subkind(arg) == V_CAST_TYPEREF || vlog_subkind(arg) == V_CAST_TYPE)
         return MAX(FOLD_POSSIBLE, get_type_state(vlog_type(arg), ctx));
      else
         return MAX(FOLD_POSSIBLE, get_fold_state(vlog_left(arg), ctx));
   case V_SYS_FCALL:
      if (vlog_sampled_value_call(arg))
         return get_shape_state(vlog_param(arg, 0), ctx);
      return FOLD_POSSIBLE;
   default:
      return FOLD_POSSIBLE;
   }
}

static fold_state_t get_fold_state(vlog_node_t v, fold_ctx_t *ctx)
{
   switch (vlog_kind(v)) {
   case V_REAL:
   case V_STRING:
   case V_NUMBER:
   case V_DOLLAR:
      return FOLD_CONST;
   case V_REF:
      {
         if (!vlog_has_ref(v))
            return FOLD_NON_CONST;

         vlog_node_t d = vlog_ref(v);
         switch (vlog_kind(d)) {
         case V_LOCALPARAM:
            if (vlog_flags(d) & VLOG_F_RUNTIME_PARAM) {
               ctx->later++;
               return FOLD_LATER;
            }
            return get_fold_state(vlog_value(d), ctx);
         case V_PARAM_DECL:
         case V_GENVAR_DECL:
            ctx->later++;
            return FOLD_LATER;
         case V_ENUM_NAME:
            return vlog_has_value(d) ? get_fold_state(vlog_value(d), ctx)
                                     : FOLD_CONST;
         default:
            ctx->nonconst = d;
            return FOLD_NON_CONST;
         }
      }
   case V_BIT_SELECT:
      {
         fold_state_t state = get_fold_state(vlog_value(v), ctx);

         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            state = MAX(state, get_fold_state(vlog_param(v, i), ctx));

         return state == FOLD_CONST ? FOLD_POSSIBLE : state;
      }
   case V_HIER_REF:
      // A parameter of another instance is known after elaboration
      if (vlog_has_ref(v)) {
         ctx->nonconst = vlog_ref(v);
         return FOLD_NON_CONST;
      }

      ctx->later++;
      return FOLD_LATER;
   case V_MEMBER_REF:
      {
         fold_state_t state = get_fold_state(vlog_value(v), ctx);
         return state == FOLD_CONST ? FOLD_POSSIBLE : state;
      }
   case V_PART_SELECT:
      {
         fold_state_t value = get_fold_state(vlog_value(v), ctx);
         fold_state_t left = get_fold_state(vlog_left(v), ctx);
         fold_state_t right = get_fold_state(vlog_right(v), ctx);
         fold_state_t state = MAX(value, MAX(left, right));
         return state == FOLD_CONST ? FOLD_POSSIBLE : state;
      }
   case V_BINARY:
      {
         fold_state_t left = get_fold_state(vlog_left(v), ctx);
         fold_state_t right = get_fold_state(vlog_right(v), ctx);
         fold_state_t state = MAX(left, right);
         return state == FOLD_CONST ? FOLD_POSSIBLE : state;
      }
   case V_MIN_TYP_MAX:
      // The component is chosen by --delay which is known when the design
      // is elaborated
      ctx->later++;
      return FOLD_LATER;
   case V_UNARY:
      {
         fold_state_t state = get_fold_state(vlog_value(v), ctx);
         return state == FOLD_CONST ? FOLD_POSSIBLE : state;
      }
   case V_CAST:
      {
         fold_state_t state = get_fold_state(vlog_value(v), ctx);
         if (vlog_subkind(v) == V_CAST_TYPEREF
             || vlog_subkind(v) == V_CAST_TYPE)
            state = MAX(state, get_type_state(vlog_type(v), ctx));
         else
            state = MAX(state, get_fold_state(vlog_left(v), ctx));
         return state == FOLD_CONST ? FOLD_POSSIBLE : state;
      }
   case V_USER_FCALL:
      {
         vlog_node_t d = vlog_ref(v);
         const vlog_flags_t flags = vlog_flags(d);
         if (!(flags & VLOG_F_CONST)) {
            ctx->nonconst = d;
            return FOLD_NON_CONST;
         }
         else if (!(flags & VLOG_F_FOLDED)) {
            hset_insert(ctx->funcdeps, d);
            ctx->later++;
            return FOLD_LATER;
         }

         fold_state_t state = FOLD_CONST;
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            state = MAX(state, get_fold_state(vlog_param(v, i), ctx));

         return state == FOLD_CONST ? FOLD_POSSIBLE : state;
      }
   case V_SYS_FCALL:
      {
         if (is_array_query(v)) {
            // The dimensions of a variable do not depend on its value
            vlog_node_t arg = vlog_param(v, 0);
            if (vlog_has_static_shape(arg))
               return get_shape_state(arg, ctx);

            ctx->nonconst = v;
            return FOLD_NON_CONST;
         }

         // See 1800-2023 section 11.2.1 for list of constant system functions
         // and 20.6.3 for $isunbounded
         switch (vlog_subkind(v)) {
         case V_SYSTF_NONE:
            if (vlog_is_sformatf(vlog_ident(v))) {
               // Formatting constant arguments is a constant expression
               // but the result, for example the hierarchical name of
               // a %m, is only known when the instance is lowered
               fold_state_t state = FOLD_CONST;
               const int nparams = vlog_params(v);
               for (int i = 0; i < nparams; i++)
                  state = MAX(state, get_fold_state(vlog_param(v, i), ctx));
               return state == FOLD_CONST ? FOLD_LATER : state;
            }
            else if (vlog_ident(v) == ident_new("$__pfmt")
                     && vlog_params(v) >= 6
                     && (vlog_kind(vlog_param(v, 0)) == V_METHOD_CALL
                         || vlog_kind(vlog_param(v, 0)) == V_SYS_FCALL)) {
               // The elements of a constant queue, dynamic array or
               // associative array are only known once its value is
               // evaluated so the formatting is deferred with it, as are
               // those of an array whose size is set by a parameter
               vlog_node_t len = vlog_param(v, 0);
               vlog_node_t array = vlog_params(v) > 6
                  ? vlog_param(v, 6)
                  : vlog_kind(len) == V_SYS_FCALL ? vlog_param(len, 0)
                  : vlog_value(len);
               fold_state_t state = get_fold_state(array, ctx);
               return state == FOLD_CONST || state == FOLD_POSSIBLE
                  ? FOLD_LATER : state;
            }
            else if (vlog_ident(v) == ident_new("$typename")
                     && vlog_params(v) == 1) {
               // Type name is resolved during lowering once type parameters
               // and enclosing scopes are known
               ctx->later++;
               return FOLD_LATER;
            }
            else if (!is_const_sysfunc_name(vlog_ident(v))) {
               ctx->nonconst = v;
               return FOLD_NON_CONST;
            }
            break;
         case V_SYSTF_CLOG2:
         case V_SYSTF_SIGNED:
         case V_SYSTF_UNSIGNED:
         case V_SYSTF_RTOI:
         case V_SYSTF_SQRT:
         case V_SYSTF_CEIL:
         case V_SYSTF_FLOOR:
         case V_SYSTF_MATH:
            break;
         default:
            ctx->nonconst = v;
            return FOLD_NON_CONST;
         }

         fold_state_t state = FOLD_CONST;
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            state = MAX(state, get_fold_state(vlog_param(v, i), ctx));

         return state == FOLD_CONST ? FOLD_POSSIBLE : state;
      }
   case V_METHOD_CALL:
      switch (vlog_subkind(v)) {
      case V_METHOD_STR_LEN:
      case V_METHOD_STR_TOUPPER:
      case V_METHOD_STR_TOLOWER:
      case V_METHOD_STR_GETC:
      case V_METHOD_STR_COMPARE:
      case V_METHOD_STR_ICOMPARE:
      case V_METHOD_STR_SUBSTR:
      case V_METHOD_STR_ATOI:
      case V_METHOD_STR_ATOHEX:
      case V_METHOD_STR_ATOOCT:
      case V_METHOD_STR_ATOBIN:
      case V_METHOD_STR_ATOREAL:
         {
            fold_state_t state = get_fold_state(vlog_value(v), ctx);
            const int nparams = vlog_params(v);
            for (int i = 0; i < nparams; i++)
               state = MAX(state, get_fold_state(vlog_param(v, i), ctx));
            return state == FOLD_CONST ? FOLD_LATER : state;
         }
      default:
         break;
      }
      if (vlog_ident(v) == ident_new("name")) {
         // The name of a constant enumeration value is known when the
         // instance is lowered
         fold_state_t state = get_fold_state(vlog_value(v), ctx);
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            state = MAX(state, get_fold_state(vlog_param(v, i), ctx));
         return state == FOLD_CONST ? FOLD_LATER : state;
      }
      if (vlog_params(v) == 0) {
         switch (vlog_subkind(v)) {
         case V_METHOD_ENUM_FIRST:
         case V_METHOD_ENUM_LAST:
         case V_METHOD_ENUM_NUM:
            {
               vlog_node_t type = vlog_get_type(vlog_value(v));
               if (type != NULL && vlog_kind(type) == V_ENUM_DECL
                   && vlog_decls(type) > 0) {
                  fold_state_t state = get_type_state(type, ctx);
                  const int nnames = vlog_decls(type);
                  for (int i = 0; i < nnames; i++) {
                     vlog_node_t d = vlog_decl(type, i);
                     if (vlog_has_value(d))
                        state = MAX(state, get_fold_state(vlog_value(d), ctx));
                  }
                  return state == FOLD_CONST ? FOLD_POSSIBLE : state;
               }
            }
            break;
         default:
            break;
         }
      }
      ctx->nonconst = v;
      return FOLD_NON_CONST;
   case V_COND_EXPR:
      {
         fold_state_t value = get_fold_state(vlog_value(v), ctx);
         fold_state_t left = get_fold_state(vlog_left(v), ctx);
         fold_state_t right = get_fold_state(vlog_right(v), ctx);
         fold_state_t state = MAX(value, MAX(left, right));
         return state == FOLD_CONST ? FOLD_POSSIBLE : state;
      }
   case V_INSIDE:
      {
         // A set membership operator is a constant expression when the
         // value and every item of the set are (IEEE 1800-2017 11.2.1)
         fold_state_t state = get_fold_state(vlog_value(v), ctx);
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            state = MAX(state, get_fold_state(vlog_param(v, i), ctx));
         return state == FOLD_CONST ? FOLD_POSSIBLE : state;
      }
   case V_INSIDE_RANGE:
      {
         // A $ bound is a constant
         fold_state_t left = get_fold_state(vlog_left(v), ctx);
         fold_state_t right = get_fold_state(vlog_right(v), ctx);
         return MAX(left, right);
      }
   case V_PATTERN_EXPR:
      {
         fold_state_t state = FOLD_CONST;
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++) {
            vlog_node_t item = vlog_param(v, i);
            if (vlog_has_left(item)) {
               // The key of a structure pattern is a member
               vlog_node_t key = vlog_left(item);
               if (vlog_kind(key) != V_REF
                   || (vlog_has_ref(key)
                       && vlog_kind(vlog_ref(key)) != V_VAR_DECL))
                  state = MAX(state, get_fold_state(key, ctx));
            }
            state = MAX(state, get_fold_state(vlog_right(item), ctx));
         }

         return state;
      }
   case V_CONCAT:
      {
         fold_state_t state = FOLD_CONST;
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++)
            state = MAX(state, get_fold_state(vlog_param(v, i), ctx));

         if (vlog_has_value(v))
            state = MAX(state, get_fold_state(vlog_value(v), ctx));

         return state == FOLD_CONST ? FOLD_POSSIBLE : state;
      }
   default:
      ctx->nonconst = NULL;
      return FOLD_NON_CONST;
   }
}

static void *fold_make_node_cb(jit_scalar_t *result, void *arg)
{
   mir_unit_t *mu = arg;

   mir_type_t type = mir_get_result(mu);

   switch (mir_get_class(mu, type)) {
   case MIR_TYPE_VEC2:
      {
         const int size = mir_get_size(mu, type);
         if (size > 64)
            return NULL;   // TODO

         const jit_scalar_t zero = { .integer = 0 };
         number_t n = number_from_jit(size, mir_get_signed(mu, type),
                                      result[0], zero);

         vlog_node_t v = vlog_new(V_NUMBER);
         vlog_set_number(v, n);
         return v;
      }
   case MIR_TYPE_VEC4:
      {
         const int size = mir_get_size(mu, type);
         const bool issigned = mir_get_signed(mu, type);

         number_t n = number_from_jit(size, issigned, result[0], result[1]);

         vlog_node_t v = vlog_new(V_NUMBER);
         vlog_set_number(v, n);
         return v;
      }
   case MIR_TYPE_REAL:
      {
         vlog_node_t v = vlog_new(V_REAL);
         vlog_set_dval(v, result[0].real);
         return v;
      }
   default:
      return NULL;  // TODO
   }
}

static vlog_node_t fold_call_thunk(vlog_node_t v, fold_ctx_t *ctx)
{
   mir_unit_t *mu = vlog_lower_thunk(ctx->mir, NULL, v);

   const bool prev_fold = jit_set_fold_limit(ctx->jit, true);
   jit_reset_fold_backedges(ctx->jit);
   vlog_node_t result = jit_call_thunk2(ctx->jit, mu, NULL,
                                        fold_make_node_cb, mu);
   const bool limit_hit = jit_fold_limit_hit(ctx->jit);
   jit_set_fold_limit(ctx->jit, prev_fold);
   jit_reset_exit_status(ctx->jit);

   if (result == NULL && limit_hit)
      error_at(vlog_loc(v), "constant evaluation exceeded iteration limit");

   mir_unit_free(mu);
   return result;
}

static void fold_report_non_const(vlog_node_t v, fold_ctx_t *ctx)
{
   if (ctx->nonconst == NULL)
      error_at(vlog_loc(v), "expression is not a constant");
   else {
      diag_t *d = diag_new(DIAG_ERROR, vlog_loc(v));
      diag_printf(d, "cannot ");
      switch (vlog_kind(ctx->nonconst)) {
      case V_FUNC_DECL:
         diag_printf(d, "call non-constant user function");
         break;
      case V_SYS_FCALL:
         diag_printf(d, "call system function");
         break;
      case V_VAR_DECL:
         diag_printf(d, "reference variable");
         break;
      case V_NET_DECL:
         diag_printf(d, "reference net");
         break;
      default:
         diag_printf(d, "reference");
         break;
      }
      diag_printf(d, " %pQ in constant expression",
                  vlog_ident(ctx->nonconst));

      if (vlog_kind(ctx->nonconst) != V_SYS_FCALL)
         diag_hint(d, vlog_loc(ctx->nonconst), "%pQ declared here",
                   vlog_ident(ctx->nonconst));

      diag_emit(d);
   }
}

static vlog_node_t fold_pattern_items(vlog_node_t v, fold_ctx_t *ctx);

static vlog_node_t fold_const_expr(vlog_node_t v, fold_ctx_t *ctx)
{
   switch (get_fold_state(v, ctx)) {
   case FOLD_CONST:
      return v;
   case FOLD_POSSIBLE:
      if (vlog_kind(v) == V_PATTERN_EXPR)
         return fold_pattern_items(v, ctx);
      return fold_call_thunk(v, ctx);
   case FOLD_LATER:
      return NULL;
   case FOLD_NON_CONST:
      fold_report_non_const(v, ctx);
      return NULL;
   default:
      should_not_reach_here();
   }
}

static vlog_node_t fold_pattern_items(vlog_node_t v, fold_ctx_t *ctx)
{
   // An assignment pattern has no value that can be returned from a thunk
   // so fold the expression of each item and keep the pattern

   vlog_node_t copy = vlog_new(V_PATTERN_EXPR);
   vlog_set_loc(copy, vlog_loc(v));
   if (vlog_has_type(v))
      vlog_set_type(copy, vlog_type(v));

   const int nparams = vlog_params(v);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t item = vlog_param(v, i);

      vlog_node_t right = vlog_right(item);
      if (vlog_kind(right) == V_PATTERN_EXPR)
         right = fold_pattern_items(right, ctx);
      else if (vlog_kind(right) == V_PART_SELECT
               && vlog_kind(vlog_value(right)) == V_REF
               && vlog_has_ref(vlog_value(right))
               && vlog_is_fixed_unpacked(vlog_ref(vlog_value(right)))) {
         // Keep unpacked array slice intact for element splicing; fold bounds
         vlog_node_t l = fold_const_expr(vlog_left(right), ctx);
         vlog_node_t r = fold_const_expr(vlog_right(right), ctx);
         if (l == NULL || r == NULL)
            return NULL;
         vlog_set_left(right, l);
         vlog_set_right(right, r);
      }
      else {
         vlog_node_t folded = fold_const_expr(right, ctx);
         if (folded == NULL)
            return NULL;
         right = folded;
      }

      if (right == NULL)
         return NULL;

      vlog_node_t it = vlog_new(V_PATTERN_ITEM);
      vlog_set_subkind(it, vlog_subkind(item));
      vlog_set_loc(it, vlog_loc(item));
      if (vlog_has_left(item))
         vlog_set_left(it, vlog_left(item));
      vlog_set_right(it, right);
      vlog_add_param(copy, it);
   }

   return copy;
}

static bool is_packed_elem_type(vlog_node_t et)
{
   if (et == NULL)
      return false;

   switch (vlog_kind(et)) {
   case V_DATA_TYPE:
      switch (vlog_subkind(et)) {
      case DT_LOGIC:
      case DT_BIT:
      case DT_BYTE:
      case DT_SHORTINT:
      case DT_INT:
      case DT_INTEGER:
      case DT_LONGINT:
      case DT_TIME:
         return true;
      default:
         return false;
      }
   case V_ENUM_DECL:
      return true;
   case V_STRUCT_DECL:
   case V_UNION_DECL:
      return !!(vlog_flags(et) & VLOG_F_PACKED);
   default:
      return false;
   }
}

static bool is_unpacked_array_expr(vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_REF:
   case V_MEMBER_REF:
   case V_HIER_REF:
      return vlog_has_ref(v) && vlog_is_fixed_unpacked(vlog_ref(v));
   case V_BIT_SELECT:
      {
         vlog_node_t base = vlog_value(v);
         int depth = 0;
         while (vlog_kind(base) == V_BIT_SELECT) {
            depth += vlog_params(base);
            base = vlog_value(base);
         }
         if ((vlog_kind(base) == V_REF || vlog_kind(base) == V_MEMBER_REF
              || vlog_kind(base) == V_HIER_REF)
             && vlog_has_ref(base) && vlog_is_fixed_unpacked(vlog_ref(base)))
            return vlog_ranges(vlog_ref(base)) > depth + vlog_params(v);
         return false;
      }
   case V_PART_SELECT:
      return is_unpacked_array_expr(vlog_value(v));
   case V_USER_FCALL:
      if (vlog_has_ref(v) && vlog_has_type(vlog_ref(v))) {
         vlog_node_t rt = vlog_get_type(vlog_type(vlog_ref(v)));
         return rt != NULL && vlog_kind(rt) == V_DATA_TYPE
            && vlog_subkind(rt) == DT_DYNARRAY && vlog_ranges(rt) == 1
            && vlog_subkind(vlog_range(rt, 0)) != V_DIM_UNSIZED;
      }
      return false;
   case V_PATTERN_EXPR:
      if (vlog_has_type(v)) {
         vlog_node_t rt = vlog_get_type(vlog_type(v));
         return rt != NULL && vlog_kind(rt) == V_DATA_TYPE
            && vlog_subkind(rt) == DT_DYNARRAY && vlog_ranges(rt) == 1
            && vlog_subkind(vlog_range(rt, 0)) != V_DIM_UNSIZED;
      }
      return false;
   default:
      return false;
   }
}

static bool pattern_has_spliced_item(vlog_node_t v)
{
   if (vlog_kind(v) != V_PATTERN_EXPR)
      return false;

   const int nparams = vlog_params(v);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t item = vlog_param(v, i);
      if (vlog_has_left(item) || vlog_subkind(item) != 0)
         return false;
      if (is_unpacked_array_expr(vlog_right(item)))
         return true;
   }
   return false;
}

static vlog_node_t fold_unpack_array_pattern(number_t flat, vlog_node_t v,
                                             int dim_idx, unsigned *bit_off,
                                             unsigned elem_bits, bool issigned)
{
   const int nranges = vlog_ranges(v);
   vlog_node_t pat = vlog_new(V_PATTERN_EXPR);
   vlog_set_loc(pat, vlog_loc(v));
   if (dim_idx == nranges - 1)
      vlog_set_type(pat, vlog_get_type(vlog_type(v)));

   const unsigned nelems = vlog_size(vlog_range(v, dim_idx));
   for (unsigned i = 0; i < nelems; i++) {
      vlog_node_t elem;
      if (dim_idx + 1 < nranges)
         elem = fold_unpack_array_pattern(flat, v, dim_idx + 1, bit_off,
                                          elem_bits, issigned);
      else {
         *bit_off -= elem_bits;
         elem = vlog_new(V_NUMBER);
         vlog_set_loc(elem, vlog_loc(v));
         vlog_set_number(elem, number_slice(flat, *bit_off, elem_bits,
                                            issigned));
      }

      vlog_node_t item = vlog_new(V_PATTERN_ITEM);
      vlog_set_loc(item, vlog_loc(v));
      vlog_set_right(item, elem);
      vlog_add_param(pat, item);
   }

   return pat;
}

static vlog_node_t fold_localparam(vlog_node_t v, fold_ctx_t *ctx)
{
   if (vlog_flags(v) & VLOG_F_RUNTIME_PARAM)
      return v;

   vlog_node_t value = vlog_value(v);
   if (vlog_has_type(v) && vlog_ranges(v) == 0 && value != NULL) {
      vlog_node_t dt = vlog_get_type(vlog_type(v));
      if (dt != NULL
          && (vlog_kind(dt) == V_STRUCT_DECL || vlog_kind(dt) == V_UNION_DECL)
          && !(vlog_flags(dt) & VLOG_F_PACKED)
          && (vlog_kind(value) == V_NUMBER || vlog_kind(value) == V_REAL
              || vlog_kind(value) == V_STRING)) {
         error_at(vlog_loc(value), "cannot assign scalar value to unpacked "
                  "%s parameter %pQ",
                  vlog_kind(dt) == V_UNION_DECL ? "union" : "structure",
                  vlog_ident(v));
         return v;
      }
   }
   switch (get_fold_state(value, ctx)) {
   case FOLD_CONST:
      break;
   case FOLD_POSSIBLE:
      if (vlog_kind(value) == V_PATTERN_EXPR && vlog_ranges(v) > 0
          && !pattern_has_spliced_item(value)) {
         vlog_node_t result = fold_pattern_items(value, ctx);
         if (result != NULL) {
            vlog_set_value(v, (value = result));
            break;
         }
      }
      if (vlog_ranges(v) > 0) {
         if (!vlog_is_fixed_unpacked(v)
             || get_ranges_state(v, ctx) != FOLD_CONST
             || get_type_state(vlog_type(v), ctx) != FOLD_CONST)
            return v;

         vlog_node_t et = vlog_get_type(vlog_type(v));
         if (!is_packed_elem_type(et))
            return v;

         const unsigned nelems = vlog_size(v);
         const unsigned elem_bits = vlog_size(et);
         if (nelems == 0 || elem_bits == 0)
            return v;

         vlog_node_t flat = fold_call_thunk(v, ctx);
         if (flat == NULL || vlog_kind(flat) != V_NUMBER
             || number_width(vlog_number(flat)) != nelems * elem_bits)
            return v;

         unsigned bit_off = nelems * elem_bits;
         vlog_node_t pat = fold_unpack_array_pattern(
            vlog_number(flat), v, 0, &bit_off, elem_bits, vlog_is_signed(et));
         vlog_set_value(v, (value = pat));
         break;
      }
      else {
         vlog_node_t result = fold_call_thunk(v, ctx);
         if (result == NULL)
            return v;

         vlog_set_value(v, (value = result));
      }
      break;
   case FOLD_LATER:
      return v;
   case FOLD_NON_CONST:
      fold_report_non_const(v, ctx);
      return v;
   }

   vlog_node_t vtype = vlog_type(v);
   if (!is_implicit_data_type(vtype) || vlog_ranges(vtype) > 0
       || vlog_kind(value) == V_DOLLAR)
      return v;

   vlog_node_t dt = vlog_new(V_DATA_TYPE);
   vlog_set_loc(dt, vlog_loc(v));

   int width = 32;
   bool issigned = true;
   const vlog_kind_t kind = vlog_kind(value);
   if (kind == V_REAL || vlog_is_real(value))
      vlog_set_subkind(dt, DT_REAL);
   else {
      width = vlog_width(value);
      issigned = vlog_is_signed(value);

      // The signing declared with the parameter overrides that of the value
      // (1800-2017 6.20.2)
      const vlog_flags_t sign =
         vlog_flags(vtype) & (VLOG_F_SIGNED | VLOG_F_UNSIGNED);
      if (sign != 0 && issigned != !!(sign & VLOG_F_SIGNED)) {
         issigned = !!(sign & VLOG_F_SIGNED);
         if (kind == V_NUMBER) {
            vlog_node_t n = vlog_new(V_NUMBER);
            vlog_set_number(n, number_with_sign(vlog_number(value), issigned));
            vlog_set_loc(n, vlog_loc(value));
            vlog_set_value(v, (value = n));
         }
      }

      if (width == 32 && issigned) {
         vlog_set_subkind(dt, DT_INTEGER);
         vlog_set_flags(dt, VLOG_F_SIGNED);
      }
      else {
         vlog_set_subkind(dt, DT_LOGIC);
         if (issigned)
            vlog_set_flags(dt, VLOG_F_SIGNED);
      }
   }

   if (width != 1) {
      vlog_node_t left = vlog_new(V_NUMBER);
      vlog_set_number(left, number_from_int(width - 1));

      vlog_node_t right = vlog_new(V_NUMBER);
      vlog_set_number(right, number_from_int(0));

      vlog_node_t r = vlog_new(V_DIMENSION);
      vlog_set_subkind(r, V_DIM_PACKED);
      vlog_set_left(r, left);
      vlog_set_right(r, right);

      vlog_add_range(dt, r);
   }

   vlog_set_type(v, dt);
   return v;
}

static const loc_t *fold_bound_loc(vlog_node_t bound, vlog_node_t dim)
{
   // A bound folded from an expression may not have a location
   if (!loc_invalid_p(vlog_loc(bound)))
      return vlog_loc(bound);
   else
      return vlog_loc(dim);
}

static void fold_reset_dimension(vlog_node_t v)
{
   // Avoid further errors from a dimension already reported

   vlog_node_t zero = vlog_new(V_NUMBER);
   vlog_set_number(zero, number_from_int(0));
   vlog_set_loc(zero, vlog_loc(v));

   vlog_set_left(v, zero);
   vlog_set_right(v, zero);
}

static void fold_range_error(vlog_node_t dim, const loc_t *loc,
                             const char *fmt, ...)
{
   // A dimension of a generate block checked when the block is
   // elaborated may belong to a library unit which cannot be changed to
   // avoid further errors so elaboration stops there

   va_list ap;
   va_start(ap, fmt);
   char *msg = xvasprintf(fmt, ap);
   va_end(ap);

   if (vlog_frozen(dim))
      fatal_at(loc, "%s", msg);

   error_at(loc, "%s", msg);
   free(msg);

   fold_reset_dimension(dim);
}

static void fold_check_dimension(vlog_node_t v)
{
   // The bounds of a range shall not contain x or z bits (1800-2017
   // sections 6.9.1 and 7.4) and the number of elements is limited by the
   // 32-bit counts and offsets of signals and variables

   vlog_node_t left = vlog_left(v), right = vlog_right(v);
   if (vlog_kind(left) != V_NUMBER || vlog_kind(right) != V_NUMBER)
      return;

   number_t ln = vlog_number(left), rn = vlog_number(right);
   if (!number_is_defined(ln) || !number_is_defined(rn)) {
      vlog_node_t bad = number_is_defined(ln) ? right : left;
      fold_range_error(v, fold_bound_loc(bad, v), "range bound must not "
                       "contain unknown (x) or high-impedance (z) bits");
      return;
   }

   const int64_t l = number_integer(ln), r = number_integer(rn);
   const uint64_t span = l >= r ? (uint64_t)l - r : (uint64_t)r - l;
   if (vlog_subkind(v) == V_DIM_UNPACKED) {
      if (span >= (uint64_t)INT64_MAX)
         fold_range_error(v, fold_bound_loc(left, v), "sorry, range [%"PRIi64
                          ":%"PRIi64"] has more elements than the maximum "
                          "supported %"PRIi64, l, r, INT64_MAX);
   }
   else if (span >= INT32_MAX)
      fold_range_error(v, fold_bound_loc(left, v), "sorry, range [%"PRIi64
                       ":%"PRIi64"] has more elements than the maximum "
                       "supported %d", l, r, INT32_MAX);
   else if (l < INT32_MIN || l > INT32_MAX || r < INT32_MIN || r > INT32_MAX) {
      const bool bad_l = (l < INT32_MIN || l > INT32_MAX);
      fold_range_error(v, fold_bound_loc(bad_l ? left : right, v),
                       "range bound %"PRIi64" is outside 32-bit signed "
                       "integer range [%d:%d]", bad_l ? l : r,
                       INT32_MIN, INT32_MAX);
   }
}

static void fold_check_sizes(vlog_node_t decl)
{
   // A dimension written as a size [N] shall have a positive N (1800-2017
   // section 7.4.2): with N a parameter this is known in the instance

   const int nranges = vlog_ranges(decl);
   for (int i = 0; i < nranges; i++) {
      vlog_node_t r = vlog_range(decl, i);
      if (vlog_kind(r) != V_DIMENSION || !(vlog_flags(r) & VLOG_F_SIZE_DIM))
         continue;

      vlog_node_t right = vlog_right(r);
      if (vlog_kind(right) != V_NUMBER
          || !number_is_defined(vlog_number(right)))
         continue;

      const int64_t size = number_integer(vlog_number(right)) + 1;
      if (size > 0)
         continue;

      if (vlog_kind(decl) == V_DATA_TYPE)
         fold_range_error(r, vlog_loc(r), "the size of an unpacked array "
                          "dimension must be positive but is %"PRIi64, size);
      else
         fold_range_error(r, vlog_loc(r), "the size of unpacked array "
                          "dimension %d of '%s' must be positive but is %"
                          PRIi64, i + 1, istr(vlog_ident(decl)), size);
   }
}

static void fold_check_packed_width(vlog_node_t v)
{
   // The width of a packed array is limited as for a range

   const int nranges = vlog_ranges(v);
   if (nranges == 0)
      return;

   uint64_t width = 1;
   for (int i = 0; i < nranges && width <= INT32_MAX; i++) {
      vlog_node_t r = vlog_range(v, i);
      int64_t left, right;
      if (vlog_subkind(r) == V_DIM_UNSIZED || !vlog_bounds(r, &left, &right))
         return;

      const uint64_t span =
         left >= right ? (uint64_t)left - right : (uint64_t)right - left;
      width *= span + 1;
   }

   if (width > INT32_MAX)
      fold_range_error(vlog_range(v, 0), vlog_loc(vlog_range(v, 0)),
                       "sorry, packed array has more than the maximum "
                       "supported %d bits", INT32_MAX);
}

static vlog_node_t fold_dimension(vlog_node_t v, fold_ctx_t *ctx)
{
   if (vlog_subkind(v) == V_DIM_UNSIZED)
      return v;

   vlog_node_t left = fold_const_expr(vlog_left(v), ctx);
   if (left != NULL)
      vlog_set_left(v, left);

   vlog_node_t right = fold_const_expr(vlog_right(v), ctx);
   if (right != NULL)
      vlog_set_right(v, right);

   // A declaration in a generate block is checked when the block is
   // elaborated: a branch that is not taken may have a range such as
   // [W-1:0] with an unsigned W of zero that is never declared
   if (vlog_subkind(v) != V_DIM_ASSOC && ctx->gen_depth == 0)
      fold_check_dimension(v);

   return v;
}

static vlog_node_t fold_sva_op(vlog_node_t v, fold_ctx_t *ctx)
{
   if (!vlog_has_left(v))
      return v;

   // The bound may be a formal argument of a sequence or property
   if (get_fold_state(vlog_left(v), ctx) == FOLD_NON_CONST
       || get_fold_state(vlog_right(v), ctx) == FOLD_NON_CONST)
      return v;

   vlog_node_t left = fold_const_expr(vlog_left(v), ctx);
   if (left != NULL)
      vlog_set_left(v, left);

   vlog_node_t right = fold_const_expr(vlog_right(v), ctx);
   if (right != NULL)
      vlog_set_right(v, right);

   return v;
}

static vlog_node_t fold_past(vlog_node_t v, fold_ctx_t *ctx)
{
   // The number of ticks of $past is a constant expression

   if (vlog_ident(v) != ident_new("$past") || vlog_params(v) < 2)
      return v;

   vlog_node_t ticks = vlog_param(v, 1);
   if (vlog_kind(ticks) == V_EMPTY || vlog_kind(ticks) == V_EVENT_CONTROL
       || get_fold_state(ticks, ctx) != FOLD_POSSIBLE)
      return v;

   vlog_node_t folded = fold_const_expr(ticks, ctx);
   if (folded != NULL)
      vlog_set_param(v, 1, folded);

   return v;
}

static vlog_node_t fold_param_decl(vlog_node_t v, fold_ctx_t *ctx)
{
   if (vlog_has_value(v)) {
      vlog_node_t value = vlog_value(v);
      if (get_fold_state(value, ctx) == FOLD_NON_CONST)
         fold_report_non_const(value, ctx);
   }

   return v;
}

static vlog_node_t fold_enum_decl(vlog_node_t v, fold_ctx_t *ctx)
{
   const int ndecls = vlog_decls(v);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t di = vlog_decl(v, i);
      assert(vlog_has_value(di));

      vlog_node_t value = vlog_value(di);
      if (vlog_kind(value) != V_NUMBER)
         continue;

      number_t n = vlog_number(value);

      for (int j = 0; j < i; j++) {
         vlog_node_t dj = vlog_decl(v, j), cmp = vlog_value(dj);
         if (vlog_kind(cmp) != V_NUMBER)
            continue;
         else if (number_equal(vlog_number(cmp), n)) {
            error_at(vlog_loc(di), "enum names %pQ and %pQ both have "
                     "value %"PRIi64, vlog_ident(dj), vlog_ident(di),
                     number_integer(n));
            return v;
         }
      }
   }

   return v;
}

static vlog_node_t fold_part_select(vlog_node_t v, fold_ctx_t *ctx)
{
   vlog_node_t type = vlog_get_type(vlog_value(v));
   if (type != NULL && vlog_kind(type) == V_DATA_TYPE
       && vlog_subkind(type) == DT_QUEUE)
      return v;   // Queue slice bounds are evaluated at run time

   if (type != NULL && vlog_kind(type) == V_DATA_TYPE
       && vlog_subkind(type) == DT_DYNARRAY) {
      // The slice of a streamed dynamic array need not be constant
      fold_state_t state = get_fold_state(vlog_right(v), ctx);
      if (vlog_subkind(v) == V_RANGE_CONST)
         state = MAX(state, get_fold_state(vlog_left(v), ctx));
      if (state >= FOLD_LATER)
         return v;
   }

   if (vlog_subkind(v) == V_RANGE_CONST) {
      vlog_node_t left = fold_const_expr(vlog_left(v), ctx);
      if (left != NULL)
         vlog_set_left(v, left);
   }

   vlog_node_t right = fold_const_expr(vlog_right(v), ctx);
   if (right != NULL)
      vlog_set_right(v, right);

   // A generate block which is not selected may use values for which the
   // width is not valid
   int64_t width;
   if (vlog_subkind(v) != V_RANGE_CONST && ctx->gen_depth == 0
       && vlog_get_const(vlog_right(v), &width) && width <= 0)
      error_at(vlog_loc(vlog_right(v)), "width of an indexed part-select must "
               "be positive");
   else if (vlog_subkind(v) != V_RANGE_CONST && ctx->gen_depth == 0
            && vlog_get_const(vlog_right(v), &width) && width > INT32_MAX)
      error_at(vlog_loc(vlog_right(v)), "sorry, part-select has more than "
               "the maximum supported %d bits", INT32_MAX);

   int64_t lval, rval;
   if (vlog_subkind(v) == V_RANGE_CONST && ctx->gen_depth == 0
       && vlog_get_const(vlog_left(v), &lval)
       && vlog_get_const(vlog_right(v), &rval)) {
      const uint64_t span =
         lval >= rval ? (uint64_t)lval - rval : (uint64_t)rval - lval;
      if (span >= INT32_MAX)
         error_at(vlog_loc(v), "sorry, part-select [%"PRIi64":%"PRIi64"] has "
                  "more than the maximum supported %d bits", lval, rval,
                  INT32_MAX);
   }

   return v;
}

static vlog_node_t fold_const_value(vlog_node_t v, fold_ctx_t *ctx);

static vlog_node_t fold_enum_name(vlog_node_t v, fold_ctx_t *ctx)
{
   if (!vlog_has_value(v))
      return v;

   vlog_node_t value = vlog_value(v);
   vlog_node_t etype = vlog_type(v);
   vlog_node_t base = vlog_has_type(etype)
      ? vlog_get_type(vlog_type(etype)) : NULL;
   if (base == NULL || get_type_state(etype, ctx) != FOLD_CONST
       || vlog_size(base) == 0)
      return fold_const_value(v, ctx);

   fold_state_t state = get_fold_state(value, ctx);

   switch (state) {
   case FOLD_CONST:
      {
         if (vlog_kind(value) != V_NUMBER)
            return v;

         number_t n = vlog_number(value);
         const unsigned bits = vlog_size(base);
         const bool issigned = vlog_is_signed(base);
         if (!(vlog_flags(value) & VLOG_F_FILL) && bits > 0
             && number_width(n) == bits && number_signed(n) == issigned)
            return v;
      }
      // Fall-through
   case FOLD_POSSIBLE:
      {
         vlog_node_t result = fold_call_thunk(v, ctx);
         if (result != NULL) {
            vlog_set_loc(result, vlog_loc(value));
            vlog_set_value(v, result);
         }
         return v;
      }
   case FOLD_LATER:
      return v;
   case FOLD_NON_CONST:
      fold_report_non_const(value, ctx);
      return v;
   default:
      should_not_reach_here();
   }
}

static vlog_node_t fold_const_value(vlog_node_t v, fold_ctx_t *ctx)
{
   if (vlog_has_value(v) && !is_data_type(vlog_value(v))
       && !(vlog_kind(vlog_value(v)) == V_REF && vlog_has_ref(vlog_value(v))
            && is_data_type(vlog_ref(vlog_value(v))))) {
      vlog_node_t value = fold_const_expr(vlog_value(v), ctx);
      if (value != NULL)
         vlog_set_value(v, value);
   }

   return v;
}

static vlog_node_t fold_cast(vlog_node_t v, fold_ctx_t *ctx)
{
   if (vlog_subkind(v) != V_CAST_WIDTH)
      return v;

   vlog_node_t width = fold_const_expr(vlog_left(v), ctx);
   if (width != NULL)
      vlog_set_left(v, width);

   return v;
}

static vlog_node_t fold_if_generate(vlog_node_t v, fold_ctx_t *ctx)
{
   const int nconds = vlog_conds(v);
   for (int i = 0; i < nconds; i++) {
      vlog_node_t c = vlog_cond(v, i);
      if (vlog_has_value(c)) {
         vlog_node_t value = fold_const_expr(vlog_value(c), ctx);
         if (value == NULL)
            return v;

         vlog_set_value(c, value);

         int64_t ival;
         if (!vlog_get_const(value, &ival) || ival == 0)
            continue;
      }

      if (vlog_stmts(c) == 1) {
         vlog_node_t s = vlog_stmt(c, 0);
         return vlog_kind(s) == V_IF_GENERATE ? fold_if_generate(s, ctx) : s;
      }
      return NULL;
   }

   return NULL;   // None of the conditions are true
}

static void cond_has_call_cb(vlog_node_t v, void *context)
{
   bool *has_call = context;
   switch (vlog_kind(v)) {
   case V_USER_FCALL:
   case V_METHOD_CALL:
   case V_SYS_FCALL:
      *has_call = true;
      break;
   default:
      break;
   }
}

static bool fold_preserve_stmts = false;

void vlog_fold_set_preserve_stmts(bool on)
{
   fold_preserve_stmts = on;
}

static vlog_node_t fold_stmts_to_node(vlog_node_t parent, const loc_t *loc)
{
   const int nstmts = vlog_stmts(parent);
   if (nstmts == 0) {
      vlog_node_t e = vlog_new(V_SEQ_BLOCK);
      vlog_set_loc(e, loc);
      return e;
   }
   else if (nstmts == 1)
      return vlog_stmt(parent, 0);
   else {
      vlog_node_t blk = vlog_new(V_SEQ_BLOCK);
      vlog_set_loc(blk, vlog_loc(parent));
      for (int j = 0; j < nstmts; j++)
         vlog_add_stmt(blk, vlog_stmt(parent, j));
      return blk;
   }
}

static bool fold_eval_number(vlog_node_t expr, fold_ctx_t *ctx, number_t *out)
{
   bool has_call = false;
   vlog_visit(expr, cond_has_call_cb, &has_call);
   if (has_call)
      return false;

   const fold_state_t st = get_fold_state(expr, ctx);
   if (st > FOLD_POSSIBLE)
      return false;

   vlog_node_t val;
   if (st == FOLD_CONST
       && (vlog_kind(expr) == V_NUMBER || vlog_kind(expr) == V_STRING))
      val = expr;
   else
      val = fold_call_thunk(expr, ctx);

   if (val == NULL)
      return false;

   if (vlog_kind(val) == V_NUMBER || vlog_kind(val) == V_STRING) {
      number_t n = vlog_number(val);
      if (number_width(n) == 0)
         return false;
      *out = n;
      return true;
   }

   return false;
}

static vlog_node_t fold_if(vlog_node_t v, fold_ctx_t *ctx)
{
   if (fold_preserve_stmts || ctx->defer_typeparams || ctx->func != NULL
       || ctx->in_proc == 0)
      return v;

   if (vlog_flags(v) & (VLOG_F_UNIQUE | VLOG_F_UNIQUE0 | VLOG_F_PRIORITY))
      return v;

   const int nconds = vlog_conds(v);
   vlog_node_t *kept LOCAL = xmalloc_array(nconds, sizeof(vlog_node_t));
   int nkept = 0;
   bool changed = false;

   for (int i = 0; i < nconds; i++) {
      vlog_node_t c = vlog_cond(v, i);
      if (!vlog_has_value(c)) {
         kept[nkept++] = c;
         if (i + 1 < nconds)
            changed = true;
         break;
      }

      number_t n;
      if (fold_eval_number(vlog_value(c), ctx, &n) && number_is_defined(n)) {
         changed = true;
         if (!number_truthy(n))
            continue;

         if (nkept == 0) {
            ctx->stmt_folds++;
            vlog_node_t body = fold_stmts_to_node(c, vlog_loc(v));
            return vlog_kind(body) == V_IF ? fold_if(body, ctx) : body;
         }

         vlog_node_t else_c = vlog_new(V_COND);
         vlog_set_loc(else_c, vlog_loc(c));
         const int nstmts = vlog_stmts(c);
         for (int j = 0; j < nstmts; j++)
            vlog_add_stmt(else_c, vlog_stmt(c, j));
         kept[nkept++] = else_c;
         break;
      }

      kept[nkept++] = c;
   }

   if (nkept == 0) {
      ctx->stmt_folds++;
      vlog_node_t e = vlog_new(V_SEQ_BLOCK);
      vlog_set_loc(e, vlog_loc(v));
      return e;
   }

   if (!changed)
      return v;

   ctx->stmt_folds++;

   if (nkept == 1 && !vlog_has_value(kept[0])) {
      vlog_node_t body = fold_stmts_to_node(kept[0], vlog_loc(v));
      return vlog_kind(body) == V_IF ? fold_if(body, ctx) : body;
   }

   vlog_node_t nv = vlog_new(V_IF);
   vlog_set_loc(nv, vlog_loc(v));
   for (int i = 0; i < nkept; i++)
      vlog_add_cond(nv, kept[i]);
   return nv;
}

static bool case_numbers_match(number_t sel, number_t item, unsigned width,
                               bool is_signed, vlog_case_kind_t kind)
{
   const unsigned sw = number_width(sel);
   const unsigned iw = number_width(item);
   const vlog_logic_t s_ext = is_signed ? number_bit(sel, sw - 1) : LOGIC_0;
   const vlog_logic_t i_ext = is_signed ? number_bit(item, iw - 1) : LOGIC_0;

   for (unsigned b = 0; b < width; b++) {
      const vlog_logic_t sb = b < sw ? number_bit(sel, b) : s_ext;
      const vlog_logic_t ib = b < iw ? number_bit(item, b) : i_ext;
      if (sb == ib)
         continue;
      if (kind == V_CASE_Z && (sb == LOGIC_Z || ib == LOGIC_Z))
         continue;
      if (kind == V_CASE_X
          && (sb == LOGIC_Z || ib == LOGIC_Z
              || sb == LOGIC_X || ib == LOGIC_X))
         continue;
      return false;
   }

   return true;
}

static vlog_node_t fold_case(vlog_node_t v, fold_ctx_t *ctx)
{
   if (fold_preserve_stmts || ctx->defer_typeparams || ctx->func != NULL
       || ctx->in_proc == 0)
      return v;

   if (vlog_flags(v) & (VLOG_F_UNIQUE | VLOG_F_UNIQUE0 | VLOG_F_PRIORITY))
      return v;

   const vlog_case_kind_t ckind = vlog_subkind(v);
   if (ckind != V_CASE_NORMAL && ckind != V_CASE_X && ckind != V_CASE_Z)
      return v;

   number_t sel_num;
   if (!fold_eval_number(vlog_value(v), ctx, &sel_num))
      return v;

   const int nitems = vlog_stmts(v);
   int nexprs = 0, default_item = -1;
   for (int i = 0; i < nitems; i++) {
      vlog_node_t item = vlog_stmt(v, i);
      const int np = vlog_params(item);
      if (np == 0)
         default_item = i;
      else
         nexprs += np;
   }

   number_t *pnums LOCAL = xmalloc_array(MAX(nexprs, 1), sizeof(number_t));
   unsigned max_width = number_width(sel_num);
   bool all_signed = number_signed(sel_num);

   for (int i = 0, idx = 0; i < nitems; i++) {
      vlog_node_t item = vlog_stmt(v, i);
      const int np = vlog_params(item);
      for (int j = 0; j < np; j++) {
         number_t pn;
         if (!fold_eval_number(vlog_param(item, j), ctx, &pn))
            return v;
         max_width = MAX(max_width, number_width(pn));
         all_signed &= number_signed(pn);
         pnums[idx++] = pn;
      }
   }

   for (int i = 0, idx = 0; i < nitems; i++) {
      vlog_node_t item = vlog_stmt(v, i);
      const int np = vlog_params(item);
      for (int j = 0; j < np; j++) {
         if (case_numbers_match(sel_num, pnums[idx++], max_width,
                                all_signed, ckind)) {
            ctx->stmt_folds++;
            vlog_node_t body = fold_stmts_to_node(item, vlog_loc(v));
            if (vlog_kind(body) == V_IF)
               return fold_if(body, ctx);
            if (vlog_kind(body) == V_CASE)
               return fold_case(body, ctx);
            return body;
         }
      }
   }

   ctx->stmt_folds++;

   if (default_item >= 0) {
      vlog_node_t body = fold_stmts_to_node(vlog_stmt(v, default_item),
                                            vlog_loc(v));
      if (vlog_kind(body) == V_IF)
         return fold_if(body, ctx);
      if (vlog_kind(body) == V_CASE)
         return fold_case(body, ctx);
      return body;
   }

   vlog_node_t e = vlog_new(V_SEQ_BLOCK);
   vlog_set_loc(e, vlog_loc(v));
   return e;
}

static vlog_node_t fold_always(vlog_node_t v, fold_ctx_t *ctx)
{
   if (ctx->stmt_folds == ctx->always_start_folds)
      return v;

   const vlog_always_kind_t ak = vlog_subkind(v);
   if (ak != V_ALWAYS_COMB_DONE && ak != V_ALWAYS_LATCH_DONE)
      return v;

   if (vlog_stmts(v) != 1)
      return v;

   vlog_node_t b = vlog_stmt(v, 0);
   if (vlog_kind(b) != V_SEQ_BLOCK || vlog_stmts(b) != 2)
      return v;

   vlog_node_t timing = vlog_stmt(b, 1);
   if (vlog_kind(timing) != V_TIMING || vlog_stmts(timing) != 0)
      return v;

   vlog_node_t old_ctrl = vlog_value(timing);
   if (vlog_kind(old_ctrl) != V_EVENT_CONTROL)
      return v;

   vlog_node_t new_ctrl = vlog_rebuild_sensitivity(ctx->mod, vlog_stmt(b, 0),
                                                   vlog_loc(old_ctrl), true);
   vlog_node_t new_timing = vlog_new(V_TIMING);
   vlog_set_loc(new_timing, vlog_loc(timing));
   vlog_set_value(new_timing, new_ctrl);

   vlog_node_t new_b = vlog_new(V_SEQ_BLOCK);
   vlog_set_loc(new_b, vlog_loc(b));
   vlog_add_stmt(new_b, vlog_stmt(b, 0));
   vlog_add_stmt(new_b, new_timing);

   vlog_node_t new_v = vlog_new(V_ALWAYS);
   vlog_set_loc(new_v, vlog_loc(v));
   vlog_set_subkind(new_v, ak);
   vlog_set_ident(new_v, vlog_ident(v));
   vlog_add_stmt(new_v, new_b);

   ctx->always_start_folds = ctx->stmt_folds;
   return new_v;
}

static vlog_node_t fold_func_decl(vlog_node_t v, fold_ctx_t *ctx)
{
   assert(ctx->func == v);

   if (ctx->later == 0 && ctx->call_later == 0) {
      vlog_set_flags(v, VLOG_F_FOLDED);
      ctx->retry |= hset_contains(ctx->funcdeps, v);
   }
   else if (ctx->later == 0 && (vlog_flags(v) & VLOG_F_CONST)
            && !(vlog_flags(v) & VLOG_F_FOLDED))
      APUSH(ctx->pending_funcs, v);

   // Back to any function which this was first reached from
   if (ctx->stack.count > 0) {
      const fold_saved_t saved = APOP(ctx->stack);
      ctx->func = saved.func;
      ctx->later = saved.later;
      ctx->call_later = saved.call_later;
   }
   else
      ctx->func = NULL;

   return v;
}

static vlog_node_t fold_user_fcall(vlog_node_t v, fold_ctx_t *ctx)
{
   if (ctx->func != NULL && vlog_has_ref(v)) {
      vlog_node_t d = vlog_ref(v);
      if (d != ctx->func && (vlog_flags(d) & VLOG_F_CONST)
          && !(vlog_flags(d) & VLOG_F_FOLDED)) {
         hset_insert(ctx->funcdeps, d);
         ctx->call_later++;
      }
   }

   return v;
}

static vlog_node_t fold_ref(vlog_node_t v, fold_ctx_t *ctx)
{
   if (ctx->func != NULL) {
      // Do not evalulate constant functions which reference unbound or
      // unfolded parameters
      (void)get_fold_state(v, ctx);
   }

   return v;
}

static vlog_node_t fixed_real_array(vlog_node_t v, int64_t *left,
                                    int64_t *right)
{
   // A variable which is a one dimensional unpacked array of reals

   if (vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return NULL;

   vlog_node_t decl = vlog_ref(v);
   if (vlog_kind(decl) != V_VAR_DECL || vlog_ranges(decl) != 1)
      return NULL;

   vlog_node_t type = vlog_get_type(decl);
   if (type == NULL || vlog_kind(type) != V_DATA_TYPE
       || (vlog_subkind(type) != DT_REAL && vlog_subkind(type) != DT_SHORTREAL
           && vlog_subkind(type) != DT_REALTIME))
      return NULL;

   return vlog_bounds(vlog_range(decl, 0), left, right) ? decl : NULL;
}

static bool simple_condition(vlog_node_t v)
{
   // An expression of references, numbers and operators which has no
   // effect and can be evaluated again.  This does not use vlog_visit as
   // a visit during the fold rewrite would clear its marks.

   switch (vlog_kind(v)) {
   case V_REF:
   case V_NUMBER:
      return true;
   case V_BINARY:
      return simple_condition(vlog_left(v)) && simple_condition(vlog_right(v));
   case V_UNARY:
      return simple_condition(vlog_value(v));
   case V_COND_EXPR:
      return simple_condition(vlog_value(v)) && simple_condition(vlog_left(v))
         && simple_condition(vlog_right(v));
   case V_BIT_SELECT:
      {
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++) {
            if (!simple_condition(vlog_param(v, i)))
               return false;
         }
         return simple_condition(vlog_value(v));
      }
   default:
      return false;
   }
}

static vlog_node_t real_array_operand(vlog_node_t v, int64_t *left,
                                      int64_t *right)
{
   // A fixed size array of reals or a conditional expression choosing
   // between two such arrays of the same size whose condition can be
   // evaluated once for each element

   if (vlog_kind(v) != V_COND_EXPR)
      return fixed_real_array(v, left, right);

   int64_t ll, lr, rl, rr;
   if (real_array_operand(vlog_left(v), &ll, &lr) == NULL
       || real_array_operand(vlog_right(v), &rl, &rr) == NULL
       || llabs(lr - ll) != llabs(rr - rl)
       || !simple_condition(vlog_value(v)))
      return NULL;

   // Elements are numbered from zero in the operands
   *left = 0;
   *right = llabs(lr - ll);
   return v;
}

static vlog_node_t array_element(vlog_node_t ref, int64_t index);

static vlog_node_t real_array_element(vlog_node_t v, int64_t pos)
{
   // Element pos counted from the left bound; an element of a
   // conditional expression of arrays is the conditional expression of
   // the elements, which gives 0.0 for an x or z condition if they
   // differ as the array does (11.4.11)

   if (vlog_kind(v) == V_COND_EXPR) {
      vlog_node_t cond = vlog_new(V_COND_EXPR);
      vlog_set_loc(cond, vlog_loc(v));
      vlog_set_value(cond, vlog_value(v));
      vlog_set_left(cond, real_array_element(vlog_left(v), pos));
      vlog_set_right(cond, real_array_element(vlog_right(v), pos));
      return cond;
   }

   int64_t l, r;
   fixed_real_array(v, &l, &r);
   return array_element(v, l + (r >= l ? pos : -pos));
}

static vlog_node_t array_element(vlog_node_t ref, int64_t index)
{
   vlog_node_t sel = vlog_new(V_BIT_SELECT);
   vlog_set_value(sel, ref);
   vlog_set_loc(sel, vlog_loc(ref));

   vlog_node_t num = vlog_new(V_NUMBER);
   vlog_set_number(num, number_from_int(index));
   vlog_set_loc(num, vlog_loc(ref));
   vlog_add_param(sel, num);
   return sel;
}

static vlog_node_t fold_binary(vlog_node_t v)
{
   // Fixed size arrays of reals are equal if every element is equal

   const vlog_binary_t op = vlog_subkind(v);
   if (op != V_BINARY_LOG_EQ && op != V_BINARY_LOG_NEQ
       && op != V_BINARY_CASE_EQ && op != V_BINARY_CASE_NEQ)
      return v;

   int64_t ll, lr, rl, rr;
   if (real_array_operand(vlog_left(v), &ll, &lr) == NULL
       || real_array_operand(vlog_right(v), &rl, &rr) == NULL)
      return v;

   const bool ne = op == V_BINARY_LOG_NEQ || op == V_BINARY_CASE_NEQ;
   const int64_t n = llabs(lr - ll) + 1;
   if (n != llabs(rr - rl) + 1)
      return v;

   vlog_node_t chain = NULL;
   for (int64_t i = 0; i < n; i++) {
      vlog_node_t cmp = vlog_new(V_BINARY);
      vlog_set_subkind(cmp, ne ? V_BINARY_LOG_NEQ : V_BINARY_LOG_EQ);
      vlog_set_loc(cmp, vlog_loc(v));
      vlog_set_left(cmp, real_array_element(vlog_left(v), i));
      vlog_set_right(cmp, real_array_element(vlog_right(v), i));

      if (chain == NULL)
         chain = cmp;
      else {
         vlog_node_t join = vlog_new(V_BINARY);
         vlog_set_subkind(join, ne ? V_BINARY_LOG_OR : V_BINARY_LOG_AND);
         vlog_set_loc(join, vlog_loc(v));
         vlog_set_left(join, chain);
         vlog_set_right(join, cmp);
         chain = join;
      }
   }

   return chain;
}

static void vlog_fold_pre_cb(vlog_node_t v, void *context)
{
   fold_ctx_t *ctx = context;

   if (vlog_kind(v) == V_GEN_BLOCK)
      ctx->gen_depth++;
   else if (vlog_kind(v) == V_INITIAL)
      ctx->in_proc++;
   else if (vlog_kind(v) == V_ALWAYS) {
      if (ctx->in_proc == 0)
         ctx->always_start_folds = ctx->stmt_folds;
      ctx->in_proc++;
   }

   if (vlog_kind(v) == V_FUNC_DECL) {
      if (ctx->func != NULL) {
         const fold_saved_t saved = { ctx->func, ctx->later, ctx->call_later };
         APUSH(ctx->stack, saved);
      }

      ctx->func = v;
      ctx->later = 0;
      ctx->call_later = 0;
   }
}

static vlog_node_t vlog_fold_post_cb(vlog_node_t v, void *context)
{
   fold_ctx_t *fctx = context;
   if (vlog_kind(v) == V_GEN_BLOCK && fctx->gen_depth > 0)
      fctx->gen_depth--;
   else if ((vlog_kind(v) == V_INITIAL || vlog_kind(v) == V_ALWAYS)
            && fctx->in_proc > 0)
      fctx->in_proc--;

   switch (vlog_kind(v)) {
   case V_BINARY:
      return fold_binary(v);
   case V_LOCALPARAM:
      if (fctx->gen_depth == 0)
         fold_check_sizes(v);
      return fold_localparam(v, context);
   case V_PARAM_DECL:
      if (fctx->gen_depth == 0)
         fold_check_sizes(v);
      return fold_param_decl(v, context);
   case V_ENUM_DECL:
      return fold_enum_decl(v, context);
   case V_DIMENSION:
      return fold_dimension(v, context);
   case V_DATA_TYPE:
      if (fctx->gen_depth == 0) {
         fold_check_packed_width(v);
         fold_check_sizes(v);
      }
      return v;
   case V_PORT_DECL:
   case V_NET_DECL:
   case V_VAR_DECL:
   case V_TF_PORT_DECL:
   case V_LOCAL_DECL:
      if (fctx->gen_depth == 0)
         fold_check_sizes(v);
      return v;
   case V_SVA_OP:
      return fold_sva_op(v, context);
   case V_SYS_FCALL:
      return fold_past(v, context);
   case V_PART_SELECT:
      return fold_part_select(v, context);
   case V_CONCAT:
      if (vlog_has_value(v)) {
         // The number of repeats of a string does not have to be constant
         for (int i = 0; i < vlog_params(v); i++) {
            if (vlog_kind(vlog_param(v, i)) == V_STRING)
               return v;
         }
      }
      // Fall-through
   case V_PARAM_ASSIGN:
      if (vlog_has_value(v) && vlog_kind(vlog_value(v)) == V_DELAY_CONTROL) {
         // Delay of a UDP instance written without parentheses
         (void)fold_const_value(vlog_value(v), context);
         return v;
      }
      else if (vlog_has_value(v) && vlog_kind(vlog_value(v)) == V_CONCAT
          && !vlog_has_value(vlog_value(v))) {
         // Keep bare concatenations intact until instantiation so an
         // unpacked array parameter override can interpret them as elements
         vlog_node_t c = vlog_value(v);
         const int nparams = vlog_params(c);
         for (int i = 0; i < nparams; i++) {
            vlog_node_t item = vlog_param(c, i);
            if (get_fold_state(item, context) == FOLD_POSSIBLE) {
               vlog_node_t folded = fold_const_expr(item, context);
               if (folded != NULL)
                  vlog_set_param(c, i, folded);
            }
         }
         return v;
      }
      if (vlog_has_value(v) && is_unpacked_array_expr(vlog_value(v)))
         return v;
      // Fall-through
   case V_DEFPARAM:
      return fold_const_value(v, context);
   case V_ENUM_NAME:
      return fold_enum_name(v, context);
   case V_PATTERN_EXPR:
      {
         vlog_node_t bt = vlog_has_type(v)
            ? vlog_get_type(vlog_type(v)) : NULL;
         const bool is_assoc = bt != NULL && vlog_kind(bt) == V_DATA_TYPE
            && vlog_subkind(bt) == DT_ASSOC;
         if (!is_assoc) {
            const int nparams = vlog_params(v);
            for (int i = 0; i < nparams; i++) {
               vlog_node_t item = vlog_param(v, i);
               if (vlog_kind(item) != V_PATTERN_ITEM || !vlog_has_left(item)
                   || vlog_subkind(item) == 3)
                  continue;

               vlog_node_t key = vlog_left(item);
               if (!(vlog_kind(key) == V_REF && vlog_has_ref(key)
                     && (vlog_kind(vlog_ref(key)) == V_VAR_DECL
                         || is_data_type(vlog_ref(key))))
                   && get_fold_state(key, context) == FOLD_POSSIBLE) {
                  vlog_node_t folded = fold_const_expr(key, context);
                  if (folded != NULL)
                     vlog_set_left(item, folded);
               }
            }
         }
      }
      return v;
   case V_CAST:
      return fold_cast(v, context);
   case V_IF_GENERATE:
      return fold_if_generate(v, context);
   case V_IF:
      return fold_if(v, context);
   case V_CASE:
      return fold_case(v, context);
   case V_ALWAYS:
      return fold_always(v, context);
   case V_FUNC_DECL:
      return fold_func_decl(v, context);
   case V_USER_FCALL:
      return fold_user_fcall(v, context);
   case V_REF:
      return fold_ref(v, context);
   case V_MOD_REF:
      {
         // The index of an element of an instance array may call a
         // constant function
         const int nparams = vlog_params(v);
         for (int i = 0; i < nparams; i++) {
            vlog_node_t item = vlog_param(v, i);
            if (vlog_kind(item) != V_NUMBER
                && get_fold_state(item, context) == FOLD_POSSIBLE) {
               vlog_node_t folded = fold_const_expr(item, context);
               if (folded != NULL)
                  vlog_set_param(v, i, folded);
            }
         }
         return v;
      }
   default:
      return v;
   }
}

static void param_dep_cb(vlog_node_t v, void *ctx)
{
   bool *found = ctx;
   if (!vlog_has_ref(v))
      return;

   vlog_node_t d = vlog_ref(v);
   if (vlog_kind(d) == V_PARAM_DECL)
      *found = true;
   else if (vlog_kind(d) == V_LOCALPARAM && vlog_has_value(d))
      vlog_visit_only(vlog_value(d), param_dep_cb, found, V_REF);
}

static bool depends_on_param(vlog_node_t v)
{
   // The value may be overridden when the module is instantiated
   bool found = false;
   vlog_visit_only(v, param_dep_cb, &found, V_REF);
   return found;
}

static void fold_check_port_ranges(vlog_node_t mod)
{
   // The consistency check in the semantic pass cannot evaluate calls to
   // constant functions so compare the ranges again now they are folded

   const int nports = vlog_ports(mod);
   for (int i = 0; i < nports; i++) {
      vlog_node_t p = vlog_port(mod, i);
      if (vlog_kind(p) == V_REF && vlog_has_ref(p))
         p = vlog_ref(p);   // Non-ANSI port list

      if (vlog_kind(p) != V_PORT_DECL || !vlog_has_ref(p))
         continue;

      vlog_node_t ref = vlog_ref(p);
      vlog_node_t pt = vlog_type(p), rt = vlog_type(ref);
      if (pt == rt || vlog_ranges(pt) != vlog_ranges(rt))
         continue;

      for (int j = 0; j < vlog_ranges(pt); j++) {
         vlog_node_t pr = vlog_range(pt, j), rr = vlog_range(rt, j);
         if (vlog_subkind(pr) == V_DIM_UNSIZED
             || vlog_subkind(rr) == V_DIM_UNSIZED)
            continue;

         if (depends_on_param(vlog_left(pr)) || depends_on_param(vlog_right(pr))
             || depends_on_param(vlog_left(rr))
             || depends_on_param(vlog_right(rr)))
            continue;   // Compared with the values of the instance

         int64_t pl, pright, rl, rright;
         if (!vlog_get_const(vlog_left(pr), &pl)
             || !vlog_get_const(vlog_right(pr), &pright)
             || !vlog_get_const(vlog_left(rr), &rl)
             || !vlog_get_const(vlog_right(rr), &rright))
            continue;

         if (pl != rl || pright != rright) {
            diag_t *d = diag_new(DIAG_ERROR, vlog_loc(rr));
            diag_printf(d, "inconsistent dimensions for '%s'",
                        istr(vlog_ident(ref)));
            diag_hint(d, vlog_loc(p), "earlier declaration here");
            diag_emit(d);
         }
      }
   }
}

typedef struct {
   vlog_node_t *funcs;
   unsigned     count;
   bool         blocked;
} pending_check_t;

static void check_pending_call_cb(vlog_node_t v, void *context)
{
   pending_check_t *pc = context;
   if (pc->blocked || !vlog_has_ref(v))
      return;

   vlog_node_t d = vlog_ref(v);
   if (vlog_flags(d) & VLOG_F_FOLDED)
      return;

   for (unsigned i = 0; i < pc->count; i++) {
      if (pc->funcs[i] == d)
         return;
   }

   pc->blocked = true;
}

static void fold_resolve_pending_funcs(fold_ctx_t *ctx)
{
   bool changed;
   do {
      changed = false;
      for (unsigned i = 0; i < ctx->pending_funcs.count; i++) {
         vlog_node_t fn = ctx->pending_funcs.items[i];
         if (fn == NULL)
            continue;

         pending_check_t pc = {
            .funcs   = ctx->pending_funcs.items,
            .count   = ctx->pending_funcs.count,
            .blocked = false,
         };
         vlog_visit_only(fn, check_pending_call_cb, &pc, V_USER_FCALL);
         if (pc.blocked) {
            ctx->pending_funcs.items[i] = NULL;
            changed = true;
         }
      }
   } while (changed);

   for (unsigned i = 0; i < ctx->pending_funcs.count; i++) {
      vlog_node_t fn = ctx->pending_funcs.items[i];
      if (fn != NULL) {
         vlog_set_flags(fn, VLOG_F_FOLDED);
         ctx->retry |= hset_contains(ctx->funcdeps, fn);
      }
   }
}

typedef struct {
   unsigned  gen_depth;
   hset_t   *types;
} gen_check_ctx_t;

static void gen_check_pre_cb(vlog_node_t v, void *context)
{
   gen_check_ctx_t *ctx = context;
   if (vlog_kind(v) == V_GEN_BLOCK)
      ctx->gen_depth++;
}

static void gen_check_post_cb(vlog_node_t v, void *context)
{
   gen_check_ctx_t *ctx = context;

   const vlog_kind_t kind = vlog_kind(v);
   if (kind == V_GEN_BLOCK) {
      ctx->gen_depth--;
      return;
   }
   else if (ctx->gen_depth > 0)
      return;   // Checked when that block is elaborated
   else if (kind == V_DIMENSION) {
      if (vlog_subkind(v) != V_DIM_UNSIZED && vlog_subkind(v) != V_DIM_ASSOC)
         fold_check_dimension(v);
      return;
   }

   switch (kind) {
   case V_PORT_DECL:
   case V_NET_DECL:
   case V_VAR_DECL:
   case V_TF_PORT_DECL:
   case V_LOCAL_DECL:
   case V_PARAM_DECL:
   case V_LOCALPARAM:
      fold_check_sizes(v);
      break;
   default:
      break;
   }

   if (!vlog_kind_has_type(kind) || !vlog_has_type(v))
      return;

   // The visit does not follow types so check the packed dimensions of
   // an anonymous type here
   vlog_node_t type = vlog_type(v);
   if (vlog_kind(type) != V_DATA_TYPE || hset_contains(ctx->types, type))
      return;

   hset_insert(ctx->types, type);

   const int nranges = vlog_ranges(type);
   for (int i = 0; i < nranges; i++) {
      vlog_node_t r = vlog_range(type, i);
      if (vlog_subkind(r) != V_DIM_UNSIZED && vlog_subkind(r) != V_DIM_ASSOC)
         fold_check_dimension(r);
   }

   fold_check_packed_width(type);
   fold_check_sizes(type);
}

static void fold_check_gen_body(vlog_node_t body)
{
   // The ranges in a generate block are not checked when the enclosing
   // module is folded as a branch that is not taken may have a range such
   // as [W-1:0] with an unsigned W of zero that is never declared: check
   // them now the block is elaborated, including the declarations shared
   // with the module that the fold of this body does not rewrite

   gen_check_ctx_t ctx = {
      .types = hset_new(64),
   };
   vlog_visit_prepost(body, gen_check_pre_cb, gen_check_post_cb, &ctx);
   hset_free(ctx.types);
}

typedef struct {
   fold_ctx_t *fctx;
   hset_t     *dead;
   unsigned    skip_depth;
} partsel_check_ctx_t;

static void fold_mark_dead_if(vlog_node_t v, partsel_check_ctx_t *ctx)
{
   const int nconds = vlog_conds(v);
   bool taken = false;

   for (int i = 0; i < nconds; i++) {
      vlog_node_t c = vlog_cond(v, i);
      if (taken) {
         hset_insert(ctx->dead, c);
         continue;
      }

      if (!vlog_has_value(c)) {
         taken = true;
         continue;
      }

      number_t n;
      if (fold_eval_number(vlog_value(c), ctx->fctx, &n)
          && number_is_defined(n)) {
         if (number_truthy(n))
            taken = true;
         else {
            const int nstmts = vlog_stmts(c);
            for (int j = 0; j < nstmts; j++)
               hset_insert(ctx->dead, vlog_stmt(c, j));
         }
      }
   }
}

static void fold_mark_dead_case(vlog_node_t v, partsel_check_ctx_t *ctx)
{
   const vlog_case_kind_t ckind = vlog_subkind(v);
   if (ckind != V_CASE_NORMAL && ckind != V_CASE_X && ckind != V_CASE_Z)
      return;

   number_t sel_num;
   if (!fold_eval_number(vlog_value(v), ctx->fctx, &sel_num))
      return;

   const int nitems = vlog_stmts(v);
   int nexprs = 0, default_item = -1;
   for (int i = 0; i < nitems; i++) {
      vlog_node_t item = vlog_stmt(v, i);
      const int np = vlog_params(item);
      if (np == 0)
         default_item = i;
      else
         nexprs += np;
   }

   number_t *pnums LOCAL = xmalloc_array(MAX(nexprs, 1), sizeof(number_t));
   unsigned max_width = number_width(sel_num);
   bool all_signed = number_signed(sel_num);

   for (int i = 0, idx = 0; i < nitems; i++) {
      vlog_node_t item = vlog_stmt(v, i);
      const int np = vlog_params(item);
      for (int j = 0; j < np; j++) {
         number_t pn;
         if (!fold_eval_number(vlog_param(item, j), ctx->fctx, &pn))
            return;
         max_width = MAX(max_width, number_width(pn));
         all_signed &= number_signed(pn);
         pnums[idx++] = pn;
      }
   }

   int matched = -1;
   for (int i = 0, idx = 0; i < nitems; i++) {
      vlog_node_t item = vlog_stmt(v, i);
      const int np = vlog_params(item);
      for (int j = 0; j < np; j++) {
         if (matched < 0
             && case_numbers_match(sel_num, pnums[idx], max_width,
                                   all_signed, ckind))
            matched = i;
         idx++;
      }
   }

   if (matched < 0)
      matched = default_item;

   for (int i = 0; i < nitems; i++) {
      if (i != matched)
         hset_insert(ctx->dead, vlog_stmt(v, i));
   }
}

static bool is_implicit_event(vlog_node_t e)
{
   if (vlog_kind(e) != V_EVENT || vlog_subkind(e) != V_EVENT_LEVEL)
      return false;

   const loc_t *eloc = vlog_loc(e);
   const loc_t *vloc = vlog_loc(vlog_value(e));
   if (eloc->file_ref != vloc->file_ref)
      return true;

   if (vloc->first_line < eloc->first_line)
      return true;

   const unsigned e_end_line = eloc->first_line + eloc->line_delta;
   if (vloc->first_line > e_end_line)
      return true;

   if (vloc->first_line == e_end_line
       && vloc->first_column > eloc->first_column + eloc->column_delta)
      return true;

   return false;
}

static vlog_node_t fold_partsel_dim(vlog_node_t v, int skip)
{
   switch (vlog_kind(v)) {
   case V_BIT_SELECT:
      return fold_partsel_dim(vlog_value(v), skip + vlog_params(v));
   case V_REF:
   case V_MEMBER_REF:
   case V_HIER_REF:
      {
         if (!vlog_has_ref(v))
            return NULL;

         vlog_node_t decl = vlog_kind(v) == V_MEMBER_REF
            ? vlog_member_decl(v) : vlog_ref(v);
         if (decl == NULL || !vlog_has_type(decl))
            return NULL;

         switch (vlog_kind(decl)) {
         case V_VAR_DECL:
         case V_NET_DECL:
         case V_PORT_DECL:
         case V_LOCAL_DECL:
         case V_TF_PORT_DECL:
         case V_PARAM_DECL:
         case V_LOCALPARAM:
            {
               const int nu = vlog_ranges(decl);
               if (skip < nu)
                  return vlog_range(decl, skip);
               skip -= nu;
               break;
            }
         default:
            return NULL;
         }

         vlog_node_t dt = vlog_get_type(decl);
         while (dt != NULL) {
            if (vlog_kind(dt) == V_ENUM_DECL) {
               const int nr = vlog_ranges(dt);
               if (skip < nr)
                  return vlog_range(dt, skip);
               skip -= nr;
               vlog_node_t next = vlog_has_type(dt)
                  ? vlog_get_type(vlog_type(dt)) : NULL;
               if (next == dt)
                  return NULL;
               dt = next;
               continue;
            }

            if (vlog_kind(dt) != V_DATA_TYPE)
               return NULL;

            switch (vlog_subkind(dt)) {
            case DT_DYNARRAY:
            case DT_QUEUE:
            case DT_ASSOC:
            case DT_STRING:
               {
                  // Unsized dynamic/queue/assoc/string dimensions do not have
                  // a fixed declared range (e.g. a queue slice Q[a:b] with
                  // a > b yields an empty queue per IEEE 1800-2017 7.10.1),
                  // and must not fall through to the element type's range.
                  const int nr = vlog_ranges(dt);
                  if (skip == 0)
                     return nr > 0 ? vlog_range(dt, 0) : NULL;
                  skip--;
                  break;
               }
            default:
               {
                  const int nr = vlog_ranges(dt);
                  if (skip < nr)
                     return vlog_range(dt, skip);
                  skip -= nr;
                  break;
               }
            }

            vlog_node_t next = vlog_has_type(dt)
               ? vlog_get_type(vlog_type(dt)) : NULL;
            if (next == dt)
               return NULL;
            dt = next;
         }
         return NULL;
      }
   default:
      return NULL;
   }
}

static void partsel_check_pre_cb(vlog_node_t v, void *context)
{
   partsel_check_ctx_t *ctx = context;
   const vlog_kind_t kind = vlog_kind(v);

   if (ctx->skip_depth > 0 || kind == V_GEN_BLOCK
       || is_implicit_event(v)
       || hset_contains(ctx->dead, v)) {
      ctx->skip_depth++;
      return;
   }

   switch (kind) {
   case V_IF:
      fold_mark_dead_if(v, ctx);
      break;
   case V_CASE:
      fold_mark_dead_case(v, ctx);
      break;
   case V_COND_EXPR:
      {
         number_t n;
         if (fold_eval_number(vlog_value(v), ctx->fctx, &n)
             && number_is_defined(n))
            hset_insert(ctx->dead,
                        number_truthy(n) ? vlog_right(v) : vlog_left(v));
      }
      break;
   case V_PART_SELECT:
      {
         int64_t lval, rval;
         if (vlog_subkind(v) == V_RANGE_CONST
             && vlog_get_const(vlog_left(v), &lval)
             && vlog_get_const(vlog_right(v), &rval)
             && lval != rval) {
            vlog_node_t dim = fold_partsel_dim(vlog_value(v), 0);
            int64_t dl, dr;
            if (dim != NULL && vlog_subkind(dim) != V_DIM_UNSIZED
                && vlog_subkind(dim) != V_DIM_ASSOC
                && vlog_bounds(dim, &dl, &dr) && dl != dr
                && (lval > rval) != (dl > dr)) {
               if (vlog_subkind(dim) != V_DIM_UNPACKED
                   || !(vlog_flags(dim) & VLOG_F_SIZE_DIM))
                  error_at(vlog_loc(v), "part-select direction "
                           "[%"PRIi64":%"PRIi64"] does not match declared "
                           "range [%"PRIi64":%"PRIi64"]",
                           lval, rval, dl, dr);
            }
         }
      }
      break;
   default:
      break;
   }
}

static void partsel_unmark_cb(vlog_node_t v, void *context)
{
}

static void partsel_check_post_cb(vlog_node_t v, void *context)
{
   partsel_check_ctx_t *ctx = context;
   if (ctx->skip_depth > 0) {
      ctx->skip_depth--;
      // An implicit sensitivity event (always @* / always_comb) shares the
      // expression node with the process body and may be visited before it;
      // advance its visit generation so the live body visit still checks it.
      if (ctx->skip_depth == 0 && is_implicit_event(v))
         vlog_visit(vlog_value(v), partsel_unmark_cb, NULL);
   }
}

static void fold_check_part_selects(vlog_node_t mod, fold_ctx_t *fctx)
{
   // Check deferred parameter-dependent part-select directions after
   // fold_if/fold_case have pruned dead branches, while also skipping
   // statically unreachable arms that were kept in the AST (e.g. inside
   // functions, unique/priority statements, or when fold_preserve_stmts
   // is set).

   fctx->funcdeps = hset_new(4);

   partsel_check_ctx_t ctx = {
      .fctx = fctx,
      .dead = hset_new(32),
   };
   vlog_visit_prepost(mod, partsel_check_pre_cb, partsel_check_post_cb, &ctx);

   hset_free(ctx.dead);
   hset_free(fctx->funcdeps);
   fctx->funcdeps = NULL;
}

void vlog_fold(vlog_node_t mod, mir_context_t *mc, jit_t *j)
{
   fold_ctx_t ctx = {
      .mir = mc,
      .jit = j,
      .mod = mod,
      .defer_typeparams = vlog_kind(mod) == V_MODULE
         || vlog_kind(mod) == V_PROGRAM,
   };

   vlog_lower_const_funcs(mc, mod);

   const int base_errors = error_count();
   do {
      ctx.funcdeps = hset_new(4);
      ctx.retry = false;
      ctx.later = 0;
      ctx.call_later = 0;
      ctx.pending_funcs.count = 0;
      vlog_rewrite(mod, vlog_fold_pre_cb, vlog_fold_post_cb, &ctx);
      if (!ctx.retry && ctx.pending_funcs.count > 0)
         fold_resolve_pending_funcs(&ctx);
      hset_free(ctx.funcdeps);
   } while (ctx.retry && error_count() == base_errors);

   ACLEAR(ctx.stack);
   ACLEAR(ctx.pending_funcs);

   if ((vlog_kind(mod) == V_MODULE || vlog_kind(mod) == V_INST_BODY)
       && error_count() == base_errors)
      fold_check_port_ranges(mod);

   if (vlog_kind(mod) == V_INST_BODY && error_count() == base_errors)
      fold_check_part_selects(mod, &ctx);

   if (vlog_kind(mod) == V_INST_BODY && (vlog_flags(mod) & VLOG_F_GEN_BODY))
      fold_check_gen_body(mod);
}

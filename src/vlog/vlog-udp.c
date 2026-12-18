//
//  Copyright (C) 2023-2026  Nick Gasson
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
#include "mir/mir-node.h"
#include "mir/mir-unit.h"
#include "svsim/svsim.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-number.h"
#include "vlog/vlog-phase.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static mir_value_t vlog_lower_rvalue(mir_unit_t *mu, vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_NUMBER:
      {
         number_t num = vlog_number(v);

         mir_type_t t_logic = mir_vec4_type(mu, 1, false);
         const unsigned bit = number_bit(num, 0);
         return mir_const_vec(mu, t_logic, bit & 1, (bit >> 1) & 1);
      }
   default:
      CANNOT_HANDLE(v);
   }
}

static vlog_node_t vlog_udp_delay(vlog_node_t table)
{
   // The delay of the instance follows the initial statement
   const int nstmts = vlog_stmts(table);
   if (nstmts > 0 && vlog_kind(vlog_stmt(table, nstmts - 1)) == V_DELAY_CONTROL)
      return vlog_stmt(table, nstmts - 1);
   else
      return NULL;
}

static vlog_node_t vlog_udp_initial(vlog_node_t table)
{
   if (vlog_stmts(table) > 0
       && vlog_kind(vlog_stmt(table, 0)) != V_DELAY_CONTROL)
      return vlog_stmt(table, 0);
   else
      return NULL;
}

static int64_t vlog_udp_delay_fs(vlog_node_t v, int64_t ival)
{
   ival = vlog_time_resolve(ival);
   const int64_t scale = VLOG_TIME_UNIT(ival);
   const unsigned log10 = VLOG_TIME_LOG10(ival);

   switch (vlog_kind(v)) {
   case V_NUMBER:
      if (number_is_defined(vlog_number(v))) {
         const int64_t value = number_integer(vlog_number(v));
         if (vlog_flags(v) & VLOG_F_ONESTEP)
            return vlog_time_quantum(log10);
         else if (vlog_flags(v) & VLOG_F_TIMELIT)
            return vlog_round_time(value, log10);
         else
            return value * scale;
      }
      break;
   case V_REAL:
      {
         const int64_t quantum = vlog_time_quantum(log10);
         return llround(vlog_dval(v) * scale / quantum) * quantum;
      }
   default:
      break;
   }

   fatal_at(vlog_loc(v), "sorry, the delay of a UDP instance must be a "
            "constant number");
}

static mir_value_t vlog_udp_after(mir_unit_t *mu, vlog_node_t delay,
                                  mir_value_t result)
{
   // The rise delay applies when the output changes to 1, the fall delay
   // when it changes to 0 and the lesser of the two when it changes to x

   mir_type_t t_time = mir_time_type(mu);
   mir_type_t t_logic = mir_vec4_type(mu, 1, false);

   const int64_t ival = vlog_ival(delay);
   const int64_t rise = vlog_udp_delay_fs(vlog_value(delay), ival);
   if (vlog_params(delay) == 0)
      return mir_const(mu, t_time, rise);

   const int64_t fall = vlog_udp_delay_fs(vlog_param(delay, 0), ival);

   mir_value_t is1 = mir_build_test(
      mu, mir_build_binary(mu, MIR_VEC_CASE_EQ, t_logic, result,
                           mir_const_vec(mu, t_logic, 1, 0)));
   mir_value_t is0 = mir_build_test(
      mu, mir_build_binary(mu, MIR_VEC_CASE_EQ, t_logic, result,
                           mir_const_vec(mu, t_logic, 0, 0)));

   mir_value_t after = mir_const(mu, t_time, MIN(rise, fall));
   after = mir_build_select(mu, t_time, is0, mir_const(mu, t_time, fall),
                            after);
   return mir_build_select(mu, t_time, is1, mir_const(mu, t_time, rise),
                           after);
}

static mir_value_t vlog_udp_cmp(mir_unit_t *mu, mir_value_t left,
                                unsigned sym, const mir_value_t level_map[127])
{
   mir_type_t t_logic = mir_vec4_type(mu, 1, false);

   switch (sym) {
   case 'b':
   case 'B':
      {
         mir_value_t eq0 = mir_build_binary(mu, MIR_VEC_CASE_EQ, t_logic, left,
                                            level_map['0']);
         mir_value_t eq1 = mir_build_binary(mu, MIR_VEC_CASE_EQ, t_logic, left,
                                            level_map['1']);
         mir_value_t test0 = mir_build_test(mu, eq0);
         mir_value_t test1 = mir_build_test(mu, eq1);
         return mir_build_or(mu, test0, test1);
      }
   case '*':
      should_not_reach_here();
   default:
      {
         mir_value_t eq = mir_build_binary(mu, MIR_VEC_CASE_EQ, t_logic, left,
                                           level_map[sym]);
         return mir_build_test(mu, eq);
      }
   }
}

static void vlog_lower_comb_udp(mir_unit_t *mu, vlog_node_t udp)
{
   vlog_node_t table = vlog_stmt(udp, 0);
   assert(vlog_kind(table) == V_UDP_TABLE);

   mir_block_t start_bb = mir_add_block(mu);
   assert(start_bb.id == 1);

   mir_type_t t_offset = mir_offset_type(mu);
   mir_type_t t_logic = mir_vec4_type(mu, 1, false);

   vlog_node_t out_decl = vlog_ref(vlog_port(udp, 0));
   assert(vlog_kind(out_decl) == V_PORT_DECL);
   assert(vlog_subkind(out_decl) == V_PORT_OUTPUT);

   int hops;
   mir_value_t out_var = mir_search_object(mu, out_decl, &hops);
   assert(!mir_is_null(out_var));

   const int nports = vlog_ports(udp);
   mir_value_t *in_vars LOCAL = xmalloc_array(nports - 1, sizeof(mir_value_t));
   for (int i = 1; i < nports; i++) {
      vlog_node_t decl = vlog_ref(vlog_port(udp, i));
      assert(vlog_kind(decl) == V_PORT_DECL);
      assert(vlog_subkind(decl) == V_PORT_INPUT);

      int hops;
      in_vars[i - 1] = mir_search_object(mu, decl, &hops);
      assert(!mir_is_null(in_vars[i - 1]));
   }

   mir_value_t result_var = mir_add_var(mu, t_logic, MIR_NULL_STAMP,
                                        ident_new("result"), MIR_VAR_TEMP);

   // An instance with a delay outputs x until its first update takes
   // effect
   vlog_node_t delay = vlog_udp_delay(table);
   mir_value_t first_var = MIR_NULL_VALUE;
   if (delay != NULL) {
      mir_type_t t_bool = mir_bool_type(mu);
      first_var = mir_add_var(mu, t_bool, MIR_NULL_STAMP,
                              ident_new("first"), 0);
      mir_build_store(mu, first_var, mir_const(mu, t_bool, 1));
   }

   {
      const int nports = vlog_ports(udp);
      for (int i = 0; i < nports; i++) {
         vlog_node_t decl = vlog_ref(vlog_port(udp, i));
         assert(vlog_kind(decl) == V_PORT_DECL);

         int hops;
         mir_value_t var = mir_search_object(mu, decl, &hops);
         assert(!mir_is_null(var));

         mir_value_t upref = mir_build_var_upref(mu, hops, var.id);
         mir_value_t nets = mir_build_load(mu, upref);
         mir_value_t count = mir_const(mu, t_offset, 1);

         if (vlog_subkind(decl) == V_PORT_INPUT)
            mir_build_sched_event(mu, nets, count);
         else
            mir_build_drive_signal(mu, nets, count);
      }

      mir_build_return(mu, MIR_NULL_VALUE);
   }

   mir_set_cursor(mu, start_bb, MIR_APPEND);

   if (!mir_is_null(first_var)) {
      mir_block_t init_bb = mir_add_block(mu);
      mir_block_t eval_bb = mir_add_block(mu);
      mir_build_cond(mu, mir_build_load(mu, first_var), init_bb, eval_bb);

      mir_set_cursor(mu, init_bb, MIR_APPEND);

      mir_value_t upref = mir_build_var_upref(mu, hops, out_var.id);
      mir_value_t out = mir_build_load(mu, upref);
      mir_value_t x = mir_build_unpack(mu, mir_const_vec(mu, t_logic, 1, 1),
                                       ST_STRONG, MIR_NULL_VALUE);
      mir_build_put_driver(mu, out, mir_const(mu, t_offset, 1), x);
      mir_build_store(mu, first_var, mir_const(mu, mir_bool_type(mu), 0));
      mir_build_jump(mu, eval_bb);

      mir_set_cursor(mu, eval_bb, MIR_APPEND);
   }

   mir_block_t wait_bb = mir_add_block(mu);

   mir_build_store(mu, result_var, mir_const_vec(mu, t_logic, 1, 1));

   mir_value_t one = mir_const(mu, t_offset, 1);
   mir_value_t logic0 = mir_const_vec(mu, t_logic, 0, 0);
   mir_value_t logic1 = mir_const_vec(mu, t_logic, 1, 0);
   mir_value_t logicX = mir_const_vec(mu, t_logic, 1, 1);

   mir_value_t level_map[127];
   level_map['0'] = logic0;
   level_map['1'] = logic1;
   level_map['x'] = level_map['X'] = logicX;

   mir_value_t *mem LOCAL = xmalloc_array(nports * 2, sizeof(mir_value_t));
   mir_value_t *in_regs = mem, *in_nets = mem + nports;

   for (int i = 1; i < nports; i++) {
      mir_value_t upref = mir_build_var_upref(mu, hops, in_vars[i - 1].id);
      mir_value_t nets = mir_build_load(mu, upref);
      mir_value_t value = mir_build_load(mu, mir_build_resolved(mu, nets));
      in_regs[i - 1] = mir_build_pack(mu, t_logic, value);
      in_nets[i - 1] = nets;
   }

   mir_block_t test_bb = mir_get_cursor(mu, NULL);

   const int nentries = vlog_params(table);
   for (int i = 0; i < nentries; i++) {
      vlog_node_t entry = vlog_param(table, i);
      assert(vlog_kind(entry) == V_UDP_ENTRY);

      mir_block_t hit_bb = mir_add_block(mu);
      mir_value_t and = MIR_NULL_VALUE;

      int pos = 0;
      for (int j = 0; j < nports - 1; j++) {
         mir_value_t cmp = MIR_NULL_VALUE;
         vlog_node_t sym = vlog_param(entry, pos++);
         assert(vlog_kind(sym) == V_UDP_LEVEL);

         const unsigned val = vlog_ival(sym);
         if (val == '*')
            cmp = mir_build_event_flag(mu, in_nets[j], one);
         else if (val != '?')
            cmp = vlog_udp_cmp(mu, in_regs[j], val, level_map);

         if (mir_is_null(and))
            and = cmp;
         else if (!mir_is_null(cmp))
            and = mir_build_and(mu, and, cmp);
      }

      if (mir_is_null(and))
         mir_build_jump(mu, hit_bb);
      else {
         test_bb = mir_add_block(mu);
         mir_build_cond(mu, and, hit_bb, test_bb);
      }

      mir_set_cursor(mu, hit_bb, MIR_APPEND);

      vlog_node_t sym = vlog_param(entry, pos++);
      assert(vlog_kind(sym) == V_UDP_LEVEL);
      assert(pos == vlog_params(entry));

      mir_value_t drive;
      switch (vlog_ival(sym)) {
      case '0':
      case '1':
      case 'x':
      case 'X':
         drive = level_map[vlog_ival(sym)];
         break;
      case '-':
         // No change, skip assignment to output
         drive = MIR_NULL_VALUE;
         mir_build_wait(mu, start_bb);

         if (mir_is_null(and))
            break;

         mir_set_cursor(mu, test_bb, MIR_APPEND);
         continue;
      default:
         CANNOT_HANDLE(entry);
      }

      mir_build_store(mu, result_var, drive);
      mir_build_jump(mu, wait_bb);

      if (mir_is_null(and))
         break;

      mir_set_cursor(mu, test_bb, MIR_APPEND);
   }

   mir_set_cursor(mu, test_bb, MIR_APPEND);

   if (!mir_block_finished(mu, test_bb)) {
      mir_build_store(mu, result_var, logicX);
      mir_build_jump(mu, wait_bb);
   }

   mir_set_cursor(mu, wait_bb, MIR_APPEND);

   mir_value_t result = mir_build_load(mu, result_var);
   mir_value_t drive =
      mir_build_unpack(mu, result, ST_STRONG, MIR_NULL_VALUE);

   mir_value_t upref = mir_build_var_upref(mu, hops, out_var.id);
   mir_value_t out = mir_build_load(mu, upref);

   if (delay != NULL) {
      mir_value_t after = vlog_udp_after(mu, delay, result);
      mir_build_sched_waveform(mu, out, one, drive, after, after);
   }
   else
      mir_build_put_driver(mu, out, one, drive);

   mir_build_wait(mu, start_bb);

   mir_optimise(mu, MIR_PASS_O1);
}

static void vlog_lower_seq_udp(mir_unit_t *mu, vlog_node_t udp)
{
   vlog_node_t table = vlog_stmt(udp, 0);
   assert(vlog_kind(table) == V_UDP_TABLE);

   mir_block_t start_bb = mir_add_block(mu);
   assert(start_bb.id == 1);

   vlog_node_t out_decl = vlog_ref(vlog_port(udp, 0));
   assert(vlog_kind(out_decl) == V_PORT_DECL);
   assert(vlog_subkind(out_decl) == V_PORT_OUTPUT);

   int hops;
   mir_value_t out_var = mir_search_object(mu, out_decl, &hops);
   assert(!mir_is_null(out_var));

   const int nports = vlog_ports(udp);
   mir_value_t *in_vars LOCAL = xmalloc_array(nports - 1, sizeof(mir_value_t));
   for (int i = 1; i < nports; i++) {
      vlog_node_t decl = vlog_ref(vlog_port(udp, i));
      assert(vlog_kind(decl) == V_PORT_DECL);
      assert(vlog_subkind(decl) == V_PORT_INPUT);

      int hops;
      in_vars[i - 1] = mir_search_object(mu, decl, &hops);
      assert(!mir_is_null(in_vars[i - 1]));
   }

   mir_type_t t_offset = mir_offset_type(mu);
   mir_type_t t_logic = mir_vec4_type(mu, 1, false);

   mir_value_t result_var = mir_add_var(mu, t_logic, MIR_NULL_STAMP,
                                        ident_new("result"), MIR_VAR_TEMP);

   // An edge is a change of an input since the process last ran, not an
   // event in the current delta cycle: the process also runs again in the
   // same cycle when another input changes, as the cells around it update
   // without delta cycles in between, and an edge must not be seen twice
   mir_value_t first_var = mir_add_var(mu, mir_bool_type(mu), MIR_NULL_STAMP,
                                       ident_new("first"), 0);
   mir_value_t *prev_vars LOCAL = xmalloc_array(nports, sizeof(mir_value_t));
   for (int i = 1; i < nports; i++) {
      prev_vars[i - 1] = mir_add_var(mu, t_logic, MIR_NULL_STAMP,
                                     ident_uniq("prev"), 0);
   }

   {
      mir_value_t one = mir_const(mu, t_offset, 1);

      for (int i = 1; i < nports; i++) {
         mir_value_t upref = mir_build_var_upref(mu, hops, in_vars[i - 1].id);
         mir_value_t nets = mir_build_load(mu, upref);
         mir_build_sched_event(mu, nets, one);
      }

      mir_build_store(mu, first_var, mir_const(mu, mir_bool_type(mu), 1));

      vlog_node_t initial = vlog_udp_initial(table);
      if (initial != NULL) {
         mir_value_t upref = mir_build_var_upref(mu, hops, out_var.id);
         mir_value_t out = mir_build_load(mu, upref);
         // The start value of the output, and an event at time zero for
         // anything waiting on it (29.7): like a continuous assignment
         // it changes the output from x
         mir_value_t init = vlog_lower_rvalue(mu, vlog_value(initial));
         mir_build_map_const_event(mu, init, out, one);
      }

      mir_build_return(mu, MIR_NULL_VALUE);
   }

   mir_block_t wait_bb = mir_add_block(mu);

   mir_set_cursor(mu, start_bb, MIR_APPEND);

   mir_build_store(mu, result_var, mir_const_vec(mu, t_logic, 1, 1));

   {
      mir_value_t one = mir_const(mu, t_offset, 1);
      mir_value_t logic0 = mir_const_vec(mu, t_logic, 0, 0);
      mir_value_t logic1 = mir_const_vec(mu, t_logic, 1, 0);
      mir_value_t logicZ = mir_const_vec(mu, t_logic, 0, 1);
      mir_value_t logicX = mir_const_vec(mu, t_logic, 1, 1);

      mir_value_t level_map[127];
      level_map['0'] = logic0;
      level_map['1'] = logic1;
      level_map['x'] = level_map['X'] = logicX;

      mir_value_t *mem LOCAL = xmalloc_array(nports * 2, sizeof(mir_value_t));
      mir_value_t *in_regs = mem, *in_nets = mem + nports;

      for (int i = 1; i < nports; i++) {
         mir_value_t upref = mir_build_var_upref(mu, hops, in_vars[i - 1].id);
         mir_value_t nets = mir_build_load(mu, upref);
         mir_value_t value = mir_build_load(mu, mir_build_resolved(mu, nets));
         mir_value_t packed = mir_build_pack(mu, t_logic, value);
         // IEEE 1800-2017 29.6: z values on UDP inputs are treated as x
         mir_value_t is_z = mir_build_test(
            mu, mir_build_binary(mu, MIR_VEC_CASE_EQ, t_logic, packed, logicZ));
         in_regs[i - 1] = mir_build_select(mu, t_logic, is_z, logicX, packed);
         in_nets[i - 1] = nets;
      }

      // The first run, at time zero, sees no change: the previous values
      // are the current ones
      mir_block_t init_bb = mir_add_block(mu);
      mir_block_t cont_bb = mir_add_block(mu);
      mir_value_t first = mir_build_load(mu, first_var);
      mir_build_cond(mu, first, init_bb, cont_bb);

      mir_set_cursor(mu, init_bb, MIR_APPEND);
      for (int i = 1; i < nports; i++)
         mir_build_store(mu, prev_vars[i - 1], in_regs[i - 1]);

      mir_build_store(mu, first_var, mir_const(mu, mir_bool_type(mu), 0));
      mir_build_jump(mu, cont_bb);

      mir_set_cursor(mu, cont_bb, MIR_APPEND);

      mir_value_t *last_in LOCAL = xmalloc_array(nports, sizeof(mir_value_t));
      mir_value_t *changed_in LOCAL =
         xmalloc_array(nports, sizeof(mir_value_t));
      mir_value_t changed = MIR_NULL_VALUE;
      for (int i = 1; i < nports; i++) {
         last_in[i - 1] = mir_build_load(mu, prev_vars[i - 1]);
         mir_value_t eq = mir_build_binary(mu, MIR_VEC_CASE_EQ, t_logic,
                                           last_in[i - 1], in_regs[i - 1]);
         changed_in[i - 1] = mir_build_not(mu, mir_build_test(mu, eq));
         mir_build_store(mu, prev_vars[i - 1], in_regs[i - 1]);
         changed = mir_is_null(changed)
            ? changed_in[i - 1] : mir_build_or(mu, changed, changed_in[i - 1]);
      }

      mir_block_t test_bb = cont_bb;

      // An input going from z to x is no change once z is treated as x
      // (29.6): the table is not evaluated again, which also makes the
      // result independent of a glitch value the input may take in the
      // same time step.  The first run at time zero evaluates the level
      // entries.  With an initial statement the output keeps that value
      // until an input changes, so the first run is idle too
      if (!mir_is_null(changed)) {
         mir_block_t idle_bb = mir_add_block(mu);
         test_bb = mir_add_block(mu);
         mir_value_t run = changed;
         if (vlog_udp_initial(table) == NULL)
            run = mir_build_or(mu, changed, first);
         mir_build_cond(mu, run, test_bb, idle_bb);

         mir_set_cursor(mu, idle_bb, MIR_APPEND);
         mir_build_wait(mu, start_bb);

         mir_set_cursor(mu, test_bb, MIR_APPEND);
      }

      const int nentries = vlog_params(table);
      for (int i = 0; i < nentries; i++) {
         vlog_node_t entry = vlog_param(table, i);
         assert(vlog_kind(entry) == V_UDP_ENTRY);

         mir_block_t hit_bb = mir_add_block(mu);
         mir_value_t and = MIR_NULL_VALUE;

         int pos = 0;
         for (int j = 0; j < nports - 1; j++) {
            mir_value_t cmp = MIR_NULL_VALUE;
            vlog_node_t sym = vlog_param(entry, pos++);
            switch (vlog_kind(sym)) {
            case V_UDP_LEVEL:
               {
                  const unsigned val = vlog_ival(sym);
                  if (val == '*')
                     cmp = changed_in[j];
                  else if (val != '?')
                     cmp = vlog_udp_cmp(mu, in_regs[j], val, level_map);
               }
               break;

            case V_UDP_EDGE:
               {
                  const unsigned left = vlog_ival(vlog_left(sym));
                  const unsigned right = vlog_ival(vlog_right(sym));

                  cmp = changed_in[j];

                  if (left != '?') {
                     mir_value_t eq = vlog_udp_cmp(mu, last_in[j], left,
                                                   level_map);
                     cmp = mir_build_and(mu, cmp, eq);
                  }

                  if (right != '?') {
                     mir_value_t eq = vlog_udp_cmp(mu, in_regs[j], right,
                                                   level_map);
                     cmp = mir_build_and(mu, cmp, eq);
                  }
               }
               break;

            default:
               CANNOT_HANDLE(entry);
            }

            if (mir_is_null(and))
               and = cmp;
            else if (!mir_is_null(cmp))
               and = mir_build_and(mu, and, cmp);
         }

         mir_value_t upref = mir_build_var_upref(mu, hops, out_var.id);
         mir_value_t out = mir_build_load(mu, upref);
         mir_value_t resolved = mir_build_resolved(mu, out);
         mir_value_t cur = mir_build_load(mu, resolved);
         mir_value_t packed = mir_build_pack(mu, t_logic, cur);

         vlog_node_t isym = vlog_param(entry, pos++);
         assert(vlog_kind(isym) == V_UDP_LEVEL);

         mir_value_t cmp = MIR_NULL_VALUE;
         switch (vlog_ival(isym)) {
         case '0':
         case '1':
         case 'x':
         case 'X':
         case 'b':
         case 'B':
            cmp = vlog_udp_cmp(mu, packed, vlog_ival(isym), level_map);
            break;
         case '?':
            break;
         default:
            CANNOT_HANDLE(isym);
         }

         if (mir_is_null(and))
            and = cmp;
         else if (!mir_is_null(cmp))
            and = mir_build_and(mu, and, cmp);

         if (mir_is_null(and))
            mir_build_jump(mu, hit_bb);
         else {
            test_bb = mir_add_block(mu);
            mir_build_cond(mu, and, hit_bb, test_bb);
         }

         mir_set_cursor(mu, hit_bb, MIR_APPEND);

         vlog_node_t osym = vlog_param(entry, pos++);
         assert(vlog_kind(osym) == V_UDP_LEVEL);
         assert(pos == vlog_params(entry));

         mir_value_t drive;
         switch (vlog_ival(osym)) {
         case '0':
         case '1':
         case 'x':
         case 'X':
            drive = level_map[vlog_ival(osym)];
            break;
         case '-':
            // No change, skip assignment to output
            drive = MIR_NULL_VALUE;
            mir_build_wait(mu, start_bb);
            if (mir_is_null(and))
               break;

            mir_set_cursor(mu, test_bb, MIR_APPEND);
            continue;
         default:
            CANNOT_HANDLE(entry);
         }

         mir_build_store(mu, result_var, drive);
         mir_build_jump(mu, wait_bb);

         if (mir_is_null(and))
            break;

         mir_set_cursor(mu, test_bb, MIR_APPEND);
      }

      mir_set_cursor(mu, test_bb, MIR_APPEND);

      if (!mir_block_finished(mu, test_bb)) {
         mir_build_store(mu, result_var, logicX);
         mir_build_jump(mu, wait_bb);
      }

      mir_set_cursor(mu, wait_bb, MIR_APPEND);

      mir_value_t result = mir_build_load(mu, result_var);
      mir_value_t drive = mir_build_unpack(mu, result, 0, MIR_NULL_VALUE);

      mir_value_t upref = mir_build_var_upref(mu, hops, out_var.id);
      mir_value_t out = mir_build_load(mu, upref);
      vlog_node_t delay = vlog_udp_delay(table);
      if (delay != NULL) {
         mir_value_t after = vlog_udp_after(mu, delay, result);
         mir_build_sched_deposit(mu, out, one, drive, after);
      }
      else
         mir_build_deposit_signal(mu, out, one, drive);

      mir_build_wait(mu, start_bb);
   }

   mir_optimise(mu, MIR_PASS_O0);
}

void vlog_lower_udp(mir_unit_t *mu, object_t *obj)
{
   vlog_node_t body = vlog_from_object(obj);
   assert(vlog_kind(body) == V_INST_BODY);

   vlog_node_t table = vlog_stmt(body, 0);
   assert(vlog_kind(table) == V_UDP_TABLE);

   if (vlog_subkind(table) == V_UDP_SEQ)
      vlog_lower_seq_udp(mu, body);
   else
      vlog_lower_comb_udp(mu, body);
}

////////////////////////////////////////////////////////////////////////////
// Combinational tables evaluated by svsim (--sv-engine=fast)
//
// A combinational table with no delay whose entries hold only level
// symbols gives a value that depends on the input values alone: svsim
// runs it as a continuous assignment of that value to the output.  The
// value is computed as vlog_lower_comb_udp computes it: the first entry
// that matches the inputs (compared with ===) gives the output, x when
// none does.

static bool vlog_udp_level_sym(unsigned sym, bool output)
{
   switch (sym) {
   case '0':
   case '1':
   case 'x':
   case 'X':
      return true;
   case '?':
      return !output;
   default:
      return false;
   }
}

static bool vlog_udp_seq_level_sym(unsigned sym)
{
   switch (sym) {
   case '0':
   case '1':
   case 'x':
   case 'X':
   case '?':
   case 'b':
   case 'B':
      return true;
   default:
      return false;
   }
}

static bool vlog_udp_seq_next_sym(unsigned sym)
{
   switch (sym) {
   case '0':
   case '1':
   case 'x':
   case 'X':
   case '-':
      return true;
   default:
      return false;
   }
}

bool vlog_udp_is_seq(vlog_node_t body)
{
   if (vlog_kind(body) != V_INST_BODY || vlog_stmts(body) != 1)
      return false;
   vlog_node_t table = vlog_stmt(body, 0);
   return vlog_kind(table) == V_UDP_TABLE && vlog_subkind(table) == V_UDP_SEQ;
}

bool vlog_udp_svsim_ok(vlog_node_t body)
{
   if (vlog_kind(body) != V_INST_BODY || vlog_stmts(body) != 1)
      return false;

   vlog_node_t table = vlog_stmt(body, 0);
   if (vlog_kind(table) != V_UDP_TABLE)
      return false;

   const int nports = vlog_ports(body);
   if (vlog_subkind(table) == V_UDP_COMB) {
      if (vlog_stmts(table) > 0)
         return false;   // Delay or initial value

      if (nports < 2 || nports - 1 > VLOG_UDP_SVSIM_MAX_INPUTS)
         return false;

      const int nentries = vlog_params(table);
      for (int i = 0; i < nentries; i++) {
         vlog_node_t entry = vlog_param(table, i);
         if (vlog_kind(entry) != V_UDP_ENTRY || vlog_params(entry) != nports)
            return false;
         for (int j = 0; j < nports; j++) {
            vlog_node_t sym = vlog_param(entry, j);
            if (vlog_kind(sym) != V_UDP_LEVEL
                || !vlog_udp_level_sym(vlog_ival(sym), j == nports - 1))
               return false;
         }
      }

      return true;
   }

   if (vlog_subkind(table) != V_UDP_SEQ)
      return false;

   if (vlog_udp_delay(table) != NULL)
      return false;

   vlog_node_t initial = vlog_udp_initial(table);
   if (initial != NULL
       && (!vlog_has_value(initial)
           || vlog_kind(vlog_value(initial)) != V_NUMBER))
      return false;

   const int nins = nports - 1;
   if (nins < 1 || nins > VLOG_UDP_SEQ_MAX_INPUTS)
      return false;

   const int nentries = vlog_params(table);
   for (int i = 0; i < nentries; i++) {
      vlog_node_t entry = vlog_param(table, i);
      if (vlog_kind(entry) != V_UDP_ENTRY || vlog_params(entry) != nports + 1)
         return false;

      int nedges = 0;
      for (int j = 0; j < nins; j++) {
         vlog_node_t sym = vlog_param(entry, j);
         switch (vlog_kind(sym)) {
         case V_UDP_LEVEL:
            if (vlog_ival(sym) == '*')
               nedges++;
            else if (!vlog_udp_seq_level_sym(vlog_ival(sym)))
               return false;
            break;
         case V_UDP_EDGE:
            nedges++;
            if (vlog_kind(vlog_left(sym)) != V_UDP_LEVEL
                || vlog_kind(vlog_right(sym)) != V_UDP_LEVEL
                || !vlog_udp_seq_level_sym(vlog_ival(vlog_left(sym)))
                || !vlog_udp_seq_level_sym(vlog_ival(vlog_right(sym))))
               return false;
            break;
         default:
            return false;
         }
      }
      if (nedges > 1)
         return false;

      vlog_node_t isym = vlog_param(entry, nins);
      vlog_node_t osym = vlog_param(entry, nins + 1);
      if (vlog_kind(isym) != V_UDP_LEVEL
          || !vlog_udp_seq_level_sym(vlog_ival(isym))
          || vlog_kind(osym) != V_UDP_LEVEL
          || !vlog_udp_seq_next_sym(vlog_ival(osym)))
         return false;
   }

   return true;
}

static uint8_t vlog_udp_allow_mask(unsigned sym)
{
   switch (sym) {
   case '0':           return (1u << 0);
   case '1':           return (1u << 1);
   case 'x': case 'X': return (1u << 3);
   case 'b': case 'B': return (1u << 0) | (1u << 1);
   case '?':           return (1u << 0) | (1u << 1) | (1u << 3);
   default:            should_not_reach_here();
   }
}

uint32_t vlog_udp_svsim_seq_inputs_used(vlog_node_t body)
{
   assert(vlog_udp_is_seq(body));
   vlog_node_t table = vlog_stmt(body, 0);
   const int nins = vlog_ports(body) - 1;
   const int nentries = vlog_params(table);

   uint32_t used = 0;
   for (int i = 0; i < nentries; i++) {
      vlog_node_t entry = vlog_param(table, i);
      for (int j = 0; j < nins; j++) {
         vlog_node_t sym = vlog_param(entry, j);
         if (vlog_kind(sym) == V_UDP_EDGE || vlog_ival(sym) != '?')
            used |= UINT32_C(1) << j;
      }
   }

   return used != 0 ? used : 1u;
}

uint32_t vlog_udp_svsim_seq_encode(vlog_node_t body, svsim_seq_row_t *rows,
                                   bool *has_init, uint8_t *init_val,
                                   bool *has_level_row)
{
   assert(vlog_udp_is_seq(body));
   vlog_node_t table = vlog_stmt(body, 0);
   const int nins = vlog_ports(body) - 1;
   const int nentries = vlog_params(table);

   if (has_init != NULL) {
      vlog_node_t initial = vlog_udp_initial(table);
      *has_init = (initial != NULL);
      if (init_val != NULL) {
         if (initial != NULL) {
            number_t num = vlog_number(vlog_value(initial));
            const unsigned bit = number_bit(num, 0) & 3u;
            *init_val = (uint8_t)(bit | ((bit & 2u) >> 1));
         }
         else
            *init_val = SVSIM_SEQ_VAL_X;
      }
   }

   if (rows == NULL)
      return (uint32_t)nentries;

   bool any_level = false;
   for (int i = 0; i < nentries; i++) {
      vlog_node_t entry = vlog_param(table, i);
      svsim_seq_row_t r = {};

      for (int j = 0; j < nins; j++) {
         vlog_node_t sym = vlog_param(entry, j);
         if (vlog_kind(sym) == V_UDP_LEVEL) {
            const unsigned val = vlog_ival(sym);
            if (val == '*')
               r.edge_col_mask |= UINT64_C(0xF) << (4 * j);
            else {
               const uint64_t rej = (~vlog_udp_allow_mask(val)) & 0xFu;
               r.cur_reject |= rej << (4 * j);
            }
         }
         else {
            assert(vlog_kind(sym) == V_UDP_EDGE);
            const unsigned left = vlog_ival(vlog_left(sym));
            const unsigned right = vlog_ival(vlog_right(sym));
            const uint64_t prej = (~vlog_udp_allow_mask(left)) & 0xFu;
            const uint64_t crej = (~vlog_udp_allow_mask(right)) & 0xFu;
            r.prev_reject |= prej << (4 * j);
            r.cur_reject |= crej << (4 * j);
            r.edge_col_mask |= UINT64_C(0xF) << (4 * j);
         }
      }

      if (r.edge_col_mask == 0)
         any_level = true;

      r.q_allow = vlog_udp_allow_mask(vlog_ival(vlog_param(entry, nins)));

      switch (vlog_ival(vlog_param(entry, nins + 1))) {
      case '0':           r.next_val = SVSIM_SEQ_VAL_0;    break;
      case '1':           r.next_val = SVSIM_SEQ_VAL_1;    break;
      case 'x': case 'X': r.next_val = SVSIM_SEQ_VAL_X;    break;
      case '-':           r.next_val = SVSIM_SEQ_VAL_HOLD; break;
      default:            should_not_reach_here();
      }

      rows[i] = r;
   }

   if (has_level_row != NULL)
      *has_level_row = any_level;

   return (uint32_t)nentries;
}

void vlog_udp_svsim_masks(vlog_node_t body, uint64_t *ones, uint64_t *unknown)
{
   // The output for each combination of 0 and 1 inputs: bit k of the
   // ONES (UNKNOWN) word array is set when it is 1 (x) for the inputs
   // whose bit i is bit i of k, input i being port i + 1.  The arrays have
   // VLOG_UDP_SVSIM_WORDS(inputs) words.
   vlog_node_t table = vlog_stmt(body, 0);
   const int nins = vlog_ports(body) - 1;
   const int nentries = vlog_params(table);
   assert(nins <= VLOG_UDP_SVSIM_MAX_INPUTS);

   const unsigned nwords = VLOG_UDP_SVSIM_WORDS(nins);
   memset(ones, 0, nwords * sizeof(uint64_t));
   memset(unknown, 0, nwords * sizeof(uint64_t));

   for (uint64_t k = 0; k < (UINT64_C(1) << nins); k++) {
      unsigned out = 'x';
      for (int i = 0; i < nentries; i++) {
         vlog_node_t entry = vlog_param(table, i);
         bool match = true;
         for (int j = 0; j < nins && match; j++) {
            const unsigned sym = vlog_ival(vlog_param(entry, j));
            const unsigned bit = (k >> j) & 1;
            match = sym == '?' || sym == (bit ? '1' : '0');
         }
         if (match) {
            out = vlog_ival(vlog_param(entry, nins));
            break;
         }
      }
      if (out == '1')
         ones[k / 64] |= UINT64_C(1) << (k % 64);
      else if (out != '0')
         unknown[k / 64] |= UINT64_C(1) << (k % 64);
   }
}

mir_value_t vlog_udp_svsim_value(mir_unit_t *mu, vlog_node_t body,
                                 const mir_value_t *ins)
{
   // Exact value for inputs which may be unknown: the entries in order
   vlog_node_t table = vlog_stmt(body, 0);
   const int nins = vlog_ports(body) - 1;
   const int nentries = vlog_params(table);

   mir_type_t t_logic = mir_vec4_type(mu, 1, false);
   mir_value_t level_map[127];
   level_map['0'] = mir_const_vec(mu, t_logic, 0, 0);
   level_map['1'] = mir_const_vec(mu, t_logic, 1, 0);
   level_map['x'] = level_map['X'] = mir_const_vec(mu, t_logic, 1, 1);

   mir_value_t result = mir_add_var(mu, t_logic, MIR_NULL_STAMP,
                                    ident_uniq("udp_result"), MIR_VAR_TEMP);
   mir_block_t done_bb = mir_add_block(mu);

   for (int i = 0; i < nentries; i++) {
      vlog_node_t entry = vlog_param(table, i);
      mir_value_t and = MIR_NULL_VALUE;
      for (int j = 0; j < nins; j++) {
         const unsigned sym = vlog_ival(vlog_param(entry, j));
         if (sym == '?')
            continue;
         mir_value_t cmp = vlog_udp_cmp(mu, ins[j], sym, level_map);
         and = mir_is_null(and) ? cmp : mir_build_and(mu, and, cmp);
      }

      const unsigned out = vlog_ival(vlog_param(entry, nins));
      if (mir_is_null(and)) {
         mir_build_store(mu, result, level_map[out]);
         mir_build_jump(mu, done_bb);
         mir_set_cursor(mu, done_bb, MIR_APPEND);
         return mir_build_load(mu, result);
      }

      mir_block_t hit_bb = mir_add_block(mu);
      mir_block_t next_bb = mir_add_block(mu);
      mir_build_cond(mu, and, hit_bb, next_bb);

      mir_set_cursor(mu, hit_bb, MIR_APPEND);
      mir_build_store(mu, result, level_map[out]);
      mir_build_jump(mu, done_bb);

      mir_set_cursor(mu, next_bb, MIR_APPEND);
   }

   mir_build_store(mu, result, level_map['x']);
   mir_build_jump(mu, done_bb);

   mir_set_cursor(mu, done_bb, MIR_APPEND);
   return mir_build_load(mu, result);
}

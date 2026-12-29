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
#include "option.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-number.h"
#include "object.h"

#include <string.h>
#include <inttypes.h>
#include <stdlib.h>

STATIC_ASSERT(V_LAST_NODE_KIND < 256);

static const imask_t has_map[V_LAST_NODE_KIND] = {
   // V_MODULE
   (I_IDENT | I_PORTS | I_STMTS | I_DECLS | I_IDENT2 | I_FLAGS | I_IVAL
    | I_PRAGMAS),

   // V_PORT_DECL
   (I_IDENT | I_SUBKIND | I_IDENT2 | I_REF | I_RANGES | I_TYPE | I_VALUE
    | I_PRAGMAS | I_FLAGS),

   // V_REF
   (I_IDENT | I_REF),

   // V_ALWAYS
   (I_IDENT | I_SUBKIND | I_STMTS),

   // V_TIMING
   (I_VALUE | I_STMTS),

   // V_NBASSIGN
   (I_TARGET | I_VALUE | I_DELAY),

   // V_EVENT
   (I_SUBKIND | I_VALUE | I_LEFT),

   // V_INITIAL
   (I_IDENT | I_STMTS),

   // V_SEQ_BLOCK
   (I_IDENT | I_DECLS | I_STMTS | I_FLAGS),

   // V_SYS_TCALL
   (I_IDENT | I_PARAMS | I_SUBKIND | I_IVAL | I_FLAGS),

   // V_STRING
   (I_NUMBER),

   // V_NUMBER
   (I_NUMBER | I_FLAGS),

   // V_NET_DECL
   (I_IDENT | I_SUBKIND | I_TYPE | I_RANGES | I_VALUE | I_DELAY | I_PARAMS
    | I_PRAGMAS | I_FLAGS),

   // V_ASSIGN
   (I_TARGET | I_VALUE | I_IDENT | I_DELAY | I_PARAMS | I_FLAGS),

   // V_DIMENSION
   (I_SUBKIND | I_LEFT | I_RIGHT | I_FLAGS),

   // V_IF
   (I_CONDS | I_FLAGS),

   // V_COND
   (I_VALUE | I_STMTS),

   // V_VAR_DECL
   (I_IDENT | I_TYPE | I_RANGES | I_VALUE | I_FLAGS | I_IDENT2 | I_REF
    | I_PRAGMAS),

   // V_DELAY_CONTROL
   (I_VALUE | I_IVAL | I_PARAMS),

   // V_BINARY
   (I_LEFT | I_RIGHT | I_SUBKIND),

   // V_BASSIGN
   (I_TARGET | I_VALUE | I_DELAY),

   // V_UNARY
   (I_VALUE | I_SUBKIND),

   // V_GATE_INST
   (I_SUBKIND | I_PARAMS | I_IDENT | I_REF | I_TARGET | I_DELAY),

   // V_STRENGTH
   (I_SUBKIND),

   // V_MOD_INST
   (I_IDENT | I_PARAMS | I_RANGES | I_IVAL),

   // V_BIT_SELECT
   (I_VALUE | I_PARAMS),

   // V_SYS_FCALL
   (I_IDENT | I_PARAMS | I_SUBKIND | I_IVAL | I_FLAGS),

   // V_FOREVER
   (I_STMTS),

   // V_SPECIFY
   (I_DECLS | I_STMTS),

   // V_PRIMITIVE
   (I_IDENT | I_IDENT2 | I_PORTS | I_DECLS | I_STMTS),

   // V_UDP_TABLE
   (I_IDENT | I_PARAMS | I_SUBKIND | I_STMTS),

   // V_UDP_ENTRY
   (I_PARAMS),

   // V_DATA_TYPE
   (I_SUBKIND | I_RANGES | I_FLAGS | I_TYPE | I_REF | I_IDENT | I_PARAMS),

   // V_TYPE_DECL
   (I_IDENT | I_IDENT2 | I_TYPE | I_FLAGS | I_REF),

   // V_ENUM_DECL
   (I_IDENT | I_TYPE | I_RANGES | I_DECLS),

   // V_ENUM_NAME
   (I_IDENT | I_TYPE | I_VALUE),

   // V_UNION_DECL
   (I_IDENT | I_DECLS | I_FLAGS),

   // V_STRUCT_DECL
   (I_IDENT | I_DECLS | I_FLAGS),

   // V_EVENT_CONTROL
   (I_PARAMS | I_VALUE | I_FLAGS),

   // V_EMPTY
   (0),

   // V_REPEAT
   (I_VALUE | I_STMTS),

   // V_WHILE
   (I_VALUE | I_STMTS),

   // V_DO_WHILE
   (I_VALUE | I_STMTS),

   // V_TASK_DECL
   (I_IDENT | I_IDENT2 | I_IDENT3 | I_STMTS | I_DECLS | I_PORTS | I_FLAGS
    | I_REF),

   // V_FUNC_DECL
   (I_IDENT | I_IDENT2 | I_IDENT3 | I_STMTS | I_DECLS | I_TYPE | I_PORTS
    | I_FLAGS | I_REF),

   // V_WAIT
   (I_VALUE | I_STMTS),

   // V_PARAM_DECL
   (I_IDENT | I_VALUE | I_TYPE | I_RANGES),

   // V_COND_EXPR
   (I_VALUE | I_LEFT | I_RIGHT),

   // V_REAL
   (I_DVAL),

   // V_CONCAT
   (I_PARAMS | I_VALUE),

   // V_FOR_LOOP
   (I_LEFT | I_VALUE | I_RIGHT | I_STMTS),

   // V_FOR_INIT
   (I_DECLS | I_STMTS),

   // V_FOR_STEP
   (I_STMTS),

   // V_PREFIX
   (I_TARGET | I_SUBKIND),

   // V_POSTFIX
   (I_TARGET | I_SUBKIND),

   // V_LOCALPARAM
   (I_IDENT | I_VALUE | I_TYPE | I_RANGES | I_FLAGS),

   // V_CASE
   (I_SUBKIND | I_VALUE | I_STMTS | I_FLAGS),

   // V_CASE_ITEM
   (I_PARAMS | I_STMTS),

   // V_INST_LIST
   (I_PARAMS | I_STMTS | I_IDENT | I_FLAGS),

   // V_PARAM_ASSIGN
   (I_IDENT | I_VALUE),

   // V_INST_BODY
   (I_IDENT | I_IDENT2 | I_PORTS | I_STMTS | I_DECLS | I_FLAGS | I_IVAL
    | I_PRAGMAS),

   // V_PORT_CONN
   (I_IDENT | I_VALUE | I_REF | I_FLAGS),

   // V_PART_SELECT
   (I_SUBKIND | I_VALUE | I_LEFT | I_RIGHT),

   // V_IF_GENERATE
   (I_CONDS),

   // V_EVENT_TRIGGER
   (I_IDENT | I_VALUE | I_SUBKIND | I_DELAY),

   // V_USER_FCALL
   (I_IDENT | I_REF | I_PARAMS),

   // V_UDP_LEVEL
   (I_SUBKIND | I_IVAL),

   // V_UDP_EDGE
   (I_SUBKIND | I_LEFT | I_RIGHT),

   // V_SPECPARAM
   (I_IDENT | I_VALUE),

   // V_FORK
   (I_IDENT | I_DECLS | I_STMTS | I_SUBKIND | I_FLAGS),

   // V_ATTR_INST
   (I_IDENT | I_IDENT2),

   // V_USER_TCALL
   (I_IDENT | I_REF | I_PARAMS),

   // V_VOID_CALL
   (I_VALUE),

   // V_GENVAR_DECL
   (I_IDENT | I_TYPE),

   // V_FOR_GENERATE
   (I_LEFT | I_VALUE | I_RIGHT | I_STMTS),

   // V_DEASSIGN
   (I_TARGET),

   // V_FORCE
   (I_TARGET | I_VALUE),

   // V_RELEASE
   (I_TARGET | I_VALUE),

   // V_DISABLE
   (I_IDENT | I_VALUE | I_REF),

   // V_HIER_REF
   (I_IDENT | I_VALUE | I_REF | I_FLAGS),

   // V_TF_PORT_DECL
   (I_IDENT | I_SUBKIND | I_RANGES | I_TYPE | I_VALUE | I_REF | I_FLAGS),

   // V_RETURN
   (I_REF | I_VALUE),

   // V_OP_ASSIGN
   (I_TARGET | I_SUBKIND | I_VALUE),

   // V_MEMBER_REF
   (I_VALUE | I_IDENT | I_REF),

   // V_PACKAGE
   (I_DECLS | I_IDENT | I_IDENT2 | I_IVAL),

   // V_MIN_TYP_MAX
   (I_LEFT | I_VALUE | I_RIGHT),

   // V_PROGRAM
   (I_IDENT | I_STMTS | I_DECLS | I_IDENT2 | I_PORTS | I_IVAL),

   // V_CLASS_DECL
   (I_IDENT | I_IDENT2 | I_DECLS | I_FLAGS | I_REF | I_PARAMS),

   // V_NULL
   (I_TYPE),

   // V_CLASS_NEW
   (I_TYPE | I_PARAMS | I_VALUE),

   // V_DYNAMIC_NEW
   (I_TYPE | I_LEFT | I_VALUE),

   // V_CONSTRUCTOR
   (I_IDENT | I_IDENT2 | I_PARAMS | I_STMTS | I_DECLS | I_REF | I_FLAGS),

   // V_SUPER_CALL
   (I_PARAMS | I_REF),

   // V_IMPORT_DECL
   (I_REF | I_IDENT | I_FLAGS),

   // V_NAMESPACE
   (I_DECLS | I_IDENT),

   // V_DEFPARAM
   (I_TARGET | I_VALUE),

   // V_PORT_MAP
   (I_IDENT | I_REF | I_VALUE | I_PARAMS | I_SUBKIND),

   // V_FINAL
   (I_IDENT | I_STMTS),

   // V_LOCAL_DECL
   (I_IDENT | I_TYPE | I_RANGES | I_VALUE | I_FLAGS),

   // V_GEN_BLOCK
   (I_IDENT | I_DECLS | I_STMTS),

   // V_METHOD_CALL
   (I_IDENT | I_VALUE | I_REF | I_SUBKIND | I_PARAMS | I_STMTS),

   // V_MOD_REF
   (I_IDENT | I_PARAMS | I_VALUE | I_REF),

   // V_ASSERT
   (I_IDENT | I_VALUE | I_CONDS | I_SUBKIND),

   // V_ASSUME
   (I_IDENT | I_VALUE | I_CONDS | I_SUBKIND),

   // V_COVER
   (I_IDENT | I_VALUE | I_CONDS | I_SUBKIND),

   // V_PATTERN_EXPR
   (I_TYPE | I_PARAMS),

   // V_PATTERN_ITEM
   (I_LEFT | I_RIGHT | I_SUBKIND),

   // V_CAST
   (I_SUBKIND | I_LEFT | I_VALUE | I_TYPE),

   // V_TCHECK
   (I_SUBKIND | I_PARAMS | I_IVAL | I_LEFT | I_RIGHT),

   // V_TCHECK_EVENT
   (I_PARAMS),

   // V_THIS
   (I_TYPE | I_FLAGS),

   // V_DOLLAR
   (I_FLAGS),

   // V_LOOP_JUMP
   (I_SUBKIND),

   // V_FORK_CTRL
   (I_SUBKIND),

   // V_CONSTRAINT
   (I_IDENT | I_STMTS | I_FLAGS | I_REF),

   // V_CONS_EXPR
   (I_VALUE | I_FLAGS),

   // V_CONS_IMPLY
   (I_VALUE | I_STMTS),

   // V_CONS_IF
   (I_VALUE | I_LEFT | I_RIGHT),

   // V_CONS_BLOCK
   (I_STMTS),

   // V_CONS_FOREACH
   (I_VALUE | I_DECLS | I_STMTS),

   // V_CONS_UNIQUE
   (I_PARAMS),

   // V_CONS_SOLVE
   (I_LEFT | I_RIGHT),

   // V_INSIDE
   (I_VALUE | I_PARAMS),

   // V_INSIDE_RANGE
   (I_LEFT | I_RIGHT),

   // V_DIST
   (I_VALUE | I_PARAMS),

   // V_DIST_ITEM
   (I_LEFT | I_RIGHT | I_DELAY | I_SUBKIND),

   // V_STD_RANDOMIZE
   (I_PARAMS | I_STMTS),

   // V_RANDCASE
   (I_STMTS),

   // V_RANDCASE_ITEM
   (I_VALUE | I_STMTS),

   // V_STREAM
   (I_SUBKIND | I_VALUE | I_PARAMS),

   // V_NAMED_ARG
   (I_IDENT | I_VALUE),

   // V_MODPORT
   (I_IDENT | I_DECLS),

   // V_IFACE_PORT
   (I_IDENT | I_IDENT2 | I_SUBKIND | I_REF | I_RANGES),

   // V_MODPORT_PORT
   (I_IDENT | I_SUBKIND | I_VALUE),

   // V_MATCHES
   (I_VALUE | I_DECLS | I_LEFT | I_SUBKIND),

   // V_MATCH_PAT
   (I_SUBKIND | I_VALUE | I_REF | I_PARAMS | I_TYPE),

   // V_SVA_OP
   (I_SUBKIND | I_PARAMS | I_LEFT | I_RIGHT | I_VALUE),

   // V_SVA_DECL
   (I_IDENT | I_SUBKIND | I_PORTS | I_DECLS | I_VALUE),

   // V_PROP_SPEC
   (I_VALUE | I_TARGET | I_LEFT),

   // V_EXPECT
   (I_VALUE | I_CONDS),

   // V_BIND
   (I_IDENT | I_IDENT2 | I_STMTS | I_DECLS | I_PARAMS),

   // V_DPI_EXPORT
   (I_IDENT | I_IDENT3),

   // V_CONFIG
   (I_IDENT | I_IDENT2 | I_DECLS | I_STMTS | I_PARAMS),

   // V_CONFIG_RULE
   (I_SUBKIND | I_IDENT | I_IDENT2 | I_PARAMS),

   // V_FOREACH
   (I_VALUE | I_DECLS | I_STMTS),

   // V_PATH
   (I_SUBKIND | I_PARAMS | I_DECLS | I_STMTS | I_VALUE | I_IVAL),
};

static const char *kind_text_map[V_LAST_NODE_KIND] = {
   "V_MODULE",        "V_PORT_DECL",    "V_REF",           "V_ALWAYS",
   "V_TIMING",        "V_NBASSIGN",     "V_EVENT",         "V_INITIAL",
   "V_SEQ_BLOCK",     "V_SYS_TCALL",    "V_STRING",        "V_NUMBER",
   "V_NET_DECL",      "V_ASSIGN",       "V_DIMENSION",     "V_IF",
   "V_COND",          "V_VAR_DECL",     "V_DELAY_CONTROL", "V_BINARY",
   "V_BASSIGN",       "V_UNARY",        "V_GATE_INST",     "V_STRENGTH",
   "V_MOD_INST",      "V_BIT_SELECT",   "V_SYS_FCALL",     "V_FOREVER",
   "V_SPECIFY",       "V_PRIMITIVE",    "V_UDP_TABLE",     "V_UDP_ENTRY",
   "V_DATA_TYPE",     "V_TYPE_DECL",    "V_ENUM_DECL",     "V_ENUM_NAME",
   "V_UNION_DECL",    "V_STRUCT_DECL",  "V_EVENT_CONTROL", "V_EMPTY",
   "V_REPEAT",        "V_WHILE",        "V_DO_WHILE",      "V_TASK_DECL",
   "V_FUNC_DECL",     "V_WAIT",         "V_PARAM_DECL",    "V_COND_EXPR",
   "V_REAL",          "V_CONCAT",       "V_FOR_LOOP",      "V_FOR_INIT",
   "V_FOR_STEP",      "V_PREFIX",       "V_POSTFIX",       "V_LOCALPARAM",
   "V_CASE",          "V_CASE_ITEM",    "V_INST_LIST",     "V_PARAM_ASSIGN",
   "V_INST_BODY",     "V_PORT_CONN",    "V_PART_SELECT",   "V_IF_GENERATE",
   "V_EVENT_TRIGGER", "V_USER_FCALL",   "V_UDP_LEVEL",     "V_UDP_EDGE",
   "V_SPECPARAM",     "V_FORK",         "V_ATTR_INST",     "V_USER_TCALL",
   "V_VOID_CALL",     "V_GENVAR_DECL",  "V_FOR_GENERATE",  "V_DEASSIGN",
   "V_FORCE",         "V_RELEASE",      "V_DISABLE",       "V_HIER_REF",
   "V_TF_PORT_DECL",  "V_RETURN",       "V_OP_ASSIGN",     "V_MEMBER_REF",
   "V_PACKAGE",       "V_MIN_TYP_MAX",  "V_PROGRAM",       "V_CLASS_DECL",
   "V_NULL",          "V_CLASS_NEW",    "V_DYNAMIC_NEW",   "V_CONSTRUCTOR",
   "V_SUPER_CALL",    "V_IMPORT_DECL",  "V_NAMESPACE",     "V_DEFPARAM",
   "V_PORT_MAP",      "V_FINAL",        "V_LOCAL_DECL",    "V_GEN_BLOCK",
   "V_METHOD_CALL",   "V_MOD_REF",      "V_ASSERT",        "V_ASSUME",
   "V_COVER",         "V_PATTERN_EXPR", "V_PATTERN_ITEM",  "V_CAST",
   "V_TCHECK",        "V_TCHECK_EVENT",  "V_THIS",          "V_DOLLAR",
   "V_LOOP_JUMP",     "V_FORK_CTRL",    "V_CONSTRAINT",    "V_CONS_EXPR",
   "V_CONS_IMPLY",    "V_CONS_IF",      "V_CONS_BLOCK",    "V_CONS_FOREACH",
   "V_CONS_UNIQUE",   "V_CONS_SOLVE",   "V_INSIDE",        "V_INSIDE_RANGE",
   "V_DIST",          "V_DIST_ITEM",    "V_STD_RANDOMIZE", "V_RANDCASE",
   "V_RANDCASE_ITEM", "V_STREAM",        "V_NAMED_ARG",
   "V_MODPORT",       "V_IFACE_PORT",   "V_MODPORT_PORT",  "V_MATCHES",
   "V_MATCH_PAT",    "V_SVA_OP",       "V_SVA_DECL",      "V_PROP_SPEC",
   "V_EXPECT",        "V_BIND",         "V_DPI_EXPORT",
   "V_CONFIG",        "V_CONFIG_RULE",  "V_FOREACH",
   "V_PATH",
};

static const change_allowed_t change_allowed[] = {
   { V_NET_DECL, V_VAR_DECL },
   { -1, -1 }
};

object_class_t vlog_object = {
   .name           = "vlog",
   .change_allowed = change_allowed,
   .has_map        = has_map,
   .kind_text_map  = kind_text_map,
   .tag            = OBJECT_TAG_VLOG,
   .last_kind      = V_LAST_NODE_KIND,
   .has_loc        = true,
   .gc_roots       = { V_MODULE, V_PRIMITIVE, V_PROGRAM, V_PACKAGE,
                       V_NAMESPACE, V_BIND, V_CONFIG },
   .gc_num_roots   = 7,
};

struct _vlog_node {
   object_t object;
};

static inline vlog_node_t vlog_array_nth(item_t *item, unsigned n)
{
   object_t *o = obj_array_nth(item->obj_array, n);
   return container_of(o, struct _vlog_node, object);
}

static inline void vlog_array_add(item_t *item, vlog_node_t v)
{
   obj_array_add(&(item->obj_array), &(v->object));
}

vlog_node_t vlog_new(vlog_kind_t kind)
{
   object_t *o = object_new(NULL, &vlog_object, kind);
   return container_of(o, struct _vlog_node, object);
}

void vlog_change_kind(vlog_node_t v, vlog_kind_t kind)
{
   object_change_kind(&vlog_object, &(v->object), kind);
}

vlog_kind_t vlog_kind(vlog_node_t v)
{
   return v->object.kind;
}

const char *vlog_kind_str(vlog_kind_t kind)
{
   return kind_text_map[kind];
}

ident_t vlog_ident(vlog_node_t v)
{
   item_t *item = lookup_item(&vlog_object, v, I_IDENT);
   assert(item->ident != NULL);
   return item->ident;
}

void vlog_set_ident(vlog_node_t v, ident_t i)
{
   lookup_item(&vlog_object, v, I_IDENT)->ident = i;
}

bool vlog_has_ident(vlog_node_t v)
{
   return lookup_item(&vlog_object, v, I_IDENT)->ident != NULL;
}

ident_t vlog_ident2(vlog_node_t v)
{
   item_t *item = lookup_item(&vlog_object, v, I_IDENT2);
   assert(item->ident != NULL);
   return item->ident;
}

bool vlog_has_ident2(vlog_node_t v)
{
   return lookup_item(&vlog_object, v, I_IDENT2)->ident != NULL;
}

void vlog_set_ident2(vlog_node_t v, ident_t i)
{
   lookup_item(&vlog_object, v, I_IDENT2)->ident = i;
}

ident_t vlog_ident3(vlog_node_t v)
{
   item_t *item = lookup_item(&vlog_object, v, I_IDENT3);
   assert(item->ident != NULL);
   return item->ident;
}

bool vlog_has_ident3(vlog_node_t v)
{
   return lookup_item(&vlog_object, v, I_IDENT3)->ident != NULL;
}

void vlog_set_ident3(vlog_node_t v, ident_t i)
{
   lookup_item(&vlog_object, v, I_IDENT3)->ident = i;
}

const loc_t *vlog_loc(vlog_node_t v)
{
   assert(v != NULL);
   return &(v->object.loc);
}

void vlog_set_loc(vlog_node_t v, const loc_t *loc)
{
   assert(v != NULL);
   assert(loc != NULL);
   v->object.loc = *loc;
}

vlog_node_t vlog_ref(vlog_node_t v)
{
   item_t *item = lookup_item(&vlog_object, v, I_REF);
   assert(item->object != NULL);
   return container_of(item->object, struct _vlog_node, object);
}

bool vlog_has_ref(vlog_node_t v)
{
   return lookup_item(&vlog_object, v, I_REF)->object != NULL;
}

void vlog_set_ref(vlog_node_t v, vlog_node_t d)
{
   object_t *d_obj = vlog_to_object(d);
   lookup_item(&vlog_object, v, I_REF)->object = d_obj;
   object_write_barrier(&(v->object), d_obj);
}

unsigned vlog_stmts(vlog_node_t v)
{
   item_t *item = lookup_item(&vlog_object, v, I_STMTS);
   return obj_array_count(item->obj_array);
}

vlog_node_t vlog_stmt(vlog_node_t v, unsigned n)
{
   item_t *item = lookup_item(&vlog_object, v, I_STMTS);
   return vlog_array_nth(item, n);
}

void vlog_add_stmt(vlog_node_t v, vlog_node_t s)
{
   assert(s != NULL);
   vlog_array_add(lookup_item(&vlog_object, v, I_STMTS), s);
   object_write_barrier(&(v->object), &(s->object));
}

unsigned vlog_ports(vlog_node_t v)
{
   item_t *item = lookup_item(&vlog_object, v, I_PORTS);
   return obj_array_count(item->obj_array);
}

vlog_node_t vlog_port(vlog_node_t v, unsigned n)
{
   item_t *item = lookup_item(&vlog_object, v, I_PORTS);
   return vlog_array_nth(item, n);
}

void vlog_delete_port(vlog_node_t v, unsigned n)
{
   obj_array_t *a = lookup_item(&vlog_object, v, I_PORTS)->obj_array;
   assert(n < obj_array_count(a));

   for (unsigned i = n + 1; i < a->count; i++)
      a->items[i - 1] = a->items[i];

   a->count--;
}

void vlog_add_port(vlog_node_t v, vlog_node_t p)
{
   assert(p != NULL);
   assert(p->object.kind == V_REF || p->object.kind == V_PORT_DECL
          || p->object.kind == V_TF_PORT_DECL);
   vlog_array_add(lookup_item(&vlog_object, v, I_PORTS), p);
   object_write_barrier(&(v->object), &(p->object));
}

unsigned vlog_pragmas(vlog_node_t v)
{
   item_t *item = lookup_item(&vlog_object, v, I_PRAGMAS);
   return obj_array_count(item->obj_array);
}

vlog_node_t vlog_pragma(vlog_node_t v, unsigned n)
{
   item_t *item = lookup_item(&vlog_object, v, I_PRAGMAS);
   return vlog_array_nth(item, n);
}

void vlog_add_pragma(vlog_node_t v, vlog_node_t p)
{
   assert(p != NULL);
   assert(p->object.kind == V_ATTR_INST);
   vlog_array_add(lookup_item(&vlog_object, v, I_PRAGMAS), p);
   object_write_barrier(&(v->object), &(p->object));
}

unsigned vlog_params(vlog_node_t v)
{
   item_t *item = lookup_item(&vlog_object, v, I_PARAMS);
   return obj_array_count(item->obj_array);
}

vlog_node_t vlog_param(vlog_node_t v, unsigned n)
{
   item_t *item = lookup_item(&vlog_object, v, I_PARAMS);
   return vlog_array_nth(item, n);
}

void vlog_add_param(vlog_node_t v, vlog_node_t p)
{
   assert(p != NULL);
   vlog_array_add(lookup_item(&vlog_object, v, I_PARAMS), p);
   object_write_barrier(&(v->object), &(p->object));
}

void vlog_set_param(vlog_node_t v, unsigned n, vlog_node_t p)
{
   assert(p != NULL);
   item_t *item = lookup_item(&vlog_object, v, I_PARAMS);
   assert(n < obj_array_count(item->obj_array));
   item->obj_array->items[n] = vlog_to_object(p);
   object_write_barrier(&(v->object), &(p->object));
}

unsigned vlog_ranges(vlog_node_t v)
{
   item_t *item = lookup_item(&vlog_object, v, I_RANGES);
   return obj_array_count(item->obj_array);
}

vlog_node_t vlog_range(vlog_node_t v, unsigned n)
{
   item_t *item = lookup_item(&vlog_object, v, I_RANGES);
   return vlog_array_nth(item, n);
}

void vlog_add_range(vlog_node_t v, vlog_node_t r)
{
   assert(r != NULL);
   assert(r->object.kind == V_DIMENSION);
   vlog_array_add(lookup_item(&vlog_object, v, I_RANGES), r);
   object_write_barrier(&(v->object), &(r->object));
}

void vlog_clear_ranges(vlog_node_t v)
{
   item_t *item = lookup_item(&vlog_object, v, I_RANGES);
   if (item->obj_array != NULL)
      item->obj_array->count = 0;
}

unsigned vlog_decls(vlog_node_t v)
{
   item_t *item = lookup_item(&vlog_object, v, I_DECLS);
   return obj_array_count(item->obj_array);
}

vlog_node_t vlog_decl(vlog_node_t v, unsigned n)
{
   item_t *item = lookup_item(&vlog_object, v, I_DECLS);
   return vlog_array_nth(item, n);
}

void vlog_add_decl(vlog_node_t v, vlog_node_t d)
{
   assert(d != NULL);
   vlog_array_add(lookup_item(&vlog_object, v, I_DECLS), d);
   object_write_barrier(&(v->object), &(d->object));
}

unsigned vlog_conds(vlog_node_t v)
{
   item_t *item = lookup_item(&vlog_object, v, I_CONDS);
   return obj_array_count(item->obj_array);
}

vlog_node_t vlog_cond(vlog_node_t v, unsigned n)
{
   item_t *item = lookup_item(&vlog_object, v, I_CONDS);
   return vlog_array_nth(item, n);
}

void vlog_add_cond(vlog_node_t v, vlog_node_t c)
{
   assert(c != NULL && c->object.kind == V_COND);
   vlog_array_add(lookup_item(&vlog_object, v, I_CONDS), c);
   object_write_barrier(&(v->object), &(c->object));
}

unsigned vlog_subkind(vlog_node_t v)
{
   return lookup_item(&vlog_object, v, I_SUBKIND)->ival;
}

void vlog_set_subkind(vlog_node_t v, unsigned sub)
{
   lookup_item(&vlog_object, v, I_SUBKIND)->ival = sub;
}

vlog_node_t vlog_value(vlog_node_t v)
{
   item_t *item = lookup_item(&vlog_object, v, I_VALUE);
   assert(item->object != NULL);
   return container_of(item->object, struct _vlog_node, object);
}

bool vlog_has_value(vlog_node_t v)
{
   return lookup_item(&vlog_object, v, I_VALUE)->object != NULL;
}

void vlog_set_value(vlog_node_t v, vlog_node_t e)
{
   lookup_item(&vlog_object, v, I_VALUE)->object = &(e->object);
   object_write_barrier(&(v->object), &(e->object));
}

vlog_node_t vlog_target(vlog_node_t v)
{
   item_t *item = lookup_item(&vlog_object, v, I_TARGET);
   assert(item->object != NULL);
   return container_of(item->object, struct _vlog_node, object);
}

void vlog_set_target(vlog_node_t v, vlog_node_t e)
{
   lookup_item(&vlog_object, v, I_TARGET)->object = &(e->object);
   object_write_barrier(&(v->object), &(e->object));
}

vlog_node_t vlog_delay(vlog_node_t v)
{
   item_t *item = lookup_item(&vlog_object, v, I_DELAY);
   assert(item->object != NULL);
   return container_of(item->object, struct _vlog_node, object);
}

bool vlog_has_delay(vlog_node_t v)
{
   if (lookup_item(&vlog_object, v, I_DELAY)->object == NULL)
      return false;

   // The delay of a delayed timing check signal is part of the timing
   // checks: without them the signal is a plain copy (1800-2017 31.9.4)
   if (v->object.kind == V_ASSIGN
       && (lookup_item(&vlog_object, v, I_FLAGS)->ival & VLOG_F_TCHECK_DELAY)
       && (opt_get_int(OPT_NO_SPECIFY) || opt_get_int(OPT_NO_TIMING_CHECKS)))
      return false;

   return true;
}

void vlog_set_delay(vlog_node_t v, vlog_node_t d)
{
   object_t *d_obj = vlog_to_object(d);
   lookup_item(&vlog_object, v, I_DELAY)->object = d_obj;
   object_write_barrier(&(v->object), d_obj);
}

vlog_node_t vlog_type(vlog_node_t v)
{
   item_t *item = lookup_item(&vlog_object, v, I_TYPE);
   assert(item->object != NULL);
   return container_of(item->object, struct _vlog_node, object);
}

bool vlog_has_type(vlog_node_t v)
{
   return lookup_item(&vlog_object, v, I_TYPE)->object != NULL;
}

void vlog_set_type(vlog_node_t v, vlog_node_t t)
{
   object_t *t_obj = vlog_to_object(t);
   lookup_item(&vlog_object, v, I_TYPE)->object = t_obj;
   object_write_barrier(&(v->object), t_obj);
}

number_t vlog_number(vlog_node_t v)
{
   return lookup_item(&vlog_object, v, I_NUMBER)->number;
}

void vlog_set_number(vlog_node_t v, number_t n)
{
   lookup_item(&vlog_object, v, I_NUMBER)->number = n;
}

vlog_node_t vlog_left(vlog_node_t v)
{
   item_t *item = lookup_item(&vlog_object, v, I_LEFT);
   assert(item->object != NULL);
   return container_of(item->object, struct _vlog_node, object);
}

bool vlog_has_left(vlog_node_t v)
{
   return lookup_item(&vlog_object, v, I_LEFT)->object != NULL;
}

bool vlog_has_target(vlog_node_t v)
{
   return lookup_item(&vlog_object, v, I_TARGET)->object != NULL;
}

void vlog_set_left(vlog_node_t v, vlog_node_t e)
{
   lookup_item(&vlog_object, v, I_LEFT)->object = &(e->object);
   object_write_barrier(&(v->object), &(e->object));
}

vlog_node_t vlog_right(vlog_node_t v)
{
   item_t *item = lookup_item(&vlog_object, v, I_RIGHT);
   assert(item->object != NULL);
   return container_of(item->object, struct _vlog_node, object);
}

bool vlog_has_right(vlog_node_t v)
{
   return lookup_item(&vlog_object, v, I_RIGHT)->object != NULL;
}

void vlog_set_right(vlog_node_t v, vlog_node_t e)
{
   lookup_item(&vlog_object, v, I_RIGHT)->object = &(e->object);
   object_write_barrier(&(v->object), &(e->object));
}

double vlog_dval(vlog_node_t v)
{
   return lookup_item(&vlog_object, v, I_DVAL)->dval;
}

void vlog_set_dval(vlog_node_t v, double d)
{
   lookup_item(&vlog_object, v, I_DVAL)->dval = d;
}

int64_t vlog_ival(vlog_node_t v)
{
   return lookup_item(&vlog_object, v, I_IVAL)->ival;
}

void vlog_set_ival(vlog_node_t v, int64_t i)
{
   lookup_item(&vlog_object, v, I_IVAL)->ival = i;
}

vlog_flags_t vlog_flags(vlog_node_t t)
{
   return lookup_item(&vlog_object, t, I_FLAGS)->ival;
}

void vlog_set_flags(vlog_node_t v, vlog_flags_t mask)
{
   lookup_item(&vlog_object, v, I_FLAGS)->ival |= mask;
}

void vlog_clear_flags(vlog_node_t v, vlog_flags_t mask)
{
   lookup_item(&vlog_object, v, I_FLAGS)->ival &= ~mask;
}

static unsigned sv_std_encode(sv_standard_t std)
{
   switch (std) {
   case SV_STD_05: return 1;
   case SV_STD_09: return 2;
   case SV_STD_12: return 3;
   case SV_STD_17: return 4;
   case SV_STD_23:
   default:        return 0;
   }
}

static sv_standard_t sv_std_decode(unsigned code)
{
   switch (code) {
   case 1:  return SV_STD_05;
   case 2:  return SV_STD_09;
   case 3:  return SV_STD_12;
   case 4:  return SV_STD_17;
   default: return SV_STD_23;
   }
}

sv_standard_t vlog_sv_std(vlog_node_t v)
{
   if (v == NULL)
      return SV_STD_23;

   switch (vlog_kind(v)) {
   case V_MODULE:
   case V_INST_BODY:
      return sv_std_decode((unsigned)(vlog_flags(v) & VLOG_F_SV_STD_MASK));
   case V_PACKAGE:
   case V_PROGRAM:
      return sv_std_decode(
         (unsigned)(((uint64_t)vlog_ival(v) >> VLOG_IVAL_SV_STD_SHIFT) & 7));
   default:
      return SV_STD_23;
   }
}

void vlog_set_sv_std(vlog_node_t v, sv_standard_t std)
{
   const unsigned code = sv_std_encode(std);

   switch (vlog_kind(v)) {
   case V_MODULE:
   case V_INST_BODY:
      vlog_clear_flags(v, VLOG_F_SV_STD_MASK);
      vlog_set_flags(v, (vlog_flags_t)code);
      break;
   case V_PACKAGE:
   case V_PROGRAM:
      {
         const int64_t ival = vlog_ival(v) & ~VLOG_IVAL_SV_STD_MASK;
         vlog_set_ival(v, ival | ((int64_t)code << VLOG_IVAL_SV_STD_SHIFT));
      }
      break;
   default:
      break;
   }
}

void vlog_visit(vlog_node_t v, vlog_visit_fn_t fn, void *context)
{
   vlog_visit_only(v, fn, context, V_LAST_NODE_KIND);
}

void vlog_visit_only(vlog_node_t v, vlog_visit_fn_t fn, void *context,
                     vlog_kind_t kind)
{
   assert(v != NULL);

   object_visit_ctx_t ctx = {
      .count      = 0,
      .postorder  = (object_visit_fn_t)fn,
      .preorder   = NULL,
      .context    = context,
      .kind       = kind,
      .tag        = OBJECT_TAG_VLOG,
      .generation = object_next_generation(),
      .deep       = false
   };

   object_visit(&(v->object), &ctx);
}

void vlog_visit_prepost(vlog_node_t v, vlog_visit_fn_t pre,
                        vlog_visit_fn_t post, void *context)
{
   assert(v != NULL);

   object_visit_ctx_t ctx = {
      .count      = 0,
      .postorder  = (object_visit_fn_t)post,
      .preorder   = (object_visit_fn_t)pre,
      .context    = context,
      .kind       = V_LAST_NODE_KIND,
      .tag        = OBJECT_TAG_VLOG,
      .generation = object_next_generation(),
      .deep       = false
   };

   object_visit(&(v->object), &ctx);
}

bool vlog_kind_has_type(vlog_kind_t kind)
{
   return !!(has_map[kind] & I_TYPE);
}

bool vlog_kind_has_ident(vlog_kind_t kind)
{
   return !!(has_map[kind] & I_IDENT);
}

bool vlog_kind_has_ident2(vlog_kind_t kind)
{
   return !!(has_map[kind] & I_IDENT2);
}

bool vlog_kind_has_ref(vlog_kind_t kind)
{
   return !!(has_map[kind] & I_REF);
}

bool vlog_frozen(vlog_node_t v)
{
   return arena_frozen(object_arena(&(v->object)));
}

vlog_node_t vlog_rewrite(vlog_node_t v, vlog_rewrite_pre_fn_t pre_fn,
                         vlog_rewrite_post_fn_t post_fn, void *context)
{
   object_arena_t *arena = object_arena(&(v->object));
   if (arena_frozen(arena))
      return v;

   object_rewrite_ctx_t ctx = {
      .generation = object_next_generation(),
      .context    = context,
      .arena      = arena,
   };

   ctx.pre_fn[OBJECT_TAG_VLOG] = (object_rewrite_pre_fn_t)pre_fn;
   ctx.post_fn[OBJECT_TAG_VLOG] = (object_rewrite_post_fn_t)post_fn;

   object_t *result = object_rewrite(&(v->object), &ctx);
   free(ctx.cache);
   return container_of(result, struct _vlog_node, object);
}

vlog_node_t vlog_copy(vlog_node_t v, vlog_copy_pred_t pred, void *ctx)
{
   object_copy_ctx_t *copy LOCAL = xcalloc_flex(sizeof(object_copy_ctx_t),
                                                1, sizeof(object_t *));
   copy->generation   = object_next_generation();
   copy->pred_context = ctx;
   copy->nroots       = 1;
   copy->roots[0]     = &(v->object);

   copy->should_copy[OBJECT_TAG_VLOG] = (object_copy_pred_t)pred;

   object_copy_begin(copy);
   object_copy_finish(copy);

   return container_of(copy->roots[0], struct _vlog_node, object);
}

object_t *vlog_to_object(vlog_node_t v)
{
   return v != NULL ? &(v->object) : NULL;
}

vlog_node_t vlog_from_object(object_t *obj)
{
   if (obj != NULL && obj->tag == OBJECT_TAG_VLOG)
      return container_of(obj, struct _vlog_node, object);
   else
      return NULL;
}

vlog_global_flags_t vlog_global_flags(vlog_node_t v)
{
   return arena_flags(object_arena(&(v->object)));
}

void vlog_set_global_flags(vlog_node_t v, vlog_global_flags_t flags)
{
   arena_set_flags(object_arena(&(v->object)), flags);
}

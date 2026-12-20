//
//  Copyright (C) 2024 Nick Gasson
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

#ifndef _SDF_UTIL_H
#define _SDF_UTIL_H

#include "prim.h"

//
// SDF standard revisions
//
typedef enum {
   SDF_STD_1_0,
   SDF_STD_2_0,
   SDF_STD_2_1,
   SDF_STD_3_0,
   SDF_STD_4_0
} sdf_std_t;

typedef enum {
   S_F_POSEDGE             = (1 << 0),
   S_F_NEGEDGE             = (1 << 1),
   S_F_VALUE_ABSOLUTE      = (1 << 2),
   S_F_VALUE_INCREMENT     = (1 << 3),
   S_F_MIN_VALUES          = (1 << 4),
   S_F_TYP_VALUES          = (1 << 5),
   S_F_MAX_VALUES          = (1 << 6)
} sdf_flags_t;

#define S_F_MIN_MAX_SPEC_ALL (S_F_MIN_VALUES | S_F_TYP_VALUES | S_F_MAX_VALUES)
#define S_F_DELTYPE_ALL (S_F_DELTYPE_ABSOLUTE  | S_F_DELTYPE_INCREMENT)

typedef enum {
   S_HEADER_SDF_VERSION    = (1 << 0),
   S_HEADER_DESIGN         = (1 << 1),
   S_HEADER_DATE           = (1 << 2),
   S_HEADER_VENDOR         = (1 << 3),
   S_HEADER_PROGRAM        = (1 << 4),
   S_HEADER_VERSION        = (1 << 5),
   S_HEADER_DIVIDER        = (1 << 6),
   S_HEADER_VOLTAGE        = (1 << 7),
   S_HEADER_PROCESS        = (1 << 8),
   S_HEADER_TEMPERATURE    = (1 << 9),
   S_HEADER_TIMESCALE      = (1 << 10),
} sdf_header_item_kind_t;

typedef enum {
   S_COND_COND,
   S_COND_CONDELSE,
   S_COND_SCOND,
   S_COND_CCOND
} sdf_cond_kind_t;

typedef enum {
   S_TCHECK_SETUP,
   S_TCHECK_HOLD,
   S_TCHECK_SETUPHOLD,
   S_TCHECK_RECOVERY,
   S_TCHECK_REMOVAL,
   S_TCHECK_RECREM,
   S_TCHECK_SKEW,
   S_TCHECK_BIDIRSKEW,
   S_TCHECK_WIDTH,
   S_TCHECK_PERIOD,
   S_TCHECK_NOCHANGE
} sdf_tcheck_kind_t;

typedef enum {
   S_UNARY_EXPR_PLUS,
   S_UNARY_EXPR_MINUS,
   S_UNARY_EXPR_LOGNOT,
   S_UNARY_EXPR_BITNOT,
   S_UNARY_EXPR_AND,
   S_UNARY_EXPR_NAND,
   S_UNARY_EXPR_OR,
   S_UNARY_EXPR_NOR,
   S_UNARY_EXPR_XOR,
   S_UNARY_EXPR_XNOR,

   S_UNARY_EXPR_NONE,
} sdf_unary_expr_kind_t;

typedef enum {
   S_BINARY_EXPR_PLUS,
   S_BINARY_EXPR_MINUS,
   S_BINARY_EXPR_MULT,
   S_BINARY_EXPR_DIV,
   S_BINARY_EXPR_MOD,
   S_BINARY_EXPR_LOGEQ,
   S_BINARY_EXPR_LOGNEQ,
   S_BINARY_EXPR_CASEEQ,
   S_BINARY_EXPR_CASENEQ,
   S_BINARY_EXPR_LOGAND,
   S_BINARY_EXPR_LOGOR,
   S_BINARY_EXPR_LT,
   S_BINARY_EXPR_LTEQ,
   S_BINARY_EXPR_GT,
   S_BINARY_EXPR_GTEQ,
   S_BINARY_EXPR_BITAND,
   S_BINARY_EXPR_BITOR,
   S_BINARY_EXPR_BITXOR,
   S_BINARY_EXPR_BITXNOR,
   S_BINARY_EXPR_SHRIGHT,
   S_BINARY_EXPR_SHLEFT,

   S_BINARY_EXPR_NONE
} sdf_binary_expr_kind_t;

// Edge identifiers of a port (SDF 3.0 edge_identifier)
typedef enum {
   S_EDGE_NONE,
   S_EDGE_POSEDGE,
   S_EDGE_NEGEDGE,
   S_EDGE_01,
   S_EDGE_10,
   S_EDGE_0Z,
   S_EDGE_Z1,
   S_EDGE_1Z,
   S_EDGE_Z0,
} sdf_edge_t;

// A port as written in the file, with its edge and condition.  Ports
// are interned in the file: records refer to them by index.
typedef struct {
   ident_t  name;       // Hierarchical name with '.' separators
   int32_t  lo, hi;     // Bit or range select, -1 if none
   uint8_t  edge;       // sdf_edge_t
   uint32_t cond;       // Index into sdf_file_t.conds for a timing check
                        // COND, else 0
} sdf_port_t;

typedef enum {
   S_REC_IOPATH,
   S_REC_PORT,
   S_REC_INTERCONNECT,
   S_REC_NETDELAY,
   S_REC_DEVICE,
   S_REC_PATHPULSE,
   S_REC_PATHPULSEP,
   S_REC_TCHECK,
} sdf_rec_kind_t;

#define S_REC_F_INCREMENT 1   // INCREMENT, else ABSOLUTE
#define S_REC_F_CONDELSE  2   // IOPATH under CONDELSE

// One annotation construct of a cell in file order.  Values are
// femtoseconds after selecting the min:typ:max member; a delval that is
// empty or lacks that member is not present.
typedef struct {
   uint8_t  kind;       // sdf_rec_kind_t
   uint8_t  tkind;      // sdf_tcheck_kind_t for S_REC_TCHECK
   uint8_t  flags;
   uint8_t  nvals;
   uint16_t present;    // Bit i: value i is present
   uint32_t a, b;       // Port indices, 0 if none.  IOPATH: source and
                        // destination; INTERCONNECT: driver and load; PORT,
                        // NETDELAY, DEVICE, PATHPULSE: a only (or a and b
                        // for PATHPULSE); TCHECK: the ports in file order
   uint32_t cond;       // IOPATH COND expression: index into conds, or 0
   uint32_t scond, ccond;
   uint32_t vals;       // Offset into sdf_file_t.vals
} sdf_srec_t;

typedef struct {
   ident_t  celltype;   // Without quotes
   ident_t  instance;   // Dotted path, "*" for a wildcard, NULL if none
   uint32_t first, nrecs;
} sdf_cell_t;

typedef struct {
   bool   present;
   double value;
} sdf_val_t;

struct _sdf_file {
   // SDF standard
   sdf_std_t   std;

   // Multiplier for each time unit to convert into fs.
   double      unit_mult;

   // Hierarchy separator
   char        hchar;
   char        hchar_other;

   // hier_map: Hierarchy -> Cell map
   // name_map: Cell name -> Cell map (for wildcards)
   // Each cell is placed in only one of these two hash tables.
   // Duplicities are prevented by looking up cells in the hash tables before
   // adding the cell. Thus cells with equal:
   //    - hierarchy (INSTANCE [hierarchy])
   //    - cell name and wildcard (CELLNAME, INSTANCE *)
   // are merged into single S_CELL object.
   // TODO: Resolve location tracking. SDF standard says that information from
   //       SDF file should be annotated in order it is present in the SDF file.
   //       If there is a cell annotated due to cell_name and instance wildcard,
   //       and also annotated by cell with hierarchy entry, then it is currently
   //       not possible to figure out which one to apply earlier. This is because
   //       loc_t is invalid since it counts only until 1M lines! Maybe somehow
   //       tracking only line number ?
   hash_t     *hier_map;
   hash_t     *name_map;

   // Mask of delays that are parsed:
   //    S_F_MIN_DELAYS, S_F_TYP_DELAYS, S_F_MAX_DELAYS
   sdf_flags_t min_max_spec;

   // Member of min:typ:max that is kept: 0, 1 or 2
   unsigned    select;

   // The contents in file order
   sdf_cell_t  *cells;
   unsigned     ncells, maxcells;
   sdf_srec_t  *recs;
   unsigned     nrecs, maxrecs;
   unsigned     eof_parens;  // Closing parentheses missing at the end
   int64_t     *vals;
   unsigned     nvals, maxvals;
   sdf_port_t  *ports;      // Index 0 unused
   unsigned     nports, maxports;
   uint32_t    *port_hash;  // Open addressing, entries are port index + 0
   unsigned     port_hash_size;
   ident_t     *conds;      // Index 0 unused
   unsigned     nconds, maxconds;
   hash_t      *cond_map;

   // Constructs that are parsed and not stored
   unsigned     nlabel, ntenv, nretain, npulse_delval;
};

// Text form of the stored cells and records, for tests and debugging
void sdf_file_dump(const sdf_file_t *sdf, text_buf_t *tb);

// Helpers for SDF hierarchy paths where literal '.' and '\' in a component
// are escaped as '\.' and '\\', keeping unescaped '.' as the path separator.
ident_t sdf_path_escape(ident_t comp);
ident_t sdf_path_unescape(const char *s, size_t len);
ident_t sdf_path_append(ident_t prefix, ident_t raw_comp);
bool sdf_path_is_single(ident_t path);
bool sdf_path_is_prefix(ident_t prefix, ident_t path);
ident_t sdf_path_leaf(ident_t path);
ident_t sdf_path_owner(ident_t base, ident_t path);
void sdf_path_split_first(const char *s, ident_t *head, const char **tail);
const char *sdf_path_first_sep(const char *s);

sdf_file_t *sdf_file_new(int exp_hier_cells, int exp_wild_cells);
void sdf_file_free(sdf_file_t *sdf);

#endif  // _SDF_UTIL_H

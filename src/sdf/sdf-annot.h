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

#ifndef _SDF_ANNOT_H
#define _SDF_ANNOT_H

#include "prim.h"

#include <stdbool.h>
#include <stdint.h>

// SDF annotation records: the contract between the SDF front end (reader
// and matcher) and the Verilog runtime stages.  The front end resolves
// every SDF construct to flat records addressed by indices into the Verilog
// tree: the n-th V_PATH / V_TCHECK of the module (specify blocks in source
// order), port index and bit.  The runtime never sees SDF syntax.

typedef struct _sdf_annot sdf_annot_t;     // All files of one elaboration (prim.h)

typedef enum {
   SDF_R_IOPATH,
   SDF_R_RETAIN,
   SDF_R_PULSE,
   SDF_R_NET,
   SDF_R_DEVICE,
   SDF_R_TCHECK,
} sdf_rkind_t;

#define SDF_RF_INCREMENT 1   // Add to the current value, else replace
#define SDF_RF_PERCENT   2   // SDF_R_PULSE values are percent of the delay

#define SDF_NVALS 12         // Transitions of 1800-2017 Table 30-2

// Timing checks.  A TCHECK record addresses the n-th V_TCHECK of the
// module, counting every timing check of its specify blocks in source order
// whether or not it is inert (a zero limit) or elaborated.  The values are
// the limits of the check in order, each present or not:
//
//    $setup $hold $recovery $removal $skew   1: the limit
//    $setuphold $recrem                      2: setup, hold; recovery, removal
//    $width $period                          1: the limit (not the threshold)
//
// Parameters of the V_TCHECK node, for the code that applies the records
// (vlog_lower_tcheck): events first, then limits, then for $setuphold and
// $recrem the delayed reference and data signals (the terminals of the
// events when not given), then the notifier assignment if any.
//
//    $setup/$hold/$recovery/$removal/$skew   ev, ev, limit
//    $setuphold/$recrem                      ev(ref), ev(data), setup, hold,
//                                            delayed ref, delayed data
//    $width                                  ev, limit, threshold
//    $period                                 ev, limit
//
// The delays of the delayed signals follow from the limits of all the
// $setuphold and $recrem checks of an instance: when the limits of an
// instance are annotated, vlog_dly_solve (vlog-util.h) must be called again
// with the new limits (in femtoseconds), a vlog_dly_check_t per check whose
// ref and data are the indices of the signals, in the order they are first
// named, and delayable[i] true when the signal has a delayed copy (a
// V_ASSIGN with VLOG_F_TCHECK_DELAY or a copy without delay that could take
// one).  The parse time call does the same with the limits written in the
// source.

// Order of the 12 values of an IOPATH, RETAIN, NET or DEVICE record
enum {
   SDF_T_01, SDF_T_10, SDF_T_0Z, SDF_T_Z1, SDF_T_1Z, SDF_T_Z0,
   SDF_T_0X, SDF_T_X1, SDF_T_1X, SDF_T_X0, SDF_T_XZ, SDF_T_ZX,
};

typedef struct {
   uint8_t  kind, flags;
   uint8_t  nvals;      // IOPATH/RETAIN/NET/DEVICE: always 12 (expanded)
                        // PULSE: 2 (reject, error); TCHECK: 1 or 2
   uint16_t present;    // Bit i: vals[i] was given
   int32_t  target;     // IOPATH/RETAIN/PULSE: n-th V_PATH of the module,
                        // not counting PATHPULSE$ specparams
                        // TCHECK: n-th V_TCHECK; NET/DEVICE: port index
                        // (DEVICE: -1 = all outputs)
   int32_t  dst_bit;    // Bit of the destination terminal, -1 = all bits
   int32_t  src_bit;    // Bit of the source terminal, -1 = all bits
   ident_t  src_inst;   // NET from INTERCONNECT: full name of the driving
                        // instance, else NULL
   int32_t  src_port, src_port_bit;   // -1 if not known
   ident_t  src_port_name;  // NET from INTERCONNECT: name of the port of
                            // src_inst, the module is not known to the
                            // front end so src_port is -1 when this is set
   uint32_t vals;       // Offset into sdf_inst_t.vals
} sdf_rec_t;

// The records of one instance in file order: the runtime applies them in
// order so ABSOLUTE followed by INCREMENT works by construction.  The
// pointers stay valid until records are next added to the same sdf_annot_t.
typedef struct {
   unsigned         nrecs;
   const sdf_rec_t *recs;
   const int64_t   *vals;   // Femtoseconds, after mtm, scale and timescale
} sdf_inst_t;

sdf_annot_t *sdf_annot_new(void);
void sdf_annot_free(sdf_annot_t *a);

// Mismatches are errors, $sdf_annotate calls are ignored, and a log file
// of every diagnostic
void sdf_annot_set_options(sdf_annot_t *a, bool strict, bool no_calls,
                           const char *log_file);

// Read an SDF file and match it below SCOPE (NULL = the top level).  MTM
// is 0 for minimum, 1 typical, 2 maximum or -1 to follow --delay.
bool sdf_annot_add_file(sdf_annot_t *a, const char *file, ident_t scope,
                        int mtm, const char *scale);

// As above for --sdf=SCOPE=FILE: SCOPE is a path from the top level, with or
// without the library, or relative to the only top-level instance
bool sdf_annot_add_cli_file(sdf_annot_t *a, const char *file, const char *scope,
                            const char *const *tops, int ntops);

// Read records in the text form below: the debug and test input
bool sdf_annot_add_records(sdf_annot_t *a, const char *file);

// Records for the instance with this full dotted name or NULL if there is
// nothing to annotate.  Called by elab once per Verilog instance before
// its path stages are made.
const sdf_inst_t *sdf_annot_instance(sdf_annot_t *a, ident_t hier,
                                     vlog_node_t module, vlog_node_t body);

// Elab reports what it did with the records of an instance.  A record
// that matched but was never applied is a warning (an error with strict)
// and is not counted as annotated.  REC is the index in sdf_inst_t.recs.
// Net delays are reported one at a time when they reach their load, the
// other kinds by instance when the stages of its ports were made.
void sdf_annot_applied(sdf_annot_t *a, const sdf_inst_t *inst, unsigned rec);
void sdf_annot_consumed(sdf_annot_t *a, const sdf_inst_t *inst);

// Text records of every instance that has any, in the order first added
void sdf_annot_dump(sdf_annot_t *a, text_buf_t *tb);

#define SDF_PATCH_MAGIC 0x53444650u  // "SDFP"

// Delayed $sdf_annotate call patch record (executed at runtime)
typedef struct {
   uint32_t uid;        // Target path-stage UID
   uint32_t vpath_idx;  // Target local V_PATH index within the stage
   int32_t  dst_bit;    // -1 for all bits
   int32_t  src_bit;    // -1 for all bits
   uint8_t  flags;      // SDF_RF_INCREMENT
   uint8_t  pad;
   uint16_t present;    // Bitmask of present values (bits 0..11)
   int64_t  vals[SDF_NVALS];
} sdf_patch_t;

// Resolve any delayed $sdf_annotate calls matching output port PORT_IDX of
// instance HIER (BODY).  Returns a non-zero UID if any late call targets it.
uint32_t sdf_annot_collect_late(sdf_annot_t *a, ident_t hier, vlog_node_t body,
                                int port_idx, const int *vpath_to_local,
                                int total_vpaths);

// Returns true if any delayed $sdf_annotate call matches instance HIER (BODY)
bool sdf_annot_has_late_for(sdf_annot_t *a, ident_t hier, vlog_node_t body);

// Look up the resolved patch records for a delayed $sdf_annotate call node
// during lowering (valid while the active sdf_annot_t is published).
const sdf_patch_t *sdf_annot_lookup_late(vlog_node_t call, unsigned *npatches);

// Persist resolved patch blobs onto late $sdf_annotate call nodes inside the
// elaborated mutable V_INST_BODY trees while the elab arena is active.
void sdf_annot_attach_late_blobs(sdf_annot_t *a, tree_t root);

// Report instances that were never asked for, print the summary and
// write the log file
void sdf_annot_finish(sdf_annot_t *a);

// Expand one, two, three, six or twelve delay values to the twelve
// transitions (1800-2017 Tables 30-2 and 30-3).  PRESENT_IN has bit i set
// if input value i was given, the result bits are in *PRESENT_OUT.
bool sdf_expand_delvals(const int64_t *in, unsigned nin, unsigned present_in,
                        int64_t out[SDF_NVALS], uint16_t *present_out);

//
// Text records, one line each, '#' starts a comment.  Times are integer
// femtoseconds, '-' is a value that is not given.  A list of delay values
// has 1, 2, 3, 6 or 12 entries and is expanded as above; dumps always
// have 12.  Flag A = absolute, I = increment.
//
//  I <hier>                                  start the records of an instance
//  P <path#> <dst_bit> <src_bit> A|I <vals>  IOPATH
//  R <path#> <dst_bit> <src_bit> A|I <vals>  RETAIN
//  U <path#> A|I|% <reject> <error>          PATHPULSE (% = PATHPULSEPERCENT)
//  N <port#> <bit> <src_inst|-> <src_port#|name|-> <src_bit> A|I <vals>   NET
//  D <port#|-> A|I <vals>                    DEVICE
//  T <tcheck#> A|I <v1> [<v2>]               timing check limits
//
// The instance name may be written in the escaped form with spaces only
// if it contains none.
//

#endif  // _SDF_ANNOT_H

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

#ifndef _ACCESS_H
#define _ACCESS_H

#include "prim.h"
#include "sha256.h"

// Visibility of design signals to run-time tools (VPI by name, waveform
// dumps, the Tcl shell): --access=auto|full|[r:|rw:]GLOB,...
//
// With full every signal can be read and written.  Otherwise a signal
// is visible only if something known before the simulation starts needs
// it (see svsim/svsim-plan.c) or an access specification names it.
//
// Globs name signals by their hierarchical path with '.' or ':'
// between the levels, without regard to case: '*' matches within one
// level and '**' any number of levels.

typedef enum {
   ACCESS_NONE,
   ACCESS_READ,
   ACCESS_RW,
} access_level_t;

// An --access value or NVC_ACCESS: a comma separated list of auto, full
// and [r:|rw:]GLOB (no prefix is rw), or -GLOB which removes what the
// earlier specifications matched
void access_add_option(const char *value, const char *origin);

// --access-file: one specification per line, '#' starts a comment
void access_add_file(const char *fname);

// Run options which need every signal (--load, --debug-stmts, the Tcl
// shell): ignored if visibility was given explicitly
void access_imply_full(const char *why);

// Run options which read some signals (--wave with --include): GLOB is
// in the format of waveform include files where '*' matches any number
// of levels; each call with a new WHY starts a group of its own
void access_imply_wave_glob(const char *glob, bool include, const char *why);

// Run options which read every signal (--cover)
void access_imply_read_all(const char *why);

// Notes on the implied sets when not every signal is visible
void access_print_notes(void);

// Reads NVC_ACCESS if no --access or --access-file was given
void access_finalise(void);

// Defer NVC_ACCESS evaluation during elaboration so -e always uses --access=auto
void access_defer_env(bool defer);

// Whether every signal is visible, and why
bool access_is_full(const char **why);

// Whether a run option (--load, --debug-stmts, --do, -i) implied full access,
// even when overridden by an explicit --access=auto
bool access_has_implied_full(void);

// Whether visibility was given by --access, --access-file or NVC_ACCESS
bool access_is_explicit(void);

// The level the access specifications and implied sets give PATH (a
// dotted path in lower case) and the specification which gave it
access_level_t access_match_path(const char *path, const char **why);
access_level_t access_match_path_ex(const char *path, bool include_wave,
                                    const char **why);

// As above for a Verilog unpacked array, which --wave makes visible only
// if the waveform dump writes it (--dump-arrays or an exact include)
access_level_t access_match_memory(const char *path, vlog_node_t decl,
                                   const char **why);

// Whether any access specification or implied set names signals by glob
bool access_has_specs(void);

// Whether any access specification other than --cover read-all is active
bool access_has_non_cover_specs(void);

// Whether waveform (--wave) access specifications are active
bool access_has_wave_specs(void);

// Lower case dotted form of a hierarchical name or glob (':' and '.'
// separate levels, a leading separator is dropped)
void access_normalise(const char *name, text_buf_t *tb);

// Matches a normalised GLOB against a normalised PATH
bool access_glob_match(const char *glob, const char *path);

// --access-report[=FILE]: an empty FILE is standard output
void access_set_report(const char *fname);
const char *access_report_file(void);

const char *access_level_str(access_level_t level);

// Forget all options (unit tests)
// Add everything that decides what a signal's access level is to a hash:
// call after access_finalise
void access_digest(sha256_t *ctx);

void access_reset(void);

#endif  // _ACCESS_H

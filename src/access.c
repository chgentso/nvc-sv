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
#include "rt/wave.h"
#include "vlog/vlog-util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Without --access, --access-file or NVC_ACCESS only the signals that
// something known before the simulation starts needs stay visible (auto);
// --access=full makes every signal visible
#define ACCESS_DEFAULT_FULL 0

typedef struct {
   char           *glob;     // Normalised
   char           *why;
   access_level_t  level;
   bool            negate;
   int             group;
} access_spec_t;

typedef struct {
   char *glob;
   bool  include;
   bool  exact;     // No wildcard
} wave_glob_t;

enum { GROUP_EXPLICIT, GROUP_WAVE, GROUP_READ_ALL };

static A(access_spec_t) specs;
static A(wave_glob_t)   wave_globs;
static const char      *wave_why;
static bool             explicit_given;
static const char      *explicit_origin;
static bool             explicit_full;
static char            *explicit_full_why;
static const char      *implied_full_why;
static const char      *implied_read_why;
static bool             env_applied;
static bool             wave_applied;
static bool             read_all_applied;
static bool             defer_env;
static char            *report_file;

void access_normalise(const char *name, text_buf_t *tb)
{
   const char *p = name;
   while (*p == '.' || *p == ':')
      p++;

   for (; *p != '\0'; p++) {
      if (*p == ':')
         tb_append(tb, '.');
      else
         tb_append(tb, tolower((unsigned char)*p));
   }
}

bool access_glob_match(const char *glob, const char *path)
{
   const char *g = glob, *s = path;
   for (;;) {
      if (*g == '\0')
         return *s == '\0';
      else if (g[0] == '*' && g[1] == '*') {
         while (*g == '*')
            g++;
         for (;; s++) {
            if (access_glob_match(g, s))
               return true;
            else if (*s == '\0')
               return false;
         }
      }
      else if (*g == '*') {
         g++;
         for (;; s++) {
            if (access_glob_match(g, s))
               return true;
            else if (*s == '\0' || *s == '.')
               return false;
         }
      }
      else if (*s == '\0' || *s != *g)
         return false;

      s++, g++;
   }
}

static void add_spec(const char *text, const char *origin, int group)
{
   const char *p = text;
   while (isspace((unsigned char)*p))
      p++;

   size_t len = strlen(p);
   while (len > 0 && isspace((unsigned char)p[len - 1]))
      len--;

   if (len == 0)
      return;

   char *tmp LOCAL = xstrndup(p, len);

   explicit_given = true;

   if (strcasecmp(tmp, "auto") == 0)
      return;
   else if (strcasecmp(tmp, "full") == 0) {
      explicit_full = true;
      free(explicit_full_why);
      explicit_full_why = xasprintf("%s=full", origin);
      return;
   }

   access_spec_t s = { .level = ACCESS_RW, .group = group };
   const char *glob = tmp;
   if (*glob == '-') {
      s.negate = true;
      s.level = ACCESS_NONE;
      glob++;
   }
   else if (strncasecmp(glob, "rw:", 3) == 0)
      glob += 3;
   else if (strncasecmp(glob, "r:", 2) == 0) {
      s.level = ACCESS_READ;
      glob += 2;
   }

   LOCAL_TEXT_BUF tb = tb_new();
   access_normalise(glob, tb);

   if (tb_len(tb) == 0)
      fatal("invalid access specification '%s' in %s", tmp, origin);

   for (const char *c = tb_get(tb); *c; c++) {
      if (isspace((unsigned char)*c) || *c == ',')
         fatal("invalid access specification '%s' in %s", tmp, origin);
   }

   s.glob = tb_claim(tb);
   s.why = xasprintf("%s=%s", origin, tmp);
   APUSH(specs, s);
}

void access_add_option(const char *value, const char *origin)
{
   if (explicit_origin == NULL)
      explicit_origin = strcmp(origin, "NVC_ACCESS") == 0
         ? "NVC_ACCESS" : "--access";

   char *copy LOCAL = xstrdup(value);
   bool any = false;
   for (char *save = NULL, *tok = strtok_r(copy, ",", &save);
        tok != NULL; tok = strtok_r(NULL, ",", &save)) {
      add_spec(tok, origin, GROUP_EXPLICIT);
      any = true;
   }

   if (!any)
      fatal("missing value for %s", origin);

   explicit_given = true;
}

void access_add_file(const char *fname)
{
   FILE *f = fopen(fname, "r");
   if (f == NULL)
      fatal_errno("cannot open %s", fname);

   char line[1024];
   for (int lineno = 1; fgets(line, sizeof(line), f) != NULL; lineno++) {
      char *hash = strchr(line, '#');
      if (hash != NULL)
         *hash = '\0';

      char *origin LOCAL = xasprintf("%s:%d", fname, lineno);
      add_spec(line, origin, GROUP_EXPLICIT);
   }

   fclose(f);
   explicit_given = true;
   if (explicit_origin == NULL)
      explicit_origin = "--access-file";
}

void access_imply_full(const char *why)
{
   if (implied_full_why == NULL)
      implied_full_why = why;
}

void access_imply_read_all(const char *why)
{
   if (implied_read_why == NULL)
      implied_read_why = why;
}

void access_imply_wave_glob(const char *glob, bool include, const char *why)
{
   wave_why = why;

   if (glob == NULL)
      return;

   // Waveform include globs match any number of levels with '*'
   LOCAL_TEXT_BUF tb = tb_new();
   access_normalise(glob, tb);

   LOCAL_TEXT_BUF tb2 = tb_new();
   for (const char *p = tb_get(tb); *p; p++) {
      if (*p == '*') {
         tb_cat(tb2, "**");
         while (p[1] == '*')
            p++;
      }
      else
         tb_append(tb2, *p);
   }

   wave_glob_t wg = {
      .glob    = tb_claim(tb2),
      .include = include,
      .exact   = strchr(glob, '*') == NULL,
   };
   APUSH(wave_globs, wg);
}

void access_defer_env(bool defer)
{
   defer_env = defer;
}

void access_finalise(void)
{
   if (!defer_env && !env_applied && !explicit_given) {
      env_applied = true;
      const char *env = getenv("NVC_ACCESS");
      if (env != NULL && *env != '\0')
         access_add_option(env, "NVC_ACCESS");
   }

   if (wave_why != NULL && !wave_applied) {
      wave_applied = true;

      // What the waveform dump writes: the included signals or all of
      // them, less the excluded ones
      bool have_incl = false;
      for (int i = 0; i < wave_globs.count; i++) {
         if (!wave_globs.items[i].include)
            continue;

         access_spec_t s = {
            .glob  = xstrdup(wave_globs.items[i].glob),
            .why   = xasprintf("%s (include %s)", wave_why,
                               wave_globs.items[i].glob),
            .level = ACCESS_READ,
            .group = GROUP_WAVE,
         };
         APUSH(specs, s);
         have_incl = true;
      }

      if (!have_incl) {
         access_spec_t s = {
            .glob  = xstrdup("**"),
            .why   = xstrdup(wave_why),
            .level = ACCESS_READ,
            .group = GROUP_WAVE,
         };
         APUSH(specs, s);
      }

      for (int i = 0; i < wave_globs.count; i++) {
         if (wave_globs.items[i].include)
            continue;

         access_spec_t s = {
            .glob   = xstrdup(wave_globs.items[i].glob),
            .why    = xstrdup(wave_why),
            .level  = ACCESS_NONE,
            .negate = true,
            .group  = GROUP_WAVE,
         };
         APUSH(specs, s);
      }
   }

   if (implied_read_why != NULL && !read_all_applied) {
      read_all_applied = true;

      access_spec_t s = {
         .glob  = xstrdup("**"),
         .why   = xstrdup(implied_read_why),
         .level = ACCESS_READ,
         .group = GROUP_READ_ALL,
      };
      APUSH(specs, s);
   }
}

void access_print_notes(void)
{
   // The implied sets are only worth a note if the user gave the
   // visibility: by default they are what --wave, --cover and the like
   // are expected to do
   if (!access_is_explicit() || access_is_full(NULL))
      return;

   if (implied_full_why != NULL)
      notef("%s does not make every signal visible as the visibility was "
            "given with %s", implied_full_why, explicit_origin);

   if (wave_why != NULL)
      notef("the signals written to the waveform dump are visible (%s)",
            wave_why);

   if (implied_read_why != NULL)
      notef("every signal can be read (%s)", implied_read_why);
}

bool access_is_explicit(void)
{
   access_finalise();
   return explicit_given;
}

bool access_has_implied_full(void)
{
   return implied_full_why != NULL;
}

bool access_is_full(const char **why)
{
   access_finalise();

   const char *w = NULL;
   bool full;
   if (explicit_given) {
      full = explicit_full;
      w = full ? explicit_full_why : explicit_origin;
   }
   else if (implied_full_why != NULL) {
      full = true;
      w = implied_full_why;
   }
   else {
      full = ACCESS_DEFAULT_FULL;
      w = "default";
   }

   if (why != NULL)
      *why = w;

   return full;
}

bool access_has_specs(void)
{
   access_finalise();
   return specs.count > 0;
}

bool access_has_non_cover_specs(void)
{
   access_finalise();
   for (int i = 0; i < specs.count; i++) {
      if (specs.items[i].group != GROUP_READ_ALL
          && specs.items[i].group != GROUP_WAVE)
         return true;
   }
   return false;
}

bool access_has_wave_specs(void)
{
   access_finalise();
   for (int i = 0; i < specs.count; i++) {
      if (specs.items[i].group == GROUP_WAVE)
         return true;
   }
   return false;
}

static access_level_t match_path(const char *path, bool wave,
                                 const char **why)
{
   access_finalise();

   access_level_t best = ACCESS_NONE;
   const char *best_why = NULL;

   int i = 0;
   while (i < specs.count) {
      const int group = specs.items[i].group;
      access_level_t level = ACCESS_NONE;
      const char *level_why = NULL;
      if (group == GROUP_WAVE && !wave) {
         while (i < specs.count && specs.items[i].group == group)
            i++;
         continue;
      }
      for (; i < specs.count && specs.items[i].group == group; i++) {
         const access_spec_t *s = &(specs.items[i]);
         if (!access_glob_match(s->glob, path))
            continue;
         else if (s->negate)
            level = ACCESS_NONE, level_why = NULL;
         else if (s->level > level)
            level = s->level, level_why = s->why;
      }

      if (level > best)
         best = level, best_why = level_why;
   }

   if (why != NULL)
      *why = best_why;

   return best;
}

access_level_t access_match_path(const char *path, const char **why)
{
   return match_path(path, true, why);
}

access_level_t access_match_path_ex(const char *path, bool include_wave,
                                    const char **why)
{
   return match_path(path, include_wave, why);
}

access_level_t access_match_memory(const char *path, vlog_node_t decl,
                                   const char **why)
{
   // The waveform dump writes a memory within the limits of --dump-arrays
   // or when an include glob names it exactly

   bool dumped = false;
   if (wave_why != NULL) {
      for (int i = 0; i < wave_globs.count && !dumped; i++) {
         const wave_glob_t *wg = &(wave_globs.items[i]);
         dumped = wg->include && wg->exact && strcmp(wg->glob, path) == 0;
      }

      uint64_t length, bits;
      if (!dumped && vlog_unpacked_size(decl, &length, &bits))
         dumped = wave_array_in_limits(length, bits);
   }

   return match_path(path, dumped, why);
}

void access_set_report(const char *fname)
{
   free(report_file);
   report_file = xstrdup(fname ?: "");
}

const char *access_report_file(void)
{
   return report_file;
}

const char *access_level_str(access_level_t level)
{
   switch (level) {
   case ACCESS_READ: return "r";
   case ACCESS_RW:   return "rw";
   default:          return "-";
   }
}

void access_digest(sha256_t *ctx)
{
   sha256_u8(ctx, explicit_full);
   sha256_u8(ctx, implied_full_why != NULL);
   sha256_u8(ctx, implied_read_why != NULL);
   sha256_u8(ctx, wave_why != NULL);

   sha256_u32(ctx, specs.count);
   for (int i = 0; i < specs.count; i++) {
      const access_spec_t *s = &(specs.items[i]);
      sha256_str(ctx, s->glob);
      sha256_u8(ctx, s->level);
      sha256_u8(ctx, s->negate);
      sha256_u8(ctx, s->group);
   }

   sha256_u32(ctx, wave_globs.count);
   for (int i = 0; i < wave_globs.count; i++) {
      const wave_glob_t *wg = &(wave_globs.items[i]);
      sha256_str(ctx, wg->glob);
      sha256_u8(ctx, wg->include);
      sha256_u8(ctx, wg->exact);
   }

   // A memory is visible to the dump within these limits
   sha256_u32(ctx, opt_get_int(OPT_DUMP_ARRAYS));
   sha256_u64(ctx, opt_get_size(OPT_DUMP_ARRAYS_BITS));
}

void access_reset(void)
{
   for (int i = 0; i < specs.count; i++) {
      free(specs.items[i].glob);
      free(specs.items[i].why);
   }
   ACLEAR(specs);

   for (int i = 0; i < wave_globs.count; i++)
      free(wave_globs.items[i].glob);
   ACLEAR(wave_globs);

   wave_why = NULL;
   explicit_given = false;
   explicit_origin = NULL;
   explicit_full = false;
   free(explicit_full_why);
   explicit_full_why = NULL;
   implied_full_why = NULL;
   implied_read_why = NULL;
   env_applied = false;
   wave_applied = false;
   read_all_applied = false;
   defer_env = false;

   free(report_file);
   report_file = NULL;
}

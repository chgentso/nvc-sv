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

// Late-observer probe for VHDL designs: the VHPI counterpart of
// test/vpi/vpi_probe.c, with the same environment variables and the same
// log format.  Times are in nanoseconds.  The log of a design must not
// depend on how the simulator evaluates it (RTL islands on or off).
//
//   NVC_PROBE_SEED=n      random actions from seed n
//   NVC_PROBE_COUNT=n     number of random actions (default 40)
//   NVC_PROBE_SPAN=n      random actions fall in times 1 to n ns (default 200)
//   NVC_PROBE_DRIVE=0     random actions only observe (no put or force)
//   NVC_PROBE_SCRIPT=s    actions "time:kind:signal[:value];..." with kind
//                         one of get, cb, uncb, cball, uncball, put,
//                         force, release, scan, end; the signal is a
//                         path as printed in the log or with dots for the
//                         colons (top.u1.cnt)
//   NVC_PROBE_FILTER=s    only signals whose full name contains s
//   NVC_PROBE_STRICT=1    log through vhpi_printf, which adds the delta
//                         cycle, and keep the order of the callbacks
//                         (default: plain lines on the standard output, the
//                         callbacks of a time step logged sorted)
//   NVC_PROBE_BYNAME=1    resolve the signal of every action again with
//                         vhpi_handle_by_name at the time of the action
//                         (an application that asks for signals by name,
//                         late); a script may then name signals the
//                         discovery did not list
//
// A request on a signal the simulator does not keep visible fails with an
// error whose text contains "not visible".  The probe logs that as the
// value "<hidden>" (get, scan, final) or as "hidden" (cbreg, put, force and
// release): a comparison accepts a hidden signal where the reference run has
// a value, but never a different value.

#include "vhpi_user.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SIGS 2048
#define NS_FS    UINT64_C(1000000)

typedef enum { C_OTHER, C_LOGIC, C_INT } sig_class_t;

typedef struct {
   char        *name;
   vhpiHandleT  handle;
   int          size;
   sig_class_t  cls;
   vhpiHandleT  cb;
} probe_sig_t;

typedef enum {
   A_GET, A_CB, A_UNCB, A_PUT, A_FORCE, A_RELEASE, A_SCAN, A_END,
   A_CBALL, A_UNCBALL,
} action_kind_t;

typedef struct {
   uint64_t      time;     // ns
   action_kind_t kind;
   int           sig;
   char         *name;
   char         *value;
} action_t;

static probe_sig_t *sigs;
static int          nsigs;
static action_t    *actions;
static int          nactions;
static int          next_action;
static uint64_t     rng_state;

static uint64_t digest = UINT64_C(0xcbf29ce484222325);
static unsigned log_lines;
static bool     strict;     // NVC_PROBE_STRICT=1
static bool     byname;     // NVC_PROBE_BYNAME=1

#define CB_MAX 8192

static char    *cb_lines[CB_MAX];   // Callback lines of the current time
static int      ncb;
static uint64_t cb_time;

static uint64_t now_fs(void);

// Strict mode writes through vhpi_printf, which adds the time and delta
// cycle; otherwise the line is plain text on the standard output
static void emit(const char *line)
{
   for (const char *p = line; *p; p++)
      digest = (digest ^ (unsigned char)*p) * UINT64_C(0x100000001b3);
   digest = (digest ^ '\n') * UINT64_C(0x100000001b3);
   log_lines++;

   if (strict)
      vhpi_printf("%s", line);
   else {
      fprintf(stdout, "%s\n", line);
      fflush(stdout);
   }
}

static int cmp_line(const void *a, const void *b)
{
   return strcmp(*(char *const *)a, *(char *const *)b);
}

static void flush_cb(void)
{
   qsort(cb_lines, ncb, sizeof(char *), cmp_line);
   for (int i = 0; i < ncb; i++) {
      emit(cb_lines[i]);
      free(cb_lines[i]);
   }
   ncb = 0;
}

// Without NVC_PROBE_STRICT the callback lines of a time step are held back
// and written sorted at the start of the next one: the order in which the
// callbacks of different signals run inside a time step is not compared
static void settle(uint64_t t)
{
   if (ncb > 0 && (cb_time != t || ncb == CB_MAX))
      flush_cb();
}

static void plog(const char *fmt, ...)
{
   char buf[4096];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(buf, sizeof(buf), fmt, ap);
   va_end(ap);

   settle(now_fs());
   emit(buf);
}

static void plog_cb(const char *fmt, ...)
{
   char buf[4096];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(buf, sizeof(buf), fmt, ap);
   va_end(ap);

   if (strict) {
      emit(buf);
      return;
   }

   settle(now_fs());
   cb_time = now_fs();
   cb_lines[ncb++] = strdup(buf);
}

static uint64_t rng_next(void)
{
   uint64_t z = (rng_state += UINT64_C(0x9e3779b97f4a7c15));
   z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
   z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
   return z ^ (z >> 31);
}

static unsigned rng_below(unsigned n)
{
   return n == 0 ? 0 : (unsigned)(rng_next() % n);
}

static uint64_t now_fs(void)
{
   vhpiTimeT t;
   vhpi_get_time(&t, NULL);
   return ((uint64_t)(uint32_t)t.high << 32) | t.low;
}

static const char *fmt_time(uint64_t fs)
{
   static char buf[4][48];
   static int n;
   char *b = buf[n++ & 3];
   if (fs % NS_FS == 0)
      snprintf(b, 48, "%" PRIu64, fs / NS_FS);
   else
      snprintf(b, 48, "%" PRIu64 ".%06" PRIu64, fs / NS_FS, fs % NS_FS);
   return b;
}

#define HIDDEN "<hidden>"

// True if the last VHPI call failed because the signal is not visible
static bool vhpi_hidden(void)
{
   vhpiErrorInfoT info;
   if (vhpi_check_error(&info) == 0 || info.message == NULL)
      return false;
   return strstr(info.message, "not visible") != NULL;
}

// "ok", "fail" or "hidden" for the result of a call that returns a status
static const char *status(bool ok)
{
   return ok ? "ok" : vhpi_hidden() ? "hidden" : "fail";
}

// The value as text; the format is the one the object has by default
// and std_logic and bit values come as the string of their literals
static const char *get_text(vhpiHandleT h, sig_class_t *cls_out)
{
   static char buf[8192];
   static char out[64];

   vhpiValueT v = {
      .format    = vhpiObjTypeVal,
      .bufSize   = sizeof(buf),
      .value.str = (vhpiCharT *)buf,
   };

   if (vhpi_get_value(h, &v) != 0)
      return vhpi_hidden() ? HIDDEN : "(error)";

   switch (v.format) {
   case vhpiLogicVal:
   case vhpiLogicVecVal:
      {
         vhpiValueT s = {
            .format    = vhpiBinStrVal,
            .bufSize   = sizeof(buf),
            .value.str = (vhpiCharT *)buf,
         };
         if (vhpi_get_value(h, &s) != 0)
            return "(error)";
         if (cls_out)
            *cls_out = C_LOGIC;
         return (const char *)s.value.str;
      }
   case vhpiSmallEnumVal:
      snprintf(out, sizeof(out), "%d", (int)v.value.smallenumv);
      return out;
   case vhpiEnumVal:
      snprintf(out, sizeof(out), "%d", (int)v.value.enumv);
      return out;
   case vhpiCharVal:
      snprintf(out, sizeof(out), "'%c'", v.value.ch);
      return out;
   case vhpiIntVal:
      snprintf(out, sizeof(out), "%d", (int)v.value.intg);
      if (cls_out)
         *cls_out = C_INT;
      return out;
   case vhpiLongIntVal:
      snprintf(out, sizeof(out), "%" PRId64, (int64_t)v.value.longintg);
      return out;
   case vhpiRealVal:
      snprintf(out, sizeof(out), "%g", v.value.real);
      return out;
   default:
      snprintf(out, sizeof(out), "(format %d)", (int)v.format);
      return out;
   }
}

static void add_sig(vhpiHandleT h)
{
   const char *name = (const char *)vhpi_get_str(vhpiFullNameP, h);
   if (name == NULL)
      return;

   const char *filter = getenv("NVC_PROBE_FILTER");
   if (filter != NULL && *filter && strstr(name, filter) == NULL)
      return;

   if (nsigs == MAX_SIGS)
      return;

   for (int i = 0; i < nsigs; i++) {
      if (strcmp(sigs[i].name, name) == 0)
         return;
   }

   if (sigs == NULL)
      sigs = calloc(MAX_SIGS, sizeof(probe_sig_t));

   sig_class_t cls = C_OTHER;
   const char *text = get_text(h, &cls);
   if (strcmp(text, "(error)") == 0 || strncmp(text, "(format", 7) == 0)
      return;

   probe_sig_t *s = &(sigs[nsigs++]);
   s->name   = strdup(name);
   s->handle = h;
   s->size   = vhpi_get(vhpiSizeP, h);
   s->cls    = cls;
   s->cb     = NULL;
}

static void collect_region(vhpiHandleT region, int depth)
{
   static const vhpiOneToManyT kinds[] = { vhpiSigDecls, vhpiPortDecls };
   for (size_t k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++) {
      vhpiHandleT it = vhpi_iterator(kinds[k], region), h;
      if (it == NULL)
         continue;
      while ((h = vhpi_scan(it)) != NULL)
         add_sig(h);
   }

   if (depth > 8)
      return;

   vhpiHandleT it = vhpi_iterator(vhpiInternalRegions, region), r;
   if (it == NULL)
      return;
   while ((r = vhpi_scan(it)) != NULL)
      collect_region(r, depth + 1);
}

static int cmp_sig(const void *a, const void *b)
{
   return strcmp(((const probe_sig_t *)a)->name,
                 ((const probe_sig_t *)b)->name);
}

// A path in a script is written with dots, "top.u1.cnt" for :top:u1:cnt,
// because the colon separates the fields
static int find_sig(const char *name)
{
   char path[512];
   if (strchr(name, ':') == NULL && name[0] != '.') {
      snprintf(path, sizeof(path), ":%s", name);
      for (char *p = path; *p; p++) {
         if (*p == '.')
            *p = ':';
      }
      name = path;
   }

   for (int i = 0; i < nsigs; i++) {
      if (strcasecmp(sigs[i].name, name) == 0)
         return i;
   }
   return -1;
}

static void add_action(uint64_t time, action_kind_t kind, int sig,
                       const char *name, const char *value)
{
   actions = realloc(actions, (nactions + 1) * sizeof(action_t));
   action_t *a = &(actions[nactions++]);
   a->time  = time;
   a->kind  = kind;
   a->sig   = sig;
   a->name  = name != NULL ? strdup(name) : NULL;
   a->value = value != NULL ? strdup(value) : NULL;
}

static char *random_value(const probe_sig_t *s)
{
   if (s->cls == C_INT) {
      char *v = malloc(16);
      snprintf(v, 16, "%u", rng_below(4));
      return v;
   }

   // std_logic characters: 0 1 X Z mostly known
   const int n = s->size > 0 ? s->size : 1;
   char *v = malloc(n + 1);
   for (int i = 0; i < n; i++) {
      const unsigned r = rng_below(20);
      v[i] = r == 0 ? 'X' : r == 1 ? 'Z' : '0' + (char)rng_below(2);
   }
   v[n] = '\0';
   return v;
}

static void generate(uint64_t seed, int count, uint64_t span, bool drive)
{
   rng_state = seed * UINT64_C(0x2545f4914f6cdd1d) + 12345;

   if (nsigs == 0)
      return;

   for (int i = 0; i < count; i++) {
      const uint64_t time = 1 + rng_next() % span;
      const int sig = (int)rng_below(nsigs);
      const unsigned r = rng_below(100);
      const bool can_put = sigs[sig].cls != C_OTHER;
      if (r < 38)
         add_action(time, A_GET, sig, NULL, NULL);
      else if (r < 55)
         add_action(time, A_CB, sig, NULL, NULL);
      else if (r < 65)
         add_action(time, A_UNCB, sig, NULL, NULL);
      else if (r < 70)
         add_action(time, A_SCAN, -1, NULL, NULL);
      else if (!drive || !can_put)
         add_action(time, A_GET, sig, NULL, NULL);
      else if (r < 82) {
         char *v = random_value(&(sigs[sig]));
         add_action(time, A_PUT, sig, NULL, v);
         free(v);
      }
      else if (r < 91) {
         char *v = random_value(&(sigs[sig]));
         add_action(time, A_FORCE, sig, NULL, v);
         free(v);
         if (rng_below(2))
            add_action(time + 1 + rng_below(20), A_RELEASE, sig, NULL, NULL);
      }
      else
         add_action(time, A_RELEASE, sig, NULL, NULL);
   }
}

static void parse_script(const char *script)
{
   char *copy = strdup(script), *next;
   for (char *item = copy; item != NULL && *item; item = next) {
      next = strchr(item, ';');
      if (next != NULL)
         *next++ = '\0';

      char *f[4] = { NULL, NULL, NULL, NULL };
      char *p = item;
      for (int i = 0; i < 4; i++) {
         f[i] = p;
         char *c = p != NULL ? strchr(p, ':') : NULL;
         if (c != NULL) {
            *c = '\0';
            p = c + 1;
         }
         else
            p = NULL;
      }

      if (f[1] == NULL)
         continue;

      const uint64_t time = strtoull(f[0], NULL, 10);
      static const struct { const char *name; action_kind_t kind; } kinds[] = {
         { "get", A_GET }, { "cb", A_CB }, { "uncb", A_UNCB },
         { "put", A_PUT }, { "force", A_FORCE }, { "release", A_RELEASE },
         { "scan", A_SCAN }, { "end", A_END },
         { "cball", A_CBALL }, { "uncball", A_UNCBALL },
      };
      for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
         if (strcmp(f[1], kinds[i].name) == 0)
            add_action(time, kinds[i].kind, -1, f[2], f[3]);
      }
   }
   free(copy);
}

static void on_change(const vhpiCbDataT *cb)
{
   probe_sig_t *s = cb->user_data;
   plog_cb("P %s cb %s %s", fmt_time(now_fs()), s->name,
           get_text(s->handle, NULL));
}

// Put the text as the string of literals, or as an integer
static bool put_text(probe_sig_t *s, const char *text, vhpiPutValueModeT mode)
{
   vhpiValueT v;
   if (s->cls == C_INT)
      v = (vhpiValueT){ .format = vhpiIntVal, .numElems = 1,
                        .value.intg = atoi(text) };
   else
      v = (vhpiValueT){ .format = vhpiBinStrVal,
                        .bufSize = strlen(text) + 1,
                        .value.str = (vhpiCharT *)text };
   vhpi_put_value(s->handle, &v, mode);
   vhpiErrorInfoT info;
   return vhpi_check_error(&info) == 0;
}

static void add_cb(probe_sig_t *s)
{
   if (s->cb != NULL)
      return;

   vhpiCbDataT cbd = {
      .reason    = vhpiCbValueChange,
      .cb_rtn    = on_change,
      .obj       = s->handle,
      .time      = (vhpiTimeT *)-1,
      .user_data = s,
   };
   s->cb = vhpi_register_cb(&cbd, vhpiReturnCb);
   plog("P %s cbreg %s %s", fmt_time(now_fs()), s->name,
        status(s->cb != NULL));
}

static void del_cb(probe_sig_t *s)
{
   if (s->cb == NULL)
      return;

   vhpi_remove_cb(s->cb);
   s->cb = NULL;
   plog("P %s cbdel %s", fmt_time(now_fs()), s->name);
}

static void run_action(const action_t *a)
{
   const uint64_t t = now_fs();
   probe_sig_t *s = NULL;
   if (a->kind != A_SCAN && a->kind != A_END && a->kind != A_CBALL
       && a->kind != A_UNCBALL) {
      int idx = a->sig >= 0 ? a->sig : find_sig(a->name ?: "");
      if (byname) {
         // Ask for the signal by name now, as a late client does
         char *name = strdup(idx >= 0 ? sigs[idx].name : a->name ?: "");
         vhpiHandleT h = *name
            ? vhpi_handle_by_name(name, NULL) : NULL;
         if (h != NULL && idx < 0) {
            add_sig(h);
            idx = find_sig(name);
         }
         else if (h != NULL)
            sigs[idx].handle = h;
         else
            idx = -1;
         free(name);
      }
      if (idx < 0) {
         plog("P %s nosig %s", fmt_time(t), a->name ?: "?");
         return;
      }
      s = &(sigs[idx]);
   }

   switch (a->kind) {
   case A_GET:
      plog("P %s get %s %s", fmt_time(t), s->name,
                  get_text(s->handle, NULL));
      break;

   case A_CB:
      add_cb(s);
      break;

   case A_UNCB:
      del_cb(s);
      break;

   case A_CBALL:
      // A viewer attaching to the whole design
      for (int i = 0; i < nsigs; i++)
         add_cb(&(sigs[i]));
      break;

   case A_UNCBALL:
      for (int i = 0; i < nsigs; i++)
         del_cb(&(sigs[i]));
      break;

   case A_PUT:
   case A_FORCE:
   case A_RELEASE: {
      const char *op = a->kind == A_PUT ? "put"
         : a->kind == A_FORCE ? "force" : "release";
      bool ok;
      if (a->kind == A_RELEASE) {
         vhpi_put_value(s->handle, NULL, vhpiRelease);
         vhpiErrorInfoT info;
         ok = vhpi_check_error(&info) == 0;
      }
      else
         ok = put_text(s, a->value ?: "0",
                       a->kind == A_PUT ? vhpiDepositPropagate
                       : vhpiForcePropagate);
      plog("P %s %s %s %s", fmt_time(t), op, s->name,
                  ok ? "ok" : vhpi_hidden() ? "hidden" : "error");
      plog("P %s get %s %s", fmt_time(t), s->name,
                  get_text(s->handle, NULL));
      break;
   }

   case A_SCAN:
      for (int i = 0; i < nsigs; i++)
         plog("P %s scan %s %s", fmt_time(t), sigs[i].name,
                     get_text(sigs[i].handle, NULL));
      break;

   case A_END:
      vhpi_control(vhpiFinish);
      break;
   }
}

static void on_time(const vhpiCbDataT *cb)
{
   const uint64_t t = now_fs() / NS_FS;
   while (next_action < nactions && actions[next_action].time <= t)
      run_action(&(actions[next_action++]));
}

static void on_end(const vhpiCbDataT *cb)
{
   const char *t = fmt_time(now_fs());
   if (ncb > 0)
      flush_cb();
   plog("P %s end", t);
   for (int i = 0; i < nsigs; i++)
      plog("P %s final %s %s", t, sigs[i].name,
           get_text(sigs[i].handle, NULL));
   if (strict)
      vhpi_printf("P digest %u %016" PRIx64, log_lines, digest);
   else {
      fprintf(stdout, "P digest %u %016" PRIx64 "\n", log_lines, digest);
      fflush(stdout);
   }
}

static void sort_actions(void)
{
   for (int i = 1; i < nactions; i++) {
      const action_t a = actions[i];
      int j = i - 1;
      while (j >= 0 && actions[j].time > a.time) {
         actions[j + 1] = actions[j];
         j--;
      }
      actions[j + 1] = a;
   }
}

static void on_start(const vhpiCbDataT *cb)
{
   vhpiHandleT root = vhpi_handle(vhpiRootInst, NULL);
   if (root != NULL)
      collect_region(root, 0);
   if (nsigs > 0)
      qsort(sigs, nsigs, sizeof(probe_sig_t), cmp_sig);

   const char *st = getenv("NVC_PROBE_STRICT");
   strict = st != NULL && atoi(st) != 0;
   const char *bn = getenv("NVC_PROBE_BYNAME");
   byname = bn != NULL && atoi(bn) != 0;

   const char *script = getenv("NVC_PROBE_SCRIPT");
   const char *seed = getenv("NVC_PROBE_SEED");
   if (script != NULL && *script)
      parse_script(script);
   if (seed != NULL && *seed) {
      const char *count = getenv("NVC_PROBE_COUNT");
      const char *span = getenv("NVC_PROBE_SPAN");
      const char *drive = getenv("NVC_PROBE_DRIVE");
      generate(strtoull(seed, NULL, 10),
               count != NULL ? atoi(count) : 40,
               span != NULL ? strtoull(span, NULL, 10) : 200,
               drive == NULL || atoi(drive) != 0);
   }

   plog("P 0 signals %d actions %d", nsigs, nactions);
   sort_actions();

   uint64_t last = UINT64_MAX;
   for (int i = 0; i < nactions; i++) {
      if (actions[i].time == last)
         continue;
      last = actions[i].time;

      const uint64_t fs = last * NS_FS;
      vhpiTimeT delay = { .high = (int32_t)(fs >> 32), .low = (uint32_t)fs };
      vhpiCbDataT cbd = {
         .reason = vhpiCbAfterDelay,
         .cb_rtn = on_time,
         .time   = &delay,
      };
      vhpi_register_cb(&cbd, 0);
   }
}

void vhpi_probe_startup(void)
{
   vhpiCbDataT start = {
      .reason = vhpiCbStartOfSimulation,
      .cb_rtn = on_start,
   };
   vhpi_register_cb(&start, 0);

   vhpiCbDataT end = {
      .reason = vhpiCbEndOfSimulation,
      .cb_rtn = on_end,
   };
   vhpi_register_cb(&end, 0);
}

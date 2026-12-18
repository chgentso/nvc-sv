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

// Late-observer probe: an application that attaches to a design after
// the simulation has started, as a waveform viewer, a debugger or a
// co-simulation client does.  At chosen times it reads values (nets,
// registers and memory words), registers and removes value-change
// callbacks, puts, forces and releases, and logs what it sees.  The log
// of a design must not depend on how the simulator evaluates it, so the
// same run with RTL islands on, with 2-state speculation off, without
// the island fast paths and with --rtl-islands=off must give the same
// text: a difference is a read of a value the simulator did not keep
// current, or an observer that attached without the current value.
//
// The actions come from a seed or from a script:
//
//   NVC_PROBE_SEED=n      random actions from seed n
//   NVC_PROBE_COUNT=n     number of random actions (default 40)
//   NVC_PROBE_SPAN=n      random actions fall in times 1 to n (default 200)
//   NVC_PROBE_DRIVE=0     random actions only observe (no put or force)
//   NVC_PROBE_SCRIPT=s    actions "time:kind:signal[:value];..." with time
//                         in simulation time units and kind one of get,
//                         cb, uncb, cball, uncball, put, force,
//                         release, scan, end
//   NVC_PROBE_FILTER=s    only signals whose full name contains s
//   NVC_PROBE_STRICT=1    also log the delta cycle and keep the order of the
//                         callbacks (default: the callbacks of a time step
//                         are logged sorted, without the delta cycle)
//   NVC_PROBE_BYNAME=1    resolve the signal of every action again with
//                         vpi_handle_by_name at the time of the action (an
//                         application that asks for signals by name, late);
//                         a script may then name signals the discovery did
//                         not list
//
// A request on a signal the simulator does not keep visible fails with an
// error whose text contains "not visible".  The probe logs that as the
// value "<hidden>" (get, scan, final), as "hidden" (cbreg, put, force and
// release) and registers no callback for it: a comparison accepts a hidden
// signal where the reference run has a value, but never a different value.
//
// Every line of the log starts with "P " and the time (and delta cycle), and
// the last line is "P digest <lines> <hash>" over all the others, so a
// comparison of that line alone still sees a missing, extra or changed line.

#include "vpi_user.h"
#include "vpi_ext_nvc.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SIGS   2048
#define MAX_WORDS  32

typedef struct {
   char     *name;
   vpiHandle handle;
   int       size;
   vpiHandle cb;
} probe_sig_t;

typedef enum {
   A_GET, A_CB, A_UNCB, A_PUT, A_FORCE, A_RELEASE, A_SCAN, A_END,
   A_CBALL, A_UNCBALL,
} action_kind_t;

typedef struct {
   uint64_t      time;
   action_kind_t kind;
   int           sig;      // Index or -1 for a name not found
   char         *name;     // Script name to resolve
   char         *value;
} action_t;

static probe_sig_t *sigs;
static int          nsigs;
static action_t    *actions;
static int          nactions;
static uint64_t     rng_state;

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

static uint64_t now(void)
{
   s_vpi_time t = { .type = vpiSimTime };
   vpi_get_time(NULL, &t);
   return ((uint64_t)t.high << 32) | t.low;
}

static uint64_t digest = UINT64_C(0xcbf29ce484222325);
static unsigned log_lines;
static bool     strict;     // NVC_PROBE_STRICT=1
static bool     byname;     // NVC_PROBE_BYNAME=1

#define CB_MAX 8192

static char    *cb_lines[CB_MAX];   // Callback lines of the current time
static int      ncb;
static uint64_t cb_time;

static void emit(const char *line)
{
   for (const char *p = line; *p; p++)
      digest = (digest ^ (unsigned char)*p) * UINT64_C(0x100000001b3);
   digest = (digest ^ '\n') * UINT64_C(0x100000001b3);
   log_lines++;

   vpi_printf("%s\n", line);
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

   settle(now());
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

   settle(now());
   cb_time = now();
   cb_lines[ncb++] = strdup(buf);
}

// Time, with the delta cycle in strict mode: "<time>+<delta>"
static const char *stamp(void)
{
   static char buf[4][48];
   static int n;
   char *b = buf[n++ & 3];
   if (strict)
      snprintf(b, 48, "%" PRIu64 "+%d", now(), (int)vpi_nvc_get_delta());
   else
      snprintf(b, 48, "%" PRIu64, now());
   return b;
}

#define HIDDEN "<hidden>"

// True if the last VPI call failed because the signal is not visible
static bool vpi_hidden(void)
{
   s_vpi_error_info info;
   if (vpi_chk_error(&info) == 0 || info.message == NULL)
      return false;
   return strstr(info.message, "not visible") != NULL;
}

static const char *get_bin(vpiHandle h)
{
   s_vpi_value v = { .format = vpiBinStrVal };
   vpi_get_value(h, &v);
   if (v.value.str == NULL && vpi_hidden())
      return HIDDEN;
   return v.value.str != NULL ? v.value.str : "(null)";
}

static bool vpi_failed(void)
{
   s_vpi_error_info info;
   return vpi_chk_error(&info) != 0;
}

// "ok", "fail" or "hidden" for the result of a call that returns a status
static const char *status(bool ok)
{
   return ok ? "ok" : vpi_hidden() ? "hidden" : "fail";
}

static void add_sig(const char *name, vpiHandle h)
{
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

   probe_sig_t *s = &(sigs[nsigs++]);
   s->name   = strdup(name);
   s->handle = h;
   s->size   = vpi_get(vpiSize, h);
   s->cb     = NULL;
}

static void collect_words(vpiHandle arr, PLI_INT32 elem_type)
{
   vpiHandle it = vpi_iterate(elem_type, arr), e;
   int n = 0;
   if (it == NULL)
      return;
   while ((e = vpi_scan(it)) != NULL) {
      if (n++ >= MAX_WORDS) {
         vpi_free_object(it);
         break;
      }
      const char *name = vpi_get_str(vpiFullName, e);
      if (name != NULL)
         add_sig(name, e);
   }
}

static void collect_kind(vpiHandle scope, PLI_INT32 type)
{
   vpiHandle it = vpi_iterate(type, scope), h;
   if (it == NULL)
      return;

   while ((h = vpi_scan(it)) != NULL) {
      const char *name = vpi_get_str(vpiFullName, h);
      if (name == NULL)
         continue;

      switch (vpi_get(vpiType, h)) {
      case vpiRegArray:
      case vpiMemory:
         collect_words(h, vpiReg);
         break;
      case vpiNetArray:
         collect_words(h, vpiNet);
         break;
      default:
         if (vpi_get(vpiSize, h) > 0)
            add_sig(name, h);
         break;
      }
   }
}

static void collect_scope(vpiHandle scope, int depth)
{
   collect_kind(scope, vpiNet);
   collect_kind(scope, vpiReg);
   collect_kind(scope, vpiRegArray);
   collect_kind(scope, vpiNetArray);

   if (depth > 6)
      return;

   vpiHandle it = vpi_iterate(vpiModule, scope), m;
   if (it == NULL)
      return;
   while ((m = vpi_scan(it)) != NULL)
      collect_scope(m, depth + 1);
}

static int cmp_sig(const void *a, const void *b)
{
   return strcmp(((const probe_sig_t *)a)->name,
                 ((const probe_sig_t *)b)->name);
}

static void discover(void)
{
   vpiHandle it = vpi_iterate(vpiModule, NULL), m;
   if (it == NULL)
      return;
   while ((m = vpi_scan(it)) != NULL)
      collect_scope(m, 0);

   if (nsigs > 0)
      qsort(sigs, nsigs, sizeof(probe_sig_t), cmp_sig);
}

static int find_sig(const char *name)
{
   for (int i = 0; i < nsigs; i++) {
      if (strcmp(sigs[i].name, name) == 0)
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

static char *random_value(int size)
{
   char *v = malloc(size + 1);
   for (int i = 0; i < size; i++) {
      const unsigned r = rng_below(20);
      v[i] = r == 0 ? 'x' : r == 1 ? 'z' : '0' + (char)(rng_below(2));
   }
   v[size] = '\0';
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
      if (r < 38)
         add_action(time, A_GET, sig, NULL, NULL);
      else if (r < 55)
         add_action(time, A_CB, sig, NULL, NULL);
      else if (r < 65)
         add_action(time, A_UNCB, sig, NULL, NULL);
      else if (r < 70)
         add_action(time, A_SCAN, -1, NULL, NULL);
      else if (!drive)
         add_action(time, A_GET, sig, NULL, NULL);
      else if (r < 82) {
         char *v = random_value(sigs[sig].size);
         add_action(time, A_PUT, sig, NULL, v);
         free(v);
      }
      else if (r < 91) {
         char *v = random_value(sigs[sig].size);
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

static PLI_INT32 on_change(p_cb_data cb)
{
   probe_sig_t *s = (probe_sig_t *)cb->user_data;
   plog_cb("P %s cb %s %s", stamp(), s->name,
           cb->value->value.str != NULL ? cb->value->value.str : "(null)");
   return 0;
}

static void put_value(probe_sig_t *s, const char *value, PLI_INT32 flag)
{
   s_vpi_value v = { .format = vpiBinStrVal, .value.str = (PLI_BYTE8 *)value };
   vpi_put_value(s->handle, &v, NULL, flag);
}

static void add_cb(probe_sig_t *s)
{
   if (s->cb != NULL)
      return;

   static s_vpi_value fmt = { .format = vpiBinStrVal };
   static s_vpi_time tm = { .type = vpiSuppressTime };
   s_cb_data cbd = {
      .reason    = cbValueChange,
      .cb_rtn    = on_change,
      .obj       = s->handle,
      .value     = &fmt,
      .time      = &tm,
      .user_data = (PLI_BYTE8 *)s,
   };
   s->cb = vpi_register_cb(&cbd);
   plog("P %s cbreg %s %s", stamp(), s->name, status(s->cb != NULL));
}

static void del_cb(probe_sig_t *s)
{
   if (s->cb == NULL)
      return;

   vpi_remove_cb(s->cb);
   s->cb = NULL;
   plog("P %s cbdel %s", stamp(), s->name);
}

static void run_action(const action_t *a)
{
   probe_sig_t *s = NULL;
   if (a->kind != A_SCAN && a->kind != A_END && a->kind != A_CBALL
       && a->kind != A_UNCBALL) {
      int idx = a->sig >= 0 ? a->sig : find_sig(a->name ?: "");
      if (byname) {
         // Ask for the signal by name now, as a late client does
         char *name = strdup(idx >= 0 ? sigs[idx].name : a->name ?: "");
         vpiHandle h = *name ? vpi_handle_by_name(name, NULL) : NULL;
         if (h != NULL && idx < 0 && vpi_get(vpiSize, h) > 0) {
            add_sig(name, h);
            idx = find_sig(name);
         }
         else if (h != NULL && idx >= 0)
            sigs[idx].handle = h;
         else
            idx = -1;
         free(name);
      }
      if (idx < 0) {
         plog("P %s nosig %s", stamp(), a->name ?: "?");
         return;
      }
      s = &(sigs[idx]);
   }

   switch (a->kind) {
   case A_GET: {
      const char *val = get_bin(s->handle);
      plog("P %s get %s %s", stamp(), s->name, val);
#ifdef vpiNvcAccess
      // The property of the object must agree with what a read does (0:
      // hidden).  Only a disagreement is logged, so the line never appears
      // in a run without reduced visibility.
      const bool hidden = strcmp(val, HIDDEN) == 0;
      const PLI_INT32 acc = vpi_get(vpiNvcAccess, s->handle);
      if (hidden && acc > 0)
         plog("P %s ERROR %s is hidden but vpiNvcAccess is %d", stamp(),
              s->name, (int)acc);
      else if (!hidden && acc == 0)
         plog("P %s ERROR %s is readable but vpiNvcAccess is 0", stamp(),
              s->name);
#endif
      break;
   }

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
      if (a->kind == A_RELEASE) {
         s_vpi_value v = { .format = vpiBinStrVal };
         vpi_put_value(s->handle, &v, NULL, vpiReleaseFlag);
      }
      else
         put_value(s, a->value ?: "0",
                   a->kind == A_PUT ? vpiNoDelay : vpiForceFlag);
      plog("P %s %s %s %s", stamp(), op, s->name,
                 vpi_hidden() ? "hidden" : vpi_failed() ? "error" : "ok");
      // The value after the call: a force or a put on a signal an island
      // owns must be visible at once
      plog("P %s get %s %s", stamp(), s->name, get_bin(s->handle));
      break;
   }

   case A_SCAN:
      for (int i = 0; i < nsigs; i++)
         plog("P %s scan %s %s", stamp(), sigs[i].name,
                    get_bin(sigs[i].handle));
      break;

   case A_END:
      vpi_control(vpiFinish, 0);
      break;
   }
}

static int next_action;

static PLI_INT32 on_time(p_cb_data cb)
{
   const uint64_t t = now();
   while (next_action < nactions && actions[next_action].time <= t)
      run_action(&(actions[next_action++]));
   return 0;
}

static PLI_INT32 on_end(p_cb_data cb)
{
   if (ncb > 0)
      flush_cb();
   plog("P %s end", stamp());
   for (int i = 0; i < nsigs; i++)
      plog("P %s final %s %s", stamp(), sigs[i].name,
           get_bin(sigs[i].handle));
   vpi_printf("P digest %u %016" PRIx64 "\n", log_lines, digest);
   return 0;
}

static void sort_actions(void)
{
   // Insertion sort by time, keeping the order of equal times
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

static PLI_INT32 on_start(p_cb_data cb)
{
   discover();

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

   plog("P signals %d actions %d", nsigs, nactions);
   sort_actions();

   uint64_t last = UINT64_MAX;
   for (int i = 0; i < nactions; i++) {
      if (actions[i].time == last)
         continue;
      last = actions[i].time;

      s_vpi_time delay = {
         .type = vpiSimTime,
         .high = (PLI_UINT32)(last >> 32),
         .low  = (PLI_UINT32)last,
      };
      s_cb_data cbd = {
         .reason = cbAfterDelay,
         .cb_rtn = on_time,
         .time   = &delay,
      };
      vpi_register_cb(&cbd);
   }
   return 0;
}

void vpi_probe_startup(void)
{
   s_cb_data start = { .reason = cbStartOfSimulation, .cb_rtn = on_start };
   vpi_register_cb(&start);
   s_cb_data end = { .reason = cbEndOfSimulation, .cb_rtn = on_end };
   vpi_register_cb(&end);
}

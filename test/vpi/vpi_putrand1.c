#include "vpi_test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Random sequences of puts, forces and releases (vpi_putrand1.sv).  The
// seed comes from VPI_PUTRAND_SEED.  Callbacks run at times 1 or 2 past a
// multiple of five and delayed puts land at 3 or 4 past one, so nothing
// races with the clock edges or with another callback.  The values of the
// design that changed are printed at the end of each time step.

#define END_TIME 200
#define MAX_OPS  4

static uint64_t rng_state;

static unsigned rng(unsigned n)
{
   // xorshift64*
   rng_state ^= rng_state >> 12;
   rng_state ^= rng_state << 25;
   rng_state ^= rng_state >> 27;
   return ((rng_state * UINT64_C(2685821657736338717)) >> 33) % n;
}

typedef struct {
   const char *name;
   int         width;
} target_t;

static const target_t targets[] = {
   { "kc", 4 }, { "kd", 2 }, { "kr", 4 }, { "g", 2 }, { "r", 4 },
   { "ac", 4 }, { "aa", 2 }, { "cv", 2 },
};

static const char *watched[] = {
   "clk", "kc", "kd", "kr", "g", "r", "ac", "aa", "cv",
   "pc[0]", "pc[1]", "pc[2]", "pc[3]", "nc[0]", "nc[1]", "nc[2]", "nc[3]",
   "pd[0]", "pd[1]", "nd[0]", "nd[1]",
   "pr[0]", "pr[1]", "pr[2]", "pr[3]", "nr[0]", "nr[1]", "nr[2]", "nr[3]",
   "pa[0]", "pa[1]", "pa[2]", "pa[3]", "na[0]", "na[1]", "na[2]", "na[3]",
   "pb[0]", "pb[1]", "nb[0]", "nb[1]",
};

#define NWATCHED (sizeof(watched) / sizeof(watched[0]))

static char last_value[NWATCHED][8];
static bool sync_pending;

static vpiHandle lookup(const char *name)
{
   char full[64];
   snprintf(full, sizeof(full), "vpi_putrand1.%s", name);
   return vpi_test_lookup(full);
}

static PLI_INT32 end_of_step(p_cb_data cb)
{
   // The values that changed in this time step
   sync_pending = false;

   char line[1024];
   size_t len = 0;
   for (size_t i = 0; i < NWATCHED; i++) {
      s_vpi_value v = { .format = vpiBinStrVal };
      vpi_get_value(lookup(watched[i]), &v);
      check_error();
      if (strcmp(v.value.str, last_value[i]) != 0) {
         len += snprintf(line + len, sizeof(line) - len, " %s=%s",
                         watched[i], v.value.str);
         snprintf(last_value[i], sizeof(last_value[i]), "%s", v.value.str);
      }
   }

   if (len > 0)
      vpi_printf("%u:%s\n", (unsigned)vpi_test_now(), line);

   return 0;
}

static void want_end_of_step(void)
{
   if (!sync_pending) {
      vpi_test_cb(cbReadOnlySynch, end_of_step, 0, NULL);
      sync_pending = true;
   }
}

static const char *kinds[] = {
   "put", "force", "release", "inertial", "transport", "pure"
};

static const PLI_INT32 kind_flags[] = {
   vpiNoDelay, vpiForceFlag, vpiReleaseFlag, vpiInertialDelay,
   vpiTransportDelay, vpiPureTransportDelay
};

// Kind k (an index of kinds) of what (a name, or a name and a bit) with
// value str, at time at for a delayed put
static void do_op(int k, const char *what, char *str, unsigned at)
{
   char name[32];
   int bit = -1;
   if (sscanf(what, "%31[^[][%d]", name, &bit) < 1)
      fail_if(true);

   vpiHandle h = lookup(name);
   if (bit >= 0) {
      h = vpi_handle_by_index(h, bit);
      check_handle(h);
   }

   const unsigned now = vpi_test_now();
   s_vpi_value v = { .format = vpiBinStrVal, .value.str = str };
   s_vpi_time tm = { .type = vpiSimTime };
   if (k >= 3)
      tm.low = at - now;

   vpi_put_value(h, kind_flags[k] == vpiReleaseFlag ? NULL : &v, &tm,
                 kind_flags[k]);
   check_error();

   if (kind_flags[k] == vpiReleaseFlag)
      vpi_printf("%u: %s %s\n", now, kinds[k], what);
   else if (k >= 3)
      vpi_printf("%u: %s %s=%s @%u\n", now, kinds[k], what, str, at);
   else
      vpi_printf("%u: %s %s=%s\n", now, kinds[k], what, str);
}

static void random_op(void)
{
   const target_t *t = &(targets[rng(sizeof(targets) / sizeof(targets[0]))]);

   char what[32];
   int width = t->width;
   if (rng(4) != 0) {
      snprintf(what, sizeof(what), "%s[%d]", t->name, rng(t->width));
      width = 1;
   }
   else
      snprintf(what, sizeof(what), "%s", t->name);

   char str[8];
   for (int i = 0; i < width; i++)
      str[i] = rng(10) == 0 ? 'x' : '0' + rng(2);
   str[width] = '\0';

   const unsigned now = vpi_test_now();
   unsigned at = 0;
   int k;
   switch (rng(8)) {
   case 0: case 1: k = 1; break;
   case 2: k = 2; break;
   case 3: case 4:
      // Land at 3 or 4 past a multiple of five
      at = (now / 5 + 1 + rng(2)) * 5 + 3 + rng(2);
      k = 3 + rng(3);
      break;
   default: k = 0; break;
   }

   do_op(k, what, str, at);
}

// VPI_PUTRAND_OPS replaces the random operations with a list such as
// "17 put kr 1001; 17 force g[0] 0; 32 release kr[0]; 37 pure kd[1] 0 49"
static const char *script;

static void script_ops(unsigned now)
{
   for (const char *p = script; p != NULL && *p != '\0'; ) {
      unsigned t, at = 0;
      char kind[16], what[32], str[8] = "";
      const int n = sscanf(p, " %u %15s %31[^; ] %7[^; ] %u", &t, kind, what, str,
                           &at);
      if (t == now && n >= 3) {
         int k = 0;
         while (k < 6 && strcmp(kinds[k], kind) != 0)
            k++;
         fail_if(k == 6);
         do_op(k, what, str, at);
      }
      if ((p = strchr(p, ';')) != NULL)
         p++;
   }
}

static PLI_INT32 tick(p_cb_data cb)
{
   const unsigned now = vpi_test_now();
   const unsigned phase = now % 5;

   if (script != NULL)
      script_ops(now);
   else if ((phase == 1 || phase == 2) && rng(3) == 0) {
      const int nops = 1 + rng(MAX_OPS);
      for (int i = 0; i < nops; i++)
         random_op();
   }

   want_end_of_step();

   if (now + 1 < END_TIME)
      vpi_test_cb(cbAfterDelay, tick, 1, NULL);

   return 0;
}

static PLI_INT32 on_start(p_cb_data cb)
{
   const char *seed = getenv("VPI_PUTRAND_SEED");
   rng_state = 0x9e3779b97f4a7c15ull ^ (seed ? strtoull(seed, NULL, 0) : 1);
   for (int i = 0; i < 4; i++)
      rng(2);

   if ((script = getenv("VPI_PUTRAND_OPS")) != NULL)
      vpi_printf("ops %s\n", script);
   else
      vpi_printf("seed %s\n", seed ? seed : "1");
   vpi_test_cb(cbAfterDelay, tick, 1, NULL);
   return 0;
}

static PLI_INT32 on_end(p_cb_data cb)
{
   vpi_test_pass();
   return 0;
}

void vpi_putrand1_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, on_start, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, on_end, 0, NULL);
}

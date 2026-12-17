#include "vpi_test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// A script of VPI operations on nets which only the waveform dump reads,
// taken from the environment variable WDIR_OPS as a list "op:time:name[:val]"
// separated by semicolons.  The operations print what they see so that a
// run with the direct waveform feed can be compared with one without it.
//
//   get      read the value at the time (-1 is the start of simulation)
//   cb       register a value change callback which prints each change
//   put      vpi_put_value with vpiNoDelay
//   force    vpi_put_value with vpiForceFlag
//   release  vpi_put_value with vpiReleaseFlag
//   ro       read in a cbReadOnlySynch callback at the time
//   cg       in a value change callback of the net read the net val=<name>
//   cf       in a value change callback of the net force <name>=<value>

typedef struct {
   char op[16];
   long t;
   char name[128];
   char val[64];
} op_t;

static op_t ops[64];
static int  nops;

static long now(void)
{
   s_vpi_time t = { .type = vpiSimTime };
   vpi_get_time(NULL, &t);
   return t.low;
}

static void show(const char *tag, vpiHandle h, const char *name)
{
   s_vpi_value v = { .format = vpiBinStrVal };
   vpi_get_value(h, &v);
   printf("%s %ld %s = %s\n", tag, now(), name, v.value.str);
}

static PLI_INT32 on_change(p_cb_data cb)
{
   printf("CB %ld %s = %s\n", now(), (char *)cb->user_data,
          cb->value->value.str);
   return 0;
}

static PLI_INT32 ro_cb(p_cb_data cb)
{
   op_t *o = (op_t *)cb->user_data;
   show("RO", vpi_handle_by_name(o->name, NULL), o->name);
   return 0;
}

static PLI_INT32 chain_cb(p_cb_data cb)
{
   op_t *o = (op_t *)cb->user_data;
   char tgt[64] = "", val[64] = "";
   sscanf(o->val, "%63[^=]=%63s", tgt, val);
   vpiHandle h = vpi_handle_by_name(tgt, NULL);
   if (h == NULL) {
      printf("NOHANDLE %s\n", tgt);
      return 0;
   }
   if (strcmp(o->op, "cg") == 0)
      show("CG", h, tgt);
   else {
      s_vpi_value v = { .format = vpiBinStrVal };
      v.value.str = val;
      vpi_put_value(h, &v, NULL, vpiForceFlag);
      printf("CF %ld %s\n", now(), tgt);
   }
   return 0;
}

static void doop(op_t *o)
{
   vpiHandle h = vpi_handle_by_name(o->name, NULL);
   if (h == NULL) {
      printf("NOHANDLE %s\n", o->name);
      return;
   }

   if (strcmp(o->op, "get") == 0)
      show("GET", h, o->name);
   else if (strcmp(o->op, "cb") == 0 || strcmp(o->op, "cg") == 0
            || strcmp(o->op, "cf") == 0) {
      static s_vpi_value vals[64];
      static int next;
      vals[next].format = vpiBinStrVal;
      s_vpi_time t = { .type = vpiSimTime };
      s_cb_data c = {
         .reason    = cbValueChange,
         .cb_rtn    = strcmp(o->op, "cb") == 0 ? on_change : chain_cb,
         .obj       = h,
         .value     = &vals[next++],
         .time      = &t,
         .user_data = strcmp(o->op, "cb") == 0 ? (void *)o->name : (char *)o,
      };
      vpi_register_cb(&c);
   }
   else if (strcmp(o->op, "ro") == 0) {
      s_vpi_time t = { .type = vpiSimTime };
      s_cb_data c = {
         .reason = cbReadOnlySynch, .cb_rtn = ro_cb, .time = &t,
         .user_data = (char *)o,
      };
      vpi_register_cb(&c);
   }
   else {
      s_vpi_value v = { .format = vpiBinStrVal };
      v.value.str = o->val;
      const int fl = strcmp(o->op, "put") == 0 ? vpiNoDelay
         : strcmp(o->op, "force") == 0 ? vpiForceFlag : vpiReleaseFlag;
      vpi_put_value(h, &v, NULL, fl);
      printf("%s %ld %s\n", o->op, now(), o->name);
   }
}

static PLI_INT32 timed(p_cb_data cb)
{
   doop((op_t *)cb->user_data);
   return 0;
}

static PLI_INT32 start_of_sim(p_cb_data cb)
{
   for (int i = 0; i < nops; i++) {
      if (ops[i].t < 0)
         doop(&ops[i]);
      else
         vpi_test_cb(cbAfterDelay, timed, ops[i].t, (char *)&ops[i]);
   }
   return 0;
}

static PLI_INT32 end_of_sim(p_cb_data cb)
{
   vpi_test_pass();
   return 0;
}

void vpi_wdirect2_startup(void)
{
   const char *env = getenv("WDIR_OPS");
   if (env != NULL) {
      char *copy = strdup(env), *save = NULL;
      for (char *s = strtok_r(copy, ";", &save); s != NULL && nops < 64;
           s = strtok_r(NULL, ";", &save)) {
         op_t *o = &ops[nops++];
         sscanf(s, "%15[^:]:%ld:%127[^:]:%63s", o->op, &o->t, o->name, o->val);
      }
      free(copy);   // The operations keep their own copies
   }

   vpi_test_cb(cbStartOfSimulation, start_of_sim, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, end_of_sim, 0, NULL);
}

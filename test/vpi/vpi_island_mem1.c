#include "vpi_test.h"

#include <stdio.h>

#define MEM "vpi_island_mem1.u.mem"
#define SH  "vpi_island_mem1.u.sh"

static void show(const char *what, const char *name, int index)
{
   vpiHandle arr = vpi_test_lookup(name);
   vpiHandle w = vpi_handle_by_index(arr, index);
   check_error();
   check_handle(w);

   s_vpi_value v = { .format = vpiBinStrVal };
   vpi_get_value(w, &v);
   check_error();
   vpi_printf("%s %s[%d]=%s\n", what, name + 16, index, v.value.str);
}

static void put(const char *name, int index, int value, int flags)
{
   vpiHandle arr = vpi_test_lookup(name);
   vpiHandle w = vpi_handle_by_index(arr, index);
   check_handle(w);
   s_vpi_value v = { .format = vpiIntVal, .value.integer = value };
   vpi_put_value(w, &v, NULL, flags);
   check_error();
}

static PLI_INT32 on_change(p_cb_data cb)
{
   s_vpi_time t = { .type = vpiSimTime };
   vpi_get_time(NULL, &t);
   vpi_printf("%u: change mem[%d]=%02x\n", t.low, (int)(intptr_t)cb->user_data,
              (unsigned)cb->value->value.integer);
   return 0;
}

// Before the first write of the word and of its neighbours
static PLI_INT32 at_8(p_cb_data cb)
{
   show("t8", MEM, 0);
   show("t8", MEM, 37);
   show("t8", SH, 0x155);
   return 0;
}

static PLI_INT32 at_1000(p_cb_data cb)
{
   vpi_printf("1000: read\n");
   show("t1000", MEM, 0);
   show("t1000", MEM, 37);
   show("t1000", MEM, 74);
   show("t1000", MEM, 8000);   // Never written
   show("t1000", SH, 37 ^ 0x155);
   show("t1000", SH, 8000);

   // A callback on a word that is written again later
   vpiHandle arr = vpi_test_lookup(MEM);
   vpiHandle w = vpi_handle_by_index(arr, 74);
   static s_vpi_value v = { .format = vpiIntVal };
   static s_vpi_time tm = { .type = vpiSuppressTime };
   s_cb_data cbd = {
      .reason    = cbValueChange,
      .cb_rtn    = on_change,
      .obj       = w,
      .value     = &v,
      .time      = &tm,
      .user_data = (PLI_BYTE8 *)(intptr_t)74,
   };
   check_handle(vpi_register_cb(&cbd));
   return 0;
}

static PLI_INT32 at_1500(p_cb_data cb)
{
   vpi_printf("1500: write\n");
   put(MEM, 5, 0xa5, 0);
   put(SH, 8001, 0x3c, 0);
   show("t1500", MEM, 5);
   show("t1500", SH, 8001);
   show("t1500", MEM, 0);
   return 0;
}

static PLI_INT32 at_2000(p_cb_data cb)
{
   vpi_printf("2000: force\n");
   put(MEM, 37, 0x77, vpiForceFlag);
   show("t2000", MEM, 37);
   show("t2000", MEM, 38);
   return 0;
}

static PLI_INT32 at_2500(p_cb_data cb)
{
   vpi_printf("2500: release\n");
   put(MEM, 37, 0, vpiReleaseFlag);
   show("t2500", MEM, 37);
   show("t2500", MEM, 5);
   return 0;
}

static PLI_INT32 at_3900(p_cb_data cb)
{
   vpi_printf("3900: read again\n");
   show("t3900", MEM, 74);
   show("t3900", MEM, 5);
   show("t3900", MEM, 8000);
   show("t3900", SH, 8001);
   return 0;
}

static PLI_INT32 on_start(p_cb_data cb)
{
   vpi_test_cb(cbAfterDelay, at_8, 8, NULL);
   vpi_test_cb(cbAfterDelay, at_1000, 1000, NULL);
   vpi_test_cb(cbAfterDelay, at_1500, 1500, NULL);
   vpi_test_cb(cbAfterDelay, at_2000, 2000, NULL);
   vpi_test_cb(cbAfterDelay, at_2500, 2500, NULL);
   vpi_test_cb(cbAfterDelay, at_3900, 3900, NULL);
   return 0;
}

static PLI_INT32 on_end(p_cb_data cb)
{
   vpi_test_pass();
   return 0;
}

void vpi_island_mem1_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, on_start, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, on_end, 0, NULL);
}

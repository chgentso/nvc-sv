#include "vpi_test.h"

#include <stdio.h>

// Puts into bits of a net that continuous assignments write
// (vpi_svsim_dep2.sv)

static vpiHandle bit_of(int i)
{
   vpiHandle kc = vpi_test_lookup("vpi_svsim_dep2.kc");
   vpiHandle h = vpi_handle_by_index(kc, i);
   check_handle(h);
   return h;
}

static void put(int i, int value, PLI_INT32 flags, unsigned delay)
{
   s_vpi_value v = { .format = vpiIntVal, .value.integer = value };
   s_vpi_time t = { .type = vpiSimTime, .low = delay };
   vpi_put_value(bit_of(i), &v, &t, flags);
   check_error();

   s_vpi_value r = { .format = vpiBinStrVal };
   vpi_get_value(vpi_test_lookup("vpi_svsim_dep2.kc"), &r);
   check_error();
   vpi_printf("%u: put kc[%d]=%d flags=%d delay=%u kc=%s\n",
              (unsigned)vpi_test_now(), i, value, (int)flags, delay,
              r.value.str);
}

static PLI_INT32 at_23(p_cb_data cb)
{
   // The clock is low: kc[0] rises at 24, and stays high when the clock
   // rises at 25
   put(0, 1, vpiTransportDelay, 1);
   return 0;
}

static PLI_INT32 at_43(p_cb_data cb)
{
   // kc[1] rises (not a negative edge) and stays high until the clock
   // falls at 50; kc[2] is not forced
   put(1, 1, vpiNoDelay, 0);
   put(2, 0, vpiReleaseFlag, 0);
   return 0;
}

static PLI_INT32 at_63(p_cb_data cb)
{
   put(3, 1, vpiInertialDelay, 1);
   return 0;
}

static PLI_INT32 on_start(p_cb_data cb)
{
   vpi_test_cb(cbAfterDelay, at_23, 23, NULL);
   vpi_test_cb(cbAfterDelay, at_43, 43, NULL);
   vpi_test_cb(cbAfterDelay, at_63, 63, NULL);
   return 0;
}

static PLI_INT32 on_end(p_cb_data cb)
{
   vpi_test_pass();
   return 0;
}

void vpi_svsim_dep2_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, on_start, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, on_end, 0, NULL);
}

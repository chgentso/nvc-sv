#include "vpi_test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Arrays of interface instances and arrays of interface ports
// (vpi_ifarr1.sv): sizes, ranges, IO declarations and elements of a port
// selected by its declared index

static int get_int_value(vpiHandle h)
{
   s_vpi_value value = { .format = vpiIntVal };
   vpi_get_value(h, &value);
   check_error();
   vpi_release_handle(h);
   return value.value.integer;
}

static void print_range(const char *what, vpiHandle h)
{
   vpiHandle l = vpi_handle(vpiLeftRange, h);
   vpiHandle r = vpi_handle(vpiRightRange, h);
   check_handle(l);
   check_handle(r);
   vpi_printf("%s: size %d range [%d:%d]\n", what, (int)vpi_get(vpiSize, h),
              get_int_value(l), get_int_value(r));
}

static void print_actual(const char *what, vpiHandle h)
{
   vpiHandle a = vpi_handle(vpiActual, h);
   check_handle(a);
   vpi_printf("%s: %s %s -> %s %s\n", what, vpi_get_str(vpiType, h),
              vpi_get_str(vpiFullName, h), vpi_get_str(vpiType, a),
              vpi_get_str(vpiFullName, a));
   vpi_release_handle(a);
}

static PLI_INT32 put_through_port(p_cb_data cb)
{
   // A signal through an element is the signal of the actual element
   vpiHandle x = vpi_test_lookup("vpi_ifarr1.u.p[2].x");
   check_string(vpi_get_str(vpiFullName, x), "vpi_ifarr1.arr[1].x");
   s_vpi_value v = { .format = vpiIntVal, .value.integer = 0x5a };
   vpi_put_value(x, &v, NULL, vpiNoDelay);
   check_error();
   vpi_release_handle(x);
   return 0;
}

static PLI_INT32 start_of_sim(p_cb_data cb)
{
   // A local array of interface instances
   vpiHandle arr = vpi_test_lookup("vpi_ifarr1.arr");
   check_string(vpi_get_str(vpiType, arr), "vpiInterfaceArray");
   print_range("arr", arr);

   vpiHandle e = vpi_handle_by_index(arr, 1);
   check_handle(e);
   check_string(vpi_get_str(vpiFullName, e), "vpi_ifarr1.arr[1]");
   vpi_release_handle(e);
   fail_unless(vpi_handle_by_index(arr, 3) == NULL);

   // The array of interface ports and its IO declaration
   vpiHandle p = vpi_test_lookup("vpi_ifarr1.u.p");
   check_int(vpi_get(vpiArray, p), 1);
   print_range("p", p);
   print_actual("p", p);

   vpiHandle u = vpi_test_lookup("vpi_ifarr1.u");
   vpiHandle it = vpi_iterate(vpiIODecl, u);
   check_handle(it);
   for (vpiHandle io; (io = vpi_scan(it)); vpi_release_handle(io)) {
      const char *name = vpi_get_str(vpiName, io);
      char what[64];
      snprintf(what, sizeof(what), "io %s dir %d", name,
               (int)vpi_get(vpiDirection, io));
      print_range(what, io);

      vpiHandle expr = vpi_handle(vpiExpr, io);
      check_handle(expr);
      vpi_printf("io %s expr %s %s\n", name, vpi_get_str(vpiType, expr),
                 vpi_get_str(vpiFullName, expr));
      vpi_release_handle(expr);
   }

   // Each element of the port by its declared index
   for (int i = 0; i <= 4; i++) {
      vpiHandle pe = vpi_handle_by_index(p, i);
      if (pe == NULL) {
         vpi_printf("p[%d]: none\n", i);
         continue;
      }

      char what[16];
      snprintf(what, sizeof(what), "p[%d]", i);
      print_actual(what, pe);
      vpi_release_handle(pe);
   }

   vpiHandle q = vpi_test_lookup("vpi_ifarr1.u.q");
   print_range("q", q);
   vpiHandle q1 = vpi_test_lookup("vpi_ifarr1.u.q[1]");
   print_actual("q[1]", q1);

   // Distinct elements are distinct objects
   vpiHandle p1 = vpi_handle_by_index(p, 1);
   vpiHandle p1n = vpi_test_lookup("vpi_ifarr1.u.p[1]");
   vpiHandle p2 = vpi_handle_by_index(p, 2);
   check_int(vpi_compare_objects(p1, p1n), 1);
   check_int(vpi_compare_objects(p1, p2), 0);

   vpi_test_cb(cbAfterDelay, put_through_port, 1, NULL);

   vpi_release_handle(p1);
   vpi_release_handle(p1n);
   vpi_release_handle(p2);
   vpi_release_handle(q1);
   vpi_release_handle(q);
   vpi_release_handle(u);
   vpi_release_handle(p);
   vpi_release_handle(arr);
   return 0;
}

static PLI_INT32 end_of_sim(p_cb_data cb)
{
   vpi_test_pass();
   return 0;
}

void vpi_ifarr1_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, start_of_sim, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, end_of_sim, 0, NULL);
}

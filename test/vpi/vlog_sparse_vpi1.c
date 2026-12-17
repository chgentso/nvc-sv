#include "vpi_test.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

static void expect_error_substr(const char *substr, const char *what)
{
   s_vpi_error_info info;
   if (!vpi_chk_error(&info))
      vpi_test_fail(__FILE__, __LINE__, "expected VPI error for %s", what);
   else if (info.message == NULL || strstr(info.message, substr) == NULL)
      vpi_test_fail(__FILE__, __LINE__,
                    "expected '%s' in VPI error for %s, got '%s'",
                    substr, what, info.message ? info.message : "(null)");
}

static void check_hex(vpiHandle h, const char *expect)
{
   s_vpi_value val = { .format = vpiHexStrVal };
   vpi_get_value(h, &val);
   check_error();
   check_string(val.value.str, expect);
}

static PLI_INT32 dummy_cb(p_cb_data cb)
{
   (void)cb;
   return 0;
}

static PLI_INT32 at_5(p_cb_data cb)
{
   (void)cb;

   vpiHandle mem  = vpi_test_lookup("vlog_sparse_vpi1.mem");
   vpiHandle bmem = vpi_test_lookup("vlog_sparse_vpi1.bmem");
   vpiHandle huge = vpi_test_lookup("vlog_sparse_vpi1.huge");

   // 1. vpiSize on 2**27 sparse array
   PLI_INT32 sz = vpi_get(vpiSize, mem);
   check_error();
   check_int(sz, 134217728);

   // Left/right ranges on 2**27 sparse array
   vpiHandle lr = check_handle(vpi_handle(vpiLeftRange, mem));
   vpiHandle rr = check_handle(vpi_handle(vpiRightRange, mem));
   s_vpi_value lv = { .format = vpiIntVal }, rv = { .format = vpiIntVal };
   vpi_get_value(lr, &lv);
   check_error();
   vpi_get_value(rr, &rv);
   check_error();
   check_int(lv.value.integer, 0);
   check_int(rv.value.integer, 134217727);
   vpi_free_object(lr);
   vpi_free_object(rr);

   // 2. vpiSize on > INT32_MAX sparse array -> vpiUndefined + error
   PLI_INT32 hsz = vpi_get(vpiSize, huge);
   check_int(hsz, vpiUndefined);
   expect_error_substr("PLI_INT32", "vpiSize on > INT32_MAX sparse array");

   // 3. vpi_handle_by_index + get/put on 4-state 2**27 array
   vpiHandle e0    = check_handle(vpi_handle_by_index(mem, 0));
   vpiHandle e1024 = check_handle(vpi_handle_by_index(mem, 1024));
   vpiHandle e50k  = check_handle(vpi_handle_by_index(mem, 50000));
   vpiHandle e3    = check_handle(vpi_handle_by_index(mem, 3));
   vpiHandle e5    = check_handle(vpi_handle_by_index(mem, 5));

   check_hex(e0, "11223344");
   check_hex(e1024, "deadbeef");
   // Untouched word reads as x without allocating
   check_hex(e50k, "xxxxxxxx");

   // Normal vpi_put_value (vpiNoDelay) + read-back
   s_vpi_value pv = { .format = vpiIntVal, .value.integer = (PLI_INT32)0xcafebabeu };
   vpi_put_value(e3, &pv, NULL, vpiNoDelay);
   check_error();
   check_hex(e3, "cafebabe");

   // Normal vpi_put_value (vpiInertialDelay, 0 delay) + read-back
   s_vpi_value pv2 = { .format = vpiIntVal, .value.integer = 0x55aa1234 };
   s_vpi_time t0 = { .type = vpiSimTime };
   vpi_put_value(e5, &pv2, &t0, vpiInertialDelay);
   check_error();
   check_hex(e5, "55aa1234");

   // 4. 2-state 64-bit sparse array: untouched reads 0, put + read-back
   vpiHandle b0   = check_handle(vpi_handle_by_index(bmem, 0));
   vpiHandle b50k = check_handle(vpi_handle_by_index(bmem, 50000));
   vpiHandle b2   = check_handle(vpi_handle_by_index(bmem, 2));

   check_hex(b0, "0123456789abcdef");
   check_hex(b50k, "0000000000000000");

   s_vpi_value bpv = { .format = vpiHexStrVal, .value.str = "fedcba9876543210" };
   vpi_put_value(b2, &bpv, NULL, vpiNoDelay);
   check_error();
   check_hex(b2, "fedcba9876543210");

   // 5. > INT32_MAX sparse array: untouched reads x, put + read-back
   vpiHandle h2   = check_handle(vpi_handle_by_index(huge, 2));
   vpiHandle h100 = check_handle(vpi_handle_by_index(huge, 100000));
   vpiHandle h1   = check_handle(vpi_handle_by_index(huge, 1));

   check_hex(h2, "5a");
   check_hex(h100, "xx");

   s_vpi_value hpv = { .format = vpiIntVal, .value.integer = 0xa5 };
   vpi_put_value(h1, &hpv, NULL, vpiNoDelay);
   check_error();
   check_hex(h1, "a5");

   // 6. Lazy vpi_iterate(vpiReg, mem): 4 scans must be O(1) memory
   vpiHandle it = check_handle(vpi_iterate(vpiReg, mem));
   for (int i = 0; i < 4; i++) {
      vpiHandle el = check_handle(vpi_scan(it));
      if (i == 0)
         check_hex(el, "11223344");
      else if (i == 1 || i == 2)
         check_hex(el, "xxxxxxxx");
      else if (i == 3)
         check_hex(el, "cafebabe");
      vpi_free_object(el);
   }
   vpi_free_object(it);
   check_error();

   // Lazy vpi_iterate(vpiMemoryWord, huge): 3 scans on > INT32_MAX array
   vpiHandle hit = check_handle(vpi_iterate(vpiMemoryWord, huge));
   for (int i = 0; i < 3; i++) {
      vpiHandle el = check_handle(vpi_scan(hit));
      if (i == 0)
         check_hex(el, "xx");
      else if (i == 1)
         check_hex(el, "a5");
      else if (i == 2)
         check_hex(el, "5a");
      vpi_free_object(el);
   }
   vpi_free_object(hit);
   check_error();

   // 7. cbValueChange on sparse array and element -> NULL + sorry
   s_vpi_value cbv = { .format = vpiIntVal };
   s_vpi_time cbt = { .type = vpiSuppressTime };
   s_cb_data cbd = {
      .reason = cbValueChange,
      .cb_rtn = dummy_cb,
      .obj    = mem,
      .value  = &cbv,
      .time   = &cbt,
   };
   fail_if(vpi_register_cb(&cbd) != NULL);
   expect_error_substr("sorry", "cbValueChange on sparse array");

   cbd.obj = e0;
   fail_if(vpi_register_cb(&cbd) != NULL);
   expect_error_substr("sorry", "cbValueChange on sparse element");

   // 8. vpiForceFlag / vpiReleaseFlag on sparse element and array -> NULL + sorry
   s_vpi_value fv = { .format = vpiIntVal, .value.integer = 0x12345678 };
   fail_if(vpi_put_value(e0, &fv, NULL, vpiForceFlag) != NULL);
   expect_error_substr("sorry", "vpiForceFlag on sparse element");

   fail_if(vpi_put_value(e0, NULL, NULL, vpiReleaseFlag) != NULL);
   expect_error_substr("sorry", "vpiReleaseFlag on sparse element");

   fail_if(vpi_put_value(mem, &fv, NULL, vpiForceFlag) != NULL);
   expect_error_substr("sorry", "vpiForceFlag on sparse array");

   vpi_free_object(e0);
   vpi_free_object(e1024);
   vpi_free_object(e50k);
   vpi_free_object(e3);
   vpi_free_object(e5);
   vpi_free_object(b0);
   vpi_free_object(b50k);
   vpi_free_object(b2);
   vpi_free_object(h2);
   vpi_free_object(h100);
   vpi_free_object(h1);
   vpi_free_object(mem);
   vpi_free_object(bmem);
   vpi_free_object(huge);

   return 0;
}

static PLI_INT32 on_start(p_cb_data cb)
{
   (void)cb;
   vpi_test_cb(cbAfterDelay, at_5, 5, NULL);
   return 0;
}

static PLI_INT32 on_end(p_cb_data cb)
{
   (void)cb;
   vpi_test_pass();
   return 0;
}

void vlog_sparse_vpi1_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, on_start, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, on_end, 0, NULL);
}

#include "vpicls_util.h"

// Elements of associative arrays with several entries in regress/vpi_assoc1.sv

// The keys and values of the elements in iteration order, as text
static void list(vpiHandle arr, char *buf, size_t len, bool str_key,
                 bool str_val)
{
   buf[0] = '\0';
   vpiHandle it = vpi_iterate(vpiVarSelect, arr);
   vpiHandle e;
   while (it != NULL && (e = vpi_scan(it)) != NULL) {
      vpiHandle ix = check_handle(vpi_handle(vpiIndex, e));
      char one[96];
      if (str_key && str_val) {
         char key[64];   // The helper returns a static buffer
         snprintf(key, sizeof(key), "%s", vpicls_str(ix, vpiStringVal));
         snprintf(one, sizeof(one), "%s=%s", key, vpicls_str(e, vpiStringVal));
      }
      else if (str_key)
         snprintf(one, sizeof(one), "%s=%d", vpicls_str(ix, vpiStringVal),
                  vpicls_int(e));
      else
         snprintf(one, sizeof(one), "%d=%d", vpicls_int(ix), vpicls_int(e));
      strncat(buf, buf[0] ? " " : "", len - strlen(buf) - 1);
      strncat(buf, one, len - strlen(buf) - 1);
      vpi_release_handle(ix);
      vpi_release_handle(e);
   }
}

static vpiHandle member(const vpicls_members_t *ms, const char *name)
{
   for (int i = 0; i < ms->n; i++) {
      if (strcmp(ms->item[i].name, name) == 0) {
         check_int(ms->item[i].kind, vpiNvcMemAssoc);
         return check_handle(ms->item[i].handle);
      }
   }

   vpi_test_fail(__FILE__, __LINE__, "no member %s", name);
   return NULL;
}

static PLI_INT32 at_3ns(p_cb_data cb)
{
   char buf[256];

   vpiHandle m = vpi_test_lookup("vpi_assoc1");

   // Variables of the module
   vpiHandle m_str = vpicls_var(m, "m_str", 0);
   check_int(vpi_get(vpiArrayType, m_str), vpiAssocArray);
   check_int(vpi_get(vpiSize, m_str), 3);
   list(m_str, buf, sizeof(buf), true, false);
   check_string(buf, "one=1 three=3 two=2");

   vpiHandle m_int = vpicls_var(m, "m_int", 0);
   check_int(vpi_get(vpiSize, m_int), 4);
   list(m_int, buf, sizeof(buf), false, false);
   check_string(buf, "1=10 3=30 5=50 7=70");

   // An element is found by its integer key
   vpiHandle five = check_handle(vpi_handle_by_index(m_int, 5));
   check_int(vpicls_int(five), 50);
   check_int(vpicls_int(check_handle(vpi_handle_by_index(m_int, 1))), 10);
   check_int(vpicls_int(check_handle(vpi_handle_by_index(m_int, 7))), 70);

   // Properties of an object
   vpiHandle h = vpicls_var(m, "h", 0);
   vpiHandle obj = check_handle(vpi_handle(vpiClassObj, h));

   vpicls_members_t ms;
   check_int(vpicls_members(obj, &ms), 5);

   vpiHandle by_name = member(&ms, "by_name");
   check_int(vpi_get(vpiSize, by_name), 4);
   list(by_name, buf, sizeof(buf), true, false);
   check_string(buf, "alpha=1 bravo=2 delta=4 echo=5");

   vpiHandle by_num = member(&ms, "by_num");
   check_int(vpi_get(vpiSize, by_num), 4);
   list(by_num, buf, sizeof(buf), false, false);
   check_string(buf, "-5=-5 10=1 30=3 40=4");
   check_int(vpicls_int(check_handle(vpi_handle_by_index(by_num, -5))), -5);
   check_int(vpicls_int(check_handle(vpi_handle_by_index(by_num, 40))), 4);

   vpiHandle names = member(&ms, "names");
   list(names, buf, sizeof(buf), true, true);
   check_string(buf, "x=one y=two");

   // A string key with an object as the value
   vpiHandle kids = member(&ms, "kids");
   check_int(vpi_get(vpiSize, kids), 2);
   const char *want_kid[] = { "first", "second" };
   const int want_id[] = { 11, 22 };
   vpiHandle it = vpi_iterate(vpiVarSelect, kids);
   for (int i = 0; i < 2; i++) {
      vpiHandle e = check_handle(vpi_scan(it));
      vpiHandle ix = check_handle(vpi_handle(vpiIndex, e));
      check_string(vpicls_str(ix, vpiStringVal), want_kid[i]);
      vpiHandle k = check_handle(vpi_handle(vpiClassObj, e));
      check_int(vpicls_int(vpicls_var(k, "id", 0)), want_id[i]);
   }
   fail_unless(vpi_scan(it) == NULL);

   // An object as the key
   vpiHandle by_obj = member(&ms, "by_obj");
   check_int(vpi_get(vpiSize, by_obj), 2);
   it = vpi_iterate(vpiVarSelect, by_obj);
   for (int i = 0; i < 2; i++) {
      vpiHandle e = check_handle(vpi_scan(it));
      check_int(vpicls_int(e), i + 1);
      vpiHandle ix = check_handle(vpi_handle(vpiIndex, e));
      check_int(vpi_get(vpiType, ix), vpiClassObj);
      check_int(vpicls_int(vpicls_var(ix, "id", 0)), want_id[i]);
   }
   fail_unless(vpi_scan(it) == NULL);

   vpicls_release_members(&ms);
   check_error();
   return 0;
}

static PLI_INT32 end_of_sim(p_cb_data cb)
{
   vpi_test_pass();
   return 0;
}

static PLI_INT32 start_of_sim(p_cb_data cb)
{
   vpi_test_cb(cbAfterDelay, at_3ns, 3, NULL);
   vpi_test_cb(cbEndOfSimulation, end_of_sim, 0, NULL);
   return 0;
}

void vpi_assoc1_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, start_of_sim, 0, NULL);
}

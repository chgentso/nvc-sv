// Phase callbacks registered, removed and registered again while the
// simulation runs: the repeating phases are only armed while a callback
// is registered for them (regress/vhpi40.vhd)

#include "vhpi_test.h"

static int step, starts, ends, next_steps;
static long next_step_at = -1;
static vhpiHandleT rep_start, rep_end;

static long now_ns(void)
{
   vhpiTimeT now;
   vhpi_get_time(&now, NULL);
   return now.low / 1000000;
}

static void count_start(const vhpiCbDataT *cb_data)
{
   starts++;
}

static void count_end(const vhpiCbDataT *cb_data)
{
   ends++;
}

static void next_time_step(const vhpiCbDataT *cb_data)
{
   if (next_steps++ == 0)
      next_step_at = now_ns();
}

static void tick(const vhpiCbDataT *cb_data);

static void after_20ns(void)
{
   static vhpiTimeT delay = { .low = 20000000 };
   vhpiCbDataT cb = {
      .reason = vhpiCbAfterDelay,
      .cb_rtn = tick,
      .time   = &delay,
   };
   VHPI_CHECK(vhpi_register_cb(&cb, 0));
}

static void tick(const vhpiCbDataT *cb_data)
{
   vhpi_printf("step %d: starts=%d ends=%d next_steps=%d", step, starts,
               ends, next_steps);

   switch (step++) {
   case 0:   // 25 ns: nothing was registered for these phases so far
      {
         fail_unless(starts == 0 && ends == 0 && next_steps == 0);

         vhpiCbDataT cb = {
            .reason = vhpiCbNextTimeStep,
            .cb_rtn = next_time_step,
         };
         VHPI_CHECK(vhpi_register_cb(&cb, 0));

         cb.reason = vhpiCbRepStartOfProcesses;
         cb.cb_rtn = count_start;
         rep_start = VHPI_CHECK(vhpi_register_cb(&cb, vhpiReturnCb));
      }
      break;
   case 1:   // 45 ns
      fail_unless(next_steps == 1);   // Not repeated
      fail_unless(next_step_at == 30);
      fail_unless(starts > 0);
      VHPI_CHECK(vhpi_remove_cb(rep_start));
      starts = 0;
      break;
   case 2:   // 65 ns
      {
         fail_unless(starts == 0);

         vhpiCbDataT cb = {
            .reason = vhpiCbRepStartOfProcesses,
            .cb_rtn = count_start,
         };
         rep_start = VHPI_CHECK(vhpi_register_cb(&cb, vhpiReturnCb));

         cb.reason = vhpiCbRepEndOfProcesses;
         cb.cb_rtn = count_end;
         rep_end = VHPI_CHECK(vhpi_register_cb(&cb, vhpiReturnCb));
      }
      break;
   case 3:   // 85 ns: both phases ran in the same cycles
      fail_unless(starts > 0);
      fail_unless(starts == ends);
      VHPI_CHECK(vhpi_remove_cb(rep_start));
      VHPI_CHECK(vhpi_remove_cb(rep_end));
      return;
   }

   after_20ns();
}

static void start_of_sim(const vhpiCbDataT *cb_data)
{
   static vhpiTimeT delay = { .low = 25000000 };
   vhpiCbDataT cb = {
      .reason = vhpiCbAfterDelay,
      .cb_rtn = tick,
      .time   = &delay,
   };
   VHPI_CHECK(vhpi_register_cb(&cb, 0));
}

static void end_of_sim(const vhpiCbDataT *cb_data)
{
   fail_unless(step == 4);
}

void vhpi40_startup(void)
{
   vhpiCbDataT cb_data = {
      .reason = vhpiCbStartOfSimulation,
      .cb_rtn = start_of_sim,
   };
   VHPI_CHECK(vhpi_register_cb(&cb_data, 0));

   vhpiCbDataT end_cb = {
      .reason = vhpiCbEndOfSimulation,
      .cb_rtn = end_of_sim,
   };
   VHPI_CHECK(vhpi_register_cb(&end_cb, 0));
}

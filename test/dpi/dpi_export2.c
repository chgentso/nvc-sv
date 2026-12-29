//
// C side of the DPI export tests svdpiexp2 .. svdpiexp6 (IEEE 1800-2017
// 35.5.3, 35.6, 35.7, 35.9, Annex H.9 / H.10).
//

#include <stdio.h>
#include <stdlib.h>

#include "svdpi.h"

////////////////////////////////////////////////////////////////////////////////
// svdpiexp2: exported tasks which consume time, called from imported
// context tasks

extern int sv_delay(int n, int *now);
extern int sv_wait_ev(int *value);
extern int sv_nodelay(int a, int *b);

// Calls the exported task 'count' times with delay 'step'; the export
// returns the simulation time after its delay, which must increase by
// 'step' each time.  The number of inconsistencies found goes to *bad (the
// return value of an imported task is its disable status, 35.9).
int dpi_tdelay(int step, int count, int *last, int *bad_out)
{
   int bad = 0, prev = -1;
   for (int i = 0; i < count; i++) {
      int now = -1;
      if (sv_delay(step, &now) != 0)
         bad++;
      if (prev >= 0 && now != prev + step)
         bad++;
      prev = now;
   }
   *last = prev;
   *bad_out = bad;
   return 0;
}

// Blocks in the exported task until an event delivers a value
int dpi_twait(int *value)
{
   *value = -1;
   return sv_wait_ev(value);
}

// An exported task which does not consume time, mixed with one which does
int dpi_tmix(int a, int *r)
{
   int b = 0, now = 0;
   sv_nodelay(a, &b);
   sv_delay(1, &now);
   *r = b * 1000 + now;
   return 0;
}

////////////////////////////////////////////////////////////////////////////////
// svdpiexp3: disabling an imported task blocked in an exported task (35.9)

extern int sv_block(void);

static int dis_ret = -1, dis_state = -1, dis_after_ack = -1;
static int nodis_ret = -1, nodis_state = -1;

int dpi_blocking(void)
{
   const int r = sv_block();
   if (r) {
      dis_ret = r;
      dis_state = svIsDisabledState();
      svAckDisabledState();
      dis_after_ack = svIsDisabledState();
      return 1;   // Acknowledge the disable (35.9)
   }
   else {
      nodis_ret = r;
      nodis_state = svIsDisabledState();
      return 0;
   }
}

// Packs what dpi_blocking saw: 100 * export return + 10 * disabled state
// + state after acknowledging, for the disabled and the normal call
int dpi_dis_log(int which)
{
   if (which == 0)
      return 100 * dis_ret + 10 * dis_state + dis_after_ack;
   else
      return 100 * nodis_ret + 10 * nodis_state;
}

////////////////////////////////////////////////////////////////////////////////
// svdpiexp4: exported functions of a package, called during and after
// static initialisation

extern int pk2_scale(int a);
extern int pk2_base(void);

int dpi_pk2_scale(int a)
{
   return pk2_scale(a);
}

int dpi_pk2_base(void)
{
   return pk2_base();
}

////////////////////////////////////////////////////////////////////////////////
// svdpiexp5: a non-context import calling an export (35.5.3)

extern int sv_nc_target(int a);

int dpi_noctx_call(int a)
{
   return sv_nc_target(a);
}

////////////////////////////////////////////////////////////////////////////////
// svdpiexp6: an imported function calling an exported task (35.7)

extern int sv_ftask(int a);

int dpi_func_calls_task(int a)
{
   sv_ftask(a);
   return a;
}

////////////////////////////////////////////////////////////////////////////////
// r20320_dpi: exported packed-vector returns (R21-1) and input-aliasing
// string/vector returns (R21-9)

extern svLogicVecVal *r20320_sv_l64(int sel);
extern svLogicVecVal *r20320_sv_l100(void);
extern svBitVecVal   *r20320_sv_b70(void);

int r20320_check_vec_exports(void)
{
   svLogicVecVal *p64 = r20320_sv_l64(0);
   if (p64 == NULL)
      return 1;
   if (p64[0].aval != 0x55667788u || p64[0].bval != 0u
       || p64[1].aval != 0x11223344u || p64[1].bval != 0u)
      return 2;

   // Second call exercises buffer reuse without leaking
   svLogicVecVal *p64b = r20320_sv_l64(1);
   if (p64b == NULL)
      return 3;
   if (p64b[0].aval != 0xdeadffffu || p64b[0].bval != 0x0000ffffu
       || p64b[1].aval != 0xcaf0babeu || p64b[1].bval != 0x00ff0000u)
      return 4;

   svLogicVecVal *p100 = r20320_sv_l100();
   if (p100 == NULL)
      return 5;
   if (p100[0].aval != 0x87654321u || p100[0].bval != 0u
       || p100[1].aval != 0x0fedcba9u || p100[1].bval != 0u
       || p100[2].aval != 0x87654321u || p100[2].bval != 0u
       || p100[3].aval != 0x00000009u || p100[3].bval != 0u)
      return 6;

   svBitVecVal *pb70 = r20320_sv_b70();
   if (pb70 == NULL)
      return 7;
   if (pb70[0] != 0x9abcdef0u || pb70[1] != 0x12345678u || pb70[2] != 0x2au)
      return 8;

   return 0;
}

const char *r20320_echo_str(const char *s)
{
   return s;
}

void r20320_str_alias(const char *in, const char **out)
{
   *out = in;
}

const svLogicVecVal *r20320_echo_lvec(const svLogicVecVal *v)
{
   return v;
}

const svLogicVecVal *r20320_null_lvec(void)
{
   return NULL;
}

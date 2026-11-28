//
//  Copyright (C) 2026  Nick Gasson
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

#include "test_util.h"
#include "ident.h"
#include "jit/jit-priv.h"
#include "option.h"
#include "svsim/svsim.h"
#include "svsim/svsim-lower.h"
#include "svsim/svsim-rt.h"

#include <string.h>
#include <stdlib.h>

// A small module: clk, rst, d inputs, a 4-element memory, a register, a
// continuous assignment and a combinational process
static void *build_desc(size_t *size)
{
   svsim_desc_builder_t *b = svsim_desc_builder_new("dut");

   const uint32_t clk = svsim_desc_add_port_net(b, "clk", 1, 1,
                                                SVSIM_NET_INPUT, 0);
   const uint32_t rst = svsim_desc_add_port_net(b, "rst_n", 1, 1,
                                                SVSIM_NET_INPUT, 1);
   const uint32_t d = svsim_desc_add_port_net(b, "d", 72, 1,
                                              SVSIM_NET_INPUT, 2);
   const uint32_t q = svsim_desc_add_net(b, "q", 72, 1,
                                         SVSIM_NET_PUB | SVSIM_NET_OUTPUT, 3);
   const uint32_t mem = svsim_desc_add_net(b, "mem", 8, 4, 0, 4);
   const uint32_t y = svsim_desc_add_net(b, "y", 8, 1, 0, 5);
   const uint32_t t = svsim_desc_add_net(b, NULL, 8, 1, 0, SVSIM_NONE);

   const uint32_t e_clk = svsim_desc_add_edge(b, clk, SVSIM_EDGE_POS, false);
   const uint32_t e_rst = svsim_desc_add_edge(b, rst, SVSIM_EDGE_NEG, true);

   const uint32_t ff_reads[] = { d, rst, mem };
   const uint32_t ff_writes[] = { q, mem };
   const uint32_t ff = svsim_desc_add_cone(b, SVSIM_CONE_FF, SVSIM_CF_FAST,
                                           0, 0, ff_reads, 3, ff_writes, 2,
                                           e_clk, 0);
   svsim_desc_set_async_edge(b, ff, e_rst);

   const uint32_t a_reads[] = { q };
   const uint32_t a_writes[] = { t };
   svsim_desc_add_cone(b, SVSIM_CONE_ASSIGN, 0, 0, 1, a_reads, 1,
                       a_writes, 1, SVSIM_NONE, 1);

   const uint32_t c_reads[] = { t, mem };
   const uint32_t c_writes[] = { y };
   svsim_desc_add_cone(b, SVSIM_CONE_COMB, SVSIM_CF_ARM_WAIT, 1, 0,
                       c_reads, 2, c_writes, 1, SVSIM_NONE, 2);

   svsim_desc_set_shadow_words(b, 6);

   void *blob = svsim_desc_finish(b, size);
   svsim_desc_builder_free(b);
   return blob;
}

START_TEST(test_desc_round_trip)
{
   size_t size;
   void *blob = build_desc(&size);
   ck_assert_int_eq(size % 8, 0);

   svsim_desc_t d;
   const char *why = "unset";
   ck_assert(svsim_desc_parse(blob, size, &d, &why));
   ck_assert_ptr_null(why);

   ck_assert_str_eq(svsim_desc_str(&d, d.hdr->name), "dut");
   ck_assert_int_eq(d.hdr->nnets, 7);
   ck_assert_int_eq(d.hdr->ncones, 3);
   ck_assert_int_eq(d.hdr->nedges, 2);
   ck_assert_int_eq(d.hdr->nchunks, 2);
   ck_assert_int_eq(d.hdr->nports, 3);
   ck_assert_int_eq(d.hdr->shadow_words, 6);
   ck_assert_int_eq(d.hdr->nlist, 3 + 2 + 1 + 1 + 2 + 1);

   // Local nets are laid out in declaration order: q (2 words), mem
   // (4 x 1 word), y, t
   ck_assert_int_eq(d.hdr->block_words, 2 + 4 + 1 + 1);
   ck_assert_str_eq(svsim_desc_str(&d, d.nets[3].name), "q");
   ck_assert_int_eq(d.nets[3].nwords, 2);
   ck_assert_int_eq(d.nets[3].offset, 0);
   ck_assert_int_eq(d.nets[4].offset, 2);
   ck_assert(d.nets[4].flags & SVSIM_NET_MEM);
   ck_assert_int_eq(d.nets[4].nelems, 4);
   ck_assert_int_eq(d.nets[5].offset, 6);
   ck_assert_str_eq(svsim_desc_str(&d, d.nets[6].name), "");
   ck_assert_int_eq(d.nets[6].decl, SVSIM_NONE);

   ck_assert(d.nets[2].flags & SVSIM_NET_PORT);
   ck_assert_int_eq(d.nets[2].offset, 2);   // Port slot
   ck_assert_int_eq(d.nets[2].nwords, 2);
   ck_assert(d.nets[0].flags & SVSIM_NET_CLOCK);
   ck_assert(d.nets[1].flags & SVSIM_NET_CLOCK);
   ck_assert(!(d.nets[2].flags & SVSIM_NET_CLOCK));

   ck_assert_int_eq(d.edges[1].net, 1);
   ck_assert_int_eq(d.edges[1].edge, SVSIM_EDGE_NEG);
   ck_assert_int_eq(d.edges[1].async, 1);

   const svsim_cone_desc_t *ff = &(d.cones[0]);
   ck_assert_int_eq(ff->kind, SVSIM_CONE_FF);
   ck_assert_int_eq(ff->edge, 0);
   ck_assert_int_eq(ff->async_edge, 1);
   ck_assert_int_eq(d.cones[1].async_edge, SVSIM_NONE);
   ck_assert_int_eq(ff->nreads, 3);
   ck_assert_int_eq(d.list[ff->reads + 2], 4);
   ck_assert_int_eq(ff->nwrites, 2);
   ck_assert_int_eq(d.list[ff->writes], 3);

   const svsim_cone_desc_t *comb = &(d.cones[2]);
   ck_assert_int_eq(comb->kind, SVSIM_CONE_COMB);
   ck_assert_int_eq(comb->flags, SVSIM_CF_ARM_WAIT);
   ck_assert_int_eq(comb->chunk, 1);
   ck_assert_int_eq(comb->edge, SVSIM_NONE);
   ck_assert_int_eq(d.list[comb->writes], 5);

   ck_assert_int_eq(svsim_cone_latency(d.cones[1].kind), 0);
   ck_assert_int_eq(svsim_cone_latency(comb->kind), 1);
   ck_assert_str_eq(svsim_cone_kind_str(SVSIM_CONE_CONNECT), "connect");

   free(blob);
}
END_TEST

START_TEST(test_desc_reject)
{
   size_t size;
   void *blob = build_desc(&size);
   svsim_desc_t d;
   const char *why = NULL;

   ck_assert(!svsim_desc_parse(blob, size - 8, &d, &why));
   ck_assert_str_eq(why, "descriptor size mismatch");

   svsim_desc_header_t *h = blob;
   h->abi++;
   ck_assert(!svsim_desc_parse(blob, size, &d, &why));
   ck_assert_str_eq(why, "descriptor ABI version mismatch");
   h->abi--;

   ck_assert(svsim_desc_parse(blob, size, &d, &why));
   svsim_cone_desc_t *c = (svsim_cone_desc_t *)d.cones;
   c[1].edge = 0;   // Edge group on a continuous assignment
   ck_assert(!svsim_desc_parse(blob, size, &d, &why));
   ck_assert_str_eq(why, "edge group on a non-FF cone or FF cone without one");
   c[1].edge = SVSIM_NONE;

   c[0].async_edge = 0;   // The clock group is not an async group
   ck_assert(!svsim_desc_parse(blob, size, &d, &why));
   ck_assert_str_eq(why, "bad cone async group");
   c[0].async_edge = 1;

   uint32_t *list = (uint32_t *)d.list;
   list[c[2].reads] = 99;
   ck_assert(!svsim_desc_parse(blob, size, &d, &why));
   ck_assert_str_eq(why, "bad cone read");
   list[c[2].reads] = 6;

   svsim_net_desc_t *n = (svsim_net_desc_t *)d.nets;
   n[5].offset = h->block_words;
   ck_assert(!svsim_desc_parse(blob, size, &d, &why));
   ck_assert_str_eq(why, "net outside the instance block");
   n[5].offset = 6;

   ck_assert(svsim_desc_parse(blob, size, &d, &why));
   free(blob);
}
END_TEST

START_TEST(test_design_fallback)
{
   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_ISLANDS);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   ck_assert_int_eq(vlog_svsim_design_fallback(false), SVSIM_FB_ENGINE_OFF);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_FAST);
   opt_set_int(OPT_SIM_THREADS, 1);
   ck_assert_int_eq(vlog_svsim_design_fallback(false), SVSIM_FB_NONE);
   ck_assert_int_eq(vlog_svsim_design_fallback(true), SVSIM_FB_COVER);

   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_MODULE);
   ck_assert_int_eq(vlog_svsim_design_fallback(false),
                    SVSIM_FB_ISLANDS_MODE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);

   vlog_svsim_set_run_fallback(true);
   ck_assert_int_eq(vlog_svsim_design_fallback(false), SVSIM_FB_RUN_OPTION);
   ck_assert_str_eq(vlog_svsim_fallback_str(SVSIM_FB_RUN_OPTION),
                    "run option");
   vlog_svsim_set_run_fallback(false);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_ISLANDS);
}
END_TEST

START_TEST(test_owns)
{
   rt_signal_t *s = xcalloc(sizeof(rt_signal_t));
   ck_assert(!rt_svsim_owns(NULL));
   ck_assert(!rt_svsim_owns(s));
   s->shared.flags = SIG_F_ISLAND;
   ck_assert(!rt_svsim_owns(s));
   s->shared.flags |= SIG_F_SVSIM;
   ck_assert(rt_svsim_owns(s));
   free(s);
}
END_TEST

START_TEST(test_intrinsics)
{
   // Registration calls emitted by the lowering bind to the runtime
   ck_assert_ptr_nonnull(jit_bind_intrinsic(ident_new("__svsim_module")));
   ck_assert_ptr_nonnull(jit_bind_intrinsic(ident_new("__svsim_instance")));
   ck_assert_ptr_nonnull(jit_bind_intrinsic(ident_new("__svsim_finish")));
}
END_TEST

Suite *get_svsim_tests(void)
{
   Suite *s = suite_create("svsim");

   TCase *tc = nvc_unit_test();
   tcase_add_test(tc, test_desc_round_trip);
   tcase_add_test(tc, test_desc_reject);
   tcase_add_test(tc, test_design_fallback);
   tcase_add_test(tc, test_owns);
   tcase_add_test(tc, test_intrinsics);
   suite_add_tcase(s, tc);

   return s;
}

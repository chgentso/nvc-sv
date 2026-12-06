// IEEE 1800-2017 10.6.2: force and release of bit-selects and part-selects
// of unpacked structure members wider than 64 bits
module vlog_force_struct_wide1_dut;
  typedef struct {
    logic [127:0] big4;
    bit   [127:0] big2;
    logic [0:127] asc;
    logic [135:8] nz;
    logic [99:0]  odd;
  } ws_t;

  wire ws_t n;
  logic [127:0] drv4 = 128'h0123_4567_89ab_cdef_fedc_ba98_7654_3210;
  bit   [127:0] drv2 = 128'haaaa_bbbb_cccc_dddd_1111_2222_3333_4444;
  assign n = '{big4: drv4, big2: drv2, asc: 128'h0, nz: 128'h0, odd: 100'h0};
endmodule

module vlog_force_struct_wide1;
  typedef struct {
    logic [127:0] big4;
    bit   [127:0] big2;
    logic [0:127] asc;
    logic [135:8] nz;
    logic [99:0]  odd;
  } ws_t;

  vlog_force_struct_wide1_dut dut();

  ws_t s, w;
  logic [31:0] dyn32 = 32'h1122_3344;
  int errors = 0;

  task check(string what, bit ok);
    if (!ok) begin
      $display("FAIL %s", what);
      errors++;
    end
  endtask

  initial begin
    s = '{
      big4: 128'h0000_0000_0000_0000_0000_0000_0000_0000,
      big2: 128'h0000_0000_0000_0000_0000_0000_0000_0000,
      asc:  128'h0000_0000_0000_0000_0000_0000_0000_0000,
      nz:   128'h0000_0000_0000_0000_0000_0000_0000_0000,
      odd:  100'h0
    };
    #1;

    // 1. Constant bit-select and <=64-bit part-select on 4-state & 2-state
    force s.big4[95:64] = 32'hdead_beef;
    force s.big4[70] = 1'b0;          // Overrides bit 70 inside [95:64] (0xef -> 0xaf)
    force s.big2[79:48] = 32'hcafe_babe; // Crosses 64-bit word boundary
    #1;
    check("part1",
          s.big4 === 128'h0000_0000_dead_beaf_0000_0000_0000_0000
          && s.big2 === 128'h0000_0000_0000_cafe_babe_0000_0000_0000);

    // Subsequent writes: whole member, unforced slice, NBA, whole struct
    s.big4 = 128'hffff_ffff_1111_1111_2222_2222_3333_3333;
    s.big2 = 128'h1111_2222_3333_4444_5555_6666_7777_8888;
    #1;
    check("write whole member",
          s.big4 === 128'hffff_ffff_dead_beaf_2222_2222_3333_3333
          && s.big2 === 128'h1111_2222_3333_cafe_babe_6666_7777_8888);

    s.big4[31:0] = 32'ha5a5_5a5a;
    s.big2[127:96] = 32'h9988_7766;
    #1;
    check("write unforced slice",
          s.big4 === 128'hffff_ffff_dead_beaf_2222_2222_a5a5_5a5a
          && s.big2 === 128'h9988_7766_3333_cafe_babe_6666_7777_8888);

    s.big4 <= 128'h1234_5678_9999_9999_aaaa_bbbb_cccc_dddd;
    s.big2 <= 128'hfedc_ba98_7654_3210_0123_4567_89ab_cdef;
    #1;
    check("nba",
          s.big4 === 128'h1234_5678_dead_beaf_aaaa_bbbb_cccc_dddd
          && s.big2 === 128'hfedc_ba98_7654_cafe_babe_4567_89ab_cdef);

    w = '{
      big4: 128'h7777_6666_5555_4444_3333_2222_1111_0000,
      big2: 128'h0011_2233_4455_6677_8899_aabb_ccdd_eeff,
      asc:  128'h0, nz: 128'h0, odd: 100'h0
    };
    s = w;
    #1;
    check("whole struct assign",
          s.big4 === 128'h7777_6666_dead_beaf_3333_2222_1111_0000
          && s.big2 === 128'h0011_2233_4455_cafe_babe_aabb_ccdd_eeff);

    // Release part-selects: variable holds value until next write
    release s.big4[95:64];
    release s.big2[79:48];
    #1;
    check("release hold",
          s.big4 === 128'h7777_6666_dead_beaf_3333_2222_1111_0000
          && s.big2 === 128'h0011_2233_4455_cafe_babe_aabb_ccdd_eeff);

    s.big4 = 128'h0;
    s.big2 = 128'h0;
    #1;
    check("after release", s.big4 === 128'h0 && s.big2 === 128'h0);

    // 2. >64-bit part-select (96 bits) and 4-state X/Z values
    force s.big4[127:32] = 96'hxxxx_zzzz_1234_5678_9abc_def0;
    s.big4 = 128'hffff_ffff_ffff_ffff_ffff_ffff_aaaa_bbbb;
    #1;
    check("wide >64 part + XZ",
          s.big4 === 128'hxxxx_zzzz_1234_5678_9abc_def0_aaaa_bbbb);
    release s.big4[127:32];
    s.big4 = 128'h1111_2222_3333_4444_5555_6666_7777_8888;
    #1;
    check("wide >64 release",
          s.big4 === 128'h1111_2222_3333_4444_5555_6666_7777_8888);

    // 3. Whole-member force followed by part-select release (and vice versa)
    force s.big4 = 128'h1111_2222_3333_4444_5555_6666_7777_8888;
    s.big4 = 128'h0;
    #1;
    check("whole force",
          s.big4 === 128'h1111_2222_3333_4444_5555_6666_7777_8888);
    release s.big4[95:64];
    s.big4 = 128'haaaa_bbbb_cccc_dddd_eeee_ffff_0000_9999;
    #1;
    check("whole force + part release",
          s.big4 === 128'h1111_2222_cccc_dddd_5555_6666_7777_8888);
    release s.big4;
    s.big4 = 128'h0;
    #1;
    check("whole release after part release", s.big4 === 128'h0);

    // Part-select force followed by whole-struct force then part-select release
    force s.big4[31:0] = 32'hface_feed;
    force s = '{
      big4: 128'ha1a1_b2b2_c3c3_d4d4_e5e5_f6f6_0707_1818,
      big2: 128'h2222_3333_4444_5555_6666_7777_8888_9999,
      asc:  128'h0, nz: 128'h0, odd: 100'h0
    };
    s.big4 = 128'h0;
    #1;
    check("struct force overrides part",
          s.big4 === 128'ha1a1_b2b2_c3c3_d4d4_e5e5_f6f6_0707_1818);
    release s.big4[31:0];
    s.big4 = 128'hffff_ffff_ffff_ffff_ffff_ffff_4242_2424;
    #1;
    check("struct force + part release",
          s.big4 === 128'ha1a1_b2b2_c3c3_d4d4_e5e5_f6f6_4242_2424);
    release s;
    s.big4 = 128'h0;
    #1;
    check("struct release", s.big4 === 128'h0);

    // 4. Continuous force tracking RHS variable
    force s.big4[95:64] = dyn32;
    #1;
    check("cont force init", s.big4[95:64] === 32'h1122_3344);
    dyn32 = 32'h5566_7788;
    #1;
    check("cont force update", s.big4[95:64] === 32'h5566_7788);
    s.big4 = 128'hffff_ffff_0000_0000_eeee_dddd_cccc_bbbb;
    #1;
    check("cont force after write",
          s.big4 === 128'hffff_ffff_5566_7788_eeee_dddd_cccc_bbbb);
    release s.big4[95:64];
    dyn32 = 32'h9999_9999;
    #1;
    check("cont force released", s.big4[95:64] === 32'h5566_7788);

    // 5. Ascending range [0:127], non-zero [135:8], and non-multiple-of-64 [99:0]
    force s.asc[32:63] = 32'h1234_5678;
    force s.nz[103:72] = 32'h8765_4321;
    force s.odd[99:60] = 40'hab_cdef_0123;
    s.asc = 128'hffff_ffff_0000_0000_aaaa_bbbb_cccc_dddd;
    s.nz  = 128'h1111_1111_0000_0000_2222_2222_3333_3333;
    s.odd = 100'h0_0000_0000_0555_5555_5555_5555;
    #1;
    check("asc/nz/odd",
          s.asc === 128'hffff_ffff_1234_5678_aaaa_bbbb_cccc_dddd
          && s.nz === 128'h1111_1111_8765_4321_2222_2222_3333_3333
          && s.odd === 100'hab_cdef_0123_555_5555_5555_5555);
    release s.asc[32:63];
    release s.nz[103:72];
    release s.odd[99:60];
    s.asc = 128'h0;
    s.nz  = 128'h0;
    s.odd = 100'h0;
    #1;
    check("asc/nz/odd release",
          s.asc === 128'h0 && s.nz === 128'h0 && s.odd === 100'h0);

    // 6. Wire struct net: part-select force and release restores driven bits
    force dut.n.big4[95:64] = 32'hdead_beef;
    force dut.n.big2[79:48] = 32'hfeed_face;
    #1;
    check("net force",
          dut.n.big4 === 128'h0123_4567_dead_beef_fedc_ba98_7654_3210
          && dut.n.big2 === 128'haaaa_bbbb_cccc_feed_face_2222_3333_4444);

    // Driver updates while forced: unforced bits update, forced bits hold,
    // and new driven value is remembered for release
    dut.drv4 = 128'h1111_2222_3333_4444_5555_6666_7777_8888;
    dut.drv2 = 128'h9999_8888_7777_6666_5555_4444_3333_2222;
    #1;
    check("net drv while forced",
          dut.n.big4 === 128'h1111_2222_dead_beef_5555_6666_7777_8888
          && dut.n.big2 === 128'h9999_8888_7777_feed_face_4444_3333_2222);

    release dut.n.big4[95:64];
    release dut.n.big2[79:48];
    #1;
    check("net release restores drv",
          dut.n.big4 === 128'h1111_2222_3333_4444_5555_6666_7777_8888
          && dut.n.big2 === 128'h9999_8888_7777_6666_5555_4444_3333_2222);

    if (errors == 0) $display("PASSED");
    else $display("FAILED (%0d errors)", errors);
  end
endmodule

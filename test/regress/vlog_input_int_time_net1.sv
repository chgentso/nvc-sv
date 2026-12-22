// Four-state integer and time input/inout ports default to nets
// (IEEE 1800-2017 23.2.2.3): they initialize to 'z when undriven and
// allow continuous assignments that resolve against external drivers.

module undriven_ports(
  input [3:0] a,
  [1:0] b,
  integer c,
  time t,
  wire d,
  inout integer io_c,
  inout time io_t,
  output logic ok
);
  always_comb begin
    ok = ($bits(a) == 4) && ($bits(b) == 2)
      && ($bits(c) == 32) && ($bits(t) == 64)
      && ($bits(d) == 1)
      && (a === 4'bz) && (b === 2'bz)
      && (c === 32'bz) && (t === 64'bz) && (d === 1'bz)
      && (io_c === 32'bz) && (io_t === 64'bz);
  end
endmodule

module in_int_weak(input integer c, output integer y);
  assign (weak0, weak1) c = 32'h0000_00AA;
  assign y = c;
endmodule

module in_int_strong(input integer c, output integer y);
  assign c = 32'h0000_000F;
  assign y = c;
endmodule

module in_time_weak(input time t, output time y);
  assign (weak0, weak1) t = 64'h0000_0000_0000_0055;
  assign y = t;
endmodule

module in_time_strong(input time t, output time y);
  assign t = 64'h0000_0000_0000_00F0;
  assign y = t;
endmodule

module in_nansi_int_time(c, t, yc, yt);
  input integer c;
  input time    t;
  output integer yc;
  output time    yt;
  assign (weak0, weak1) c = 32'h1234_5678;
  assign (weak0, weak1) t = 64'h0123_4567_89AB_CDEF;
  assign yc = c;
  assign yt = t;
endmodule

module in_nansi_undriven(c, t, ok);
  input integer c;
  input time    t;
  output logic  ok;
  always_comb begin
    ok = (c === 32'bz) && (t === 64'bz);
  end
endmodule

module vlog_input_int_time_net1;
  int errs = 0;

  logic ok_ansi, ok_nansi;
  undriven_ports u_undriven(.ok(ok_ansi));
  in_nansi_undriven u_nansi_u(.ok(ok_nansi));

  // Weak assignment on input integer
  wire integer wi_val = 32'hCAFE_BABE;
  wire integer wi_z   = 32'bz;
  integer      ri_var;
  integer      yi_val, yi_z, yi_unconn, yi_var;
  in_int_weak u_iw_val(.c(wi_val), .y(yi_val));
  in_int_weak u_iw_z(.c(wi_z), .y(yi_z));
  in_int_weak u_iw_u(.y(yi_unconn));
  in_int_weak u_iw_v(.c(ri_var), .y(yi_var));

  // Strong assignment contention on input integer
  wire integer wi_str = 32'h0000_0033;
  integer      yi_str;
  in_int_strong u_is(.c(wi_str), .y(yi_str));

  // Weak assignment on input time
  wire time wt_val = 64'hDEAD_BEEF_1234_5678;
  wire time wt_z   = 64'bz;
  time      rt_var;
  time      yt_val, yt_z, yt_unconn, yt_var;
  in_time_weak u_tw_val(.t(wt_val), .y(yt_val));
  in_time_weak u_tw_z(.t(wt_z), .y(yt_z));
  in_time_weak u_tw_u(.y(yt_unconn));
  in_time_weak u_tw_v(.t(rt_var), .y(yt_var));

  // Strong assignment contention on input time
  wire time wt_str = 64'h0000_0000_0000_003C;
  time      yt_str;
  in_time_strong u_ts(.t(wt_str), .y(yt_str));

  // Non-ANSI input integer and time with weak assignment
  integer yni_u, yni_d;
  time    ynt_u, ynt_d;
  wire integer wni = 32'h0F0F_0F0F;
  wire time    wnt = 64'hF0F0_F0F0_0F0F_0F0F;
  in_nansi_int_time u_ni_u(.yc(yni_u), .yt(ynt_u));
  in_nansi_int_time u_ni_d(.c(wni), .t(wnt), .yc(yni_d), .yt(ynt_d));

  task automatic chk32(input string name, input integer got, input integer exp);
    if (got !== exp) begin
      $display("FAIL %s: got=%h exp=%h", name, got, exp);
      errs++;
    end
  endtask

  task automatic chk64(input string name, input time got, input time exp);
    if (got !== exp) begin
      $display("FAIL %s: got=%h exp=%h", name, got, exp);
      errs++;
    end
  endtask

  initial begin
    ri_var = 32'h1122_3344;
    rt_var = 64'h5566_7788_99AA_BBCC;
    #1;

    if (ok_ansi !== 1'b1) begin
      $display("FAIL ok_ansi: got=%b", ok_ansi);
      errs++;
    end
    if (ok_nansi !== 1'b1) begin
      $display("FAIL ok_nansi: got=%b", ok_nansi);
      errs++;
    end

    chk32("iw_val", yi_val, 32'hCAFE_BABE);
    chk32("iw_z", yi_z, 32'h0000_00AA);
    chk32("iw_unconn", yi_unconn, 32'h0000_00AA);
    chk32("iw_var", yi_var, 32'h1122_3344);
    chk32("ri_var_unchanged", ri_var, 32'h1122_3344);
    // Strong 0x0F vs strong 0x33: matching bits resolve, differing bits are x
    chk32("is_contend", yi_str, 32'h0000_0003 | (32'h0000_003C & 32'bx));

    chk64("tw_val", yt_val, 64'hDEAD_BEEF_1234_5678);
    chk64("tw_z", yt_z, 64'h0000_0000_0000_0055);
    chk64("tw_unconn", yt_unconn, 64'h0000_0000_0000_0055);
    chk64("tw_var", yt_var, 64'h5566_7788_99AA_BBCC);
    chk64("rt_var_unchanged", rt_var, 64'h5566_7788_99AA_BBCC);
    // Strong 0xF0 vs strong 0x3C: 0x30 matches 1, 0x03 matches 0, 0xCC is x
    chk64("ts_contend", yt_str, 64'h0000_0000_0000_0030 | (64'h0000_0000_0000_00CC & 64'bx));

    chk32("nansi_int_u", yni_u, 32'h1234_5678);
    chk64("nansi_time_u", ynt_u, 64'h0123_4567_89AB_CDEF);
    chk32("nansi_int_d", yni_d, 32'h0F0F_0F0F);
    chk64("nansi_time_d", ynt_d, 64'hF0F0_F0F0_0F0F_0F0F);

    if (errs == 0)
      $display("PASSED");
    else
      $fatal(1, "%0d errors", errs);
  end
endmodule

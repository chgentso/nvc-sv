// Immediate procedural force and release on RTL island signals
// (IEEE 1800-2017 10.6.2): net part-select, internal wire, re-force without
// glitch, continuous-assigned variable, always_comb variable (keeps forced
// value), FF register (keeps forced value until next edge), and chained
// islands.  Must match --rtl-islands=off identically.
`timescale 1ns/1ns
module vlog_isl_fimm_sub1(
  input  logic       clk,
  input  logic [7:0] din,
  output wire  [7:0] w_out,
  output logic [7:0] v_assign,
  output logic [7:0] v_comb,
  output logic [7:0] q_ff
);
  wire [7:0] mid;
  assign mid      = din ^ 8'h55;
  assign w_out    = mid + 8'h01;
  assign v_assign = din + 8'h10;
  always_comb v_comb = din + 8'h20;
  always_ff @(posedge clk) q_ff <= din + 8'h30;
endmodule

module vlog_isl_fimm_sub2(
  input  logic [7:0] a,
  output wire  [7:0] b
);
  assign b = a ^ 8'h0F;
endmodule

module vlog_island_force_imm1;
  int errs = 0;
  logic       clk = 0;
  logic [7:0] din = 8'h11;
  wire  [7:0] w_out, b_out;
  logic [7:0] v_assign, v_comb, q_ff;

  vlog_isl_fimm_sub1 u1(.clk(clk), .din(din), .w_out(w_out),
                        .v_assign(v_assign), .v_comb(v_comb), .q_ff(q_ff));
  vlog_isl_fimm_sub2 u2(.a(w_out), .b(b_out));

  int w_events = 0;
  always @(w_out) w_events++;

  task automatic chk(string msg, logic [7:0] got, logic [7:0] exp);
    if (got !== exp) begin
      $error("%s: got %h expected %h", msg, got, exp);
      errs++;
    end
  endtask

  initial begin
    #5 clk = 1; #5 clk = 0; #1;
    chk("init mid", u1.mid, 8'h44);
    chk("init w_out", w_out, 8'h45);
    chk("init b_out", b_out, 8'h4A);
    chk("init v_assign", v_assign, 8'h21);
    chk("init v_comb", v_comb, 8'h31);
    chk("init q_ff", q_ff, 8'h41);

    // 1. Part-select force and release on island output net
    force u1.w_out[3:0] = 4'hA;
    chk("part force w_out", w_out, 8'h4A);
    #0;
    chk("part force b_out", b_out, 8'h45);
    din = 8'h22;
    #1;
    chk("din=22 part forced w_out", w_out, 8'h7A);
    chk("din=22 part forced b_out", b_out, 8'h75);
    release u1.w_out[3:0];
    chk("part release w_out immediate", w_out, 8'h78);
    #0;
    chk("part release b_out", b_out, 8'h77);

    // 2. Internal island wire force and release
    force u1.mid = 8'h80;
    chk("mid force immediate", u1.mid, 8'h80);
    #0;
    chk("mid force w_out", w_out, 8'h81);
    chk("mid force b_out", b_out, 8'h8E);
    release u1.mid;
    chk("mid release immediate", u1.mid, 8'h77);
    #0;
    chk("mid release w_out", w_out, 8'h78);
    chk("mid release b_out", b_out, 8'h77);

    // 3. Re-force without glitch, then release
    w_events = 0;
    force u1.w_out = 8'hAA;
    chk("reforce1", w_out, 8'hAA);
    force u1.w_out = 8'hBB;
    chk("reforce2", w_out, 8'hBB);
    #0;
    if (w_events !== 1) begin
      $error("reforce events=%0d expected 1", w_events);
      errs++;
    end
    release u1.w_out;
    chk("reforce release immediate", w_out, 8'h78);
    #0;
    chk("reforce release b_out", b_out, 8'h77);

    // 4. Continuous-assigned variable in island: immediate release
    force u1.v_assign = 8'hCC;
    chk("v_assign force", u1.v_assign, 8'hCC);
    #1;
    release u1.v_assign;
    chk("v_assign release immediate", u1.v_assign, 8'h32);
    #0;
    chk("v_assign port", v_assign, 8'h32);

    // 5. always_comb variable in island: keeps forced value on release
    force u1.v_comb = 8'hDD;
    chk("v_comb force", u1.v_comb, 8'hDD);
    #1;
    release u1.v_comb;
    chk("v_comb release keeps value", u1.v_comb, 8'hDD);
    #0;
    chk("v_comb #0 keeps value", u1.v_comb, 8'hDD);

    // 6. FF register in island: keeps forced value across release until next clk
    force u1.q_ff = 8'hEE;
    chk("q_ff force", u1.q_ff, 8'hEE);
    #5 clk = 1; #5 clk = 0; #1;
    chk("q_ff held across clk", u1.q_ff, 8'hEE);
    release u1.q_ff;
    chk("q_ff release immediate", u1.q_ff, 8'hEE);
    #1;
    chk("q_ff release kept", u1.q_ff, 8'hEE);
    #5 clk = 1; #5 clk = 0; #1;
    chk("q_ff updated on next clk", u1.q_ff, 8'h52);

    if (errs == 0) $display("PASSED");
    $finish;
  end
endmodule

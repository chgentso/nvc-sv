// Multi-region svcore<->svcore and svcore<->svsim bridge + coalesced ff_sub test.
module br_src(
  input  logic         clk,
  input  logic         rst_n,
  input  logic         en,
  input  logic [7:0]   din,
  input  logic         inj_x,
  input  logic         inj_z,
  output logic         flag_out,
  output logic [7:0]   narrow_out,
  output logic [129:0] wide_out,
  output logic [15:0]  coal_a,
  output logic [15:0]  coal_b,
  output logic [15:0]  coal_c,
  output logic [15:0]  coal_d
);
  logic [63:0] r0, r1;
  logic [15:0] ca, cb, cc, cd;
  logic [7:0]  nr;
  logic        fg;

  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      r0 <= 64'h0123_4567_89ab_cdef;
      r1 <= 64'hfedc_ba98_7654_3210;
      ca <= 16'h1111;
      cb <= 16'h2222;
      cc <= 16'h3333;
      cd <= 16'h4444;
      nr <= 8'h00;
      fg <= 1'b0;
    end else if (en) begin
      r0 <= {r0[62:0], r0[63] ^ din[0]} + {56'd0, din};
      r1 <= r1 ^ {r0[31:0], r0[63:32]} + 64'h9e37_79b9_7f4a_7c15;
      ca <= ca + {8'd0, din};
      cb <= cb + {8'd0, din ^ 8'h5a};
      cc <= cc + {8'd0, din ^ 8'ha5};
      cd <= cd + {8'd0, ~din};
      nr <= din ^ r0[7:0];
      fg <= ^din ^ r1[0];
    end
  end

  always_comb begin
    flag_out   = inj_x ? 1'bx : (inj_z ? 1'bz : fg);
    narrow_out = inj_x ? 8'hxx : (inj_z ? 8'hzz : nr);
    wide_out   = inj_x ? {2'bxx, r1 ^ 64'hffff, r0}
                       : (inj_z ? {2'bzz, 128'hz}
                                : {fg, ^nr, r1, r0});
    coal_a     = ca;
    coal_b     = cb;
    coal_c     = cc;
    coal_d     = cd;
  end
endmodule

module br_dst(
  input  logic         clk,
  input  logic         rst_n,
  input  logic         flag_in,
  input  logic [7:0]   narrow_in,
  input  logic [129:0] wide_in,
  input  logic [15:0]  coal_a,
  input  logic [15:0]  coal_b,
  input  logic [15:0]  coal_c,
  input  logic [15:0]  coal_d,
  output logic         flag_q,
  output logic [7:0]   narrow_q,
  output logic [129:0] wide_q,
  output logic [15:0]  coal_sum_q
);
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      flag_q     <= 1'b0;
      narrow_q   <= 8'h00;
      wide_q     <= 130'd0;
      coal_sum_q <= 16'd0;
    end else begin
      flag_q     <= flag_in;
      narrow_q   <= narrow_in;
      wide_q     <= wide_in;
      coal_sum_q <= coal_a ^ coal_b ^ coal_c ^ coal_d;
    end
  end
endmodule

module svcore_bridge_coalesce1;
  logic         clk = 0;
  logic         rst_n = 0;
  logic         en = 0;
  logic [7:0]   din = 8'd0;
  logic         inj_x = 0;
  logic         inj_z = 0;

  logic         flag_w;
  logic [7:0]   narrow_w;
  logic [129:0] wide_w;
  logic [15:0]  ca_w, cb_w, cc_w, cd_w;

  logic         flag_q;
  logic [7:0]   narrow_q;
  logic [129:0] wide_q;
  logic [15:0]  coal_sum_q;

  br_src u_src(
    .clk(clk), .rst_n(rst_n), .en(en), .din(din),
    .inj_x(inj_x), .inj_z(inj_z),
    .flag_out(flag_w), .narrow_out(narrow_w), .wide_out(wide_w),
    .coal_a(ca_w), .coal_b(cb_w), .coal_c(cc_w), .coal_d(cd_w)
  );

  br_dst u_dst(
    .clk(clk), .rst_n(rst_n),
    .flag_in(flag_w), .narrow_in(narrow_w), .wide_in(wide_w),
    .coal_a(ca_w), .coal_b(cb_w), .coal_c(cc_w), .coal_d(cd_w),
    .flag_q(flag_q), .narrow_q(narrow_q), .wide_q(wide_q),
    .coal_sum_q(coal_sum_q)
  );

  // Also exercise svsim-style continuous glue across the bridge
  wire [7:0] glue_inv = ~narrow_q;
  wire       glue_par = ^wide_q[63:0] ^ flag_q;

  task automatic step(input int cyc);
    #5 clk = 1'b1;
    #5 clk = 1'b0;
    $display("C%02d f=%b n=%h w=%h s=%h g=%h/%b",
             cyc, flag_q, narrow_q, wide_q, coal_sum_q, glue_inv, glue_par);
  endtask

  initial begin
    rst_n = 0; en = 0; din = 8'h00; inj_x = 0; inj_z = 0;
    step(0);
    rst_n = 1; en = 1;
    for (int i = 1; i <= 6; i++) begin
      din = 8'h13 * i[7:0] + 8'h07;
      step(i);
    end

    // Inject X and Z across narrow and wide bridges
    inj_x = 1;
    step(7);
    inj_x = 0; inj_z = 1;
    step(8);
    inj_z = 0;
    din = 8'h5c;
    step(9);

    // Force / release teardown check on both narrow and wide bridged nets
    force narrow_w = 8'ha5;
    force wide_w   = 130'h2_1234_5678_9abc_def0_0fed_cba9_8765_4321;
    step(10);
    din = 8'h91;
    step(11);
    release narrow_w;
    release wide_w;
    din = 8'h2b;
    step(12);
    din = 8'h77;
    step(13);

    // Direct unwatched shadow read after updates
    $display("SH n=%h w=%h", narrow_w, wide_w);
    $finish;
  end
endmodule

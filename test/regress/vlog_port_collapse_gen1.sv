// Test collapsing of single-driver ports with input readers and
// in-bounds shared-generate slice ports, alongside clean OOB / partial-OOB
// fallback and multi-driver contention preservation across all three engines.

module pcg_leaf(input wire clk, input logic [3:0] d,
                output reg y, output reg [3:0] q);
  initial begin
    y = 1'b0;
    q = 4'b0;
  end

  always @(posedge clk) begin
    q <= d ^ 4'h5;
    y <= ^d;
  end
endmodule

module pcg_drv1(input wire clk, input logic v, output reg o);
  always @(posedge clk)
    o <= v;
endmodule

module pcg_drv4(input wire clk, input logic [3:0] v, output reg [3:0] q);
  always @(posedge clk)
    q <= v;
endmodule

module pcg_sink1(input wire a, output logic seen);
  assign seen = ~a;
endmodule

module pcg_in_plus_drv(input wire clk, input wire ext_in, input logic v,
                       output logic seen);
  pcg_drv1 u(.clk(clk), .v(v), .o(ext_in));
  assign seen = ext_in;
endmodule

module pcg_wild_sub(input wire clk, input logic v, output reg w_wild);
  always @(posedge clk)
    w_wild <= v;
endmodule

module pcg_io_leaf(input wire drv_en, input logic drv_val, inout wire io,
                   output logic obs);
  assign io = drv_en ? drv_val : 1'bz;
  assign obs = io;
endmodule

module vlog_port_collapse_gen1;
  logic [7:0]  clk = 8'b0;
  logic [31:0] d = 32'h0;
  wire  [7:0]  y;
  wire  [31:0] q;

  genvar i;
  generate
    // 1. In-bounds shared generate: input bit-select, output bit-select,
    //    and input/output indexed part-selects with output reg ports.
    for (i = 0; i < 8; i = i + 1) begin : GEN_INB
      pcg_leaf u(.clk(clk[i]), .d(d[4*i +: 4]), .y(y[i]), .q(q[4*i +: 4]));
    end
  endgenerate

  // 2. Dynamic OOB genvar bit-select, inout bit-select, and partial-OOB
  //    disjoint indexed part-select (i=0..3 in-bounds, i=4 partial, i=5 OOB).
  logic [9:0]  oob_clk = 10'b0;
  logic [39:0] oob_d = 40'b0;
  wire  [7:0]  oob_y;
  wire  [31:0] oob_q_unused;
  logic [7:0]  oob_io_en = 8'b0;
  logic [7:0]  oob_io_val = 8'b0;
  wire  [7:0]  oob_io;
  wire  [7:0]  oob_io_obs;

  logic [5:0]  part_clk = 6'b0;
  logic [23:0] part_d = 24'b0;
  wire  [5:0]  part_y_unused;
  wire  [17:0] part_q;

  generate
    for (i = 0; i < 10; i = i + 1) begin : GEN_OOB
      pcg_leaf u(.clk(oob_clk[i]), .d(oob_d[4*i +: 4]),
                 .y(oob_y[i]), .q(oob_q_unused[4*i +: 4]));
    end
    for (i = 0; i < 8; i = i + 1) begin : GEN_IO
      pcg_io_leaf uio(.drv_en(oob_io_en[i]), .drv_val(oob_io_val[i]),
                      .io(oob_io[i]), .obs(oob_io_obs[i]));
    end
    for (i = 0; i < 6; i = i + 1) begin : GEN_PART
      pcg_leaf up(.clk(part_clk[i]), .d(part_d[4*i +: 4]),
                  .y(part_y_unused[i]), .q(part_q[4*i +: 4]));
    end
  endgenerate

  // 3. Non-gen output reg + multiple input readers (single driver -> collapses)
  //    vs 2 output reg drivers on same wire (multi-driver -> contention x)
  logic mclk = 1'b0;
  logic v0 = 1'b0, v1 = 1'b0;
  wire  w_single, s_r1, s_r2;
  pcg_drv1 u_single(.clk(mclk), .v(v0), .o(w_single));
  pcg_sink1 u_r1(.a(w_single), .seen(s_r1));
  pcg_sink1 u_r2(.a(w_single), .seen(s_r2));

  wire w_multi;
  pcg_drv1 u_m0(.clk(mclk), .v(v0), .o(w_multi));
  pcg_drv1 u_m1(.clk(mclk), .v(v1), .o(w_multi));

  // Inline wire assignment + output reg (2 drivers -> contention x)
  wire w_inline = v1;
  pcg_drv1 u_inl(.clk(mclk), .v(v0), .o(w_inline));

  // Input port + internal output reg (2 drivers -> contention x)
  wire ext_w = v1;
  wire in_drv_seen;
  pcg_in_plus_drv u_indrv(.clk(mclk), .ext_in(ext_w), .v(v0),
                          .seen(in_drv_seen));

  // External output reg + input port with internal driver (2 drivers -> x)
  wire ext_w2, in_drv2_seen;
  pcg_drv1 u_ext2(.clk(mclk), .v(v1), .o(ext_w2));
  pcg_in_plus_drv u_indrv2(.clk(mclk), .ext_in(ext_w2), .v(v0),
                           .seen(in_drv2_seen));

  // Wildcard .* driver + explicit output reg driver (2 drivers -> contention x)
  wire w_wild;
  pcg_wild_sub u_w0(.clk(mclk), .v(v0), .*);
  pcg_drv1     u_w1(.clk(mclk), .v(v1), .o(w_wild));

  // 4. Non-disjoint for-generate output reg driving w_nd[0] (contention x)
  //    and overlapping part-selects w_ov[2*i +: 4] (contention x on overlap)
  //    vs disjoint for-generate output reg driving w_disj[4*i +: 4]
  logic [3:0]  nd_v = 4'b0;
  wire  [3:0]  w_nd;
  wire  [9:0]  w_ov;
  wire  [15:0] w_disj;
  wire         disj_seen;
  generate
    for (i = 0; i < 4; i = i + 1) begin : GEN_ND
      pcg_drv1 u_nd(.clk(mclk), .v(nd_v[i]), .o(w_nd[0]));
      pcg_drv4 u_ov(.clk(mclk), .v({4{nd_v[i]}}), .q(w_ov[2*i +: 4]));
      pcg_drv4 u_dj(.clk(mclk), .v(4'h3 ^ i[3:0] ^ {4{nd_v[i]}}),
                    .q(w_disj[4*i +: 4]));
    end
  endgenerate
  pcg_sink1 u_dj_r(.a(w_disj[0]), .seen(disj_seen));

  initial begin
    #1;
    d = 32'h12345678;
    oob_d = 40'hA9_8765_4321;
    part_d = 24'hCA_FE42;
    oob_io_en = 8'b0101_0101;
    oob_io_val = 8'b1100_1101;
    #2;
    clk = 8'hAA;
    oob_clk = 10'h3FF;
    part_clk = 6'h3F;
    #2;
    clk = 8'h00;
    oob_clk = 10'h000;
    part_clk = 6'h00;
    #2;
    $display("t1 y=%b q=%h oob_y=%b oob_q=%h part_q=%b io=%b obs=%b",
             y, q, oob_y, oob_q_unused, part_q, oob_io, oob_io_obs);

    d = 32'hFEDCBA98;
    #2;
    clk = 8'hFF;
    #2;
    clk = 8'h00;
    #2;
    $display("t2 y=%b q=%h", y, q);

    // Same values -> no contention on multi-driver nets
    v0 = 1'b1;
    v1 = 1'b1;
    nd_v = 4'b1111;
    #2;
    mclk = 1'b1;
    #2;
    mclk = 1'b0;
    #2;
    $display("same s=%b r12=%b%b multi=%b inl=%b ind=%b ind2=%b wild=%b nd0=%b ov=%b disj=%h dj_seen=%b",
             w_single, s_r1, s_r2, w_multi, w_inline, in_drv_seen,
             in_drv2_seen, w_wild, w_nd[0], w_ov[5:2], w_disj, disj_seen);

    // Different values -> contention x on all multi-driver nets
    v0 = 1'b0;
    v1 = 1'b1;
    nd_v = 4'b1010;
    #2;
    mclk = 1'b1;
    #2;
    mclk = 1'b0;
    #2;
    $display("diff s=%b r12=%b%b multi=%b inl=%b ind=%b ind2=%b wild=%b nd0=%b ov=%b disj=%h dj_seen=%b",
             w_single, s_r1, s_r2, w_multi, w_inline, in_drv_seen,
             in_drv2_seen, w_wild, w_nd[0], w_ov[5:2], w_disj, disj_seen);

    $finish;
  end
endmodule

// End-to-end verification of svsim slice-links (svsim_slink):
// - Wide >64-bit parent bus sliced into 1-bit posedge/negedge FF clocks (t=0 + runtime)
// - Multi-child disjoint part-select assembly read by svsim consumer and testbench
// - Multi-driver overlap resolution (0 vs 1 -> x, identical -> 0/1)
// - Nested GP -> P -> C and C -> P -> GP hierarchies
// - 2-state vs 4-state (X/Z propagation)
// - Partial slice force/release coherence

module slk_ff_pos #(parameter logic INIT = 1'b0) (
   input  wire  clk,
   input  logic d,
   output logic q
);
   // No initial on q when testing t=0 edges
   always @(posedge clk)
      q <= d;
endmodule

module slk_ff_neg (
   input  wire  clk,
   input  logic d,
   output logic q
);
   always @(negedge clk)
      q <= d;
endmodule

module slk_ff_init (
   input  wire  clk,
   input  logic d,
   output reg   q
);
   initial q = 1'b0;
   always @(posedge clk)
      q <= d;
endmodule

module slk_drv4 (
   input  wire        clk,
   input  logic [3:0] d,
   output reg   [3:0] q
);
   initial q = 4'b0;
   always @(posedge clk)
      q <= d;
endmodule

module slk_comb4 (
   input  logic [3:0] d,
   output logic [3:0] y
);
   always_comb y = d ^ 4'hA;
endmodule

module slk_wire4 (
   input  logic [3:0] d,
   output wire  [3:0] y
);
   assign y = d ^ 4'hA;
endmodule

module slk_sink_wide (
   input  logic [15:0] din,
   output logic [15:0] dout
);
   assign dout = {din[7:0], ~din[15:8]};
endmodule

module slk_sink1 (
   input  logic din,
   output logic dout
);
   always_comb dout = ~din;
endmodule

module slk_mid_nest (
   input  logic [7:0] din,
   input  logic [7:0] p_in,
   output logic [7:0] dout,
   output logic       p_bit3_n
);
   genvar k;
   generate
      for (k = 0; k < 2; k = k + 1) begin : GM
         slk_comb4 uc(.d(din[4*k +: 4]), .y(dout[4*k +: 4]));
      end
   endgenerate
   slk_sink1 u_b3(.din(p_in[3]), .dout(p_bit3_n));
endmodule

module slk_2s_child (
   input  wire        clk,
   input  bit   [3:0] d2,
   output bit   [3:0] q2
);
   always @(posedge clk)
      q2 <= d2;
endmodule

module slk_2s_drv (
   input  bit   [3:0] v,
   output bit   [3:0] y
);
   assign y = v;
endmodule

module slk_dut (
   input  wire         mclk,
   input  wire [127:0] ext_clk128,
   input  wire [127:0] ext_dat128,
   input  wire [127:0] k_t0_clk128,
   input  wire [15:0]  comb_in,
   input  wire [15:0]  part_din,
   input  wire [7:0]   cfl_a,
   input  wire [7:0]   cfl_b,
   input  wire [15:0]  bus4_in,
   input  bit  [3:0]   mix_v,
   input  wire [3:0]   mix_w,
   output wire [127:0] t0_pos_q,
   output wire [127:0] t0_neg_q,
   output wire [127:0] k_t0_pos_q,
   output wire [127:0] rt_pos_q,
   output wire [15:0]  obs_wide,
   output wire [15:0]  obs_int,
   output wire [7:0]   nest_out,
   output wire         nest_bit3_n,
   output wire [7:0]   cfl_bus,
   output bit  [3:0]   two_q,
   output wire [7:0]   mix_bus
);
   // 1a. Internal 128-bit svsim-assigned clock bus with t=0 pattern ->
   //     1-bit posedge/negedge FF slices (tests svsim-sourced t=0 edges)
   wire [127:0] sv_t0_clk;
   assign sv_t0_clk = 128'hA5A5_5A5A_0000_0001_8000_0000_0000_0005;

   // 1b. Kernel-driven 128-bit clock bus sliced into 1-bit FF clocks
   //     (covers bit 0, bit 65, bit 127 across >64b word boundaries)
   genvar i;
   generate
      for (i = 0; i < 128; i = i + 1) begin : G_CLK
         slk_ff_pos u_t0p(.clk(sv_t0_clk[i]), .d(1'b1), .q(t0_pos_q[i]));
         slk_ff_neg u_t0n(.clk(sv_t0_clk[i]), .d(1'b1), .q(t0_neg_q[i]));
         slk_ff_pos u_kt0(.clk(k_t0_clk128[i]), .d(1'b1), .q(k_t0_pos_q[i]));
         slk_ff_init u_rtp(.clk(ext_clk128[i]), .d(ext_dat128[i]), .q(rt_pos_q[i]));
      end
   endgenerate

   // 2. Disjoint 4x 4-bit part-select assembly (w_bus & purely-internal w_bus_int)
   wire [15:0] w_bus;
   wire [15:0] w_bus_int;
   generate
      for (i = 0; i < 4; i = i + 1) begin : G_PART
         slk_wire4 u_cp(.d(part_din[4*i +: 4]), .y(w_bus[4*i +: 4]));
         slk_comb4 u_ci(.d(part_din[4*i +: 4]), .y(w_bus_int[4*i +: 4]));
      end
   endgenerate
   slk_sink_wide u_sink(.din(w_bus), .dout(obs_wide));
   slk_sink_wide u_sink_int(.din(w_bus_int), .dout(obs_int));

   // 3. Nested C -> P -> GP and GP -> P -> C
   wire [15:0] nest_gp;
   generate
      for (i = 0; i < 2; i = i + 1) begin : G_NEST
         wire [7:0] p_slice;
         wire       unused_b;
         if (i == 0) begin : B0
            slk_mid_nest u_m(.din(comb_in[7:0]), .p_in(comb_in[7:0]),
                             .dout(nest_gp[7:0]), .p_bit3_n(nest_bit3_n));
         end
         else begin : B1
            slk_mid_nest u_m(.din(comb_in[15:8]), .p_in(comb_in[15:8]),
                             .dout(nest_gp[15:8]), .p_bit3_n(unused_b));
         end
      end
   endgenerate
   assign nest_out = {nest_gp[11:8], nest_gp[3:0]};

   // 4. Multi-driver overlapping sub-slices on cfl_bus[7:0]
   //    Slice 0 drives [3:0] (cfl_a[3:0]), slice 1 drives [5:2] (cfl_b[5:2]),
   //    slice 2 drives [7:4] (cfl_a[7:4]): overlaps [3:2] and [5:4] must resolve to x!
   slk_drv4 u_c0(.clk(mclk), .d(cfl_a[3:0]), .q(cfl_bus[3:0]));
   slk_drv4 u_c1(.clk(mclk), .d(cfl_b[5:2]), .q(cfl_bus[5:2]));
   slk_drv4 u_c2(.clk(mclk), .d(cfl_a[7:4]), .q(cfl_bus[7:4]));

   // 5. 2-state vs 4-state slice bridge
   slk_2s_child u_2s(.clk(mclk), .d2(bus4_in[7:4]), .q2(two_q));
   slk_2s_drv   u_m2s(.v(mix_v), .y(mix_bus[3:0]));
   slk_comb4    u_m4s(.d(mix_w), .y(mix_bus[7:4]));
endmodule

module svsim_slink1;
   reg          mclk = 1'b0;
   reg  [127:0] ext_clk128 = 128'b0;
   reg  [127:0] ext_dat128 = 128'hCAFE_BABE_DEAD_BEEF_1234_5678_9ABC_DEF0;
   reg  [15:0]  comb_in = 16'h5A3C;
   reg  [15:0]  part_din = 16'h1234;
   reg  [7:0]   cfl_a = 8'h00;
   reg  [7:0]   cfl_b = 8'h00;
   reg  [15:0]  bus4_in = 16'h0000;
   bit  [3:0]   mix_v = 4'h9;
   reg  [3:0]   mix_w = 4'h3;

   wire [127:0] k_t0_clk128 = 128'h8000_0000_0000_0002_0000_0000_0000_0009;
   wire [127:0] t0_pos_q;
   wire [127:0] t0_neg_q;
   wire [127:0] k_t0_pos_q;
   wire [127:0] rt_pos_q;
   wire [15:0]  obs_wide;
   wire [15:0]  obs_int;
   wire [7:0]   nest_out;
   wire         nest_bit3_n;
   wire [7:0]   cfl_bus;
   bit  [3:0]   two_q;
   wire [7:0]   mix_bus;

   slk_dut dut (
      .mclk(mclk), .ext_clk128(ext_clk128), .ext_dat128(ext_dat128),
      .k_t0_clk128(k_t0_clk128),
      .comb_in(comb_in), .part_din(part_din), .cfl_a(cfl_a), .cfl_b(cfl_b),
      .bus4_in(bus4_in), .mix_v(mix_v), .mix_w(mix_w),
      .t0_pos_q(t0_pos_q), .t0_neg_q(t0_neg_q), .k_t0_pos_q(k_t0_pos_q),
      .rt_pos_q(rt_pos_q), .obs_wide(obs_wide), .obs_int(obs_int),
      .nest_out(nest_out), .nest_bit3_n(nest_bit3_n),
      .cfl_bus(cfl_bus), .two_q(two_q), .mix_bus(mix_bus)
   );

   initial begin
      #1;
      $display("t0 pos=%h neg=%h kt0=%h part=%h obs=%h obsi=%h nest=%h b3=%b mix=%h",
               t0_pos_q, t0_neg_q, k_t0_pos_q, dut.w_bus, obs_wide, obs_int,
               nest_out, nest_bit3_n, mix_bus);

      // Runtime 128-bit clock toggle across bits 0, 65, 127 + force 4s->2s X/Z clamping
      bus4_in = 16'h00z1;
      #1;
      ext_clk128 = 128'h8000_0000_0000_0002_0000_0000_0000_0001;
      mclk = 1'b1;
      #1;
      ext_clk128 = 128'b0;
      mclk = 1'b0;
      #1;
      $display("rt1 rt=%h cfl=%b two_q=%b", rt_pos_q, cfl_bus, two_q);

      // Conflicting overlapping drivers + 2-state X clamping on bus4_in[7:4]
      cfl_a = 8'hFF;
      cfl_b = 8'h00;
      bus4_in = 16'h00x7;   // Unknown bits on [7:4] clamp to 0 in 2-state child
      #1;
      mclk = 1'b1;
      #1;
      mclk = 1'b0;
      #1;
      $display("cfl_diff cfl=%b two_q=%b", cfl_bus, two_q);

      // Matching drivers on overlaps -> no x
      cfl_a = 8'h55;
      cfl_b = 8'h54;
      #1;
      mclk = 1'b1;
      #1;
      mclk = 1'b0;
      #1;
      $display("cfl_same cfl=%b", cfl_bus);

      // Partial slice force & release on w_bus[7:4] (unforced bits stay live!)
      force dut.w_bus[7:4] = 4'hD;
      part_din = 16'h5618;
      #1;
      $display("forced w_bus=%h obs=%h obsi=%h", dut.w_bus, obs_wide, obs_int);
      release dut.w_bus[7:4];
      #1;
      $display("rel1 w_bus=%h obs=%h obsi=%h", dut.w_bus, obs_wide, obs_int);
      part_din = 16'hABCD;
      #1;
      $display("rel2 w_bus=%h obs=%h obsi=%h", dut.w_bus, obs_wide, obs_int);

      $finish;
   end
endmodule

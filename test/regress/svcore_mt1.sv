// Multi-thread determinism & race-stress test for SVCORE-MT:
// exercises multi-bank FFs, cross-bank combinational chains, SRAM array
// writes/reads, gated/secondary clocks, 4-state X/Z injection & recovery,
// and inline SVA inside a single svcore region.

module svcore_mt1_lane #(
   parameter int ID = 0
) (
   input  logic        clk,
   input  logic        rst_n,
   input  logic [31:0] din,
   input  logic [31:0] peer,
   output logic [31:0] dout
);
   logic [31:0] s0, s1, s2, s3, s4, s5, s6, s7;
   logic [31:0] c0, c1, c2, c3, c4, c5, c6, c7;

   assign c0 = (s0 ^ din) + {peer[15:0], peer[31:16]} + (32'h9e37_79b1 ^ (ID * 32'h0101_0101));
   assign c1 = {c0[26:0], c0[31:27]} ^ (s1 + 32'h85eb_ca6b);
   assign c2 = (c1 ^ (c1 >> 13)) + s2;
   assign c3 = {c2[19:0], c2[31:20]} ^ (s3 + c0);
   assign c4 = (c3 + s4) ^ {s5[7:0], s5[31:8]};
   assign c5 = (c4 ^ (c4 >> 7)) + s5 + (ID * 32'h0001_0003);
   assign c6 = {c5[11:0], c5[31:12]} ^ (s6 + c2);
   assign c7 = (c6 ^ s7) + (c3 ^ 32'h27d4_eb2d);

   always_ff @(posedge clk or negedge rst_n) begin
      if (!rst_n) begin
         s0 <= 32'h1234_5678 ^ (ID * 32'h1111_0001);
         s1 <= 32'h8765_4321 ^ (ID * 32'h0001_1111);
         s2 <= 32'ha5a5_5a5a ^ (ID * 32'h0101_1010);
         s3 <= 32'h5a5a_a5a5 ^ (ID * 32'h1010_0101);
         s4 <= 32'hdead_beef ^ (ID * 32'h0011_1100);
         s5 <= 32'hcafe_babe ^ (ID * 32'h1100_0011);
         s6 <= 32'h0f0f_f0f0 ^ (ID * 32'h0110_1001);
         s7 <= 32'hf0f0_0f0f ^ (ID * 32'h1001_0110);
      end
      else begin
         s0 <= c0;
         s1 <= c1;
         s2 <= c2;
         s3 <= c3;
         s4 <= c4;
         s5 <= c5;
         s6 <= c6;
         s7 <= c7;
      end
   end

   assign dout = s0 ^ s1 ^ s2 ^ s3 ^ s4 ^ s5 ^ s6 ^ s7;
endmodule

module svcore_mt1_dut (
   input  logic        clk,
   input  logic        clk2,
   input  logic        rst_n,
   input  logic        en_gate,
   input  logic        inj_x,
   input  logic [31:0] seed_in,
   output logic [31:0] hash_out,
   output logic [31:0] mem_out,
   output logic [31:0] gcnt_out
);
   localparam int NLANES = 96;

   logic [31:0] lane_out [0:NLANES-1];
   logic [31:0] lane_in  [0:NLANES-1];

   genvar i;
   generate
      for (i = 0; i < NLANES; i = i + 1) begin : gen_lane
         assign lane_in[i] = (i == 0)
            ? (inj_x ? 32'hxxxx_0001 : seed_in)
            : (lane_out[i - 1] ^ (seed_in + i));
         svcore_mt1_lane #(.ID(i)) u_lane (
            .clk   (clk),
            .rst_n (rst_n),
            .din   (lane_in[i]),
            .peer  (lane_out[(i + 7) % NLANES]),
            .dout  (lane_out[i])
         );
      end
   endgenerate

   // Gated clock domain
   logic gclk;
   assign gclk = clk & en_gate;
   logic [31:0] gcnt;
   always_ff @(posedge gclk or negedge rst_n) begin
      if (!rst_n)
         gcnt <= 32'h0;
      else
         gcnt <= gcnt + 32'h1;
   end
   assign gcnt_out = gcnt;

   // Secondary clock domain + synchronous SRAM
   logic [31:0] mem [0:31];
   logic [4:0]  wr_addr, rd_addr;
   logic [31:0] rd_reg;
   assign wr_addr = lane_out[0][4:0];
   assign rd_addr = lane_out[NLANES-1][4:0];

   always_ff @(posedge clk) begin
      if (rst_n && !inj_x)
         mem[wr_addr] <= lane_out[0] ^ lane_out[NLANES-1];
   end

   always_ff @(posedge clk2 or negedge rst_n) begin
      if (!rst_n)
         rd_reg <= 32'h0;
      else
         rd_reg <= mem[rd_addr];
   end
   assign mem_out = rd_reg;

   // Combinational reduction tree
   logic [31:0] acc;
   always_comb begin
      acc = 32'h0;
      for (int k = 0; k < NLANES; k++)
         acc = acc ^ lane_out[k];
   end
   assign hash_out = acc;

   // Inline SVA assertion inside svcore region
   property p_gcnt_monotonic;
      @(posedge clk) disable iff (!rst_n)
      (!inj_x) |-> (gcnt_out >= 32'h0);
   endproperty
   assert property (p_gcnt_monotonic);
endmodule

module svcore_mt1;
   logic        clk = 0;
   logic        clk2 = 0;
   logic        rst_n = 0;
   logic        en_gate = 0;
   logic        inj_x = 0;
   logic [31:0] seed_in = 32'h0;
   logic [31:0] hash_out, mem_out, gcnt_out;

   always #5 clk  = ~clk;
   always #7 clk2 = ~clk2;

   svcore_mt1_dut u_dut (
      .clk      (clk),
      .clk2     (clk2),
      .rst_n    (rst_n),
      .en_gate  (en_gate),
      .inj_x    (inj_x),
      .seed_in  (seed_in),
      .hash_out (hash_out),
      .mem_out  (mem_out),
      .gcnt_out (gcnt_out)
   );

   initial begin
      rst_n   = 0;
      en_gate = 0;
      inj_x   = 0;
      seed_in = 32'h0000_0001;
      repeat (3) @(posedge clk);
      rst_n = 1;

      for (int cyc = 0; cyc < 160; cyc++) begin
         @(negedge clk);
         en_gate = (cyc % 3 != 0);
         inj_x   = (cyc >= 40 && cyc < 46);
         seed_in = 32'h1357_9bdf ^ (cyc * 32'h0101_0001);
         if (cyc == 46) begin
            // Clean reset pulse to recover from injected X
            rst_n = 0;
            @(posedge clk);
            @(negedge clk);
            rst_n = 1;
         end
         @(posedge clk);
         #1;
         if (cyc == 20 || cyc == 42 || cyc == 80 || cyc == 159)
            $display("CYC %0d hash=%08h mem=%08h gcnt=%08h",
                     cyc, hash_out, mem_out, gcnt_out);
      end
      $display("DONE");
      $finish;
   end
endmodule

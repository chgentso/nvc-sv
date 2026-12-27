// Regression test for SVCORE-MT Phase 2 lazy creation, short-run bypass,
// and bit-exact parity across T=1, T=2, T=4.
module svcore_mt_lazy1_bank #(
   parameter int BID = 0
) (
   input  logic         clk,
   input  logic         rst_n,
   input  logic         en,
   input  logic [127:0] din,
   input  logic [127:0] peer_in,
   output logic [127:0] dout
);
   logic [127:0] st0, st1;

   wire [127:0] mix0 = (din ^ peer_in) + {4{32'(BID * 32'h9e3779b1 + 32'h1234567)}};
   wire [127:0] rot0 = {mix0[114:0], mix0[127:115]} ^ (st0 >> 3);

   always @(posedge clk or negedge rst_n) begin
      if (!rst_n) begin
         st0 <= {4{32'(32'h13579bdf ^ (BID * 32'h1010101))}};
         st1 <= {4{32'(32'h2468ace0 ^ (BID * 32'h0101010))}};
      end
      else if (en) begin
         st0 <= rot0 ^ st1;
         st1 <= (st0 + peer_in) ^ {st1[120:0], st1[127:121]};
      end
   end

   assign dout = st0 ^ st1;
endmodule

module svcore_mt_lazy1_dut #(
   parameter int NBANKS = 96
) (
   input  logic              clk,
   input  logic              rst_n,
   input  logic [NBANKS-1:0] en,
   input  logic [127:0]      din,
   output logic [63:0]       fold
);
   logic [NBANKS-1:0][127:0] bank_out;

   genvar g;
   generate
      for (g = 0; g < NBANKS; g = g + 1) begin : g_b
         svcore_mt_lazy1_bank #(.BID(g)) u_b (
            .clk    (clk),
            .rst_n  (rst_n),
            .en     (en[g]),
            .din    (din ^ {4{32'(g * 32'h55aa33cc)}}),
            .peer_in(bank_out[(g + 1) % NBANKS] ^ (bank_out[(g + 5) % NBANKS] >> 5)),
            .dout   (bank_out[g])
         );
      end
   endgenerate

   integer k;
   always @* begin
      fold = 64'h0;
      for (k = 0; k < NBANKS; k = k + 1)
         fold = fold ^ bank_out[k][63:0] ^ bank_out[k][127:64];
   end
endmodule

module svcore_mt_lazy1;
   localparam int NBANKS = 96;
   logic              clk = 1'b0;
   logic              rst_n = 1'b0;
   logic [NBANKS-1:0] en = {NBANKS{1'b1}};
   logic [127:0]      din = 128'h0123456789abcdef_fedcba9876543210;
   wire  [63:0]       fold;
   int                ncycles = 220;

   svcore_mt_lazy1_dut #(.NBANKS(NBANKS)) u_dut (
      .clk  (clk),
      .rst_n(rst_n),
      .en   (en),
      .din  (din),
      .fold (fold)
   );

   always #5 clk = ~clk;

   initial begin
      int tmp;
      if ($value$plusargs("CYCLES=%d", tmp))
         ncycles = tmp;

      rst_n = 1'b0;
      repeat (3) @(posedge clk);
      rst_n = 1'b1;

      for (int c = 0; c < ncycles; c++) begin
         @(negedge clk);
         en  = {NBANKS{1'b1}};
         din = {din[119:0], din[127:120]} + 128'h0001000300050007_000b000d00110013;
         if ((c % 25) == 0 || c == ncycles - 1)
            $display("C=%0d F=%016h", c, fold);
      end
      $display("DONE");
      $finish;
   end
endmodule

// 2-region lazy MT pool-sizing test: small 2-tile region clocks faster than
// a larger 4-tile sibling region under --threads=4, verifying mgr->mt_pool is
// sized for the max tile count across all eligible lazy regions.
module svcore_mt_lazy1_big #(
   parameter int NSUB = 6,
   parameter int SUB_BANKS = 96
) (
   input  logic                 clk,
   input  logic                 rst_n,
   input  logic [SUB_BANKS-1:0] en,
   input  logic [127:0]         din,
   output logic [63:0]          fold
);
   logic [NSUB-1:0][63:0] fsub;
   genvar s;
   generate
      for (s = 0; s < NSUB; s = s + 1) begin : g_s
         svcore_mt_lazy1_dut #(.NBANKS(SUB_BANKS)) u_sub (
            .clk  (clk),
            .rst_n(rst_n),
            .en   (en),
            .din  (din ^ {4{32'(s * 32'h27d4eb2d)}}),
            .fold (fsub[s])
         );
      end
   endgenerate

   integer i;
   always @* begin
      fold = 64'h0;
      for (i = 0; i < NSUB; i = i + 1)
         fold = fold ^ fsub[i];
   end
endmodule

module svcore_mt_lazy1_multi;
   localparam int SMALL_BANKS = 128;
   localparam int SUB_BANKS   = 96;

   logic                   clk_fast = 1'b0;
   logic                   clk_slow = 1'b0;
   logic                   rst_n = 1'b0;
   logic [SMALL_BANKS-1:0] en_s = {SMALL_BANKS{1'b1}};
   logic [SUB_BANKS-1:0]   en_l = {SUB_BANKS{1'b1}};
   logic [127:0]           din_s = 128'h1122334455667788_99aabbccddeeff00;
   logic [127:0]           din_l = 128'h0123456789abcdef_fedcba9876543210;
   wire  [63:0]            fold_s;
   wire  [63:0]            fold_l;

   svcore_mt_lazy1_dut #(.NBANKS(SMALL_BANKS)) u_small (
      .clk  (clk_fast),
      .rst_n(rst_n),
      .en   (en_s),
      .din  (din_s),
      .fold (fold_s)
   );

   svcore_mt_lazy1_big #(.NSUB(6), .SUB_BANKS(SUB_BANKS)) u_large (
      .clk  (clk_slow),
      .rst_n(rst_n),
      .en   (en_l),
      .din  (din_l),
      .fold (fold_l)
   );

   always #3  clk_fast = ~clk_fast;
   always #11 clk_slow = ~clk_slow;

   initial begin
      rst_n = 1'b0;
      repeat (4) @(posedge clk_slow);
      rst_n = 1'b1;

      fork
         begin
            for (int c = 0; c < 400; c++) begin
               @(negedge clk_fast);
               din_s = {din_s[118:0], din_s[127:119]} + 128'h0001000200030004_0005000600070008;
            end
         end
         begin
            for (int c = 0; c < 180; c++) begin
               @(negedge clk_slow);
               din_l = {din_l[119:0], din_l[127:120]} + 128'h0001000300050007_000b000d00110013;
               if ((c % 30) == 0 || c == 179)
                  $display("MC=%0d S=%016h L=%016h", c, fold_s, fold_l);
            end
         end
      join
      $display("MULTI_DONE");
      $finish;
   end
endmodule

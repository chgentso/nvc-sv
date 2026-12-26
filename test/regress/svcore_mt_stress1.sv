// Multi-bank, dual-clock, wide-vector, sparse-trigger, cross-bank NBA
// feedback stress test for SVCORE-MT (--threads=1/2/4 vs --rtl-islands=off).
// Also exercises 4-state X/Z injection and recovery under MT.

module svcore_mt_bank #(
  parameter int BID = 0
) (
  input  logic         clk_a,
  input  logic         clk_b,
  input  logic         rst_n,
  input  logic         sparse_en,
  input  logic [127:0] din,
  input  logic [127:0] peer_in,
  output logic [127:0] dout,
  output logic [191:0] wide_out
);
  logic [127:0] st0, st1, st2;
  logic [191:0] w0, w1;

  wire [127:0] mix0 = (din ^ peer_in) + {4{32'(BID * 32'h9e3779b1 + 32'h1234567)}};
  wire [127:0] rot0 = {mix0[114:0], mix0[127:115]} ^ (st0 >> 3);

  always @(posedge clk_a or negedge rst_n) begin
    if (!rst_n) begin
      st0 <= {4{32'(32'h13579bdf ^ (BID * 32'h1010101))}};
      st1 <= {4{32'(32'h2468ace0 ^ (BID * 32'h0101010))}};
      w0  <= 192'h0;
    end else begin
      st0 <= rot0 ^ st1;
      st1 <= (st0 + peer_in) ^ {st1[120:0], st1[127:121]};
      if (sparse_en)
        w0 <= {st0[63:0], st1} + {w0[184:0], w0[191:185]} + 192'h1;
    end
  end

  always @(posedge clk_b or negedge rst_n) begin
    if (!rst_n) begin
      st2 <= {4{32'(32'hfeedface ^ BID)}};
      w1  <= {6{32'(32'hcafebabe ^ BID)}};
    end else begin
      st2 <= st0 ^ {st2[119:0], st2[127:120]} ^ (sparse_en ? peer_in : 128'h0);
      w1  <= w0 ^ {w1[180:0], w1[191:181]} ^ {64'h0, st2};
    end
  end

  assign dout     = st0 ^ st1 ^ st2;
  assign wide_out = w0 ^ w1;
endmodule

// Pure-RTL multi-bank DUT so svcore lowers all 32 banks into one single
// region with multiple FF banks and combinational partitions for SVCORE-MT.
module svcore_mt_dut #(
  parameter int NBANKS = 96
) (
  input  logic              clk_a,
  input  logic              clk_b,
  input  logic              rst_n,
  input  logic [NBANKS-1:0] sparse_en,
  input  logic [127:0]      din,
  output logic [63:0]       fold_a,
  output logic [63:0]       fold_w
);
  logic [NBANKS-1:0][127:0] bank_out;
  logic [NBANKS-1:0][191:0] bank_wide;

  genvar g;
  generate
    for (g = 0; g < NBANKS; g = g + 1) begin : gen_b
      svcore_mt_bank #(.BID(g)) u_bank (
        .clk_a    (clk_a),
        .clk_b    (clk_b),
        .rst_n    (rst_n),
        .sparse_en(sparse_en[g]),
        .din      (din ^ {4{32'(g * 32'h55aa33cc)}}),
        .peer_in  (bank_out[(g + 1) % NBANKS] ^ (bank_out[(g + 5) % NBANKS] >> 5)),
        .dout     (bank_out[g]),
        .wide_out (bank_wide[g])
      );
    end
  endgenerate

  integer k;
  always @* begin
    fold_a = 64'h0;
    fold_w = 64'h0;
    for (k = 0; k < NBANKS; k = k + 1) begin
      fold_a = fold_a ^ bank_out[k][63:0] ^ bank_out[k][127:64];
      fold_w = fold_w ^ bank_wide[k][63:0] ^ bank_wide[k][127:64] ^ bank_wide[k][191:128];
    end
  end
endmodule

module svcore_mt_stress1;
  localparam int NBANKS = 96;

  logic              clk_a = 1'b0;
  logic              clk_b = 1'b0;
  logic              rst_n = 1'b0;
  logic [NBANKS-1:0] sparse_en = '0;
  logic [127:0]      din = 128'h0;
  wire  [63:0]       fold_a, fold_w;

  svcore_mt_dut #(.NBANKS(NBANKS)) u_dut (
    .clk_a    (clk_a),
    .clk_b    (clk_b),
    .rst_n    (rst_n),
    .sparse_en(sparse_en),
    .din      (din),
    .fold_a   (fold_a),
    .fold_w   (fold_w)
  );

  // Coprime-ish half-periods (5 and 7 -> staggered and coincident edges)
  always #5 clk_a = ~clk_a;
  always #7 clk_b = ~clk_b;

  integer step;
  initial begin
    rst_n = 1'b0;
    sparse_en = 32'h0;
    din = 128'h0123456789abcdef_fedcba9876543210;
    #18;
    rst_n = 1'b1;

    for (step = 0; step < 60; step = step + 1) begin
      @(negedge clk_a);
      sparse_en = (step % 7 == 0) ? {NBANKS{1'b1}} :
                  (step % 5 == 0) ? {32{3'b101}} : {NBANKS{1'b0}};
      if (step == 15) begin
        // Inject 4-state X/Z values on one cycle
        din = 128'hx0z1dead_beefcafe_12345678_9abc0011;
      end else if (step == 18) begin
        // Clean reset recovery back to 2-state
        rst_n = 1'b0;
        din = 128'h0;
      end else if (step == 20) begin
        rst_n = 1'b1;
        din = 128'h1122334455667788_99aabbccddeeff00;
      end else begin
        din = {din[119:0], din[127:120]} + 128'h0001000300050007_000b000d00110013;
      end
      if (step % 6 == 0 || step == 15 || step == 16 || step == 19 || step == 21 || step == 59)
        $display("STEP %02d a=%016h w=%016h", step, fold_a, fold_w);
    end
    $display("DONE");
    $finish;
  end
endmodule

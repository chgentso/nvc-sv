// IEEE 1800-2017 16.9.3, 16.5.1: $sampled in continuous assignments gives
// the Preponed value of the current time step across all target types,
// parameterized widths, generate blocks, and always_ff/island-driven sources.

module vlog_sampled_assign_sub #(parameter int W = 8) (
  input  logic [W-1:0] din,
  output logic [W-1:0] sout,
  output logic [W-1:0] aout
);
  wire [W-1:0] wnet = $sampled(din);
  assign sout = wnet;
  assign aout = $sampled(din);
endmodule

module vlog_sampled_assign1;
  bit clk;
  logic rst_n = 1'b0;
  reg [3:0] w = 0;
  wire [3:0] s = $sampled(w);
  wire [3:0] t;
  wire c;
  wire [7:0] p;
  int errors = 0;

  assign t = $sampled(w) + 4'd1;
  assign c = $sampled(clk);
  assign p[3:0] = $sampled(w);
  assign p[7:4] = 4'hf;

  // Parameterized width + input port source
  logic [5:0] wide_in = 6'd0;
  wire [5:0] wide_s, wide_a;
  vlog_sampled_assign_sub #(.W(6)) u_sub (
    .din(wide_in),
    .sout(wide_s),
    .aout(wide_a)
  );

  // Real target and source
  real rx = 1.5;
  real ry;
  assign ry = $sampled(rx) + 0.5;

  // Unpacked struct target and source
  typedef struct {
    int a;
    logic [7:0] b;
  } pair_t;
  pair_t st = '{a: 10, b: 8'h10};
  pair_t st_s;
  assign st_s = $sampled(st);

  // Unpacked array element source
  logic [3:0] arr [2];
  wire [3:0] arr_s = $sampled(arr[1]);

  // always_ff-driven source (exercises RTL islands and svsim interaction)
  logic [3:0] ff_q;
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n)
      ff_q <= 4'd0;
    else
      ff_q <= ff_q + 4'd1;
  end
  wire [3:0] ff_s = $sampled(ff_q);
  wire [3:0] ff_a;
  assign ff_a = $sampled(ff_q) + 4'd2;

  // Wire-driven source (combinational net driving $sampled)
  wire [3:0] w_comb = w + 4'd3;
  wire [3:0] wc_s = $sampled(w_comb);

  // Generate blocks (if-generate and for-generate)
  generate
    if (1) begin : g
      wire [3:0] u;
      assign u = $sampled(w);
    end
    for (genvar i = 0; i < 2; i++) begin : gf
      wire [3:0] v = $sampled(w) + i[3:0];
    end
  endgenerate

  always #5 clk = ~clk;

  initial begin
    arr[0] = 4'd0;
    arr[1] = 4'd0;
    #1;
    // Verify time-0 values are initialized (not X/Z)
    if (s !== 4'd0 || t !== 4'd1 || c !== 1'b0 || p !== 8'hf0
        || g.u !== 4'd0 || gf[0].v !== 4'd0 || gf[1].v !== 4'd1
        || ry != 2.0 || st_s.a !== 10 || st_s.b !== 8'h10) begin
      $display("t=1 init mismatch: s=%b t=%b c=%b p=%h u=%b ry=%f st_s={%0d,%h}",
               s, t, c, p, g.u, ry, st_s.a, st_s.b);
      errors++;
    end
    #1;
    rst_n = 1'b1;
  end

  // w, wide_in, rx, st, arr[1] change at 5, 15, ...: Preponed value is prior
  always @(posedge clk) begin
    w = w + 4'd1;
    wide_in <= wide_in + 6'd1;
    rx = rx + 1.0;
    st.a = st.a + 1;
    st.b = st.b + 8'h01;
    arr[1] = w;
  end

  always @(posedge clk) begin
    #1;
    if (s !== w - 4'd1 || t !== w || c !== 1'b0 || p !== {4'hf, w - 4'd1}
        || g.u !== w - 4'd1
        || gf[0].v !== w - 4'd1 || gf[1].v !== w
        || wide_s !== wide_in - 6'd1 || wide_a !== wide_in - 6'd1
        || ry != (rx - 1.0) + 0.5
        || st_s.a !== st.a - 1 || st_s.b !== st.b - 8'h01
        || arr_s !== arr[1] - 4'd1
        || ff_s !== ff_q - 4'd1 || ff_a !== ff_q + 4'd1
        || wc_s !== w_comb - 4'd1) begin
      $display("%0t: w=%0d s=%0d t=%0d c=%b p=%h u=%0d gf0=%0d gf1=%0d wide=(%0d,%0d/%0d) ry=%f/%f st_s=(%0d,%h)/(%0d,%h) arr_s=%0d/%0d ff=(%0d,%0d/%0d) wc=%0d/%0d",
               $time, w, s, t, c, p, g.u, gf[0].v, gf[1].v,
               wide_s, wide_a, wide_in, ry, rx,
               st_s.a, st_s.b, st.a, st.b,
               arr_s, arr[1], ff_s, ff_a, ff_q, wc_s, w_comb);
      errors++;
    end
  end

  // clk falls at 10, 20, ... and was high before
  always @(negedge clk) begin
    #1;
    if (c !== 1'b1) begin
      $display("%0t: c=%b", $time, c);
      errors++;
    end
  end

  initial begin
    #100;
    if (errors == 0) $display("PASSED");
    else $display("FAILED");
    $finish;
  end
endmodule

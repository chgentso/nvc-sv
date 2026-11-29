// Flip-flop cones of --sv-engine=fast: clock edges (posedge, negedge, x
// edges), asynchronous reset and set, a clock divided by a register, a
// gated clock, non-blocking assignments to bits, dynamic part-selects in
// and out of range, wide registers, registers swapped on one edge, block
// local temporaries, 2-state registers fed with x, and kernel processes
// that read register outputs.  Compared with --rtl-islands=off.

module f_core(input logic clk, input logic rst_n, input logic set,
              input logic [7:0] d, input logic [3:0] sel,
              output logic [7:0] cnt, output logic [7:0] q_ar,
              output logic [3:0] q_as, output logic [7:0] q_neg,
              output logic [15:0] q_bits, output logic [99:0] wide,
              output logic [7:0] sw_a, output logic [7:0] sw_b,
              output logic [7:0] tmp_q, output bit [7:0] two,
              output logic div, output logic [7:0] q_div,
              output logic [7:0] q_gate, output logic [7:0] pipe2);
  logic [7:0] pipe1;
  logic       gclk;
  logic       en;

  always_ff @(posedge clk) cnt <= cnt + 8'd1;   // Starts x: stays x

  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) q_ar <= 8'h00;
    else        q_ar <= q_ar + d;

  always @(posedge clk or posedge set)
    if (set) q_as <= 4'hf;
    else     q_as <= q_as - 4'd1;

  always_ff @(negedge clk) q_neg <= d ^ 8'h5a;

  always_ff @(posedge clk) begin
    q_bits[sel] <= d[0];               // x or out of range: no write
    q_bits[sel +: 3] <= d[3:1];        // Partly out of range at the top
  end

  always_ff @(posedge clk)
    if (!rst_n) wide <= '0;
    else        wide <= {wide[98:0], wide[99] ^ d[0]};

  always_ff @(posedge clk) begin       // Same-edge swap
    if (!rst_n) begin
      sw_a <= 8'h12;
      sw_b <= 8'h34;
    end
    else begin
      sw_a <= sw_b;
      sw_b <= sw_a;
    end
  end

  always_ff @(posedge clk) begin : blk
    logic [7:0] t;
    t = d + 8'd3;
    t = t << 1;
    tmp_q <= t;
  end

  always_ff @(posedge clk) two <= d;   // x bits of d become 0

  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) div <= 1'b0;
    else        div <= ~div;

  always_ff @(posedge div) q_div <= d;  // Clock from a register

  assign en = d[7];
  assign gclk = clk & en;
  always_ff @(posedge gclk) q_gate <= q_gate + 8'd1;

  always_ff @(posedge clk) pipe1 <= d;
  always_ff @(posedge clk) pipe2 <= pipe1 + 8'd1;
endmodule

module svsim_ff1;
  logic clk = 0, rst_n = 0, set = 0;
  logic [7:0] d = 8'h00;
  logic [3:0] sel = 4'd0;
  wire [7:0] cnt, q_ar, q_neg, sw_a, sw_b, tmp_q, q_div, q_gate, pipe2;
  wire [3:0] q_as;
  wire [15:0] q_bits;
  wire [99:0] wide;
  wire [7:0] two;
  wire div;

  f_core u(.*);

  always @(q_ar) $display("%0t q_ar=%h", $time, q_ar);
  always @(posedge div) $display("%0t div rises q_div=%h", $time, q_div);

  initial begin
    #3 rst_n = 1;
    for (int i = 0; i < 24; i++) begin
      #2 clk = 1;
      #2 clk = 0;
      d = d * 8'd37 + 8'd11;
      sel = sel + 4'd5;
      if (i == 5) d = 8'bxx01_10x1;
      if (i == 6) d = 8'h3c;
      if (i == 7) sel = 4'bx01x;
      if (i == 8) sel = 4'd9;
      if (i == 9) set = 1;
      if (i == 10) set = 0;
      if (i == 12) rst_n = 0;
      if (i == 13) rst_n = 1;
      if (i == 15) clk = 1'bx;
      if (i == 16) clk = 1'b0;
    end
    #1 $display("end cnt=%h q_ar=%h q_as=%h q_neg=%h q_bits=%h", cnt, q_ar,
                q_as, q_neg, q_bits);
    $display("end wide=%h sw=%h/%h tmp=%h two=%h div=%b q_div=%h", wide,
             sw_a, sw_b, tmp_q, two, div, q_div);
    $display("end q_gate=%h pipe2=%h", q_gate, pipe2);
    $finish;
  end

  always @(clk)
    $strobe("%0t clk=%b cnt=%h q_ar=%h q_as=%h q_neg=%h q_bits=%h w=%h sw=%h/%h t=%h two=%h div=%b qd=%h qg=%h p=%h",
            $time, clk, cnt, q_ar, q_as, q_neg, q_bits, wide[99:84], sw_a,
            sw_b, tmp_q, two, div, q_div, q_gate, pipe2);
endmodule

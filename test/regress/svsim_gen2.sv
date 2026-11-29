// Generate scopes under --sv-engine=fast: generate-local nets that kernel
// processes of the scope read (a $display block, an always @(...) block),
// a child instance in each iteration connected to generate-local and
// parent nets, nested generate scopes whose inner nets read the outer
// ones, and an if-generate inside a for-generate.  Compared with
// --rtl-islands=off per time step.

module g2_inc(input logic [3:0] a, output logic [3:0] y);
  assign y = a + 4'd1;
endmodule

module g2_top(input logic clk, input logic [3:0] d, output logic [15:0] o,
              output logic [3:0] cnt);
  genvar i, j;
  generate
    for (i = 0; i < 4; i++) begin : L
      logic [3:0] r;
      wire [3:0] inc;
      always_ff @(posedge clk) r <= d ^ i[3:0];
      g2_inc u(.a(r), .y(inc));
      assign o[i*4 +: 4] = inc;
      for (j = 0; j < 2; j++) begin : M
        wire [3:0] s;
        assign s = r >> j;
        if (j == 1) begin : ODD
          always @(s) $display("%0t L[%0d].M[%0d].s=%h", $time, i, j, s);
        end
      end
    end
  endgenerate

  logic [3:0] c = 0;
  always_ff @(posedge clk) c <= c + L[1].M[0].s[0];
  assign cnt = c;

  initial begin
    #3 $display("%0t r2=%h", $time, L[2].r);
  end
endmodule

module svsim_gen2;
  logic clk = 0;
  logic [3:0] d = 4'h5;
  wire [15:0] o;
  wire [3:0] cnt;

  g2_top u(.clk, .d, .o, .cnt);

  always #5 clk = !clk;

  initial begin
    repeat (6) begin
      @(negedge clk);
      $display("%0t o=%h cnt=%h", $time, o, cnt);
      d = d * 4'd3 + 4'd1;
    end
    $finish;
  end
endmodule

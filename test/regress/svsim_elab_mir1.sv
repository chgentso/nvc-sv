module sub_leaf #(
   parameter int WIDTH = 8
) (
   input  logic             clk,
   input  logic             rst_n,
   input  logic [WIDTH-1:0] din,
   output logic [WIDTH-1:0] q
);
   logic [WIDTH-1:0] s1, s2;
   assign s1 = din ^ 8'h5a;
   assign s2 = (s1 << 1) | {{(WIDTH-1){1'b0}}, s1[WIDTH-1]};

   always_ff @(posedge clk or negedge rst_n) begin
      if (!rst_n)
         q <= '0;
      else
         q <= q + s2 + 8'd3;
   end
endmodule

module svsim_elab_mir1;
   logic       clk;
   logic       rst_n;
   logic [7:0] a, b;
   logic [7:0] q0, q1;
   logic [7:0] out;

   sub_leaf #(8) u0 (.clk, .rst_n, .din(a), .q(q0));
   sub_leaf #(8) u1 (.clk, .rst_n, .din(b), .q(q1));

   assign out = q0 ^ q1;

   initial begin
      clk = 0;
      forever #5 clk = ~clk;
   end

   initial begin
      rst_n = 0;
      a = 8'h11;
      b = 8'h22;
      #12 rst_n = 1;
      repeat (10) begin
         @(posedge clk);
         a <= a + 8'h05;
         b <= b + 8'h09;
      end
      #1;
      $display("FINAL a=%02x b=%02x q0=%02x q1=%02x out=%02x",
               a, b, q0, q1, out);
      $finish;
   end
endmodule

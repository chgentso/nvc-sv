typedef struct packed {
   logic [3:0] hi;
   logic [1:0] lo;
} wavevlogport7_inner_t;

typedef struct packed {
   logic [7:0]           f;
   wavevlogport7_inner_t sub;
   logic                 en;
} wavevlogport7_s_t;

typedef union packed {
   logic [7:0]      raw;
   struct packed {
      logic [3:0] a;
      logic [3:0] b;
   } parts;
} wavevlogport7_u_t;

module wavevlogport7_sub #(parameter int W = 1) (
   input  logic         clk,
   input  logic [W-1:0] din,
   output logic [W-1:0] dout
);
   always_ff @(posedge clk) dout <= din;
endmodule

module wavevlogport7;
   logic clk = 0;
   wavevlogport7_s_t s;
   wavevlogport7_u_t u;
   logic [7:0] q_all;
   logic [3:0] q_part, q_sub, q_ub;
   logic [1:0] q_nest;
   logic [0:0] q_bit, q_en;

   always #5 clk = ~clk;

   wavevlogport7_sub #(8) u_all  (.clk(clk), .din(s.f),          .dout(q_all));
   wavevlogport7_sub #(4) u_part (.clk(clk), .din(s.f[7:4]),     .dout(q_part));
   wavevlogport7_sub #(1) u_bit  (.clk(clk), .din(s.f[2]),       .dout(q_bit));
   wavevlogport7_sub #(4) u_sub  (.clk(clk), .din(s.sub.hi),     .dout(q_sub));
   wavevlogport7_sub #(2) u_nest (.clk(clk), .din(s.sub.lo),     .dout(q_nest));
   wavevlogport7_sub #(1) u_en   (.clk(clk), .din(s.en),         .dout(q_en));
   wavevlogport7_sub #(4) u_ub   (.clk(clk), .din(u.parts.b),    .dout(q_ub));

   initial begin
      s = '0;
      u = '0;
      repeat (4) begin
         @(posedge clk);
         s.f      <= s.f + 8'h15;
         s.sub.hi <= s.sub.hi + 4'h3;
         s.sub.lo <= s.sub.lo + 2'h1;
         s.en     <= ~s.en;
         u.raw    <= u.raw + 8'h23;
      end
      @(posedge clk);
      #1 $display("s=%h u=%h q=%h", s, u, q_all);
      $finish;
   end
endmodule

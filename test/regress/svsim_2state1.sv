// --2state with --sv-engine=fast (svsim_2state1.sh): every net svsim runs
// is 2-state, as in the RTL islands with the same option

module s2t_core (input logic clk, input logic rst_n,
                 input logic [7:0] din, input logic sel,
                 output logic [7:0] q, output logic [69:0] acc,
                 output logic [15:0] rd);
   logic [7:0]  x8;
   logic [7:0]  r;
   logic [3:0]  cnt;
   logic [15:0] mem [0:7];
   logic [69:0] w;
   logic        never;          // No driver: x in 4-state, 0 in 2-state

   assign x8 = sel ? din : 8'bx1z0_10x1;
   assign w = {din, 62'h2aaa_5555_aaaa_5555} ^ acc;

   always_comb begin
      q = x8 + r;
      if (never)
         q = ~q;
   end

   always_ff @(posedge clk or negedge rst_n) begin
      if (!rst_n) begin
         r <= 8'h00;
         cnt <= 4'd0;
         acc <= '0;
      end
      else begin
         r <= r + din;
         cnt <= cnt + 4'd1;
         acc <= w + {62'b0, x8};
         mem[cnt[2:0]] <= {x8, r};
      end
   end

   assign rd = mem[din[2:0]];
endmodule

module svsim_2state1;
   logic       clk = 0;
   logic       rst_n = 0;
   logic [7:0] din;              // x until the first assignment
   logic       sel = 0;
   logic [7:0] q;
   logic [69:0] acc;
   logic [15:0] rd;

   s2t_core u (.*);

   always #5 clk = ~clk;

   initial begin
      #1 $display("%0t: q=%b acc=%h rd=%b", $time, q, acc, rd);
      #11 rst_n = 1;
      din = 8'h13;
      repeat (6) begin
         @(negedge clk);
         din = din * 3 + 1;
         sel = ~sel;
         $display("%0t: q=%h acc=%h rd=%h", $time, q, acc, rd);
      end
      force u.r = 8'hx5;
      #1 $display("%0t: forced q=%h r=%b", $time, q, u.r);
      @(negedge clk);
      release u.r;
      #1 $display("%0t: released q=%h r=%h", $time, q, u.r);
      @(negedge clk);
      $display("%0t: q=%h acc=%h rd=%h", $time, q, acc, rd);
      $finish;
   end
endmodule

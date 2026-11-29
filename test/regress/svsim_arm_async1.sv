// Armed flip-flop skipping: asynchronous set and reset levels, memories
// whose index or contents change, derived clocks
module arm_async_dut(input logic clk, input logic rst_n, input logic set,
                     input logic [2:0] wa, input logic [2:0] ra,
                     input logic we, input logic [7:0] d,
                     output logic [7:0] q, output logic [7:0] p,
                     output logic [7:0] rd, output logic [7:0] dq);
  logic [7:0] mem [0:7];
  logic div;
  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) q <= 8'h00; else q <= d;
  always_ff @(posedge clk or posedge set)
    if (set) p <= 8'hff; else p <= d;
  always_ff @(posedge clk) if (we) mem[wa] <= d;
  always_ff @(posedge clk) rd <= mem[ra];
  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) div <= 1'b0; else div <= ~div;
  always_ff @(posedge div) dq <= rd;
endmodule

module svsim_arm_async1;
  logic clk = 0, rst_n = 0, set = 0, we = 0;
  logic [2:0] wa = 0, ra = 0;
  logic [7:0] d = 8'h11;
  wire [7:0] q, p, rd, dq;
  arm_async_dut u(.*);
  always #5 clk = ~clk;
  always @(negedge clk)
    $display("%0t q=%h p=%h rd=%h dq=%h", $time, q, p, rd, dq);
  initial begin
    #22 rst_n = 1;          // reset released while d holds: q follows d
    #20 set = 1;
    #20 set = 0;            // set level released: p follows d again
    #10 we = 1; wa = 3;
    #10 d = 8'h22;
    #10 we = 0;
    #10 ra = 3;             // index change only
    #20 wa = 3; we = 1; d = 8'h44;   // contents change at the read index
    #10 we = 0;
    #20 rst_n = 0;
    #3  rst_n = 1;          // pulse between edges
    #30 ra = 1'bx;          // unknown index
    #20 ra = 3;
    #30 $finish;
  end
endmodule

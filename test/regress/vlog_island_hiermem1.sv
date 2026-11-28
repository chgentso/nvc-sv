// A hierarchical read of a memory owned by an RTL island, from a process the
// island does not fuse, must see the current value: the kernel copy of the
// memory is only kept current once something outside the island reads it.

module vlog_island_hiermem1_leaf (input logic clk, input logic [3:0] d);
  logic [3:0] mem [0:3];
  logic [7:0] wide [0:1];
  always_ff @(posedge clk) begin
    mem[d[1:0]] <= d;
    wide[d[0]] <= {d, ~d};
  end
endmodule

module vlog_island_hiermem1;
  logic clk = 0;
  logic [3:0] d = 4'd1;
  vlog_island_hiermem1_leaf u (.clk(clk), .d(d));
  always #5 clk = ~clk;
  initial begin
    #12 d = 4'd2;
    #10 d = 4'd7;
    #10;
    if (u.mem[1] !== 4'd1 || u.mem[2] !== 4'd2 || u.mem[3] !== 4'd7)
      $display("FAILED: mem %h %h %h", u.mem[1], u.mem[2], u.mem[3]);
    else if (u.wide[1] !== 8'h78 || u.wide[0] !== 8'h2d)
      $display("FAILED: wide %h %h", u.wide[0], u.wide[1]);
    else
      $display("PASSED");
    $finish;
  end
endmodule

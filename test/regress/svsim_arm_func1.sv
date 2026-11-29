// Armed flip-flop skipping: functions that read module variables and
// static variables, X on enables
module arm_func_dut(input logic clk, input logic en, input logic [7:0] d,
                    input logic [7:0] k, output logic [7:0] q1,
                    output logic [7:0] q2, output logic [7:0] q3,
                    output logic [7:0] q4);
  logic [7:0] g;   // module variable read only inside a function
  logic [7:0] cnt;
  always_ff @(posedge clk) g <= k;
  function automatic logic [7:0] addg(logic [7:0] x);
    return x + g;
  endfunction
  function logic [7:0] bump(logic [7:0] x);   // static function
    logic [7:0] t;
    t = x + 8'd2;
    return t;
  endfunction
  always_ff @(posedge clk) q1 <= addg(d);
  always_ff @(posedge clk) q2 <= bump(d);
  always_ff @(posedge clk) if (en) q3 <= d;   // en goes to x and back
  always_ff @(posedge clk) begin : blk
    logic [7:0] tmp;                          // blocking temporary
    tmp = d;
    tmp = tmp + q4;
    q4 <= tmp;
  end
endmodule

module svsim_arm_func1;
  logic clk = 0, en = 0;
  logic [7:0] d = 8'h01, k = 8'h10;
  wire [7:0] q1, q2, q3, q4;
  arm_func_dut u(.*);
  always #5 clk = ~clk;
  always @(negedge clk)
    $display("%0t q1=%h q2=%h q3=%h q4=%h", $time, q1, q2, q3, q4);
  initial begin
    #32 k = 8'h20;
    #20 en = 1'bx;
    #20 d = 8'h05;
    #20 en = 1;
    #20 en = 1'bz;
    #20 d = 8'h07;
    #20 en = 0;
    #20 d = 8'h00;
    #20 $finish;
  end
endmodule

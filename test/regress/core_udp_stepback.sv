// Regression test: self-reading sequential UDP state updates with backward
// edges across >64 scheduled steps (step-mask word boundary) must restart
// eval_region_steps_ex() immediately from word 0 so consumers do not evaluate
// with mixed old/new state.

primitive udp_dff_r_sb (q, r, en, d, c);
  output q;
  reg q;
  input r, en, d, c;
  table
    // r en d c : q : q_next
       1 ?  ? ? : ? : 0;
       0 1  0 r : ? : 0;
       0 1  1 r : ? : 1;
       0 0  ? p : ? : -;
       0 1  0 (0x) : 0 : 0;
       0 1  1 (0x) : 1 : 1;
       0 1  0 (1x) : 0 : 0;
       0 1  1 (1x) : 1 : 1;
       0 ?  ? n : ? : -;
       0 ?  * ? : b : -;
       0 *  ? ? : b : -;
       (?0) ? ? ? : ? : -;
  endtable
endprimitive

module sb_dut (output wire [199:0] q, output wire q_dut,
               input wire clk, input wire ce_d, input wire d_d, input wire r_d,
               input wire [199:0] r, input wire [199:0] ce, input wire [199:0] d);
  genvar i;
  generate
    for (i = 0; i < 200; i = i + 1) begin : g
      udp_dff_r_sb u (q[i], r[i], ce[i], d[i], clk);
    end
  endgenerate
  udp_dff_r_sb u_dut (q_dut, r_d, ce_d, d_d, clk);
endmodule

module core_udp_stepback;
  reg clk = 0, ce_d = 0, d_d = 0, r_d = 0;
  reg [199:0] r = 200'b0, ce = 200'b0, d = 200'b0;
  wire [199:0] q;
  wire q_dut;

  sb_dut dut (.q(q), .q_dut(q_dut), .clk(clk),
              .ce_d(ce_d), .d_d(d_d), .r_d(r_d), .r(r), .ce(ce), .d(d));

  always #5 clk = ~clk;

  initial begin
    #1 r = 200'b0; ce = {200{1'b1}}; d = {5{40'h123456789a}};
       r_d = 0; ce_d = 1; d_d = 1;
    #2 r_d = 1; r = {200{1'b1}};
    #2 $display("T=%0t q_dut=%b q=%h", $time, q_dut, q);
    #2 r_d = 0; r = 200'b0; d_d = 1; d = {5{40'ha5a5a5a5a5}};
    #10 $display("T=%0t q_dut=%b q=%h", $time, q_dut, q);
    #10 d_d = 0; d = ~d;
    #10 $display("T=%0t q_dut=%b q=%h", $time, q_dut, q);
    #10 ce_d = 0; ce = 200'b0; d_d = 1;
    #10 $display("T=%0t q_dut=%b q=%h", $time, q_dut, q);
    #10 ce_d = 1; ce = {200{1'b1}}; r_d = 1; r = {200{1'b1}};
    #10 $display("T=%0t q_dut=%b q=%h", $time, q_dut, q);
    $display("DONE");
    $finish;
  end
endmodule

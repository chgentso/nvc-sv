module lut_cell(input logic a, input logic b, input logic c, output logic y);
  assign y = (a & b) ^ (~b & c) ^ (a & ~c);
endmodule

module lut_chain(
  input  logic       clk,
  input  logic       rst,
  output logic [3:0] y
);
  logic [3:0] cnt;
  always_ff @(posedge clk) begin
    if (rst)
      cnt <= 4'd0;
    else
      cnt <= cnt + 4'd1;
  end

  wire [15:0] n;
  lut_cell u0  (cnt[0], cnt[1], cnt[2], n[0]);
  lut_cell u1  (cnt[1], cnt[2], cnt[3], n[1]);
  lut_cell u2  (cnt[2], cnt[3], cnt[0], n[2]);
  lut_cell u3  (cnt[3], cnt[0], cnt[1], n[3]);
  lut_cell u4  (n[0],   n[1],   cnt[0], n[4]);
  lut_cell u5  (n[1],   n[2],   cnt[1], n[5]);
  lut_cell u6  (n[2],   n[3],   cnt[2], n[6]);
  lut_cell u7  (n[3],   n[0],   cnt[3], n[7]);
  lut_cell u8  (n[4],   n[5],   n[6],   n[8]);
  lut_cell u9  (n[5],   n[6],   n[7],   n[9]);
  lut_cell u10 (n[6],   n[7],   n[4],   n[10]);
  lut_cell u11 (n[7],   n[4],   n[5],   n[11]);
  lut_cell u12 (n[8],   n[9],   n[10],  n[12]);
  lut_cell u13 (n[9],   n[10],  n[11],  n[13]);
  lut_cell u14 (n[10],  n[11],  n[8],   n[14]);
  lut_cell u15 (n[11],  n[8],   n[9],   n[15]);

  assign y = n[15:12];
endmodule

module svsim_lut_obs1;
  logic clk = 0;
  logic rst = 1;
  logic [3:0] y;

  lut_chain dut(.clk(clk), .rst(rst), .y(y));

  always #5 clk = ~clk;

  initial begin
    #12 rst = 0;
    repeat (20) @(negedge clk)
      $display("t=%0t y=%b", $time, y);
    $finish;
  end

  // Attach a kernel observer to an internal LUT output mid-run, after
  // native LUTs have been probed and run on the fast path.
  initial begin
    #80;
    forever @(dut.n[7])
      $display("t=%0t obs n7=%b y=%b", $time, dut.n[7], y);
  end
endmodule

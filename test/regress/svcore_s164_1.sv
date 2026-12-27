module svcore_s164_1_dut(
  input  logic        clk,
  input  bit   [19:0] i0,
  output logic [6:0]  o0
);
  bit   [4:0]  r1;
  bit signed [31:0] s3;
  logic [5:0]  s7;
  logic [5:0]  s8;
  logic [7:0]  s11;
  logic [7:0]  s12;
  logic [7:0]  s13;
  assign s3 = 32'h00000218;
  assign s7 = ((i0[0] == s3) / r1[0 +: 4]);
  assign s8 = ((i0[0] == s3) % r1[0 +: 4]);
  always_comb begin
    s11 = 8'h00;
    if (i0[0])
      s11 = ({s3[16 +: 5], s7[0:0]} - (s3[15] + s3[18:4]));
  end
  always_comb begin
    s12 = 8'h00;
    if (i0[0])
      s12 = ({s3[16 +: 5], s8[0:0]} - (s3[15] + s3[18:4]));
  end
  always_comb begin
    s13 = 8'h00;
    if (i0[0])
      s13 = {4'b0000, i0[23:20]};
  end
  always_ff @(negedge clk) begin
    r1 <= s3 / s11;
  end
  assign o0 = r1 ^ s12[6:0] ^ s13[6:0];
endmodule

module svcore_s164_1;
  logic        clk = 0;
  bit   [19:0] i0 = 20'hfffff;
  logic [6:0]  o0;
  svcore_s164_1_dut dut(clk, i0, o0);

  initial begin
    #1;
    $display("s7=%b s8=%b s11=%b s12=%b s13=%b",
             dut.s7, dut.s8, dut.s11, dut.s12, dut.s13);
    if (dut.s7 !== 6'bxxxxxx || dut.s8 !== 6'bxxxxxx
        || dut.s11 !== 8'bxxxxxxxx || dut.s12 !== 8'bxxxxxxxx
        || dut.s13 !== 8'b00000000) begin
      $display("FAIL");
      $finish;
    end
    $display("OK");
    $finish;
  end
endmodule

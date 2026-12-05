// Native 1-bit table/LUT evaluation in svsim:
// - 4-input and 6-input table cells with reg o_r + assign O = o_r (fused copy)
// - X/Z input fallback to exact 4-state semantics
// - force/release on an internal output falls back cleanly
// - double-write zero-width pulse on a clock net is rejected from LUT caching

module svsim_lut1_cell6 #(parameter [63:0] INIT = 64'h0)
  (output O, input I0, I1, I2, I3, I4, I5);
  reg [63:0] init_r = INIT;
  reg o_r;
  assign O = o_r;

  always @(I0 or I1 or I2 or I3 or I4 or I5)
    if ((I0 ^ I1 ^ I2 ^ I3 ^ I4 ^ I5) === 1'b0
        || (I0 ^ I1 ^ I2 ^ I3 ^ I4 ^ I5) === 1'b1)
      o_r = init_r[{I5, I4, I3, I2, I1, I0}];
    else if (~|init_r || &init_r)
      o_r = init_r[0];
    else
      o_r = 1'bx;
endmodule

module svsim_lut1_pulse (output reg [3:0] cnt, input go);
  reg p = 1'b0;
  initial cnt = 4'd0;
  always @(go) begin
    p = 1'b1;
    p = 1'b0;
  end
  always @(posedge p)
    cnt <= cnt + 4'd1;
endmodule

module svsim_lut1;
  reg [5:0] x = 6'd0;
  reg go = 1'b0;
  wire o_par, o_maj, o_one;
  wire [3:0] pcnt;
  integer i;

  // 6-input parity
  svsim_lut1_cell6 #(64'h6996966996696996) u_par
    (o_par, x[0], x[1], x[2], x[3], x[4], x[5]);
  // 6-input custom table
  svsim_lut1_cell6 #(64'hfedcba9876543210) u_maj
    (o_maj, x[0], x[1], x[2], x[3], x[4], x[5]);
  // Constant-1 table (must output 1 even on X inputs)
  svsim_lut1_cell6 #(64'hffffffffffffffff) u_one
    (o_one, x[0], x[1], x[2], x[3], x[4], x[5]);
  // Zero-width pulse generator (must NOT collapse to constant 0)
  svsim_lut1_pulse u_pulse (pcnt, go);

  initial begin
    for (i = 0; i < 64; i = i + 1) begin
      x = i[5:0];
      if (i % 16 == 0)
        go = ~go;
      #5;
      if (i < 8 || i >= 60 || i == 23 || i == 42)
        $display("%0t x=%02h o=%b%b%b pcnt=%0d", $time, x, o_par, o_maj, o_one, pcnt);
    end
    // X input fallback
    x = 6'b10x101;
    #5;
    $display("%0t x=%b o=%b%b%b pcnt=%0d", $time, x, o_par, o_maj, o_one, pcnt);
    // Force and release while LUTs are active
    x = 6'h05;
    #5;
    force u_maj.o_r = 1'b1;
    #5;
    $display("%0t forced o=%b%b%b", $time, o_par, o_maj, o_one);
    release u_maj.o_r;
    x = 6'h06;
    #5;
    $display("%0t released o=%b%b%b", $time, o_par, o_maj, o_one);
    $finish;
  end
endmodule

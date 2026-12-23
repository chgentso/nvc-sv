`timescale 1ns/1ns

module real_buf (
  input  wire real a,
  output wire real y
);
  assign y = a * 2.0;
endmodule

module vlog_wire_real1;
  // Init propagation
  wire real init_zero = 0.0;
  wire [63:0] init_bits = $realtobits(init_zero);

  // Continuous assign, negation, and delay
  real src;
  wire real neg_w;
  wire real dly_w;
  assign neg_w = -src;
  assign #2 dly_w = src + 1.0;

  // Force / release on wire real
  real fsrc;
  wire real fnet = fsrc;
  wire real fobs = fnet + 1.0;

  // Signed zero propagation
  real zsrc;
  wire real znet = zsrc / 1.0;
  wire [63:0] zbits = $realtobits(znet);

  // Port connection with wire real
  wire real doubled;
  real_buf u_buf (.a(fnet), .y(doubled));

  // Static function return variable driving wire real
  function real acc(input real x);
    acc = acc + x;
  endfunction
  wire real acc_w = acc.acc;

  initial begin
    #1;
    if (init_bits !== 64'h0)
      $fatal(1, "init_bits=%h", init_bits);

    src = 3.5;
    #1;
    if (neg_w != -3.5)
      $fatal(1, "neg_w=%f", neg_w);
    #2;
    if (dly_w != 4.5)
      $fatal(1, "dly_w=%f", dly_w);

    // Force / release
    fsrc = 2.0;
    #1;
    if (fobs != 3.0 || doubled != 4.0)
      $fatal(1, "before force: fobs=%f doubled=%f", fobs, doubled);
    force fnet = 10.0;
    #1;
    if (fobs != 11.0 || doubled != 20.0)
      $fatal(1, "during force: fobs=%f doubled=%f", fobs, doubled);
    fsrc = 5.0;
    #1;
    if (fobs != 11.0)
      $fatal(1, "still forced: fobs=%f", fobs);
    release fnet;
    #1;
    if (fobs != 6.0 || doubled != 10.0)
      $fatal(1, "after release: fobs=%f doubled=%f", fobs, doubled);

    // Signed zero
    zsrc = 0.0;
    #1;
    if (zbits !== 64'h0000_0000_0000_0000)
      $fatal(1, "pos zero zbits=%h", zbits);
    zsrc = $bitstoreal(64'h8000_0000_0000_0000);
    #1;
    if (zbits !== 64'h8000_0000_0000_0000)
      $fatal(1, "neg zero zbits=%h", zbits);

    // Static function return variable
    if (acc(4.0) != 4.0 || acc(2.5) != 6.5)
      $fatal(1, "acc return mismatch");
    #1;
    if (acc_w != 6.5)
      $fatal(1, "acc_w=%f", acc_w);

    $display("PASSED");
  end
endmodule

// Regression test for R33-3: $bits on typedef/localparam type aliases
// to real/shortreal/realtime and packed composite types.
module r30320_sv_bits;
  typedef real r_t;
  typedef r_t r2_t;
  typedef shortreal sr_t;
  typedef realtime rt_t;
  localparam type RT = real;
  localparam type SRT = shortreal;
  typedef logic [7:0] u8_t;
  typedef struct packed {
    logic [3:0] a;
    logic [4:0] b;
  } ps_t;
  typedef union packed {
    logic [7:0] a;
    logic [7:0] b;
  } pu_t;
  typedef enum logic [2:0] { E0, E1 } e_t;
  typedef struct {
    int a;
    shortint b;
  } us_t;

  real r;
  shortreal sr;
  int errs = 0;

  initial begin
    if ($bits(r_t) != 64) begin errs++; $error("r_t=%0d", $bits(r_t)); end
    if ($bits(r2_t) != 64) begin errs++; $error("r2_t=%0d", $bits(r2_t)); end
    if ($bits(rt_t) != 64) begin errs++; $error("rt_t=%0d", $bits(rt_t)); end
    if ($bits(sr_t) != 32) begin errs++; $error("sr_t=%0d", $bits(sr_t)); end
    if ($bits(RT) != 64) begin errs++; $error("RT=%0d", $bits(RT)); end
    if ($bits(SRT) != 32) begin errs++; $error("SRT=%0d", $bits(SRT)); end
    if ($bits(real) != 64) begin errs++; $error("real=%0d", $bits(real)); end
    if ($bits(shortreal) != 32) begin errs++; $error("shortreal=%0d", $bits(shortreal)); end
    if ($bits(type(r)) != 64) begin errs++; $error("type(r)=%0d", $bits(type(r))); end
    if ($bits(type(sr)) != 32) begin errs++; $error("type(sr)=%0d", $bits(type(sr))); end
    if ($bits(u8_t) != 8) begin errs++; $error("u8_t=%0d", $bits(u8_t)); end
    if ($bits(u8_t [3:0]) != 32) begin errs++; $error("u8_t[3:0]=%0d", $bits(u8_t [3:0])); end
    if ($bits(ps_t) != 9) begin errs++; $error("ps_t=%0d", $bits(ps_t)); end
    if ($bits(pu_t) != 8) begin errs++; $error("pu_t=%0d", $bits(pu_t)); end
    if ($bits(e_t) != 3) begin errs++; $error("e_t=%0d", $bits(e_t)); end
    if ($bits(us_t) != 48) begin errs++; $error("us_t=%0d", $bits(us_t)); end
    if (errs == 0) $display("PASSED");
  end
endmodule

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
  typedef struct packed {
    int a;
    shortint b;
  } ps_atom_t;
  typedef struct {
    int a;
    shortint b;
  } us_t;
  typedef union tagged packed {
    logic [2:0] a;
    bit [5:0] b;
    bit [1:0] c;
  } tp_t;
  typedef union tagged packed {
    void v;
    bit [5:0] b;
  } tp_void_t;
  typedef union tagged packed {
    void a;
    void b;
  } tp_allvoid_t;
  typedef enum logic [3:0] { E_B = $bits(byte) } eb_t;

  real r;
  shortreal sr;
  tp_void_t tv;
  tp_allvoid_t tav;
  int errs = 0;
  int p_def_w, p_ovr_w;
  logic [31:0] cat_bits;

  r30320_param_bits u_def(.w(p_def_w));
  r30320_param_bits #(.HI(15)) u_ovr(.w(p_ovr_w));

  initial begin
    #1;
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
    if ($bits(ps_atom_t) != 48) begin errs++; $error("ps_atom_t=%0d", $bits(ps_atom_t)); end
    if ($bits(byte) != 8) begin errs++; $error("byte=%0d", $bits(byte)); end
    if ($bits(shortint) != 16) begin errs++; $error("shortint=%0d", $bits(shortint)); end
    if ($bits(int) != 32) begin errs++; $error("int=%0d", $bits(int)); end
    if ($bits(integer) != 32) begin errs++; $error("integer=%0d", $bits(integer)); end
    if ($bits(longint) != 64) begin errs++; $error("longint=%0d", $bits(longint)); end
    if ($bits(time) != 64) begin errs++; $error("time=%0d", $bits(time)); end
    if ($bits(tp_t) != 8) begin errs++; $error("tp_t=%0d", $bits(tp_t)); end
    if ($bits(tp_void_t) != 7) begin errs++; $error("tp_void_t=%0d", $bits(tp_void_t)); end
    if ($bits(tp_allvoid_t) != 1) begin errs++; $error("tp_allvoid_t=%0d", $bits(tp_allvoid_t)); end
    tv = tagged v;
    tav = tagged b;
    if ($bits(tv) != 7) begin errs++; $error("tv=%0d", $bits(tv)); end
    if ($bits(tav) != 1) begin errs++; $error("tav=%0d", $bits(tav)); end
    if (tv[6] !== 1'b0) begin errs++; $error("tv tag=%b", tv[6]); end
    if (tav !== 1'b1) begin errs++; $error("tav val=%b", tav); end
    if (p_def_w != 8) begin errs++; $error("p_def_w=%0d", p_def_w); end
    if (p_ovr_w != 16) begin errs++; $error("p_ovr_w=%0d", p_ovr_w); end
    if (E_B !== 4'd8) begin errs++; $error("E_B=%0d", E_B); end
    cat_bits = {$bits(byte)};
    if (cat_bits !== 32'd8) begin errs++; $error("cat_bits=%0d", cat_bits); end
    if (errs == 0) $display("PASSED");
  end
endmodule

module r30320_param_bits #(parameter int HI = 7) (output int w);
  typedef logic [HI:0] vec_t;
  assign w = $bits(vec_t);
endmodule

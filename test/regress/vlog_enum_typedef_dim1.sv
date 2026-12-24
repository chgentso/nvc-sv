// Verify enum base type with a typedef identifier followed by a packed
// dimension (IEEE 1800-2017 A.2.2.1: type_identifier [ packed_dimension ]).

module vlog_enum_typedef_dim1;
  typedef logic bit1_t;

  typedef enum bit1_t [3:0] {
    ST_IDLE = 4'h0,
    ST_RUN  = 4'h1,
    ST_DONE = 4'h2
  } state_t;

  typedef enum bit1_t [7:0] {
    MASK_IDLE = 8'(1 << ST_IDLE),
    MASK_RUN  = 8'(1 << ST_RUN)
  } mask_t;

  state_t s;
  mask_t  m;

  initial begin
    s = ST_RUN;
    m = MASK_RUN;
    if ($bits(s) !== 4 || $bits(m) !== 8)
      $fatal(1, "width mismatch: %0d %0d", $bits(s), $bits(m));
    if (s !== 4'h1 || m !== 8'h02)
      $fatal(1, "value mismatch: %h %h", s, m);
    $display("PASSED");
  end
endmodule

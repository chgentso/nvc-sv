package p;
  typedef logic [7:0] byte_t;
endpackage

typedef logic [3:0] byte_t;

module vlog_bits_pkg_dims;
  import p::*;
  initial begin
    if ($bits(byte_t [0:1]) !== 16) $fatal(1, "1: %0d", $bits(byte_t [0:1]));
    if ($bits(p::byte_t [3:0]) !== 32) $fatal(1, "2: %0d", $bits(p::byte_t [3:0]));
    if ($bits(p::byte_t [1:0][2:0]) !== 48) $fatal(1, "3");
    if ($bits(p::byte_t) !== 8) $fatal(1, "4");
    $display("PASSED");
  end
endmodule

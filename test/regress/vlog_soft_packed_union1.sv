// Test IEEE 1800-2023 7.3.1 soft packed unions (explicit and implicit packed,
// nested soft unions, LSB-aligned member access, and $bits).
module vlog_soft_packed_union1;
  typedef union soft packed {
    logic [31:0] word;
    logic [15:0] half;
    logic [7:0]  byte0;
  } u_soft_t;

  typedef union soft {
    bit [23:0] wide;
    bit [7:0]  low;
  } u_impl_t;

  typedef union soft packed {
    logic [15:0] all;
    union soft {
      logic [7:0] lo;
      logic [3:0] nib;
    } sub;
  } u_nest_t;

  u_soft_t a;
  u_impl_t b;
  u_nest_t c;

  initial begin
    if ($bits(u_soft_t) != 32 || $bits(a) != 32) $fatal(1, "u_soft_t bits");
    if ($bits(u_impl_t) != 24 || $bits(b) != 24) $fatal(1, "u_impl_t bits");
    if ($bits(u_nest_t) != 16 || $bits(c.sub) != 8) $fatal(1, "u_nest_t bits");

    a.word = 32'haabbccdd;
    if (a.half !== 16'hccdd || a.byte0 !== 8'hdd) $fatal(1, "a read");
    a.half = 16'h1234;
    if (a.word !== 32'haabb1234 || a.byte0 !== 8'h34) $fatal(1, "a half write");
    a.byte0 = 8'h56;
    if (a.word !== 32'haabb1256 || a.half !== 16'h1256) $fatal(1, "a byte write");

    b.wide = 24'h112233;
    if (b.low !== 8'h33) $fatal(1, "b read");
    b.low = 8'h99;
    if (b.wide !== 24'h112299) $fatal(1, "b write");

    c.all = 16'h5a3c;
    if (c.sub.lo !== 8'h3c || c.sub.nib !== 4'hc) $fatal(1, "c read");
    c.sub.nib = 4'h7;
    if (c.all !== 16'h5a37 || c.sub.lo !== 8'h37) $fatal(1, "c nib write");

    $display("PASSED");
  end
endmodule

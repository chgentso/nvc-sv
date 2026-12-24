// Verify instance-array bit slicing of packed struct, packed union, and enum
// port connections (IEEE 1800-2017 23.3.3.5).

module inv1 (
  input  wire a,
  output wire y
);
  assign y = ~a;
endmodule

module vlog_inst_array_packed1;
  typedef struct packed {
    logic hi;
    logic lo;
  } pair_t;

  typedef enum logic [1:0] { E0 = 2'b00, E1 = 2'b01, E2 = 2'b10, E3 = 2'b11 } en_t;

  typedef union packed {
    logic [1:0] raw;
    pair_t      p;
  } un_t;

  pair_t s_in, s_out;
  un_t   u_in, u_out;
  en_t   e_in;
  logic [1:0] e_out;

  inv1 u_s [1:0] (.a(s_in), .y(s_out));
  inv1 u_u [1:0] (.a(u_in), .y(u_out));
  inv1 u_e [1:0] (.a(e_in), .y(e_out));

  initial begin
    s_in = '{hi: 1'b1, lo: 1'b0};
    u_in.raw = 2'b01;
    e_in = E2;
    #1;
    if (s_out.hi !== 1'b0 || s_out.lo !== 1'b1)
      $fatal(1, "packed struct mismatch: %b", s_out);
    if (u_out.raw !== 2'b10)
      $fatal(1, "packed union mismatch: %b", u_out.raw);
    if (e_out !== 2'b01)
      $fatal(1, "enum mismatch: %b", e_out);
    $display("PASSED");
  end
endmodule

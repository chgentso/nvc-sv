package ss_pkg;
  typedef struct packed {
    logic [7:0] addr;
    logic       valid;
  } inner_t;

  typedef struct packed {
    inner_t     hdr;
    logic [3:0] tag;
  } outer_t;
endpackage

module ss_top (
  input  ss_pkg::outer_t in_p,
  output logic           ok_o
);
  ss_pkg::outer_t pkt;
  wire ss_pkg::inner_t w_hdr;
  struct packed {
    logic [1:0] mode;
    struct packed {
      logic bit0;
    } sub;
  } anon_s;

  function automatic logic check(input ss_pkg::inner_t arg);
    return arg.valid;
  endfunction

  assign ok_o = check(in_p.hdr) & pkt.hdr.valid & w_hdr.valid & anon_s.sub.bit0;
endmodule

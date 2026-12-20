module vlog_spb_prod #(parameter int W = 8) (
  input  logic [W-1:0] din,
  output logic [W-1:0] dout
);
  assign dout = din;
endmodule

module vlog_stream_port_bits1;
  typedef struct packed {
    logic [7:0] a;
    logic [7:0] b;
  } p_inner_t;

  typedef struct {
    p_inner_t x;
    logic [15:0] c;
    logic [7:0] d;
  } u_outer_t;

  typedef byte b5_t[5];

  localparam int OW = $bits(u_outer_t);
  logic [OW-1:0] src = 40'h123456789a;
  u_outer_t sr, sl;
  b5_t ar;

  vlog_spb_prod #(.W(OW)) u_sr (.din(src), .dout({>>{sr}}));
  vlog_spb_prod #(.W(OW)) u_sl (.din(src), .dout({<<8{sl}}));
  vlog_spb_prod #(.W(OW)) u_ar (.din(src), .dout({>>{ar}}));

  initial begin
    if (OW !== 40) $fatal(1, "FAIL OW=%0d", OW);
    #1;
    if ({sr.x.a, sr.x.b, sr.c, sr.d} !== 40'h123456789a)
      $fatal(1, "FAIL sr=%h%h%h%h", sr.x.a, sr.x.b, sr.c, sr.d);
    if ({sl.x.a, sl.x.b, sl.c, sl.d} !== 40'h9a78563412)
      $fatal(1, "FAIL sl=%h%h%h%h", sl.x.a, sl.x.b, sl.c, sl.d);
    if ({ar[0], ar[1], ar[2], ar[3], ar[4]} !== 40'h123456789a)
      $fatal(1, "FAIL ar");
    $display("PASSED");
    $finish;
  end
endmodule

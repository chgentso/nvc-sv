// Test non-ANSI module ports whose data type is declared later as a typedef struct.
typedef struct packed {
  logic       en;
  logic [3:0] mask;
  logic [1:0] idx;
} pkt_t;

module worker (out_pkt, in_pkt);
  input  in_pkt;
  output out_pkt;
  pkt_t  in_pkt;
  pkt_t  out_pkt;

  always @(*) begin
    out_pkt = in_pkt;
    if (in_pkt.en == 1'b1)
      out_pkt.mask[out_pkt.idx] = 1'b0;
  end
endmodule

module vlog_nonansi_struct_port1;
  pkt_t a, b;
  worker dut (.out_pkt(b), .in_pkt(a));

  initial begin
    a = '{ en: 1'b1, mask: 4'b1111, idx: 2'd2 };
    #1;
    if (b.mask !== 4'b1011 || b.en !== 1'b1 || b.idx !== 2'd2) begin
      $display("FAILED: got %b", b);
      $stop;
    end
    a = '{ en: 1'b0, mask: 4'b1010, idx: 2'd1 };
    #1;
    if (b.mask !== 4'b1010) begin
      $display("FAILED: disabled got %b", b);
      $stop;
    end
    $display("PASSED");
  end
endmodule

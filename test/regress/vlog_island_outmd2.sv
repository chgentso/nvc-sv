// An output port of a module and an inout port of an interface that
// drives the same net (z when the interface is not the host) are both
// drivers of the net, resolved with each other

interface vlog_island_outmd2_bfm (inout wire [3:0] bus);
  logic host = 1;
  logic [3:0] val = 4'h0;
  assign bus = host ? val : 'z;
endinterface

module vlog_island_outmd2_dut (input logic [3:0] a, output logic [3:0] o);
  assign o = a + 1;
endmodule

module vlog_island_outmd2;
  logic [3:0] a = 0;
  wire [3:0] w;
  vlog_island_outmd2_bfm bfm (.bus(w));
  vlog_island_outmd2_dut dut (.a(a), .o(w));
  initial begin
    #1 $display("%0t w=%h", $time, w);
    bfm.host = 0;
    #1 $display("%0t w=%h", $time, w);
    a = 5;
    #1 $display("%0t w=%h", $time, w);
    $finish;
  end
endmodule

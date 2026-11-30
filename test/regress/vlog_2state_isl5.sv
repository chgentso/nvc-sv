// --2state=islands: a struct member that a process the RTL islands leave to
// the kernel reads is two-state like the one a cone of the SV engine reads
// (vlog_2state_isl5.sh): the unknown bits of the never written struct are 0

module v2m_dut (input logic [3:0] i0, output logic [7:0] q);
  typedef struct packed { logic [3:0] f0; logic [3:0] f1; } st_t;
  st_t s;
  assign q = s.f1 + i0;
  always @(q) $display("q=%b t=%0t", q, $time);
endmodule

module vlog_2state_isl5;
  logic [3:0] i0;
  wire [7:0] q;
  v2m_dut u(.i0(i0), .q(q));
  initial begin
    #2 i0 = 4'd3;
    #2 i0 = 4'bz1x1;
    #2 $finish;
  end
endmodule

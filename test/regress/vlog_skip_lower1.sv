// Eager elab_lower is skipped only for pure RTL leaf modules; modules with
// inout ports or generate blocks keep the full lowering path.
module vlog_skip_lower1_leaf(input logic a, input logic b, output logic y);
  always_comb y = a & ~b;
endmodule
module vlog_skip_lower1_io(inout wire p, input logic en, input logic d);
  assign p = en ? d : 1'bz;
endmodule
module vlog_skip_lower1_gen #(parameter N = 2)(
  input logic [N-1:0] a, output logic [N-1:0] y);
  genvar i;
  generate
    for (i = 0; i < N; i = i + 1) begin : g
      assign y[i] = ~a[i];
    end
  endgenerate
endmodule
module vlog_skip_lower1;
  logic a, b, en, d;
  wire p;
  logic y1;
  logic [1:0] y2;
  vlog_skip_lower1_leaf l(.a(a), .b(b), .y(y1));
  vlog_skip_lower1_io io(.p(p), .en(en), .d(d));
  vlog_skip_lower1_gen #(.N(2)) g(.a({a, b}), .y(y2));
  initial begin
    a = 0; b = 0; en = 1; d = 1; #1 $display("%b %b %b", y1, p, y2);
    a = 1; b = 1; en = 0; d = 0; #1 $display("%b %b %b", y1, p, y2);
    a = 1; b = 0; en = 1; d = 0; #1 $display("%b %b %b", y1, p, y2);
    $finish;
  end
endmodule

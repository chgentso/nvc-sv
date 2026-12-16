// A modport expression naming a member of a nested interface instance
interface inner_if;
  logic [7:0] val;
endinterface

interface outer_if;
  inner_if inner ();
  modport mp (output .w(inner.val), input .r(inner.val));
endinterface

module leaf (outer_if.mp port);
  assign port.w = 8'hBE;
  wire [7:0] seen = port.r;
  initial #1 $display("leaf %h", seen);
endmodule

module cmpb_modportnest1;
  outer_if o ();
  leaf u (.port(o.mp));
  initial #2 $display("top %h", o.inner.val);
endmodule

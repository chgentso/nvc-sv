// A sequential UDP without an initial statement starts at x.  A kernel
// process that reads the net it drives (the parent module has a cell with
// a module path, so it stays in the kernel) must see x, not the z of the
// port wire, whichever engine runs the UDP.
primitive udp_latch (q, en, d);
  output q; reg q; input en, d;
  table
    1 0 : ? : 0;
    1 1 : ? : 1;
    0 ? : ? : -;
  endtable
endprimitive

module lcell (output q, input en, d);
  udp_latch u0 (q, en, d);
endmodule

module pbuf (output o, input i);
  assign o = i;
  specify
    (i => o) = (0.1, 0.2);
  endspecify
endmodule

module m (output out, output ob, input en, d);
  wire l;
  lcell c0 (l, en, d);
  assign out = l;
  pbuf p0 (ob, d);
endmodule

module svsim_udp_xinit1;
  reg en, d;
  wire out, ob;
  m dut (out, ob, en, d);
  initial begin
    #1 en = 0; d = 0;
    #1 $display("out=%b l=%b ob=%b", out, dut.l, ob);
    en = 1;
    #1 $display("out=%b l=%b ob=%b", out, dut.l, ob);
    $finish;
  end
endmodule

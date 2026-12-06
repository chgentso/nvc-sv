// The initial statement of a sequential UDP is an assignment at time zero: it
// is an event for a process waiting on the output (IEEE 1800-2017 29.7), not a
// value the output starts with silently.
primitive udff (q, d, ck);
  output q; reg q; input d, ck;
  initial q = 1'b0;
  table
    0 (01) : ? : 0;
    1 (01) : ? : 1;
    ? (?0) : ? : -;
    * ? : ? : -;
  endtable
endprimitive

module vlog_udp_init_event1;
  reg d = 1, ck = 0, qr = 1'bx;
  wire q, qo;
  integer events = 0;
  udff u (q, d, ck);
  always @q begin qr <= q; events = events + 1; end
  buf (qo, qr);
  initial begin
    #1;
    if (qr !== 1'b0 || qo !== 1'b0 || events != 1)
      $display("FAILED: qr=%b qo=%b events=%0d", qr, qo, events);
    else begin
      ck = 1;
      #1;
      if (q !== 1'b1 || qr !== 1'b1 || events != 2)
        $display("FAILED: after clock q=%b qr=%b events=%0d", q, qr, events);
      else
        $display("PASSED");
    end
  end
endmodule

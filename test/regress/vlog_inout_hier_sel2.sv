interface vlog_inout_hier_sel2_if;
  wire [3:0] dios;
  assign dios[3] = 1'b0;
endinterface

module vlog_inout_hier_sel2_pad(inout wire o, inout wire i);
  assign o = 1'b1;
  function automatic logic get_in(); return i; endfunction
endmodule

module vlog_inout_hier_sel2;
  vlog_inout_hier_sel2_if bus();
  vlog_inout_hier_sel2_pad pad(.o(bus.dios[2]), .i(bus.dios[3]));
  initial begin
    #5;
    if (bus.dios === 4'b01zz && pad.get_in() === 1'b0)
      $display("PASSED");
    else
      $display("FAILED %b %b", bus.dios, pad.get_in());
    $finish;
  end
endmodule

interface my_ifc ();
  logic sig = 0;
  modport slave(input sig);
endinterface

module dut (
    my_ifc.slave sif[2],
    output logic [1:0] seen
);
  assign seen = {sif[1].sig, sif[0].sig};
endmodule

module vlog_iface_array_wild;
  logic [1:0] seen;
  my_ifc sif[2] ();

  dut DUT (.*);

  initial begin
    sif[1].sig = 1;
    #1;
    if (seen !== 2'b10) $fatal(1, "seen=%b", seen);
    sif[0].sig = 1;
    #1;
    if (seen !== 2'b11) $fatal(1, "seen=%b", seen);
    $display("PASSED");
  end
endmodule

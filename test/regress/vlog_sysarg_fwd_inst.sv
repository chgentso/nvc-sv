// A module instance declared after its use as the scope argument of a
// system task
module vlog_sysarg_fwd_inst;
  initial begin
    $printtimescale(inst);
    $display("PASSED");
  end

  sub inst ();
endmodule

module sub;
endmodule

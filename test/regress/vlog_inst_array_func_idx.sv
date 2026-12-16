interface foo_intf;
  bit a;
endinterface

function integer identity(input integer val);
  return val;
endfunction

module vlog_inst_array_func_idx;
  localparam N = 5;
  bit [N-1:0] a_in = 5'b10110;
  bit [N-1:0] a_out;

  foo_intf foos[N-1:0] ();

  assign foos[identity(N-1)].a = a_in[identity(N-1)];
  assign foos[identity(N-2) - 1].a = a_in[N-3];
  assign a_out[N-1] = foos[identity(N-1)].a;
  assign a_out[N-3] = foos[identity(N-2) - 1].a;

  initial begin
    #1;
    if (a_out[N-1] !== 1'b1) $fatal(1, "hi");
    if (a_out[N-3] !== 1'b1) $fatal(1, "mid");
    $display("PASSED");
  end
endmodule

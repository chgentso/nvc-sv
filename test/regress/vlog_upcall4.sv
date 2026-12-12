// Compilation-unit ($unit) subroutines declared or explicitly imported after
// a module take precedence over enclosing instance subroutines, while names
// absent from $unit still resolve upward (IEEE 1800-2017 23.8.1, 26.3)
package upcall4_pkg;
  function integer imported_fn();
    return 11;
  endfunction
endpackage

integer u_fstmt = 0;
integer u_task = 0;

module upcall4_child;
  initial begin
    #1;
    void_fn();
    set_task();
    $display("w=%0d v=%0h iw=%0d iv=%0h fs=%0d tk=%0d imp=%0d",
             $bits(val_fn()), val_fn(), $bits(parent_only()), parent_only(),
             u_fstmt, u_task, imported_fn());
    if ($bits(val_fn()) == 4 && val_fn() === 4'h5 &&
        $bits(parent_only()) == 3 && parent_only() === 3'h6 &&
        u_fstmt == 1 && u_task == 1 && imported_fn() == 11)
      $display("PASSED");
    else
      $display("FAILED");
  end
endmodule

function [3:0] val_fn();
  return 4'h5;
endfunction

function void void_fn();
  u_fstmt = 1;
endfunction

task set_task();
  u_task = 1;
endtask

import upcall4_pkg::imported_fn;

module vlog_upcall4;
  upcall4_child c();

  function [7:0] val_fn();
    return 8'ha5;
  endfunction

  function [2:0] parent_only();
    return 3'h6;
  endfunction

  function void void_fn();
    u_fstmt = 2;
  endfunction

  task set_task();
    u_task = 2;
  endtask

  function integer imported_fn();
    return 22;
  endfunction
endmodule

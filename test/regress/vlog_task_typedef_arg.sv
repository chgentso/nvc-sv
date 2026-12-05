// IEEE 1800-2017 13.5.1 and 7.6: an unpacked array is passed to an output
// or inout argument whose type is an unpacked array type of the same shape
// declared with a typedef; the value is copied in and out element by
// element.
module vlog_task_typedef_arg;
  typedef bit [6:0] mem_t[4:2];
  typedef logic [7:0] wide_t[0:3];

  bit [6:0] m[4:2];
  logic [7:0] w[0:3];
  int errors = 0;

  task automatic set(output mem_t y);
    y = '{5, 6, 7};
  endtask

  task automatic bump(inout mem_t y, inout wide_t z);
    y[3] = y[3] + 10;
    z[1] = z[1] + 8'h10;
  endtask

  task automatic copy(input mem_t x, output mem_t y);
    mem_t tmp;
    tmp = x;
    tmp[4] = 1;
    y = tmp;
  endtask

  initial begin
    set(m);
    if (m != '{5, 6, 7}) begin $display("set %p", m); errors++; end
    w = '{1, 2, 3, 4};
    bump(m, w);
    if (m != '{5, 16, 7}) begin $display("bump m %p", m); errors++; end
    if (w != '{1, 8'h12, 3, 4}) begin $display("bump w %p", w); errors++; end
    copy(m, m);
    if (m != '{1, 16, 7}) begin $display("copy %p", m); errors++; end
    if (errors == 0) $display("PASSED");
    else $display("FAILED");
  end
endmodule

// IEEE 1800-2017 7.4.2 and 6.18: a variable declared with an unpacked
// array type from a typedef is the same as one declared with the
// dimensions written after its name.  Its elements can be forced and
// released (10.6.2), compared as a whole (7.6) and waited on.
module vlog_typedef_array_var;
  typedef bit [6:0] row_t[3:1];
  typedef row_t matrix_t[-1:0];
  typedef logic [7:0] mem_t[4];

  matrix_t matrix;
  mem_t mem, copy;
  bit [6:0] direct[-1:0][3:1];
  int errors = 0, events = 0;

  always @(mem[2]) events++;

  task check(string what, bit ok);
    if (!ok) begin
      $display("%s: matrix=%p mem=%p", what, matrix, mem);
      errors++;
    end
  endtask

  initial begin
    matrix = '{'{1, 2, 3}, '{4, 5, 6}};
    direct = matrix;
    check("compare", matrix == direct && $bits(matrix) == 42);
    force matrix[-1][2] = 7'h65;
    matrix[-1][2] = 0;
    #1 check("force", matrix[-1] == '{1, 7'h65, 3});
    release matrix[-1][2];
    matrix[-1][2] = 9;
    #1 check("release", matrix[-1] == '{1, 9, 3});

    mem = '{8'h10, 8'h20, 8'h30, 8'h40};
    #1;
    force mem[2] = 8'hff;
    #1 copy = mem;
    check("copy", copy == '{8'h10, 8'h20, 8'hff, 8'h40});
    release mem[2];
    mem[2] = 8'h33;
    #1 check("events", events == 3);
    check("mem", mem[2] == 8'h33);

    if (errors == 0) $display("PASSED");
    else $display("FAILED");
  end
endmodule

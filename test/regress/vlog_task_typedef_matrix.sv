// IEEE 1800-2017 13.5.1 and 7.6: output and inout arguments declared with
// nested unpacked array typedefs are copied in and out element by element
// to arrays of several dimensions held as vectors, whatever their bounds.
module vlog_task_typedef_matrix;
  typedef logic [6:0] row_t[3:1];
  typedef row_t mpos_t[0:1];
  typedef row_t mneg_t[-1:0];
  typedef row_t mmix_t[1:-1];
  typedef row_t masc_t[2:3];
  typedef mneg_t cube_t[0:1];

  logic [6:0] p[0:1][3:1];
  logic [6:0] n[-1:0][3:1];
  logic [6:0] x[1:-1][3:1];
  logic [6:0] s[2:3][3:1];
  logic [6:0] c[0:1][-1:0][3:1];
  int errors = 0;

  task automatic opos(output mpos_t y); y = '{'{1, 2, 3}, '{4, 5, 6}}; endtask
  task automatic oneg(output mneg_t y); y = '{'{1, 2, 3}, '{4, 5, 6}}; endtask
  task automatic omix(output mmix_t y);
    y = '{'{1, 2, 3}, '{4, 5, 6}, '{7, 8, 9}};
  endtask
  task automatic oasc(output masc_t y); y = '{'{1, 2, 3}, '{4, 5, 6}}; endtask
  task automatic ocube(output cube_t y);
    y = '{'{'{1, 2, 3}, '{4, 5, 6}}, '{'{7, 8, 9}, '{10, 11, 12}}};
  endtask

  task automatic ineg(inout mneg_t y);
    y[-1][3] = y[-1][3] + 10;
    y[0][1] = 77;
  endtask
  task automatic imix(inout mmix_t y);
    y[-1][2] = y[1][2] + y[0][2];
  endtask
  task automatic iasc(inout masc_t y); y[3][1] = y[2][3]; endtask
  task automatic icube(inout cube_t y);
    y[1][-1][3] = y[0][0][1];
  endtask

  task check(string got, string exp);
    if (got != exp) begin
      $display("FAIL: got %s expected %s", got, exp);
      errors++;
    end
  endtask

  initial begin
    opos(p);
    check($sformatf("%p", p), "'{'{1, 2, 3}, '{4, 5, 6}}");
    oneg(n);
    check($sformatf("%p", n), "'{'{1, 2, 3}, '{4, 5, 6}}");
    omix(x);
    check($sformatf("%p", x), "'{'{1, 2, 3}, '{4, 5, 6}, '{7, 8, 9}}");
    oasc(s);
    check($sformatf("%p", s), "'{'{1, 2, 3}, '{4, 5, 6}}");
    ocube(c);
    check($sformatf("%p", c),
          "'{'{'{1, 2, 3}, '{4, 5, 6}}, '{'{7, 8, 9}, '{10, 11, 12}}}");

    ineg(n);
    check($sformatf("%p", n), "'{'{11, 2, 3}, '{4, 5, 77}}");
    imix(x);
    check($sformatf("%p", x), "'{'{1, 2, 3}, '{4, 5, 6}, '{7, 7, 9}}");
    iasc(s);
    check($sformatf("%p", s), "'{'{1, 2, 3}, '{4, 5, 1}}");
    icube(c);
    check($sformatf("%p", c),
          "'{'{'{1, 2, 3}, '{4, 5, 6}}, '{'{6, 8, 9}, '{10, 11, 12}}}");
    if (errors == 0) $display("PASSED");
    else $display("FAILED %0d", errors);
  end
endmodule

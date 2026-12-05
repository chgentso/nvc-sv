// IEEE 1800-2017 10.6.2: force and release of a slice or a whole unpacked
// array with an assignment pattern (10.9.1) as the right-hand side.
module vlog_force_slice2;
  int ua[4];
  int m[3][2];
  wire [7:0] w[4];
  int errors = 0;

  for (genvar i = 0; i < 4; i++) assign w[i] = 8'(i + 10);

  task check(string what, bit ok);
    if (!ok) begin
      $display("%s: ua=%p m=%p w=%p", what, ua, m, w);
      errors++;
    end
  endtask

  initial begin
    ua = '{1, 2, 3, 4};
    force ua[1:2] = '{5, 6};
    #1 check("slice", ua == '{1, 5, 6, 4});
    ua[1] = 7;
    ua[0] = 8;
    #1 check("assign forced", ua == '{8, 5, 6, 4});
    release ua[1:2];
    #1 check("release", ua == '{8, 5, 6, 4});
    ua[2] = 9;
    #1 check("assign released", ua == '{8, 5, 9, 4});

    force ua = '{default: 3};
    #1 check("whole", ua == '{3, 3, 3, 3});
    release ua;

    force m[1] = '{11, 12};
    #1 check("row", m == '{'{0, 0}, '{11, 12}, '{0, 0}});
    force m = '{'{1, 2}, '{3, 4}, '{5, 6}};
    #1 check("matrix", m == '{'{1, 2}, '{3, 4}, '{5, 6}});
    release m;

    force w[2:3] = '{8'h55, 8'h66};
    #1 check("net slice", w[0] == 10 && w[1] == 11 && w[2] == 8'h55 && w[3] == 8'h66);
    release w[2:3];
    #1 check("net release", w[2] == 12 && w[3] == 13);

    if (errors == 0) $display("PASSED");
    else $display("FAILED");
  end
endmodule

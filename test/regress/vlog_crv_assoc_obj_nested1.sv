module vlog_crv_assoc_obj_nested1;

  class Cell;
    rand int x;
    rand int y;
  endclass

  class Board;
    rand Cell aa[int][bit];
    rand Cell str_aa[string][int];

    function new();
      aa[10][0] = new;
      aa[10][1] = new;
      aa[42][0] = new;
      aa[42][1] = new;
      str_aa["a"][1] = new;
      str_aa["b"][2] = new;
    endfunction

    constraint c_direct {
      aa[42][1].x == 777;
      str_aa["a"][1].x == 111;
      str_aa["b"][2].x == 222;
    }

    constraint c_foreach_nested {
      foreach (aa[k1])
        foreach (aa[k1][k2])
          aa[k1][k2].y == k1 + int'(k2);
    }

    constraint c_foreach_multi {
      foreach (str_aa[s, n])
        str_aa[s][n].y == n * 10;
    }
  endclass

  initial begin
    automatic Board b = new;

    if (!b.randomize()) $fatal(1, "randomize failed");

    if (b.aa[42][1].x != 777) $fatal(1, "aa[42][1].x = %0d", b.aa[42][1].x);
    if (b.str_aa["a"][1].x != 111) $fatal(1, "str_aa[a][1].x = %0d", b.str_aa["a"][1].x);
    if (b.str_aa["b"][2].x != 222) $fatal(1, "str_aa[b][2].x = %0d", b.str_aa["b"][2].x);

    foreach (b.aa[k1])
      foreach (b.aa[k1][k2])
        if (b.aa[k1][k2].y != k1 + int'(k2))
          $fatal(1, "aa[%0d][%0d].y = %0d", k1, k2, b.aa[k1][k2].y);

    if (b.str_aa["a"][1].y != 10) $fatal(1, "str_aa[a][1].y = %0d", b.str_aa["a"][1].y);
    if (b.str_aa["b"][2].y != 20) $fatal(1, "str_aa[b][2].y = %0d", b.str_aa["b"][2].y);

    $display("PASSED");
  end

endmodule

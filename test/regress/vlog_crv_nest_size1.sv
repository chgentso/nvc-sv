module vlog_crv_nest_size1;

  class Outer2D;
    rand int n;
    rand int q2[$][$];
    rand int da[][];

    constraint c_sizes {
      n inside {[2:4]};
      q2.size() == 4;
      foreach (q2[i]) q2[i].size() == i + 1;
      foreach (q2[i, j]) q2[i][j] == i * 10 + j;
      da.size() == n;
      foreach (da[i]) da[i].size() == 2;
      foreach (da[i, j]) da[i][j] == 100 + i * 10 + j;
    }
  endclass

  class Outer3D;
    rand int q3[$][$][$];
    constraint c3 {
      q3.size() == 2;
      q3[0].size() == 3;
      q3[1].size() == 1;
      foreach (q3[i, j]) q3[i][j].size() == 2;
      foreach (q3[i, j, k]) q3[i][j][k] == i * 100 + j * 10 + k;
    }
  endclass

  class Holder;
    rand Outer2D items[];
    constraint c_items {
      items.size() == 3;
    }
  endclass

  initial begin
    automatic Outer2D o2 = new;
    automatic Outer3D o3 = new;
    automatic Holder h = new;

    repeat (5) begin
      if (!o2.randomize()) $fatal(1, "o2.randomize failed");
      if (o2.q2.size() != 4) $fatal(1, "bad q2 outer size %0d", o2.q2.size());
      for (int i = 0; i < 4; i++) begin
        if (o2.q2[i].size() != i + 1)
          $fatal(1, "bad q2[%0d] size %0d", i, o2.q2[i].size());
        for (int j = 0; j < i + 1; j++) begin
          if (o2.q2[i][j] != i * 10 + j)
            $fatal(1, "bad q2[%0d][%0d] = %0d", i, j, o2.q2[i][j]);
        end
      end
      if (o2.da.size() != o2.n) $fatal(1, "bad da size %0d vs %0d", o2.da.size(), o2.n);
      for (int i = 0; i < o2.n; i++) begin
        if (o2.da[i].size() != 2) $fatal(1, "bad da[%0d] size", i);
        for (int j = 0; j < 2; j++) begin
          if (o2.da[i][j] != 100 + i * 10 + j)
            $fatal(1, "bad da[%0d][%0d] = %0d", i, j, o2.da[i][j]);
        end
      end
    end

    if (!o3.randomize()) $fatal(1, "o3.randomize failed");
    if (o3.q3.size() != 2) $fatal(1, "bad q3 outer size %0d", o3.q3.size());
    if (o3.q3[0].size() != 3) $fatal(1, "bad q3[0] size %0d", o3.q3[0].size());
    if (o3.q3[1].size() != 1) $fatal(1, "bad q3[1] size %0d", o3.q3[1].size());
    for (int i = 0; i < 2; i++) begin
      for (int j = 0; j < o3.q3[i].size(); j++) begin
        if (o3.q3[i][j].size() != 2) $fatal(1, "bad q3[%0d][%0d] size", i, j);
        for (int k = 0; k < 2; k++) begin
          if (o3.q3[i][j][k] != i * 100 + j * 10 + k)
            $fatal(1, "bad q3[%0d][%0d][%0d] = %0d", i, j, k, o3.q3[i][j][k]);
        end
      end
    end

    h.items = new[2];
    h.items[0] = new;
    h.items[1] = new;
    if (!h.randomize()) $fatal(1, "h.randomize failed");
    if (h.items.size() != 3) $fatal(1, "bad h.items size %0d", h.items.size());
    if (h.items[0] == null || h.items[1] == null || h.items[2] != null)
      $fatal(1, "bad h.items handles");
    if (h.items[0].q2.size() != 4 || h.items[1].q2.size() != 4)
      $fatal(1, "bad nested q2 size");

    $display("PASSED");
  end

endmodule

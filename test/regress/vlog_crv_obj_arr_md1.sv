module vlog_crv_obj_arr_md1;

  class Leaf;
    rand int a;
    rand int b;
  endclass

  class Node;
    rand Leaf one;
    rand Leaf list[3];
    function new();
      one = new;
      foreach (list[i]) list[i] = new;
    endfunction
  endclass

  class Top;
    rand Node grid1[3][2];
    rand Node grid2[2][3];
    rand Node q[$];
    rand Node da[];
    rand int sel;
    rand int lut[3];

    function new();
      foreach (grid1[i])
        foreach (grid1[i][j])
          grid1[i][j] = new;
      foreach (grid2[i, j])
        grid2[i][j] = new;
      repeat (2) begin
        automatic Node n = new;
        q.push_back(n);
      end
      da = new[2];
      foreach (da[i]) da[i] = new;
    endfunction

    constraint c_nested_foreach {
      foreach (grid1[i])
        foreach (grid1[i][j])
          grid1[i][j].one.a == i * 10 + j;
    }

    constraint c_multi_dim_foreach {
      foreach (grid2[i, j])
        grid2[i][j].one.a == 100 + i * 10 + j;
    }

    constraint c_partial_foreach {
      foreach (grid2[i]) {
        grid2[i][0].one.b == i + 1;
        grid2[i][2].one.b == i + 20;
      }
    }

    constraint c_queue_and_dyn {
      foreach (q[i])
        foreach (q[i].list[j])
          q[i].list[j].a == 200 + i * 10 + j;
      foreach (da[i])
        foreach (da[i].list[j])
          da[i].list[j].a == 300 + i * 10 + j;
    }

    constraint c_rand_idx {
      sel inside {[0:2]};
      foreach (lut[i]) lut[i] == 50 + i;
      foreach (grid1[i])
        foreach (grid1[i][j])
          grid1[i][j].one.b == lut[(i + j + sel) % 3];
    }
  endclass

  initial begin
    automatic Top t = new;

    repeat (3) begin
      if (!t.randomize()) $fatal(1, "randomize failed");

      for (int i = 0; i < 3; i++)
        for (int j = 0; j < 2; j++) begin
          if (t.grid1[i][j].one.a != i * 10 + j)
            $fatal(1, "grid1[%0d][%0d].one.a = %0d", i, j, t.grid1[i][j].one.a);
          if (t.grid1[i][j].one.b != 50 + (i + j + t.sel) % 3)
            $fatal(1, "grid1[%0d][%0d].one.b = %0d", i, j, t.grid1[i][j].one.b);
        end

      for (int i = 0; i < 2; i++) begin
        if (t.grid2[i][0].one.b != i + 1)
          $fatal(1, "grid2[%0d][0].one.b = %0d", i, t.grid2[i][0].one.b);
        if (t.grid2[i][2].one.b != i + 20)
          $fatal(1, "grid2[%0d][2].one.b = %0d", i, t.grid2[i][2].one.b);
        for (int j = 0; j < 3; j++)
          if (t.grid2[i][j].one.a != 100 + i * 10 + j)
            $fatal(1, "grid2[%0d][%0d].one.a = %0d", i, j, t.grid2[i][j].one.a);
      end

      for (int i = 0; i < 2; i++)
        for (int j = 0; j < 3; j++) begin
          if (t.q[i].list[j].a != 200 + i * 10 + j)
            $fatal(1, "q[%0d].list[%0d].a = %0d", i, j, t.q[i].list[j].a);
          if (t.da[i].list[j].a != 300 + i * 10 + j)
            $fatal(1, "da[%0d].list[%0d].a = %0d", i, j, t.da[i].list[j].a);
        end
    end

    $display("PASSED");
  end

endmodule

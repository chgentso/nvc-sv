module vlog_unpacked_to_queue_nested1;
   function automatic int sum_pair(int q[$], int d[]);
      if (q.size() != 3 || d.size() != 3) $fatal(1);
      return q[0] + q[1] + q[2] + d[0] + d[1] + d[2];
   endfunction

   function automatic void fill_nested(output int dst[$][4:6][$], input int base);
      int row[4:6][$];
      dst = '{};
      for (int i = 0; i < 2; i++) begin
         foreach (row[j]) row[j] = '{base + 10 * i + j};
         dst.push_back(row);
      end
   endfunction

   function automatic void append_nested(inout int dst[$][4:6][$]);
      foreach (dst[i, j]) dst[i][j].push_back(dst[i][j][0] + 100);
   endfunction

   initial begin
      int a[3] = '{1, 2, 3};
      int b[3] = '{4, 5, 6};
      automatic bit sel = 1'b1;
      int grid[2:1][6:4][$];

      if (sum_pair(sel ? a : b, sel ? a : b) !== 12) $fatal(1);
      sel = 1'b0;
      if (sum_pair(sel ? a : b, sel ? a : b) !== 30) $fatal(1);

      fill_nested(grid, 50);
      foreach (grid[i, j]) begin
         if (grid[i][j].size() !== 1) $fatal(1);
         if (grid[i][j][0] !== 50 + 10 * (2 - i) + (10 - j)) $fatal(1);
      end

      append_nested(grid);
      foreach (grid[i, j]) begin
         if (grid[i][j].size() !== 2) $fatal(1);
         if (grid[i][j][1] !== 150 + 10 * (2 - i) + (10 - j)) $fatal(1);
      end

      $display("PASSED");
      $finish;
   end
endmodule

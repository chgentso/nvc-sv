module vlog_multidim_queue_foreach1;
   int unp_q[2][3][$];
   int unp_d[2][2][];
   int ranged_q[3:2][4:3][$];
   int neg_q[-1:0][2:1][$];
   int unp_a[2][2][int];

   initial begin
      int cnt, sum, ecnt, esum;

      unp_q[0][0] = '{1, 2, 3};
      unp_q[1][2] = '{4, 5};
      cnt = 0; sum = 0;
      foreach (unp_q[i, j, k]) begin
         cnt++;
         sum += unp_q[i][j][k];
      end
      ecnt = 0; esum = 0;
      foreach (unp_q[i])
         foreach (unp_q[i][j])
            foreach (unp_q[i][j][k]) begin
               ecnt++;
               esum += unp_q[i][j][k];
            end
      if (cnt !== 5 || sum !== 15 || ecnt !== 5 || esum !== 15) $fatal(1);

      unp_d[0][1] = '{10, 20};
      unp_d[1][0] = '{30};
      cnt = 0; sum = 0;
      foreach (unp_d[i, j, k]) begin
         cnt++;
         sum += unp_d[i][j][k];
      end
      if (cnt !== 3 || sum !== 60) $fatal(1);

      ranged_q[3][3] = '{2, 3};
      ranged_q[2][4] = '{5};
      cnt = 0; sum = 0;
      foreach (ranged_q[i, j, k]) begin
         cnt++;
         sum += ranged_q[i][j][k];
      end
      if (cnt !== 3 || sum !== 10) $fatal(1);

      neg_q[-1][2] = '{7, 8};
      neg_q[0][1] = '{9};
      cnt = 0; sum = 0;
      foreach (neg_q[i, j, k]) begin
         cnt++;
         sum += neg_q[i][j][k];
      end
      if (cnt !== 3 || sum !== 24) $fatal(1);

      unp_a[0][1][10] = 11;
      unp_a[1][0][20] = 22;
      unp_a[1][0][30] = 33;
      cnt = 0; sum = 0;
      foreach (unp_a[i, j, k]) begin
         cnt++;
         sum += unp_a[i][j][k];
      end
      if (cnt !== 3 || sum !== 66) $fatal(1);

      $display("PASSED");
      $finish;
   end
endmodule

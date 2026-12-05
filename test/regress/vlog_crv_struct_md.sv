// IEEE 1800-2017 18.4, 18.5.8.1: the rand members of the elements of a
// rand fixed size array of unpacked structures with several dimensions
// are random, and a foreach constraint may index every dimension.
module vlog_crv_struct_md;
  typedef struct { rand bit [3:0] x; rand bit [3:0] y; bit [3:0] s; } s_t;
  class C;
    rand s_t m2 [2][3];
    rand s_t m3 [2][2][2];
    rand s_t fd [2][];
    constraint c1 { foreach (m2[i, j]) { m2[i][j].x == i * 3 + j; m2[i][j].y > m2[i][j].x; } }
    constraint c2 { foreach (m3[i, j, k]) m3[i][j][k].x == i * 4 + j * 2 + k; }
    constraint c3 { foreach (fd[i]) fd[i].size() == i + 2; foreach (fd[i, j]) fd[i][j].y == i + j; }
  endclass
  initial begin
    static C c = new;
    static int errors = 0;
    static bit [3:0] seen [bit [3:0]];
    foreach (c.m2[i, j]) c.m2[i][j].s = 9;
    repeat (4) begin
      if (!c.randomize()) errors++;
      foreach (c.m2[i, j]) begin
        if (c.m2[i][j].x != i * 3 + j || c.m2[i][j].y <= c.m2[i][j].x
            || c.m2[i][j].s != 9) errors++;
        seen[c.m2[i][j].y] = 1;
      end
      foreach (c.m3[i, j, k]) if (c.m3[i][j][k].x != i * 4 + j * 2 + k) errors++;
      foreach (c.fd[i]) if (c.fd[i].size() != i + 2) errors++;
      foreach (c.fd[i, j]) if (c.fd[i][j].y != i + j) errors++;
    end
    if (seen.size() < 3) errors++;
    if (errors == 0) $display("PASSED"); else $display("FAILED %0d", errors);
  end
endmodule

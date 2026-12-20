module svfmonitor_mcd1;
  integer a, c;
  integer m1a, m1b, m2a, fd;
  reg [64*8-1:0] line;
  byte ch;
  integer count_a, count_c, count_b;

  initial begin
    a = 0;
    c = 0;
    m1a = $fopen("svfmonitor_mcd1_a.tmp");
    m1b = $fopen("svfmonitor_mcd1_b.tmp");
    $fmonitor(m1a | m1b, "@%0t a=%0d", $time, a);
    repeat (3) begin
      #1;
      a = a + 1;
      c = c + 1;
    end
    // Closing m1a frees its MCD bit; the old $fmonitor must stop so the
    // reused bit in m2a does not receive stale 'a' lines.
    $fclose(m1a);
    m2a = $fopen("svfmonitor_mcd1_c.tmp");
    $fmonitor(m2a, "@%0t c=%0d", $time, c);
    repeat (3) begin
      #1;
      a = a + 1;
      c = c + 1;
    end
    $fclose(m1b);
    $fclose(m2a);

    count_a = 0;
    count_c = 0;
    fd = $fopen("svfmonitor_mcd1_c.tmp", "r");
    while ($fgets(line, fd)) begin
      if ($sscanf(line, "@%*d %c=", ch) == 1) begin
        if (ch == "a")
          count_a = count_a + 1;
        else if (ch == "c")
          count_c = count_c + 1;
      end
    end
    $fclose(fd);

    if (count_a != 0 || count_c != 3)
      $fatal(1, "FAIL count_a=%0d count_c=%0d", count_a, count_c);

    count_b = 0;
    fd = $fopen("svfmonitor_mcd1_b.tmp", "r");
    while ($fgets(line, fd))
      count_b = count_b + 1;
    $fclose(fd);

    if (count_b != 3)
      $fatal(1, "FAIL m1b lines=%0d", count_b);

    $display("PASSED");
    $finish;
  end
endmodule

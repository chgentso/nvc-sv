module svfmonclose1;
  integer a, c, fd1, fd3, n;
  string line, all;
  initial begin
    a = 0; c = 0; all = "";
    fd1 = $fopen("svfmonclose1.log1", "w");
    $fmonitor(fd1, "a=%0d", a);
    #1 a = a + 1; c = c + 1;
    $fclose(fd1);
    fd3 = $fopen("svfmonclose1.log3", "w");
    $fmonitor(fd3, "c=%0d", c);
    #1 a = a + 1; c = c + 1;
    #1 $fclose(fd3);
    fd3 = $fopen("svfmonclose1.log3", "r");
    while ($fgets(line, fd3) > 0) all = {all, line};
    $fclose(fd3);
    if (all != "c=1\nc=2\n") $fatal(1, "FAIL [%s]", all);
    $display("PASSED");
  end
endmodule

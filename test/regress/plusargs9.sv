module plusargs9;
  string s;
  initial begin
    if ($value$plusargs("NAME=%s", s)) $display("got %s", s);
    $finish;
  end
endmodule

// Test escaped class property identifiers containing quotes and backslashes.
module vlog_class_escaped1;
  class Box;
    int \field"quote ;
    int \field\slash ;
  endclass

  initial begin
    Box b;
    string s;
    b = new;
    b.\field"quote = 42;
    b.\field\slash = 99;
    s = $sformatf("%0p", b);
    if (b.\field"quote !== 42 || b.\field\slash !== 99) begin
      $display("FAILED: values mismatch");
      $stop;
    end
    if (s != "'{field\"quote:42,field\\slash:99}") begin
      $display("FAILED: unexpected %%0p: %s", s);
      $stop;
    end
    $display("PASSED");
  end
endmodule

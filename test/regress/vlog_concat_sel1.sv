// Indexed part-selects on constant concatenations
module vlog_concat_sel1;
  initial begin
    if ({16'h1234}[4+:8] !== 8'h23) $fatal(1, "pos");
    if ({16'h1234}[11-:8] !== 8'h23) $fatal(1, "neg");
    if ({8'h12, 8'h34}[4+:8] !== 8'h23) $fatal(1, "concat pos");
    if ({8'h12, 8'h34}[11-:8] !== 8'h23) $fatal(1, "concat neg");
    if ({8'h12, 8'h34}[11:4] !== 8'h23) $fatal(1, "concat const");
    $display("PASSED");
  end
endmodule

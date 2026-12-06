// A task argument bound to a single bit of an element of a memory chosen
// by a variable: the copy back to the memory takes a bit, not an array
module vlog_inout_varsel1;
  reg [3:0] memp [3:0];
  reg [31:0] mem [3:0];
  integer index = 0;
  integer errors = 0;

  task set_bit(input v, inout mp);
    begin mp = v; end
  endtask

  task set_byte(input [7:0] v, inout [7:0] m);
    begin m = v; end
  endtask

  task wr(input [1:0] ad, input v);
    begin
      set_bit(v, memp[ad][(index + 1) +: 1]);
      set_byte(8'hab, mem[ad][(index * 8) +: 8]);
    end
  endtask

  initial begin
    memp[3] = 4'h0; mem[3] = 32'h0;
    wr(2'd3, 1'b1);
    if (memp[3] !== 4'h2) errors = errors + 1;
    if (mem[3] !== 32'h000000ab) errors = errors + 1;
    index = 2;
    wr(2'd3, 1'b1);
    if (memp[3] !== 4'ha) errors = errors + 1;
    if (mem[3] !== 32'h00ab00ab) errors = errors + 1;
    index = 5;   // out of range of the element: nothing is assigned
    wr(2'd3, 1'b1);
    if (memp[3] !== 4'ha) errors = errors + 1;
    $display("%h %h", memp[3], mem[3]);
    if (errors == 0) $display("PASSED");
    $finish;
  end
endmodule

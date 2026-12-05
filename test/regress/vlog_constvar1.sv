// Variables with a constant initial value are read as that value only
// when nothing writes them: every writer here must be seen

module child #(parameter bit P = 0) (input logic go);
  logic [7:0] x = 8'd1;          // Shared by both specialisations
  logic [7:0] k = 8'd77;         // Never written: folded

  if (P) begin : g
    always @(posedge go) x <= 8'd2;
  end

  always @(posedge go) #1 $display("%m x=%0d k=%0d", x, k);
endmodule

module vlog_constvar1;
  logic go = 0;
  logic [7:0] v1 = 8'd10;   // Hierarchical assignment
  logic [7:0] v2 = 8'd20;   // Forced from outside
  logic [7:0] v3 = 8'd30;   // Procedural assign
  logic [7:0] v4 = 8'd40;   // Concatenation target
  logic [7:0] v5 = 8'd50;   // $sscanf
  logic [7:0] v6 = 8'd60;   // Task output argument
  logic [7:0] v7 = 8'd70;   // Function of the module
  logic [7:0] v8 = 8'd80;   // Generate block
  logic [7:0] v9 = 8'd90;   // Increment
  logic [7:0] v10 = 8'd100; // Never written
  int n;

  child #(0) c0 (go);
  child #(1) c1 (go);

  task automatic get(output logic [7:0] r);
    r = 8'd61;
  endtask

  function void set7();
    v7 = 8'd71;
  endfunction

  if (1) begin : g
    always @(posedge go) v8 <= 8'd81;
  end

  always @(posedge go)
    #2 $display("v1=%0d v2=%0d v3=%0d v4=%0d v5=%0d v6=%0d v7=%0d v8=%0d v9=%0d v10=%0d",
                v1, v2, v3, v4, v5, v6, v7, v8, v9, v10);

  initial begin
    #1 go = 1;
    #5 go = 0;
    vlog_constvar1.v1 = 8'd11;
    force sub.v2 = 8'd21;
    assign v3 = 8'd31;
    {v4[7:4], v4[3:0]} = 8'd41;
    n = $sscanf("51", "%d", v5);
    get(v6);
    set7();
    v9++;
    #1 go = 1;
    #5 go = 0;
    release sub.v2;
    deassign v3;
    #1 go = 1;
    #5 $finish;
  end

  sub sub ();
endmodule

module sub;
  logic [7:0] v2 = 8'd20;
  always @(vlog_constvar1.go) if (vlog_constvar1.go) #3 $display("sub.v2=%0d", v2);
endmodule

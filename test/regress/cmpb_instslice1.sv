interface ifc;
  logic [7:0] d;
endinterface

module leaf (ifc ports[2]);
  initial begin
    ports[1].d = 8'd11;
    ports[0].d = 8'd22;
  end
endmodule

module cmpb_instslice1;
  ifc arr [3:0] ();
  localparam int N = 2;

  // Elements 3:2 (+:) and 1:0 (-:) through indexed part selects
  leaf hi (.ports(arr[1*N +: N]));
  leaf lo (.ports(arr[N - 1 -: N]));

  initial begin
    #1 $display("%0d %0d %0d %0d", arr[3].d, arr[2].d, arr[1].d, arr[0].d);
  end
endmodule

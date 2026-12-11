interface vpi_ifarr1_if;
   logic [7:0] x;
endinterface

// Elements of an array of interface ports connect to the elements of the
// actual array by position, whatever the bounds of each
// (vpi/vpi_ifarr1.c)
module vpi_ifarr1_sub (vpi_ifarr1_if p[1:3], input [7:0] d,
                       vpi_ifarr1_if q[2]);
endmodule

module vpi_ifarr1;
   vpi_ifarr1_if arr[2:0] ();
   vpi_ifarr1_if two[0:1] ();
   logic [7:0] d;

   vpi_ifarr1_sub u (.p(arr), .d(d), .q(two));

   initial begin
      arr[0].x = 8'h10;
      arr[1].x = 8'h11;
      arr[2].x = 8'h12;
      #2;
      $display("arr = %h %h %h", arr[2].x, arr[1].x, arr[0].x);
   end
endmodule

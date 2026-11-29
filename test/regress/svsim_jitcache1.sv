// Compiled code of --sv-engine=fast loaded from the JIT cache: the chunk
// functions call the mark exit after a changed store and then other
// functions (svsim_jitcache1.sh)

module svsim_jitcache1;
   logic [7:0]  a, b;
   logic [15:0] y1, y2, y3;

   function automatic logic [15:0] mix(input logic [7:0] x, input int k);
      return {x, x ^ 8'(k)} + 16'(k * 3);
   endfunction

   function logic [15:0] twist(input logic [15:0] v);
      return {v[7:0], v[15:8]} ^ 16'h0f0f;
   endfunction

   always_comb begin
      y1 = mix(a, 1);
      y1 = twist(y1) + mix(b, 2);
   end

   always_comb y2 = twist(mix(a ^ b, 5)) ^ y1;

   always_comb begin
      logic [15:0] t;
      t = mix(b, 7);
      y3 = twist(t) + twist(y2);
   end

   initial begin
      for (int i = 0; i < 6; i++) begin
         a = 8'(i * 37 + 1);
         b = 8'(i * 11 + 5);
         #1 $display("%h %h %h", y1, y2, y3);
      end
   end
endmodule

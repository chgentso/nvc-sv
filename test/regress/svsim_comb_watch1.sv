module comb_watch_cell (
   input  logic       a,
   input  logic       b,
   input  logic       sel,
   output logic [3:0] cnt_nba,
   output logic [3:0] cnt_blk,
   output logic [3:0] cnt_multi
);
   reg y_nba, y_blk, y_multi;

   // Single-write-per-path NBA comb: safe to absorb into svsim when level-watched
   always @(a or b or sel) begin
      if (sel)
         y_nba <= a;
      else
         y_nba <= b;
   end

   // Single-write-per-path blocking comb: safe to absorb into svsim when level-watched
   always @(a or b or sel) begin
      if (sel)
         y_blk = a ^ b;
      else
         y_blk = a & b;
   end

   // Multi-write blocking comb: must stay in kernel so transient 1->0->1 wakes watcher
   always @(a or b or sel) begin
      y_multi = 1'b0;
      if (sel)
         y_multi = a;
   end

   initial begin
      cnt_nba   = 4'd0;
      cnt_blk   = 4'd0;
      cnt_multi = 4'd0;
   end

   // Ejected kernel watchers (syscall makes them level-watch y_nba, y_blk, y_multi)
   always @(y_nba) begin
      cnt_nba = cnt_nba + 4'd1;
      $display("watch_nba: y=%b cnt=%0d", y_nba, cnt_nba);
   end

   always @(y_blk) begin
      cnt_blk = cnt_blk + 4'd1;
      $display("watch_blk: y=%b cnt=%0d", y_blk, cnt_blk);
   end

   always @(y_multi) begin
      cnt_multi = cnt_multi + 4'd1;
      $display("watch_multi: y=%b cnt=%0d", y_multi, cnt_multi);
   end
endmodule

module svsim_comb_watch1;
   logic       a, b, sel;
   logic [3:0] cnt_nba, cnt_blk, cnt_multi;

   comb_watch_cell uut (
      .a(a), .b(b), .sel(sel),
      .cnt_nba(cnt_nba), .cnt_blk(cnt_blk), .cnt_multi(cnt_multi)
   );

   initial begin
      a = 1'b0; b = 1'b0; sel = 1'b0;
      #1 a = 1'b1; b = 1'b0; sel = 1'b1;
      // Flip b while a=1, sel=1: y_multi glitches 1->0->1 and must wake watcher
      #1 a = 1'b1; b = 1'b1; sel = 1'b1;
      #1 a = 1'b0; b = 1'b1; sel = 1'b0;
      #1 a = 1'b1; b = 1'b1; sel = 1'b1;
      #1 a = 1'b0; b = 1'b0; sel = 1'b1;
      #1 $display("FINAL: nba=%0d blk=%0d multi=%0d",
                  cnt_nba, cnt_blk, cnt_multi);
      $finish;
   end
endmodule

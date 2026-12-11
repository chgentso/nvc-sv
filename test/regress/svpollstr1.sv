// An event control on a string waits for the variable to be written
// instead of polling it in every delta cycle.  Every way of writing a
// string must still wake it, and writing the same value must not.

module svpollstr1_child (input string i, output string o);
   always @(i) o = {i, "."};
endmodule

module svpollstr1;
   class C;
      string name;
   endclass

   string s, t, po;
   string sa[2];
   C      c = new;
   int    ns, nt, nsa, nc, npo;

   task automatic set_ref(ref string x, input string v);
      x = v;
   endtask

   svpollstr1_child u (.i(s), .o(po));

   always @(s) ns++;
   always @(s or t) nt++;
   always @(sa[1]) nsa++;
   always @(c.name) nc++;
   always @(po) npo++;

   task check(int ens, int ent, string what);
      if (ns !== ens || nt !== ent)
         $fatal(1, "%s: ns=%0d nt=%0d, expected %0d %0d", what, ns, nt,
                ens, ent);
   endtask

   initial begin
      #1 s = "a";
      #1 check(1, 1, "assign");
      s = "a";
      #1 check(1, 1, "same value");
      s[0] = "b";
      #1 check(2, 2, "element");
      s.putc(0, "c");
      #1 check(3, 3, "putc");
      s.putc(0, "c");
      #1 check(3, 3, "putc same");
      t = "x";
      #1 check(3, 4, "other operand");
      set_ref(s, "zz");
      #1 check(4, 5, "ref argument");
      s = {s, "!"};
      #1 check(5, 6, "concatenation");
      $sformat(s, "%0d", 5);
      #1 check(6, 7, "$sformat");
      s.itoa(42);
      #1 check(7, 8, "itoa");
      s <= "nba";
      #0 check(7, 8, "before nba");
      #1 check(8, 9, "nba");
      s = "";
      #1 check(9, 10, "empty");
      #1 sa[1] = "q";
      #1 sa[0] = "q";
      #1 sa[1] = "r";
      #1 c.name = "n";
      #1 c.name = "n";
      #1 c.name = "m";
      #1;
      if (nsa !== 2 || nc !== 2)
         $fatal(1, "nsa=%0d nc=%0d", nsa, nc);
      if (po != "." || npo !== 9)
         $fatal(1, "po='%s' npo=%0d", po, npo);
      $display("PASSED");
   end
endmodule

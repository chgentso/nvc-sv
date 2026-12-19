// Associative arrays with several entries, found through VPI in a class
// and in a module: string, integer and class keys.  The C side is
// test/vpi/vpi_assoc1.c.

module vpi_assoc1;
   class item;
      int id;
      function new(int i);
         id = i;
      endfunction
   endclass

   class holder;
      int    by_name[string];
      int    by_num[int];
      item   kids[string];
      int    by_obj[item];
      string names[string];
   endclass

   holder h;
   item   a, b;
   int    m_str[string];
   int    m_int[int];

   initial begin
      h = new;
      a = new(11);
      b = new(22);

      // Inserted out of order and with a deletion of an inner node
      h.by_name["delta"] = 4;
      h.by_name["alpha"] = 1;
      h.by_name["charlie"] = 3;
      h.by_name["bravo"] = 2;
      h.by_name["echo"] = 5;
      h.by_name.delete("charlie");

      h.by_num[30] = 3;
      h.by_num[-5] = -5;
      h.by_num[10] = 1;
      h.by_num[20] = 2;
      h.by_num[40] = 4;
      h.by_num.delete(20);

      h.kids["first"] = a;
      h.kids["second"] = b;
      h.by_obj[a] = 1;
      h.by_obj[b] = 2;
      h.names["x"] = "one";
      h.names["y"] = "two";

      m_str["two"] = 2;
      m_str["one"] = 1;
      m_str["three"] = 3;
      m_int[7] = 70;
      m_int[3] = 30;
      m_int[5] = 50;
      m_int[1] = 10;
      #5;
   end
endmodule

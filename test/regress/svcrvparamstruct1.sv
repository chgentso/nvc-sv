// A member of an element of a parameter array of unpacked structures selected
// by a random index in a constraint (IEEE 1800-2017 18.3).  Such an array is
// held as a dynamic array of fixed size; it was not seen as a table, so the
// member was read with the index the variable had before solving.
typedef struct { int lo; int hi; byte unsigned tag; } range_t;
localparam range_t TBL[3] = '{'{0, 3, 8'h11}, '{10, 13, 8'h22}, '{20, 23, 8'h33}};
typedef struct { int unsigned f; } s_t;
localparam s_t TAB[4] = '{'{5}, '{6}, '{7}, '{8}};

package svcrvparamstruct1_p;
  typedef struct { int unsigned f; } p_t;
  localparam p_t PTAB[4] = '{'{50}, '{60}, '{70}, '{80}};
endpackage

class svcrvparamstruct1_c;
  rand int idx, val, v, w;
  rand int unsigned i, j;
  rand byte unsigned t;
  constraint c1 { idx inside {[0:2]}; val >= TBL[idx].lo; val <= TBL[idx].hi; t == TBL[idx].tag; }
  constraint c2 { i < 4; v == TAB[i].f; }
  constraint c3 { j < 4; w == svcrvparamstruct1_p::PTAB[j].f + 1; }
endclass

module svcrvparamstruct1;
  initial begin
    automatic svcrvparamstruct1_c o = new;
    automatic int errs = 0;
    repeat (30) begin
      if (!o.randomize()) begin errs++; $error("randomize failed"); end
      else begin
        if (o.val < TBL[o.idx].lo || o.val > TBL[o.idx].hi || o.t != TBL[o.idx].tag)
          begin errs++; $error("idx=%0d val=%0d t=%h", o.idx, o.val, o.t); end
        if (o.v != TAB[o.i].f) begin errs++; $error("i=%0d v=%0d", o.i, o.v); end
        if (o.w != svcrvparamstruct1_p::PTAB[o.j].f + 1) begin errs++; $error("j=%0d w=%0d", o.j, o.w); end
      end
    end
    if (errs == 0) $display("PASSED");
  end
endmodule

module cell(input a);       // Error
endmodule

module m1(input a);
  wire use;                 // Error
  wire \cell ;              // OK, escaped
endmodule

`begin_keywords "1364-2001-noconfig"
module config(input cell);  // OK, not reserved here
  wire design, instance;
endmodule
`end_keywords

`begin_keywords "1364-1995"
module liblist;             // OK, not reserved here
endmodule
`end_keywords

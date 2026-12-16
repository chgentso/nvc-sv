-- TEXTIO WRITE of a BOOLEAN is upper case before VHDL-2008

use std.textio.all;

entity textio_bool1 is
end entity;

architecture test of textio_bool1 is
begin
    process is
        variable l : line;
    begin
        write(l, false);
        write(l, ' ');
        write(l, true);
        assert l.all = "FALSE TRUE";
        wait;
    end process;
end architecture;

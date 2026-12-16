-- TEXTIO WRITE of a BOOLEAN gives the lower case image in VHDL-2008

use std.textio.all;

entity textio_bool2 is
end entity;

architecture test of textio_bool2 is
begin
    process is
        variable l : line;
    begin
        write(l, false);
        write(l, ' ');
        write(l, true);
        assert l.all = "false true";
        wait;
    end process;
end architecture;

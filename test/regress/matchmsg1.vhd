library ieee;
use ieee.std_logic_1164.all;

entity matchmsg1 is
end entity;

architecture test of matchmsg1 is
begin
    process is
        variable r, a, b : std_ulogic;
    begin
        a := '1'; b := '-';
        r := a ?< b;
        wait;
    end process;
end architecture;

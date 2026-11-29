package pack is
    function count(n : natural) return natural;
end package;

package body pack is
    function count(n : natural) return natural is
        variable r : natural := 0;
    begin
        for i in 1 to n loop
            r := (r + i) mod 1000;
        end loop;
        return r;
    end function;
end package body;

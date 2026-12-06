package recurse1 is
    function depth(n : integer) return integer;
end package;

package body recurse1 is
    function depth(n : integer) return integer is
    begin
        if n = 0 then
            return 0;
        else
            return depth(n + 1) + 1;   -- never ends for n > 0
        end if;
    end function;
end package body;

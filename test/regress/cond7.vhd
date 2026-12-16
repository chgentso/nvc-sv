entity cond7 is
end entity;

architecture test of cond7 is
    signal s : integer := 1;

    function f (x : integer) return integer is
    begin
        return unaffected when x = 1 else 2;
        return 3;
    end function;
begin

    p1: process is
        variable v : integer := 5;
    begin
        v := unaffected;                -- No assignment (VHDL-2019)
        assert v = 5;
        v := unaffected when s = 1;
        assert v = 5;
        v := unaffected when s = 1 else 6;
        assert v = 5;
        v := unaffected when s = 2 else 6;
        assert v = 6;
        s <= unaffected;
        wait for 1 ns;
        assert s = 1;
        assert f(1) = 3;
        assert f(0) = 2;
        report "done";
        wait;
    end process;

end architecture;

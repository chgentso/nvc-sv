entity nonobj is
end entity;

architecture test of nonobj is
    signal s : bit;
begin
    nonobj <= '1';
    with test select s <= '1' when others;

    p1: process is
        variable v : bit;
    begin
        test := '1';
        p1 <= force '1';
        p1 <= release;
        with nonobj select v := '0' when others;
        (v, test) := bit_vector'("10");
        v := nonobj;
        wait;
    end process;
end architecture;

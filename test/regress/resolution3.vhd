entity resolution3 is
end entity;

architecture test of resolution3 is
    type word_array is array (natural range <>) of bit_vector;

    function resolve_or (x : word_array) return bit_vector is
        variable r : bit_vector(x(x'left)'range) := (others => '0');
    begin
        for i in x'range loop
            r := r or x(i);
        end loop;
        return r;
    end function;

    signal z : integer := 2;

    impure function get_low return integer is
    begin
        return z;
    end function;

    -- The bounds of these resolved subtypes are not known until
    -- elaboration
    signal s : resolve_or bit_vector(7 downto get_low);
    signal t : resolve_or bit_vector(get_low to 5);

    -- Resolved unconstrained subtype used with different constraints
    subtype rbv is resolve_or bit_vector;
    signal u : rbv(0 to 1);
    signal v : rbv(3 downto 1);
begin

    s <= "100000", "010000" after 1 ns;
    s <= "000001", "000010" after 2 ns;

    t <= "1100";
    t <= "0011" after 1 ns;

    u <= "10";
    u <= "01";
    v <= "100";
    v <= "001";

    check: process is
    begin
        assert s'length = 6;
        assert t'length = 4;
        wait for 0 ns;
        assert s = "100001" report to_string(s);
        assert t = "1100" report to_string(t);
        assert u = "11" report to_string(u);
        assert v = "101" report to_string(v);
        wait for 1 ns;
        assert s = "010001" report to_string(s);
        assert t = "1111" report to_string(t);
        wait for 1 ns;
        assert s = "010010" report to_string(s);
        wait;
    end process;

end architecture;

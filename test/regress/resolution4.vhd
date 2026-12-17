entity resolution4 is
end entity;

architecture test of resolution4 is
    type word_array is array (natural range <>) of bit_vector;

    function resolve_and (x : word_array) return bit_vector is
        variable r : bit_vector(x(x'left)'range) := (others => '1');
    begin
        for i in x'range loop
            r := r and x(i);
        end loop;
        return r;
    end function;

    signal z : integer := 1;

    impure function get_high return integer is
    begin
        return z + 2;
    end function;

    -- A named resolved subtype whose bounds are not known until
    -- elaboration has both a bounds and a resolution variable
    subtype word is resolve_and bit_vector(get_high downto 0);
    subtype word2 is word;

    signal s : word := "1111";
    signal u : word2;

    package nested is
        -- Same in a nested package
        subtype nword is resolve_and bit_vector(get_high - 1 downto 0);
        signal n : nword;
    end package;
begin

    s <= "1100", "1010" after 1 ns;
    s <= "0110";

    u <= "1111";

    nested.n <= "110";
    nested.n <= "011";

    check: process is
    begin
        assert s'length = 4;
        assert u'length = 4;
        wait for 0 ns;
        assert s = "0100" report to_string(s);
        assert u = "1111" report to_string(u);
        assert nested.n = "010" report to_string(nested.n);
        wait for 1 ns;
        assert s = "0010" report to_string(s);
        wait;
    end process;

end architecture;

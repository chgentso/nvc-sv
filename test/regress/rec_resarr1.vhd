-- Record fields with a resolved array subtype driven by two processes

entity rec_resarr1 is
end entity;

architecture test of rec_resarr1 is
    type word_vec is array (natural range <>) of bit_vector(3 downto 0);

    function resolve_word (v : word_vec) return bit_vector is
        variable r : bit_vector(3 downto 0) := "0000";
    begin
        for i in v'range loop
            r := r or v(i);
        end loop;
        return r;
    end function;

    subtype word is resolve_word bit_vector(3 downto 0);

    type rec1_t is record
        f : word;
    end record;

    type rec2_t is record
        a : bit;
        g : word;
    end record;

    type rec2_arr_t is array (0 to 1) of rec2_t;

    signal s1  : rec1_t;
    signal s2  : rec2_t;
    signal arr : rec2_arr_t;
    signal w   : word;
begin
    p1: process is
    begin
        s1.f     <= "0011";
        s2.g     <= "0010";
        arr(1).g <= "0101";
        w        <= "0011";
        wait;
    end process;

    p2: process is
    begin
        s1.f     <= "1100";
        s2.g     <= "1001";
        arr(1).g <= "1010";
        w        <= "1100";
        wait;
    end process;

    check: process is
    begin
        wait for 1 ns;
        assert s1.f = "1111";
        assert s2.g = "1011";
        assert arr(1).g = "1111";
        assert w = "1111";
        wait;
    end process;
end architecture;

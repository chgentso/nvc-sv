entity portelem1 is
end entity;

architecture test of portelem1 is
    type rec_t is record
        v : bit_vector(1 downto 0);
        c : character;
    end record;

    type rec_array is array (natural range <>) of rec_t;

    type rec2_t is record
        a : bit_vector(1 downto 0);
        b : bit_vector;
    end record;

    type vec_array is array (natural range <>) of bit_vector(0 to 1);

    signal y : bit_vector(0 to 1) := "10";
    signal x : bit_vector(0 to 2) := "110";
begin

    -- Individual association of subelements of elements and fields of
    -- ports whose subtype is not fully constrained
    b1: block is
        port (m : rec_array; p : rec2_t; q : vec_array);
        port map (m(0).v => "01", m(0).c => 'A', m(1).v => y, m(1).c => 'V',
                  p.a(1) => '1', p.a(0) => '0', p.b => x,
                  q(3)(0) => '1', q(3)(1) => '0', q(4) => "11");
    begin
        check: process is
        begin
            assert m'length = 2;
            assert m(0).v = "01";
            assert m(0).c = 'A';
            assert m(1).v = "10";
            assert m(1).c = 'V';
            assert p.a = "10";
            assert p.b = "110";
            assert q'left = 3;
            assert q'right = 4;
            assert q(3) = "10";
            assert q(4) = "11";
            wait;
        end process;
    end block;

end architecture;

entity sigassoc1 is
end entity;

architecture test of sigassoc1 is
    type vec_t is array (natural range <>) of bit;

    procedure asgn (signal o : out vec_t(1 downto 0); a1, a0 : in bit) is
    begin
        o <= a1 & a0;
    end procedure;

    signal a, b : bit;
begin
    process is
    begin
        asgn (o(1) => a, o(0) => b, a1 => '1', a0 => '0');
        wait for 0 ns;
        assert a = '1' and b = '0';
        wait;
    end process;
end architecture;

package nullrange1_pkg is
    type sub_rec_t is record
        arg1 : bit_vector;
        arg2 : bit_vector;
    end record;
    type rec_t is record
        sub : sub_rec_t;
    end record;
end package;

-------------------------------------------------------------------------------

use work.nullrange1_pkg.all;

entity nullrange1 is
end entity;

architecture test of nullrange1 is
    constant W1 : positive := 4;
    constant W2 : natural := 0;

    function zeros (size : natural) return bit_vector is
        variable v : bit_vector(size - 1 downto 0);
    begin
        v := (others => '0');
        return v;
    end function;

    signal r1 : rec_t(sub(arg1(W1 - 1 downto 0), arg2(W2 - 1 downto 0)));
    signal r2 : rec_t(sub(arg1(W1 - 1 downto 0), arg2(W1 - 1 downto 0)));
    signal t  : bit_vector(W1 - 1 downto 0) := "1010";
begin

    -- Element with a null range constraint and an unconstrained function
    -- result
    r1.sub <= ( arg1 => t, arg2 => zeros(W2) );
    r2.sub <= ( arg1 => t, arg2 => zeros(W1) );

    check: process is
    begin
        wait for 1 ns;
        assert r1.sub.arg1 = "1010";
        assert r1.sub.arg2'length = 0;
        assert r1.sub.arg2'left = -1;
        assert r1.sub.arg2'right = 0;
        assert r2.sub.arg2 = "0000";
        assert r2.sub.arg2'left = 3;
        wait;
    end process;

end architecture;

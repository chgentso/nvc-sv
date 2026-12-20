-- Individual association of several elements of a signal parameter of
-- array type (constrained, unconstrained, in/out/inout, concurrent and
-- sequential procedure calls, and function call)
entity sigassoc2 is
end entity;

architecture test of sigassoc2 is
    type vec_t is array (natural range <>) of bit;

    procedure drive_vec (signal dst : out bit_vector; v : in bit_vector) is
    begin
        dst <= v;
    end procedure;

    procedure drive_later (signal dst : out bit_vector; v : in bit_vector) is
    begin
        wait for 1 ns;
        dst <= v after 1 ns;
    end procedure;

    procedure drive_fixed (signal o : out vec_t(1 downto 0); a1, a0 : in bit) is
    begin
        o <= a1 & a0;
    end procedure;

    procedure toggle_io (signal s : inout bit_vector) is
    begin
        s <= not s;
    end procedure;

    function all_and (signal s : bit_vector) return bit is
        variable res : bit := '1';
    begin
        for i in s'range loop
            res := res and s(i);
        end loop;
        return res;
    end function;

    signal c1, c0 : bit := '0';
    signal s1, s0 : bit := '0';
    signal f1, f0 : bit := '0';
    signal i1, i0 : bit := '1';
    signal io1 : bit := '1';
    signal io0 : bit := '0';
    signal and_out : bit := '0';
begin
    -- Concurrent procedure call with unconstrained out signal parameter
    -- Named choices 1 and 0 form index range 0 to 1, so c0 gets '0', c1 gets '1'
    drive_vec (dst(1) => c1, dst(0) => c0, v => "01");

    -- Concurrent function call with unconstrained in signal parameter
    and_out <= all_and (s(1) => i1, s(0) => i0);

    check: process is
    begin
        -- Sequential call to constrained downto signal parameter
        drive_fixed (o(1) => f1, o(0) => f0, a1 => '1', a0 => '0');

        -- Sequential call with wait and delayed assignment (no extra delta)
        drive_later (dst(1) => s1, dst(0) => s0, v => "01");
        wait for 1 ns;
        assert s1 = '1' and s0 = '0' report "s mismatch";
        assert c1 = '1' and c0 = '0' report "c mismatch";
        assert f1 = '1' and f0 = '0' report "f mismatch";
        assert and_out = '1' report "and_out mismatch (1)";

        i0 <= '0';
        wait for 0 ns;
        wait for 0 ns;
        assert and_out = '0' report "and_out mismatch (0)";

        -- Inout signal parameter
        toggle_io (s(1) => io1, s(0) => io0);
        wait for 0 ns;
        wait for 0 ns;
        assert io1 = '0' and io0 = '1' report "io mismatch";

        wait;
    end process;
end architecture;

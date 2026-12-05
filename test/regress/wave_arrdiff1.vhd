entity wave_arrdiff1 is
end entity;

architecture test of wave_arrdiff1 is
    -- Only the elements of an array which changed are written to the dump
    type state_t is (idle, busy, done);
    type arr_t is array (0 to 3) of state_t;
    type iarr_t is array (0 to 3) of integer range 0 to 255;
    signal s : arr_t := (others => idle);
    signal n : iarr_t := (others => 0);
begin
    process is
    begin
        wait for 1 ns;
        s(1) <= busy;
        n(2) <= 5;
        wait for 1 ns;
        s(3) <= done;
        wait for 1 ns;
        s(1) <= done;
        n(0) <= 1;
        wait;
    end process;
end architecture;

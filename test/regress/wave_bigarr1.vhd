entity wave_bigarr1 is
end entity;

architecture test of wave_bigarr1 is
    -- Dumping an array used to build a temporary of one word per element
    -- on the stack, which a million elements overflow
    type mem_t is array (0 to 1048575) of integer range 0 to 255;
    signal mem : mem_t := (others => 0);
begin

    main: process is
    begin
        mem(3) <= 42;
        mem(1048575) <= 7 after 1 ns;
        wait for 2 ns;
        mem(3) <= 43;
        wait;
    end process;

end architecture;

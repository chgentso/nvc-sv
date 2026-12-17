entity fewcons is
end entity;

architecture test of fewcons is
    type int3d is array (natural range <>, natural range <>) of integer;
    constant c : int3d(1 to 3);         -- Error
begin
    process is
        variable v : int3d(1 to 2);     -- Error
    begin
        assert v'length = 2;
        assert c'length(2) = 2;
        wait;
    end process;
end architecture;

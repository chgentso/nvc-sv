entity bigexp is
end entity;

architecture test of bigexp is
    constant c1 : integer := 2#1#e5;            -- OK
    constant c2 : integer := 2#1#e992147483647;  -- Error
    constant c3 : integer := 16#F#e20;          -- Error
    constant c4 : integer := 0#1#e5;            -- Error
    constant c5 : integer := 8#0#e992147483647;  -- OK
begin
end architecture;

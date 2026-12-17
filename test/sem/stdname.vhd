entity std is                           -- Hides library STD
    generic ( g : integer := 2 );
    type t is range 0 to 10;
end entity;

architecture test of std is
    signal s : integer := g + 1;
    signal b : boolean := s > 1;
    constant c : t := t'high - 1;
begin
    s <= s * 2 after 1 ns;
end architecture;

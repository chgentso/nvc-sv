entity genidx is
    generic ( type i is (<>) );
end entity;

architecture test of genidx is
    type t is array (i range <>) of character;
    constant c1 : t := ('a', 'b', 'c');
    constant c2 : t := "abc";           -- Error
begin
end architecture;

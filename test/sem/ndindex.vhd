entity ndindex is
end entity;

architecture test of ndindex is
    type t1 is array (bit_vector range <>) of bit;      -- Error
    constant c1 : t1 := (0 => '1');
    constant c2 : t1 := "10";
    type t2 is array (real range <>) of character;      -- Error
    constant c3 : t2 := "ab";
    type t3 is array (missing range <>) of character;   -- Error
    signal s3 : t3(0 to 1);
begin
    assert s3 = "01";
end architecture;

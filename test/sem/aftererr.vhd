entity aftererr is
end entity;

architecture test of aftererr is
    type ptr is access bit_vector(0 to 3);
    type bva is array (natural range <>) of bit_vector;  -- Error
    function f return bva;
    function g return 5;                -- Error
    type small is range 1 to 5;
    type abase is array (small range <>) of boolean;
    subtype a1 is abase(small);
    type a2base is array (small) of a1;
    subtype a2 is a2base(abase);        -- Error
    type pt is protected
        procedure proc;
    end protected;
    type pt is protected body
        procedure proc is
        begin
        end procedure;
    end protected body;
    shared variable sv : pt;
begin
    process is
        variable v1 : ptr(0 to 3);      -- Error
        variable v2 : f'subtype;        -- Error
        constant k : bit_vector := g;
        variable v3 : a2;
        variable v4 : a1;
    begin
        v3(1 to 2) := v3(2 to 3);
        sv(1);                          -- Error
        wait;
    end process;
end architecture;

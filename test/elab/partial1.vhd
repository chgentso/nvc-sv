entity partial1 is
end entity;

architecture test of partial1 is
    type rec_t is record
        v : bit_vector;
        c : character;
    end record;

    type rec_array is array (natural range <>) of rec_t;

    signal y : bit_vector(0 to 1);
begin

    b1: block is
        port (m : rec_array(0 to 1));
        port map (m(0).v => "01", m(0).c => 'A',    -- Error
                  m(1).v => y, m(1).c => 'V');
    begin
    end block;

end architecture;

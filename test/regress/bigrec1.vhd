-- Fatal error during composite record signal initialisation must unwind
-- nested record/array scopes cleanly without tripping create_scope assertions
entity bigrec1 is
end entity;

architecture test of bigrec1 is
    type rec_t is record
        wide : bit_vector;
        empty : bit_vector;
    end record;

    signal s : rec_t(wide(2147483647 downto 0), empty(3 to 1));
begin
end architecture;

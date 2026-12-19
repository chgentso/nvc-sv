set -xe

nvc -a $TESTDIR/regress/vlog_cover_fsm.sv \
    -e --cover=fsm-state vlog_cover_fsm -r
nvc --cover-export --format=xml --relative=$TESTDIR/regress -o fsm.xml \
    vlog_cover_fsm.ncdb

# Enum FSM: u_enum_a visits E_IDLE, E_RUN, E_DONE (not E_ERR);
#           u_enum_b visits E_IDLE, E_RUN, E_ERR (not E_DONE).
grep -qE 'u_enum_a\..*BIN_STATE\.E_IDLE" data="[1-9]' fsm.xml
grep -qE 'u_enum_a\..*BIN_STATE\.E_RUN" data="[1-9]' fsm.xml
grep -qE 'u_enum_a\..*BIN_STATE\.E_DONE" data="[1-9]' fsm.xml
grep -qE 'u_enum_a\..*BIN_STATE\.E_ERR" data="0"' fsm.xml

grep -qE 'u_enum_b\..*BIN_STATE\.E_IDLE" data="[1-9]' fsm.xml
grep -qE 'u_enum_b\..*BIN_STATE\.E_RUN" data="[1-9]' fsm.xml
grep -qE 'u_enum_b\..*BIN_STATE\.E_ERR" data="[1-9]' fsm.xml
grep -qE 'u_enum_b\..*BIN_STATE\.E_DONE" data="0"' fsm.xml

# Localparam binary FSM: B_IDLE/B_WAIT/B_WORK hit, B_DEAD unhit.
grep -qE 'u_bin\..*BIN_STATE\.B_IDLE" data="[1-9]' fsm.xml
grep -qE 'u_bin\..*BIN_STATE\.B_WAIT" data="[1-9]' fsm.xml
grep -qE 'u_bin\..*BIN_STATE\.B_WORK" data="[1-9]' fsm.xml
grep -qE 'u_bin\..*BIN_STATE\.B_DEAD" data="0"' fsm.xml

# Localparam one-hot FSM (non-contiguous values 1,2,4,8): O_UNUSED unhit.
grep -qE 'u_oh\..*BIN_STATE\.O_IDLE" data="[1-9]' fsm.xml
grep -qE 'u_oh\..*BIN_STATE\.O_STEP" data="[1-9]' fsm.xml
grep -qE 'u_oh\..*BIN_STATE\.O_STOP" data="[1-9]' fsm.xml
grep -qE 'u_oh\..*BIN_STATE\.O_UNUSED" data="0"' fsm.xml

# HTML report generates cleanly and mentions FSM states.
nvc --cover-report -o html vlog_cover_fsm.ncdb
grep -qi 'FSM' html/index.html

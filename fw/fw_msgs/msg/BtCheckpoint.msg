# A behavior block's whole state (fw §6 M9 C1/C2, taps: trace): sent on /fw/tap/<box>/<block>/_checkpoint at
# activate, every checkpoint period, when the trace tap turns on, and after tapped data was dropped. It is the state
# after tick tick_seq (0: activate, all IDLE); a replay applies the BtTrace changes with a larger tick_seq.
# Per node (indexes BtTreeInfo.path): its status, its last result (IDLE: never ticked) and the tick that last ticked it
# (0: never). root_since: the tick from which the root has been RUNNING (0: it is not RUNNING).
uint8 IDLE=0
uint8 RUNNING=1
uint8 SUCCESS=2
uint8 FAILURE=3
uint8 SKIPPED=4
uint8 ACTIVATE=0
uint8 PERIOD=1
uint8 TAP_ON=2
uint8 RESYNC=3
uint64 tick_seq
int64 stamp      # the tick's stamp (activate: the time of activate), ROS clock in nanoseconds
uint8 reason
uint8[] status
uint8[] result
uint64[] last_tick
uint64 root_since

# One tick of a behavior block (fw §4.13, taps: trace): the nodes whose status changed, in order. node indexes
# BtTreeInfo.path; status values as fw::bt::Status. ticked: the nodes ticked in this tick (each once, in the order
# first ticked; a node returning SKIPPED was ticked), added in M9; older recordings lack it.
uint8 IDLE=0
uint8 RUNNING=1
uint8 SUCCESS=2
uint8 FAILURE=3
uint8 SKIPPED=4
uint64 tick_seq
int64 stamp      # the tick's stamp, ROS clock in nanoseconds
uint32[] node
uint8[] status
uint32[] ticked

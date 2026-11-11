# A behavior block's root completed (fw §4.13): its built-in output `status`, sent once per round, never while
# RUNNING. Values as fw::bt::Status (BehaviorTree.CPP's NodeStatus).
uint8 SUCCESS=2
uint8 FAILURE=3
uint8 result
uint64 tick_seq    # the tick that completed it (1, 2, ... since activate)
uint64 root_ticks  # ticks of this round, from IDLE to completion

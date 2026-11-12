// .msg definitions of fw's own types, for a recording whose schema came without its text (the recorder found no
// .msg, §6 M9 S1); copied from fw/fw_msgs/msg without comments: keep in step with it
export const BUILTIN_DEFINITIONS: Record<string, string> = {
  "fw_msgs/msg/BtTrace": "uint8 IDLE=0\nuint8 RUNNING=1\nuint8 SUCCESS=2\nuint8 FAILURE=3\nuint8 SKIPPED=4\nuint64 tick_seq\nint64 stamp\nuint32[] node\nuint8[] status\nuint32[] ticked",
  "fw_msgs/msg/BtCheckpoint": "uint8 IDLE=0\nuint8 RUNNING=1\nuint8 SUCCESS=2\nuint8 FAILURE=3\nuint8 SKIPPED=4\nuint8 ACTIVATE=0\nuint8 PERIOD=1\nuint8 TAP_ON=2\nuint8 RESYNC=3\nuint64 tick_seq\nint64 stamp\nuint8 reason\nuint8[] status\nuint8[] result\nuint64[] last_tick\nuint64 root_since",
  "fw_msgs/msg/BtTreeInfo": "string block\nstring tree\nstring sha256\nstring[] path\nstring[] kind\nint32[] parent",
  "fw_msgs/msg/BtStatus": "uint8 SUCCESS=2\nuint8 FAILURE=3\nuint8 result\nuint64 tick_seq\nuint64 root_ticks",
};

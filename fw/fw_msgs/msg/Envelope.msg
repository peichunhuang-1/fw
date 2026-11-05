# A cross-box message (fw §4.3): the fw envelope plus the content, serialized separately so that neither
# changes the other (the content's header is never rewritten). Field order is part of the wire format: the
# three 8-byte fields come first so that every RMW's CDR alignment gives the same layout.
int64 stamp      # envelope stamp, ROS clock in nanoseconds
uint64 seq       # per publisher, from 1; a gap means messages were lost on the way
uint64 run       # the sending process's run id: a new value means the sender was restarted
string type      # content type, e.g. sensor_msgs/msg/Image
uint8[] payload  # CDR of the content, with its encapsulation header

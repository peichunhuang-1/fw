# One cross-box output of a box: its data topic, whether it ended in the current round, and how many
# messages it sent (its last sequence number). Part of fw_msgs/msg/Flow.
string topic   # /_fw/<box>/<block>/<port>
bool ended
uint64 sent
uint64 run     # the sending process's run id, as in its envelopes
bool over_ros  # sent over DDS on its topic ; false: only through its shared memory ring
string ring    # its shared memory ring, empty when none

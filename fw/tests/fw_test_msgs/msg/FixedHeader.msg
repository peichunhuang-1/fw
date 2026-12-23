# header after fixed-size fields only: always at the same place, which is not the first
int32 a
float64[3] b
std_msgs/Header header
string tail

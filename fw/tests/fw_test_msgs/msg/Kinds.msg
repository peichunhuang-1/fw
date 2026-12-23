# every kind of field a message can have, in an order that needs padding
bool on
float64 wide
uint8 narrow
int16[3] three
bool[5] flags
uint32 between
bool[] switches
byte one_byte
char letter
string text
string<=8 short_text
uint64 big
string[2] two_texts
string[] texts
string<=4[<=3] few_texts
float32[] numbers
uint8[] bytes
uint8[] bytes_by_default [1, 2]
int32[] numbers_by_default [1, 2, 3]
string text_by_default "hello"
float64[<=4] few_numbers
builtin_interfaces/Time[] times
std_msgs/ColorRGBA[2] two_colors
std_msgs/ColorRGBA[] colors
std_msgs/Header[2] two_headers
std_msgs/Header[] headers
std_msgs/MultiArrayLayout layout
Gaps gaps
Gaps[2] two_gaps
Gaps[] many_gaps
Gaps[<=2] few_gaps
Switch[] more_switches
std_msgs/Empty nothing
std_msgs/Empty[] nothings
int8 last

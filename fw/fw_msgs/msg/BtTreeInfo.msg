# The tree a behavior block's BtTrace refers to (fw §4.13), sent at every activate: per node index, its instance
# path (SubTree nodes prefixed, e.g. approach/MoveTo), kind and parent (-1: the root).
string block
string tree      # the tree file, relative to graphs/
string sha256    # of its bytes
string[] path
string[] kind
int32[] parent

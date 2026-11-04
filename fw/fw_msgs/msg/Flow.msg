# The EOS state of a box's cross-box outputs (fw §4.3), on /fw/<box>/flow: the current state, not a history of
# events. Published (reliable, transient_local, depth 1) whenever it changes and at every activate (nothing
# ended): a receiver that starts later gets the sender's current state, never an earlier round's.
string box
FlowOutput[] outputs

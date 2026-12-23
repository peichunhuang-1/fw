------------------------------ MODULE lockstep ------------------------------
(***************************************************************************)
(* The lockstep of the simulator protocol, reset and start included        *)
(* (fw/docs/en/reference/sim-protocol.md), for the model checker TLC:      *)
(* fw/docker/check_model.sh tries every order in which it can happen.      *)
(*                                                                         *)
(* One world and two boxes. "sense" takes the world's sensor topic and     *)
(* sends what it makes of each message to "ctl" over a cross-box link;     *)
(* "ctl" answers each with a command to the world, and sends one more, its *)
(* stop value, when it stops. Messages of one topic arrive in order and    *)
(* none is lost; between two topics nothing is said about the order. The   *)
(* world may start over at any time, also when it has only just started.   *)
(*                                                                         *)
(* A message is the epoch and the step of the world it comes from. A box   *)
(* does not see the epoch of a message, only its time: the step stands for *)
(* that.                                                                   *)
(***************************************************************************)
EXTENDS Integers, Sequences

CONSTANTS Steps,   \* how far the world steps in an epoch
          Resets   \* how often it starts over

Boxes == {"sense", "ctl"}
None == [epoch |-> -1, k |-> -1, sent |-> 0]

VARIABLES
    \* The world: what it does, where it is, and what it counted in this epoch
    phase,      \* "running", or "resetting": it waits for the boxes to be ready
    epoch, k,
    sent,       \* sensor messages it published
    cmds,       \* commands that arrived
    heard,      \* the last done of each box
    answered,   \* the last ready of each box: what it sent the world in the epoch that ends, and its links' counts
    \* The topics, first in first out
    sensor, link, command,
    stepTopic,  \* the newest step a box has not looked at yet (transient_local, depth 1)
    control,    \* reset and start, per box
    done, ready,
    \* The boxes
    box,
    \* What must not happen, noted when it does
    wrong

world == <<phase, epoch, k, sent, cmds, heard, answered>>
topics == <<sensor, link, command, stepTopic, control, done, ready>>
vars == <<world, topics, box, wrong>>

Msg(e, n) == [epoch |-> e, k |-> n]

Init ==
    /\ phase = "running" /\ epoch = 0 /\ k = 0 /\ sent = 0 /\ cmds = 0
    /\ heard = [b \in Boxes |-> [epoch |-> -1, k |-> -1, in |-> 0, out |-> 0, cmds |-> 0]]
    /\ answered = [b \in Boxes |-> [epoch |-> -1, cmds |-> 0, in |-> 0, out |-> 0]]
    /\ sensor = <<>> /\ link = <<>> /\ command = <<>>
    /\ stepTopic = [b \in Boxes |-> [epoch |-> 0, k |-> 0, sent |-> 0]]
    /\ control = [b \in Boxes |-> <<>>] /\ done = [b \in Boxes |-> <<>>] /\ ready = [b \in Boxes |-> <<>>]
    /\ box = [b \in Boxes |-> [
           on |-> TRUE, epoch |-> 0,
           step |-> None,       \* the step it works on
           time |-> 0,          \* its clock
           arrived |-> 0,       \* messages that came on its input, since it was configured
           out |-> 0,           \* messages it sent, since then
           arrived0 |-> 0,      \* the two counts where those of this epoch begin
           out0 |-> 0,
           todo |-> <<>>,       \* received, not handled yet
           said |-> [epoch |-> -1, k |-> -1, in |-> 0, out |-> 0],  \* its last done
           \* the reset it stopped for: what the world had sent it, and what it had sent the world
           reset |-> [epoch |-> -1, sent |-> 0, cmds |-> 0],
           told |-> [epoch |-> -1, in |-> 0, out |-> 0]]]           \* its last ready
    /\ wrong = {}

Range(s) == {s[i] : i \in 1..Len(s)}
OnTheWay == Range(sensor) \cup Range(link) \cup Range(command) \cup Range(box["sense"].todo) \cup Range(box["ctl"].todo)

-----------------------------------------------------------------------------
(* The world *)

\* It steps once every box has done the last one and nothing of it is on its way
Step ==
    /\ phase = "running" /\ k < Steps
    /\ \A b \in Boxes : heard[b].epoch = epoch /\ heard[b].k = k
    /\ heard["ctl"].in >= heard["sense"].out
    /\ cmds >= heard["ctl"].cmds
    /\ k' = k + 1 /\ sent' = sent + 1
    /\ sensor' = Append(sensor, Msg(epoch, k'))
    /\ stepTopic' = [b \in Boxes |-> [epoch |-> epoch, k |-> k', sent |-> sent']]
    /\ wrong' = wrong \cup (IF \E m \in OnTheWay : m.epoch = epoch THEN {"the world stepped ahead of a message"} ELSE {})
    /\ UNCHANGED <<phase, epoch, cmds, heard, answered, link, command, control, done, ready, box>>

Reset ==
    /\ phase = "running" /\ epoch < Resets
    /\ phase' = "resetting"
    /\ control' = [b \in Boxes |-> Append(control[b], [op |-> "reset", epoch |-> epoch + 1, sent |-> sent])]
    /\ UNCHANGED <<epoch, k, sent, cmds, heard, answered, sensor, link, command, stepTopic, done, ready, box, wrong>>

\* Every box is ready, and what they sent the world and each other in the epoch that ends has come: the new epoch begins
\* with step 0
Start ==
    /\ phase = "resetting"
    /\ \A b \in Boxes : answered[b].epoch = epoch + 1
    /\ cmds >= answered["ctl"].cmds
    /\ answered["ctl"].in >= answered["sense"].out
    /\ phase' = "running" /\ epoch' = epoch + 1 /\ k' = 0 /\ sent' = 0 /\ cmds' = 0
    /\ control' = [b \in Boxes |-> Append(control[b], [op |-> "start", epoch |-> epoch', sent |-> 0])]
    /\ stepTopic' = [b \in Boxes |-> [epoch |-> epoch', k |-> 0, sent |-> 0]]
    /\ UNCHANGED <<heard, answered, sensor, link, command, done, ready, box, wrong>>

TakeCommand ==
    /\ command # <<>>
    /\ command' = Tail(command) /\ cmds' = cmds + 1
    /\ wrong' = wrong \cup (IF Head(command).epoch # epoch THEN {"a command acted in another epoch"} ELSE {})
    /\ UNCHANGED <<phase, epoch, k, sent, heard, answered, sensor, link, stepTopic, control, done, ready, box>>

TakeDone(b) ==
    /\ done[b] # <<>>
    /\ done' = [done EXCEPT ![b] = Tail(@)]
    /\ heard' = [heard EXCEPT ![b] = Head(done[b])]
    /\ UNCHANGED <<phase, epoch, k, sent, cmds, answered, sensor, link, command, stepTopic, control, ready, box, wrong>>

TakeReady(b) ==
    /\ ready[b] # <<>>
    /\ ready' = [ready EXCEPT ![b] = Tail(@)]
    /\ answered' = [answered EXCEPT ![b] = Head(ready[b])]
    /\ UNCHANGED <<phase, epoch, k, sent, cmds, heard, sensor, link, command, stepTopic, control, done, box, wrong>>

-----------------------------------------------------------------------------
(* A box *)

Input(b) == IF b = "sense" THEN sensor ELSE link
Without(b) == IF b = "sense" THEN sensor' = Tail(sensor) /\ UNCHANGED link ELSE link' = Tail(link) /\ UNCHANGED sensor

\* A message reaches the box; while it is stopped it is turned away, and counted all the same
Arrive(b) ==
    LET m == Head(Input(b)) IN
    /\ Input(b) # <<>>
    /\ Without(b)
    /\ box' = [box EXCEPT ![b].arrived = @ + 1, ![b].todo = IF box[b].on THEN Append(@, m) ELSE @]
    /\ wrong' = wrong
         \cup (IF box[b].on /\ m.epoch # box[b].epoch THEN {"a box took a message of another epoch"} ELSE {})
         \cup (IF ~box[b].on /\ m.epoch = epoch /\ phase = "running"
               THEN {"a box turned away a message of the epoch that runs"} ELSE {})
    /\ UNCHANGED <<world, command, stepTopic, control, done, ready>>

\* What a box sends for the messages ms
Send(b, ms) ==
    IF b = "sense" THEN link' = link \o ms /\ UNCHANGED command ELSE command' = command \o ms /\ UNCHANGED link

Handle(b) ==
    /\ box[b].todo # <<>>
    /\ Send(b, <<Head(box[b].todo)>>)
    /\ box' = [box EXCEPT ![b].todo = Tail(@), ![b].out = @ + 1]
    /\ UNCHANGED <<world, sensor, stepTopic, control, done, ready, wrong>>

LookAtStep(b) ==
    LET s == stepTopic[b] IN
    /\ box[b].on /\ s.epoch = box[b].epoch /\ s # box[b].step
    /\ box' = [box EXCEPT ![b].step = s]
    /\ UNCHANGED <<world, topics, wrong>>

\* All the world sent it in this epoch has come (only "sense" takes a topic of the world)
AllCame(b, n) == b = "sense" => box[b].arrived - box[b].arrived0 >= n

\* The step's data has come: the box's clock moves to the step
Advance(b) ==
    /\ box[b].on /\ box[b].step.epoch = box[b].epoch /\ box[b].time # box[b].step.k
    /\ AllCame(b, box[b].step.sent)
    /\ box' = [box EXCEPT ![b].time = box[b].step.k]
    /\ UNCHANGED <<world, topics, wrong>>

\* Nothing is left to do: done, and once more when what crossed the box's boundary changed. Its counts are of the moment
\* when nothing was left to do (Container::settled_counts): a message counted after it would not have been handled
SayDone(b) ==
    LET s == box[b].step
        now == [epoch |-> s.epoch, k |-> s.k, in |-> box[b].arrived, out |-> box[b].out]
    IN /\ box[b].on /\ s.epoch = box[b].epoch /\ box[b].time = s.k /\ box[b].todo = <<>>
       /\ AllCame(b, s.sent)
       /\ box[b].said # now
       /\ box' = [box EXCEPT ![b].said = now]
       /\ done' = [done EXCEPT ![b] = Append(@, [epoch |-> s.epoch, k |-> s.k, in |-> now.in, out |-> now.out,
                                                 cmds |-> now.out - box[b].out0])]
       /\ UNCHANGED <<world, sensor, link, command, stepTopic, control, ready, wrong>>

\* A reset: it finishes what it has received and sends its stop value. What it sends from now on is the next epoch's
Stop(b) ==
    LET ms == box[b].todo \o (IF b = "ctl" THEN <<Msg(box[b].epoch, box[b].time)>> ELSE <<>>)
        sentAll == box[b].out + Len(ms)
        r == Head(control[b])
    IN /\ control[b] # <<>> /\ r.op = "reset"
       /\ control' = [control EXCEPT ![b] = Tail(@)]
       /\ Send(b, ms)
       /\ box' = [box EXCEPT ![b].on = FALSE, ![b].todo = <<>>, ![b].out = sentAll, ![b].out0 = sentAll,
                             ![b].reset = [epoch |-> r.epoch, sent |-> r.sent, cmds |-> sentAll - box[b].out0]]
       /\ UNCHANGED <<world, sensor, stepTopic, done, ready, wrong>>

\* Ready, once all the world sent it has come, so none of it comes in the next epoch; and once more when its link's
\* count changed
SayReady(b) ==
    LET r == box[b].reset
        first == box[b].told.epoch # r.epoch
        now == [epoch |-> r.epoch, in |-> box[b].arrived, out |-> box[b].out]
    IN /\ ~box[b].on /\ box[b].told # now
       /\ first => AllCame(b, r.sent)
       /\ box' = [box EXCEPT ![b].told = now, ![b].epoch = r.epoch,
                             ![b].arrived0 = IF first THEN box[b].arrived ELSE @]
       /\ ready' = [ready EXCEPT ![b] = Append(@, [epoch |-> r.epoch, cmds |-> r.cmds, in |-> now.in, out |-> now.out])]
       /\ UNCHANGED <<world, sensor, link, command, stepTopic, control, done, wrong>>

\* A block of "ctl" may send a command as the box starts, before it has seen the epoch's first step
StartAgain(b) ==
    /\ control[b] # <<>> /\ Head(control[b]).op = "start"
    /\ control' = [control EXCEPT ![b] = Tail(@)]
    /\ \E early \in IF b = "ctl" THEN {<<>>, <<Msg(box[b].epoch, 0)>>} ELSE {<<>>} :
         /\ command' = command \o early
         /\ box' = [box EXCEPT ![b].on = TRUE, ![b].step = None, ![b].out = @ + Len(early)]
    /\ UNCHANGED <<world, sensor, link, stepTopic, done, ready, wrong>>

-----------------------------------------------------------------------------
Progress ==
    \/ Step \/ Start \/ TakeCommand
    \/ \E b \in Boxes : \/ TakeDone(b) \/ TakeReady(b) \/ Arrive(b) \/ Handle(b) \/ LookAtStep(b) \/ Advance(b)
                        \/ SayDone(b) \/ Stop(b) \/ SayReady(b) \/ StartAgain(b)

Spec == Init /\ [][Progress \/ Reset]_vars /\ WF_vars(Progress)

(* The result does not depend on how fast anything runs: the world never steps while something of the epoch is on *)
(* its way or not handled, and nothing of one epoch is used in another                                           *)
NothingWrong == wrong = {}

(* However often it starts over, the world gets to its last step *)
GetsThere == <>[](k = Steps)

(* What a counterexample shows of each state *)
Short == [
    world |-> <<phase, epoch, k>>, sensor |-> sensor, link |-> link, command |-> command, wrong |-> wrong,
    boxes |-> [b \in Boxes |-> <<IF box[b].on THEN "on" ELSE "off", "epoch", box[b].epoch, "step", box[b].step.epoch, box[b].step.k,
                                "time", box[b].time, "arrived", box[b].arrived - box[b].arrived0, "todo", box[b].todo>>]]
=============================================================================

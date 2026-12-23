-------------------------------- MODULE ring --------------------------------
(***************************************************************************)
(* The buffers of the shared memory link (src/ros/shm_ring.cpp): which one *)
(* the writer may write into while readers hold others, for the model      *)
(* checker TLC (fw/docker/check_model.sh). Each access to memory the       *)
(* processes share is a step of its own, and the steps come in every order *)
(* there is. A reader may detach, attach again, and crash at any moment.   *)
(*                                                                         *)
(* The memory is sequentially consistent here. The code uses that order    *)
(* where the writer and a reader each write and then read what the other   *)
(* wrote (seq, holds); elsewhere a store releases what the load of it      *)
(* acquires.                                                               *)
(***************************************************************************)
EXTENDS Integers, FiniteSets, TLC

CONSTANTS Readers,
          Depth,      \* the queue length of the connection
          MostHeld,   \* how many messages a reader holds before it copies the next one out
          Messages,   \* how many are written
          Crashes     \* how often a reader crashes

None == -1
Buffers == 0 .. Depth + Cardinality(Readers) * (MostHeld + 1)
Min(a, b) == IF a < b THEN a ELSE b
Max(a, b) == IF a > b THEN a ELSE b

VARIABLES
    \* Shared: Writer::Control and Writer::Data
    written, where, seq, attached, cursor, holds,
    content,    \* the message whose bytes a buffer has; None while they are written
    \* The writer: what it does, and what it noted for itself
    writer, note,
    reader,     \* what each reader does
    mine,       \* the messages it holds: buffer and number
    crashes,
    wrong       \* what must not happen, noted when it does

shared == <<written, where, seq, attached, cursor, holds, content>>
vars == <<shared, writer, note, reader, mine, crashes, wrong>>

Init ==
    /\ written = 0 /\ where = [i \in 0..Depth - 1 |-> 0] /\ seq = [b \in Buffers |-> 0]
    /\ attached = [r \in Readers |-> FALSE] /\ cursor = [r \in Readers |-> 0]
    /\ holds = [r \in Readers |-> [b \in Buffers |-> 0]]
    /\ content = [b \in Buffers |-> None]
    /\ writer = [at |-> "start", wanted |-> 0, left |-> {}, b |-> 0]
    /\ note = [b \in Buffers |-> None]
    \* since: an older message than the last one when it attached is not promised to it
    /\ reader = [r \in Readers |-> [at |-> "off", next |-> 0, k |-> 0, b |-> 0, there |-> FALSE, since |-> 0,
                                    crashed |-> FALSE]]
    /\ mine = [r \in Readers |-> {}]
    /\ crashes = 0 /\ wrong = {}

-----------------------------------------------------------------------------
(* The writer: reserve() and commit() of message `written` *)

StartMessage ==
    /\ writer.at = "start" /\ written < Messages
    /\ writer' = [at |-> "readers", wanted |-> written, left |-> Readers, b |-> 0]
    /\ UNCHANGED <<shared, note, reader, mine, crashes, wrong>>

\* first_wanted()
LookIfAttached(r) ==
    /\ writer.at = "readers" /\ r \in writer.left
    /\ writer' = IF attached[r] THEN [writer EXCEPT !.at = "cursor", !.left = {r} \cup @]
                 ELSE [writer EXCEPT !.left = @ \ {r}]
    /\ UNCHANGED <<shared, note, reader, mine, crashes, wrong>>
LookAtCursor(r) ==
    /\ writer.at = "cursor" /\ r \in writer.left /\ attached[r]
    /\ writer' = [writer EXCEPT !.at = "readers", !.left = @ \ {r}, !.wanted = Min(@, cursor[r])]
    /\ UNCHANGED <<shared, note, reader, mine, crashes, wrong>>
KnowsWanted ==
    /\ writer.at = "readers" /\ writer.left = {}
    /\ writer' = [writer EXCEPT !.at = "buffer", !.wanted = Max(@, written - Depth + 1)]
    /\ UNCHANGED <<shared, note, reader, mine, crashes, wrong>>

\* take_over(): not the last message, nor one a reader wants; then its number, then who holds it
TakeOver ==
    /\ writer.at = "buffer" /\ writer.b \in Buffers
    /\ LET b == writer.b IN
       IF note[b] # None /\ (note[b] + 1 = written \/ note[b] >= writer.wanted)
       THEN /\ writer' = [writer EXCEPT !.b = @ + 1]
            /\ UNCHANGED seq
       ELSE /\ seq' = [seq EXCEPT ![b] = 2 * written + 1]
            /\ writer' = [writer EXCEPT !.at = "held", !.left = Readers]
    /\ UNCHANGED <<written, where, attached, cursor, holds, content, note, reader, mine, crashes, wrong>>
LookIfHeld(r) ==
    /\ writer.at = "held" /\ r \in writer.left
    /\ writer' = IF holds[r][writer.b] > 0 THEN [writer EXCEPT !.at = "buffer", !.b = @ + 1]
                 ELSE [writer EXCEPT !.left = @ \ {r}]
    /\ UNCHANGED <<shared, note, reader, mine, crashes, wrong>>
BeginWriting ==
    /\ writer.at = "held" /\ writer.left = {}
    /\ note' = [note EXCEPT ![writer.b] = None]
    /\ content' = [content EXCEPT ![writer.b] = None]
    /\ writer' = [writer EXCEPT !.at = "written"]
    /\ UNCHANGED <<written, where, seq, attached, cursor, holds, reader, mine, crashes, wrong>>

CommitSeq ==
    /\ writer.at = "written"
    /\ content' = [content EXCEPT ![writer.b] = written]
    /\ note' = [note EXCEPT ![writer.b] = written]
    /\ seq' = [seq EXCEPT ![writer.b] = 2 * written + 2]
    /\ writer' = [writer EXCEPT !.at = "where"]
    /\ UNCHANGED <<written, where, attached, cursor, holds, reader, mine, crashes, wrong>>
CommitWhere ==
    /\ writer.at = "where"
    /\ where' = [where EXCEPT ![written % Depth] = writer.b]
    /\ writer' = [writer EXCEPT !.at = "count"]
    /\ UNCHANGED <<written, seq, attached, cursor, holds, content, note, reader, mine, crashes, wrong>>
CommitCount ==
    /\ writer.at = "count"
    /\ written' = written + 1
    /\ writer' = [writer EXCEPT !.at = "start"]
    /\ UNCHANGED <<where, seq, attached, cursor, holds, content, note, reader, mine, crashes, wrong>>

Writer ==
    \/ StartMessage \/ KnowsWanted \/ TakeOver \/ BeginWriting \/ CommitSeq \/ CommitWhere \/ CommitCount
    \/ \E r \in Readers : LookIfAttached(r) \/ LookAtCursor(r) \/ LookIfHeld(r)

-----------------------------------------------------------------------------
(* A reader *)

Set(r, x) == reader' = [reader EXCEPT ![r] = x]

\* The constructor: at the last message or at the next one; after a crash, what it held is let go
Attach(r) ==
    /\ reader[r].at = "off"
    /\ \E from \in {written, Max(written - 1, 0)} : Set(r, [reader[r] EXCEPT !.at = "cursor", !.next = from])
    /\ holds' = IF reader[r].crashed THEN [holds EXCEPT ![r] = [b \in Buffers |-> 0]] ELSE holds
    /\ UNCHANGED <<written, where, seq, attached, cursor, content, writer, note, mine, crashes, wrong>>
AttachCursor(r) ==
    /\ reader[r].at = "cursor"
    /\ cursor' = [cursor EXCEPT ![r] = reader[r].next]
    /\ Set(r, [reader[r] EXCEPT !.at = "attach"])
    /\ UNCHANGED <<written, where, seq, attached, holds, content, writer, note, mine, crashes, wrong>>
Attached(r) ==
    /\ reader[r].at = "attach"
    /\ attached' = [attached EXCEPT ![r] = TRUE]
    /\ Set(r, [reader[r] EXCEPT !.at = "idle", !.since = Max(written - 1, 0), !.crashed = FALSE])
    /\ UNCHANGED <<written, where, seq, cursor, holds, content, writer, note, mine, crashes, wrong>>
Detach(r) ==
    /\ reader[r].at = "idle"
    /\ attached' = [attached EXCEPT ![r] = FALSE]
    /\ Set(r, [reader[r] EXCEPT !.at = "off"])
    /\ UNCHANGED <<written, where, seq, cursor, holds, content, writer, note, mine, crashes, wrong>>

\* take(): which message, where it is, hold it, look at its number, say that it was taken
Next1(r) ==
    LET k == Max(reader[r].next, written - Depth) IN
    /\ reader[r].at = "idle" /\ reader[r].next < written
    /\ Set(r, [reader[r] EXCEPT !.at = "where", !.k = k, !.next = k + 1])
    /\ UNCHANGED <<shared, writer, note, mine, crashes, wrong>>
Where(r) ==
    /\ reader[r].at = "where"
    /\ Set(r, [reader[r] EXCEPT !.at = "hold", !.b = where[reader[r].k % Depth]])
    /\ UNCHANGED <<shared, writer, note, mine, crashes, wrong>>
Hold(r) ==
    /\ reader[r].at = "hold"
    /\ holds' = [holds EXCEPT ![r][reader[r].b] = @ + 1]
    /\ Set(r, [reader[r] EXCEPT !.at = "look"])
    /\ UNCHANGED <<written, where, seq, attached, cursor, content, writer, note, mine, crashes, wrong>>
Look(r) ==
    LET k == reader[r].k
        there == seq[reader[r].b] = 2 * k + 2
        \* It lagged by the queue length, or was not attached yet when the message was overwritten
        lost_is_right == k + Depth <= written \/ k < reader[r].since
    IN
    /\ reader[r].at = "look"
    /\ Set(r, [reader[r] EXCEPT !.at = "say", !.there = there])
    /\ wrong' = wrong \cup (IF there \/ lost_is_right THEN {} ELSE {"a message was lost that the queue has room for"})
    /\ UNCHANGED <<shared, writer, note, mine, crashes>>
\* A box that attached again may take a message that it still holds
Another(r) ==
    LET m(n) == [b |-> reader[r].b, k |-> reader[r].k, n |-> n]
    IN m(CHOOSE n \in 0..MostHeld : m(n) \notin mine[r] /\ \A i \in 0..n - 1 : m(i) \in mine[r])
Say(r) ==
    /\ reader[r].at = "say"
    /\ cursor' = [cursor EXCEPT ![r] = reader[r].next]
    /\ IF reader[r].there /\ Cardinality(mine[r]) < MostHeld
       THEN /\ mine' = [mine EXCEPT ![r] = @ \cup {Another(r)}]
            /\ Set(r, [reader[r] EXCEPT !.at = "idle"])
       ELSE /\ Set(r, [reader[r] EXCEPT !.at = "let go"])  \* at once, or once it copied the message
            /\ UNCHANGED mine
    /\ UNCHANGED <<written, where, seq, attached, holds, content, writer, note, crashes, wrong>>
LetGo(r) ==
    /\ reader[r].at = "let go"
    /\ holds' = [holds EXCEPT ![r][reader[r].b] = @ - 1]
    /\ Set(r, [reader[r] EXCEPT !.at = "idle"])
    /\ UNCHANGED <<written, where, seq, attached, cursor, content, writer, note, mine, crashes, wrong>>

\* The box is done with a message, whatever its reader does meanwhile
Done(r) ==
    /\ \E m \in mine[r] :
        /\ mine' = [mine EXCEPT ![r] = @ \ {m}]
        /\ holds' = [holds EXCEPT ![r][m.b] = @ - 1]
    /\ UNCHANGED <<written, where, seq, attached, cursor, content, writer, note, reader, crashes, wrong>>
Crash(r) ==
    /\ crashes < Crashes /\ reader[r].at # "off"
    /\ crashes' = crashes + 1
    /\ mine' = [mine EXCEPT ![r] = {}]
    /\ Set(r, [reader[r] EXCEPT !.at = "off", !.crashed = TRUE])
    /\ UNCHANGED <<shared, writer, note, wrong>>

Reader(r) ==
    \/ Attach(r) \/ AttachCursor(r) \/ Attached(r) \/ Detach(r)
    \/ Next1(r) \/ Where(r) \/ Hold(r) \/ Look(r) \/ Say(r) \/ LetGo(r) \/ Done(r) \/ Crash(r)

Next == Writer \/ \E r \in Readers : Reader(r)
Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------

NothingWrong == wrong = {}
\* What a reader holds, or copies, is the message it took
Whole == \A r \in Readers :
    /\ \A m \in mine[r] : content[m.b] = m.k
    /\ reader[r].at = "let go" /\ reader[r].there => content[reader[r].b] = reader[r].k
\* The writer never waits: one of the buffers can always be written to
RoomForOne == writer.b \in Buffers

Alike == Permutations(Readers)
=============================================================================

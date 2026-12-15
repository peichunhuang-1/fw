# Tutorial chapter B3 in this project

**Goal.** Follow the tutorial chapter "B3. The wheel loop" (`docs/en/example/b3-wheel-loop.md`, and the pages it
links) in this VS Code, as its reader would.

**Start.** The project `diffbot_fw` in VS Code, as chapter B2 leaves it: the robot's description, the device `Motors` with the bench model, the graph `drive` with `truth` and `motors`, built. You are in the environment the chapter's dev container gives.

**Done when.** You reached what the chapter says you should see at its end. Note every step where the chapter and
the screen did not agree.

**Limits.** About 250 actions.

**Lab.** `ui-lab/lab.sh up --start diffbot_fw@b2`

**Answer.** `diffbot_fw@b3` (`params/*.hpp` from `fw scaffold` differ from the answer's in comments, `DESC` and `RANGE`, as in B2: not a finding when their fields and defaults are the same; the gains in `config/*.yaml` are the chapter's.)

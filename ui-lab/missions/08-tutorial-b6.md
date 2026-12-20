# Tutorial chapter B6 in this project

**Goal.** Follow the tutorial chapter "B6. Putting the system together" (`docs/en/example/b6-system.md`, and the pages it
links) in this VS Code, as its reader would.

**Start.** The project `diffbot_fw` in VS Code, as chapter B5 leaves it: the graphs `drive` and `diffbot` with the sub-graph `controller`, built. `orb_slam3_fw` is installed (its `.deb`), as the chapter asks. You are in the environment the chapter's dev container gives.

**Done when.** You reached what the chapter says you should see at its end. Note every step where the chapter and
the screen did not agree.

**Limits.** About 150 actions.

**Lab.** `ui-lab/lab.sh up --start diffbot_fw@b5 --deb orb_slam3_fw`

**Answer.** `diffbot_fw@b6` (the `systems/` graph's layout file is the editor's own; `config/slam.yaml` is what B6.3's **Create or Open Config Overrides…** writes, with the chapter's two values uncommented. The chapter ends at `fw check` (the test world's images cannot be tracked): `real target` errors of `slam__orb_extractor`'s sync inputs and the lockstep note are what B6.4 shows, not findings.)

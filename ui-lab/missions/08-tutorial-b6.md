# Tutorial chapter B6 in this project

**Goal.** Follow the tutorial chapter "B6. Putting the system together" (`docs/en/example/b6-system.md`, and the pages it
links) in this VS Code, as its reader would.

**Start.** The project `diffbot_fw` in VS Code, as chapter B5 leaves it: the graphs `drive` and `diffbot` with the sub-graph `controller`, built. `orb_slam3_fw` is installed (its `.deb`), as the chapter asks. You are in the environment the chapter's dev container gives.

B6.3 says the contents of `config/stereo_rig.yaml` are in the example's file, which this VS Code does not have:
write this file as `config/stereo_rig.yaml` yourself (it is the example's file, as it is):

```yaml
# The diffbot's stereo pair and IMU for ORB-SLAM3 (orb_slam3_fw's stereo_rig block): where each sits on base_link
# (robots/diffbot/urdf/diffbot.urdf), and the IMU's noise. Camera frames look along z (x right, y down): from
# base_link (x forward, z up) that is roll -90, yaw -90.
body_frame: base_link
imu_frame: imu_link
left_x: 0.18
left_y: 0.055
left_z: 0.15
left_roll: -90.0
left_yaw: -90.0
right_x: 0.18
right_y: -0.055
right_z: 0.15
right_roll: -90.0
right_yaw: -90.0
imu_z: 0.13
```

**Done when.** You reached what the chapter says you should see at its end. Note every step where the chapter and
the screen did not agree.

**Limits.** About 150 actions.

**Lab.** `ui-lab/lab.sh up --start diffbot_fw@b5 --deb <orb_slam3_fw's .deb>`

**Answer.** `diffbot_fw@b6` (the `systems/` graph's layout file is the editor's own. The chapter ends at `fw check` (the test world's images cannot be tracked): `real target` errors of `slam__orb_extractor`'s sync inputs and the lockstep note are what B6.4 shows, not findings.)

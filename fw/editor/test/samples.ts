// What the tests give as a box's statistics: everything a box sends (src/stats_json.cpp), empty but for what a test says.
import type { BoxStatsJson } from "../shared/live_stats";

export const boxStats = (over: Partial<BoxStatsJson> = {}): BoxStatsJson => ({
  ports: [],
  remote_in: [],
  remote_out: [],
  outputs: [],
  handlers: [],
  calls: [],
  health: [],
  taps: [],
  resources: [],
  trees: [],
  actuators: [],
  devices: [],
  groups: [],
  ros_in: [],
  ros_out: [],
  ros_services: [],
  ...over,
});

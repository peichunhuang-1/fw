// Which panels a topic's type opens; the page uses it too
import type { PanelKind } from "../protocol";

const IMAGE_TYPES = ["sensor_msgs/msg/Image", "sensor_msgs/msg/CompressedImage"];
const CLOUD_TYPES = ["sensor_msgs/msg/PointCloud2"];

// A ROS 1 style name (sensor_msgs/Image) as ROS 2's
export const norm = (type: string) => type.replace(/^(\w+)\/(\w+)$/, "$1/msg/$2");

// Message always; image, cloud by type. A plot comes from a field of the message tree.
export function kindsFor(type: string): PanelKind[] {
  const t = norm(type);
  return [
    "message",
    ...(IMAGE_TYPES.includes(t) ? ["image" as const] : []),
    ...(CLOUD_TYPES.includes(t) ? ["cloud" as const] : []),
  ];
}

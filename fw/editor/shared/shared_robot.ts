// Whether a robot is the shared one of its name, in the words of the robot node, its details and the list of Add robot…;
// empty: it is the shared one itself. state: fw robots diff's
export function sharedInWords(state: string, differences: number): string {
  switch (state) {
    case "shared":
      return "";
    case "same":
      return "same as the shared robot";
    case "different":
      return `${differences} difference${differences === 1 ? "" : "s"} from the shared robot`;
    case "not_shared":
      return "not shared yet";
    default:
      return "not compared with the shared robot";
  }
}

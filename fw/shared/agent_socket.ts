// Where fw_agent listens (§4.11): the same place as agent_socket_path in src/agent.cpp. Shared by the editor and the
// viewer, which each bundle it: $XDG_RUNTIME_DIR/fw/agent.sock, else /tmp/fw-<uid>/agent.sock.
import * as os from "node:os";
import * as path from "node:path";

export function agentSocketPath(env: NodeJS.ProcessEnv = process.env, uid: number = os.userInfo().uid): string {
  const dir = env.XDG_RUNTIME_DIR ? path.join(env.XDG_RUNTIME_DIR, "fw") : `/tmp/fw-${uid}`;
  return path.join(dir, "agent.sock");
}

// Where fw_agent listens: the same place as agent_socket_path in src/agent.cpp. Shared by the editor and the
// viewer, which each bundle it: $XDG_RUNTIME_DIR/fw/agent.sock, else /tmp/fw-<uid>/agent.sock.
import * as fs from "node:fs";
import * as path from "node:path";

// This process's uid. Not os.userInfo(): that looks the user up in /etc/passwd and throws when the uid has no entry
// there (a container started with `-u <uid>`), which stopped the viewer from activating at all.
const myUid = (): number => process.getuid?.() ?? 0;

export function agentSocketPath(env: NodeJS.ProcessEnv = process.env, uid: number = myUid()): string {
  const dir = env.XDG_RUNTIME_DIR ? path.join(env.XDG_RUNTIME_DIR, "fw") : `/tmp/fw-${uid}`;
  return path.join(dir, "agent.sock");
}

// As agent_dir_private in src/agent.cpp: /tmp/fw-<uid> is a name anyone can make first, and another user's folder
// there (or a link to one) would get our socket and log. Only a real folder of this user is used; one of ours that
// others may read is made private. `create` makes it when it is missing (the viewer only connects, so it does not).
// Undefined when it may be used, else why not.
export function agentDirProblem(socket: string, create: boolean, uid: number = myUid()): string | undefined {
  const dir = path.dirname(socket);
  try {
    if (create) fs.mkdirSync(dir, { recursive: true, mode: 0o700 });
    const st = fs.lstatSync(dir);
    if (!st.isDirectory() || st.uid !== uid) {
      return (
        `${dir} is not a folder of this user (another user may have made it): fw_agent's socket is not used there.` +
        " Remove it, or set XDG_RUNTIME_DIR to a folder of your own"
      );
    }
    if ((st.mode & 0o077) !== 0) fs.chmodSync(dir, 0o700);
    return undefined;
  } catch (e) {
    return `cannot use ${dir}: ${(e as Error).message}`;
  }
}

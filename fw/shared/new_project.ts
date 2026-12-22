// Making a project: what the launcher's New Project and the editor's have in common

export function packageNameProblem(name: string): string | null {
  if (!/^[a-z][a-z0-9_]*$/.test(name)) return "Lowercase letters, digits and _, starting with a letter";
  // fw new refuses it too: an installed package's runs go to ~/.local/share/fw/<package>, and assets is taken
  return name === "assets" ? "assets is taken: ~/.local/share/fw/assets holds the shared robots and worlds" : null;
}

// docker run of fw new. The files must belong to whoever runs this, and not to the container's root
export function dockerNewArgs(
  name: string,
  parent: string,
  image: string,
  ids: { uid: number; gid: number } | null,
): string[] {
  return [
    "run",
    "--rm",
    ...(ids ? ["--user", `${ids.uid}:${ids.gid}`] : []),
    "--volume",
    `${parent}:/w`,
    "--workdir",
    "/w",
    image,
    "fw",
    "new",
    name,
  ];
}

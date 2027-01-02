// The backups fw keeps of a data:// file, as fw data backups --json lists them: newest first, which is the number
// fw data restore takes
export interface Backup {
  name: string; // 20261230-081500-clean.txt
  clean: boolean; // the file had been closed properly
}

// null: that was no answer of it
export function readBackups(stdout: string): Backup[] | null {
  try {
    const doc = JSON.parse(stdout) as { fw_data_backups?: number; backups?: Backup[] };
    return doc.fw_data_backups === 1 && Array.isArray(doc.backups) ? doc.backups : null;
  } catch {
    return null;
  }
}

// A row to choose each from, by when it was made
export function backupRows(backups: Backup[]): { value: string; label: string; description: string; detail: string }[] {
  return backups.map((b, i) => {
    const t = /^(\d{4})(\d\d)(\d\d)-(\d\d)(\d\d)(\d\d)/.exec(b.name);
    return {
      value: String(i),
      label: t ? `${t[1]}-${t[2]}-${t[3]} ${t[4]}:${t[5]}:${t[6]}` : b.name,
      description: b.clean ? "closed properly" : "after a crash: it was not closed properly",
      detail: b.name,
    };
  });
}

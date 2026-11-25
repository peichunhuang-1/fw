// A slow link between the extension host and the page, for measuring (test/suite/remote.bench.ts; never set
// otherwise): each message, either way, waits for the ones before it to have gone at the link's rate, then takes
// half the round trip. As over Remote SSH, where the host is on the far side and the page on this machine.

export interface LinkSpec {
  mbps: number;
  rttMs: number;
}

// Told as each message arrives: when it was sent (performance.now())
type Observer = (dir: "toPage" | "toHost", m: unknown, bytes: number, sentAt: number) => void;

class Pipe {
  #free = 0;  // when what was sent before has gone
  constructor(private spec: LinkSpec) {}
  send(bytes: number, deliver: () => void) {
    const now = performance.now();
    this.#free = Math.max(now, this.#free) + (bytes * 8) / (this.spec.mbps * 1e3);
    setTimeout(deliver, this.#free + this.spec.rttMs / 2 - now);
  }
}

let link: { toPage: Pipe; toHost: Pipe } | undefined;
let observer: Observer | undefined;

export function emulateLink(spec: LinkSpec | undefined, observe?: Observer) {
  link = spec ? { toPage: new Pipe(spec), toHost: new Pipe(spec) } : undefined;
  observer = observe;
}

// A message's bytes as it is sent: typed arrays as they are, the rest about as JSON
export function sizeOf(v: unknown): number {
  if (v === null || v === undefined) return 4;
  if (ArrayBuffer.isView(v)) return v.byteLength;
  if (typeof v === "string") return v.length + 2;
  if (typeof v !== "object") return 8;
  let n = 2;
  for (const [k, x] of Object.entries(v)) n += k.length + 3 + sizeOf(x);
  return n;
}

// Sent over the link if there is one, else at once
export function over(dir: "toPage" | "toHost", m: unknown, deliver: () => void) {
  if (!link && !observer) return deliver();
  const bytes = sizeOf(m), sentAt = performance.now(), seen = observer;
  const arrive = () => {
    seen?.(dir, m, bytes, sentAt);
    deliver();
  };
  if (link) link[dir].send(bytes, arrive);
  else arrive();
}

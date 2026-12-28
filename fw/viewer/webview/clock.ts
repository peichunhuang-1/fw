// The playback's clock on the page. The host moves the cursor and says where it is 25 times a second; over Remote
// SSH those messages come late and in bunches, so a page that only showed the newest stopped and then jumped. Between
// messages the page counts on by itself. A message can only be late, never early: of those of one run (between two
// moves by hand) the one furthest ahead is nearest to the host's clock, and the others do not pull the cursor back.
export interface Tick {
  t: number; // ns from the start
  playing: boolean;
  speed: number;
  run: number; // another number: the cursor was moved, or play, pause or the speed pressed
}

const WINDOW_MS = 5000; // the messages compared: long enough to span a stall, short enough for two machines' clocks
const HOLD_MS = 2000; // no message for this long: the connection is gone, and the cursor waits
const SLEW = 0.1; // caught up at this share of the playback's speed, not at once ...
const JUMP_MS = 500; // ... unless it is further off than this (after a hold)

export class PlayClock {
  #tick: Tick | undefined;
  #heard = 0; // when the newest message came
  #lead: { at: number; ns: number }[] = []; // per message, t less what this page's clock counted (falling)
  #shown = 0; // the lead shown, moved towards the best at most SLEW
  #shownAt = 0;

  receive(m: Tick, now: number) {
    const again = !this.#tick?.playing || !m.playing || m.run !== this.#tick.run;
    this.#tick = m;
    this.#heard = now;
    const ns = m.t - now * 1e6 * m.speed;
    if (again) {
      this.#lead = [{ at: now, ns }];
      this.#shown = ns;
      this.#shownAt = now;
      return;
    }
    while (this.#lead.length && this.#lead[this.#lead.length - 1]!.ns <= ns) this.#lead.pop();
    this.#lead.push({ at: now, ns });
    while (this.#lead[0]!.at < now - WINDOW_MS) this.#lead.shift(); // the one just pushed stays
  }

  // Where the cursor is; end: the recording's
  at(now: number, end: number): number {
    const m = this.#tick;
    if (!m) return 0;
    if (!m.playing) return m.t;
    const until = Math.min(now, this.#heard + HOLD_MS);
    const most = Math.max(0, until - this.#shownAt) * 1e6 * m.speed * SLEW;
    const off = (this.#lead[0]?.ns ?? this.#shown) - this.#shown;
    this.#shown += Math.abs(off) > JUMP_MS * 1e6 * m.speed ? off : Math.min(most, Math.max(-most, off));
    this.#shownAt = Math.max(this.#shownAt, until);
    return Math.min(end, this.#shown + until * 1e6 * m.speed);
  }
}

# Bug hunt: findings and fix plan

Date: 2026-12-13. Method: `/bug-hunt` over the whole repo. Three passes, each run by a separate agent: a Hunter reported 50 findings, a Skeptic challenged them, and a Referee read the code again and gave the verdict. Nothing was run or tested, so every finding comes from reading the code.

**Result:** 21 confirmed (1 Critical, 4 Medium, 16 Low) and 29 dismissed. The Hunter read about 45 of the roughly 450 source files in full. The scan concentrated on IPC, concurrency, file handling and the viewer/editor. This is not a full audit.

Paths are relative to the repo root. Line numbers are approximate; find the code by its quoted text.

Before editing any function below, run `impact` on it, as CLAUDE.md requires. Run `detect_changes` before committing.

## Status (2026-12-13)

All 21 confirmed bugs are fixed and committed on the branch `fix/bug-hunt`.

One more fix, not found by the bug hunt: **clicked details came late at random**.
- **Where:** [fw/editor/webview/click_wait.ts](../fw/editor/webview/click_wait.ts)
- **Problem:** A block that a double-click opens (one with a source, a tree, a loop, or a SubTree) held its details for 200 ms after the release, in case a second click came. Any other block showed them at once, and so did a second click on a block already showing. The same click therefore felt instant on one block and slow on the next.
- **Fix:** Details now show at once on every click. Only a double-click that actually happens closes them, until the next press.

New tests:
- `the_agent_s_folder_must_be_a_private_one_of_this_user` (BUG-1)
- `copy_on_open_keeps_a_live_process_s_copy` (BUG-32)
- An over-long `msec` in `test_bt_xml` (BUG-36)
- An oversize ordinary stream item in `test_agent` (BUG-18)
- A cloud field past `point_step` (BUG-41)
- Two reads of one chunk at once (BUG-24); this test fails without the fix
- Clicking a card with a source shows its details within 150 ms, in `tree.test.ts`

Also in this change:
- **Details folded by default.** The graph canvas's details panel now opens folded. Its **Details** bar names what is selected, and once you open the panel it stays open for whatever you select next. The tests unfold it before reading the details.
- **Stale `behavior` test updated.** It now expects the current message, "a tap names one of output, resource, trace, key and probe".

Results:
- **C++ ctest:** 192/192 pass.
- **Unit tests:** editor 218/218, viewer 34/34.
- **VS Code (`test_editor.sh --all`):** 19 + 2 + 8 + 108, all pass.

---

## Phase 1: Critical

### BUG-1: Agent runtime dir can be hijacked by another local user
- **Where:** [fw/src/agent.cpp:41-46](fw/src/agent.cpp#L41-L46) `agent_dir()`. The same fallback is in [fw/editor/src/agent_client.ts:39-40](fw/editor/src/agent_client.ts#L39-L40) and [fw/tools/fw_agent.cpp:1179-1197](fw/tools/fw_agent.cpp#L1179-L1197).
- **Problem:** When `XDG_RUNTIME_DIR` is unset (ssh sessions, containers without logind), the dir is `/tmp/fw-<uid>`. The code calls `mkdir(d, 0700)` and ignores the result, and never checks who owns the dir or its mode. Another user can create the dir first. They can then serve a fake `agent.sock` that sends `overlay` commands to boxes, or plant symlinks for `agent.log` and `agent.lock`.
- **Fix:**
  1. Add one helper, `ensure_private_dir(path)`. It runs `mkdir(0700)`, then `lstat`, and requires all of: a real directory (not a symlink), `st_uid == getuid()`, and `(st_mode & 077) == 0`. Otherwise it fails with a clear error, or falls back to a fresh dir from `mkdtemp`.
  2. Use it in `agent_dir()` and in fw_agent's startup. Port the same check to `agent_client.ts` with `fs.lstatSync` and `process.getuid()`.
  3. Open `agent.log`, `agent.lock` and `crashes.jsonl` with `O_NOFOLLOW`.
- **Test:** Unit test: pre-create the dir with the wrong mode, or as a symlink, and expect a refusal.

## Phase 2: Medium

### BUG-2: An exception escapes `~TapRecorder` and terminates the process
- **Where:** [fw/src/ros/tap_recorder.cpp](fw/src/ros/tap_recorder.cpp): `flush()` at 109-118, `PartialSink::end()` at 106, `~TapRecorder` at 236, `close()` at 278-286.
- **Problem:** On a full disk or an I/O error, `flush()` throws. The call path is destructor → `close()` → `writer.close()` → `end()` → `flush()`. A destructor is implicitly noexcept, so the throw calls `std::terminate` and the box dies.
- **Fix:** Put a try/catch around the body of `close()`. Report the failure through `impl_->warn` and leave the `.partial` in place. The destructor must never throw.
- **Test:** Use a sink that fails on write, destroy the recorder, and expect a warning and no abort.

### BUG-6: `run_cmd` in `fw pack` deadlocks when stderr has a lot of output
- **Where:** [fw/tools/fw/pack.cpp:99-103](fw/tools/fw/pack.cpp#L99-L103)
- **Problem:** The code reads stdout to EOF before it reads stderr. If a child such as `cmake --build` writes more than about 64 KB to stderr, it blocks on the full pipe, and both processes hang.
- **Fix:** Read both fds in one `poll()` loop until both report EOF. If keeping stdout and stderr separate does not matter, `dup2` stderr onto the stdout pipe instead.
- **Test:** Run a child that writes 1 MB to stderr and then 1 MB to stdout, and expect it to finish.

### BUG-7: Edits that overlap in `CanvasSession.edit()` corrupt the document
- **Where:** [fw/editor/src/canvas_session.ts:150-170](fw/editor/src/canvas_session.ts#L150-L170). Callers such as `tree_editor.ts` use `void this.edit(...)`.
- **Problem:** `edit()` computes its range from `doc.getText()` and then calls `applyEdit` asynchronously. A second webview message that arrives before the first edit lands computes its offsets on stale text. The result is a corrupted YAML document.
- **Fix:** Chain every edit through one promise queue: `this.queue = this.queue.then(() => this.#doEdit(...))`. Each edit then reads the text only after the previous `applyEdit` has finished. Optionally, also compare `doc.version` and recompute if it changed.
- **Test:** Fire two edits back to back without awaiting, and expect both changes in the final text.

### BUG-9: The launch log is re-read in full every 200 ms
- **Where:** [fw/editor/src/graph_run.ts:186-191](fw/editor/src/graph_run.ts#L186-L191)
- **Problem:** Every tick calls `readFileSync(logFile)` and then slices from `offset`. The cost of each tick grows with the size of the log, and the reads block the extension host.
- **Fix:** Keep an fd open. On each tick call `fstatSync`, then `readSync(fd, buf, 0, size - offset, offset)`. Handle truncation: if `size < offset`, reset `offset` to 0. Close the fd on dispose.

## Phase 3: Low (group into a few small PRs)

### PR A: C++ core: concurrency and robustness
| Bug | Where | Fix |
|---|---|---|
| BUG-3 | [container_errors.cpp:34-36](fw/src/container_errors.cpp#L34-L36), [container.cpp:594](fw/src/container.cpp#L594) | Guard `stopper` with a mutex in `request_stop` and `shutdown`. In `shutdown`, set `stop_pending` first so that a block error cannot start a new stopper, then join under the lock. |
| BUG-15 | [agent.cpp:368-374, 464](fw/src/agent.cpp#L368-L374) | Keep a `waiting` set of ids. Store an answer only if its id is still waited for, and remove the id on timeout. |
| BUG-17 | [agent.cpp:256-271](fw/src/agent.cpp#L256-L271) | Recompute `first` under `sq_mu`. If `announced.insert` succeeds while `schema` is empty, fetch the schema before announcing. |
| BUG-18 | [stream_queue.hpp:110-122](fw/include/fw/detail/stream_queue.hpp#L110-L122) | Check `bytes.size() > budget_` (and drop the item) before the eviction loop. |
| BUG-22 | [tap_recorder.cpp:283](fw/src/ros/tap_recorder.cpp#L283) | If `ec` is set after the rename, call `impl_->warn("cannot rename …: " + ec.message())`. |
| BUG-49 | [stats.hpp:39-67](fw/src/stats.hpp#L39-L67) | If `rank` is never reached, set `p95 = max`. Alternatively, compute `rank` from the sum of the buckets. |

### PR B: C++ core: input parsing and files
| Bug | Where | Fix |
|---|---|---|
| BUG-32 | [data_file.cpp:256-261](fw/src/data_file.cpp#L256-L261) | Name copies `copy-<box>-<pid>-…`. Delete a copy only if its pid is dead (the same check `remove_stale_segments` uses). |
| BUG-34 | [fw_agent.cpp:633-636](fw/tools/fw_agent.cpp#L633-L636), [pending.cpp:25-28](fw/src/pending.cpp#L25-L28) | Have `file_under_config` reject a relative path that is empty or starts with `..`. The box should also skip `propose` for files outside `config/`, as `notice_pending` already does. |
| BUG-36 | [bt_xml.cpp:613-616](fw/src/bt_xml.cpp#L613-L616) | Replace `stoll` with `std::from_chars` and report overflow through `error(...)`. |
| BUG-37 | [rec.cpp:567-576](fw/src/rec.cpp#L567-L576) | Parse with `from_chars`, check `v <= LLONG_MAX / mul`, and return `nullopt` on failure. |

### PR C: Viewer extension
| Bug | Where | Fix |
|---|---|---|
| BUG-8 | [mcap.ts:280-285](fw/viewer/src/core/mcap.ts#L280-L285) | Wrap the loop over records inside a chunk in try/catch. On error, set `truncated` and `error` with the chunk offset and stop. |
| BUG-24 | [mcap.ts:340-347](fw/viewer/src/core/mcap.ts#L340-L347) | Add a `Map<blob, Promise>` of reads in progress so that concurrent misses share one decompression. Alternatively, subtract the size of the entry being replaced. |
| BUG-26 | [agent_stream.ts:278-290](fw/viewer/src/core/agent_stream.ts#L278-L290) | Store the pending request's promise on the watch entry so later callers await it. If it fails, delete the entry and reject every waiter. |
| BUG-27 | [panel.ts:64-108](fw/viewer/src/panel.ts#L64-L108) | After each await in `#open` and `#openLive`, check `if (this.#disposed) { void r.close(); return; }` before assigning or scheduling. |
| BUG-41 | [cloud.ts:84-97](fw/viewer/src/core/cloud.ts#L84-L97) | Check `field.offset + typeSize <= point_step` for every field used, and return an error frame otherwise. |
| BUG-45 | [extension.ts:193-199](fw/viewer/src/extension.ts#L193-L199) | Stop listening to `onDidChange` for `*.partial`. If a growing size must still show, throttle change-triggered refreshes to one every 5 s or so, and refresh only that session. |

---

## Flagged for manual review

These verdicts were not High confidence, so check them before acting on them.

- **Confirmed at Medium confidence:** BUG-3, 7, 15, 17, 24, 26, 36, 41, 49.
- **Confirmed at Low confidence:** BUG-22, 32, 34, 37, 45. BUG-45 may be intentional, to show the recording's size as it grows.
- **Dismissed at Low confidence:** some of these may still be real.
  - BUG-10: `take_files` merges overlays into `applied` instead of replacing them.
  - BUG-13: fw_agent truncates the socket path with `strncpy`, while clients refuse over-long paths.
  - BUG-14: an invalid `FW_AGENT_IDLE` value becomes 0.
  - BUG-31: `stoi` on a backup's sequence number.
  - BUG-38: duration overflow in spec.cpp and graph_file.cpp.
  - BUG-44: `openSession` throws on a missing folder.
  - BUG-46: if one `process.kill` throws, the rest of the pids are not signalled.
  - BUG-48: route keys collide after a port rename.

<details>
<summary>Dismissed findings (29)</summary>

- BUG-4: BoxNode stopper detach. A second stop needs a full deactivate/activate cycle, and the destructor joins the latest stopper under `stopper_mu_`.
- BUG-5: `copy_into` removes the destination before the rename. This is the documented `.partial` design, and backups always exist.
- BUG-10: `applied` stays in step with the pending layer through `unapply`.
- BUG-11, BUG-12, BUG-16: Problems in the agent protocol: unquoted ids, spoofable roles, an unbounded buffer. The socket is 0600 and used by one user, so there is no trust boundary.
- BUG-13: A `socket()` failure shows up at `bind`. Truncation needs an absurd path length.
- BUG-14: The developer's own env var. The only effect is an early idle exit.
- BUG-19: Box names are validated as ROS name segments, so they cannot contain '.'.
- BUG-20: The writer clamps `depth` to at least 1.
- BUG-21: The odd-generation window is a short memcpy, and 8 retries cover it.
- BUG-23: ROS 2 `.msg` field types are `pkg/Type` or bare `Type`, and the code handles both.
- BUG-25: Ring memory is counted against the budget, and dropping on overwrite is by design.
- BUG-28, BUG-42: The input comes from the extension's own webview, or the names are validated.
- BUG-29: The standard VS Code nonce pattern.
- BUG-30: The live `refresh` finishes entirely in microtasks.
- BUG-31: Backup names are generated by fw.
- BUG-33: Graph URIs are validated by `parse_uri`. The CLI argument is the user's own.
- BUG-35: `persist` is a per-unit attribute.
- BUG-38: Overflows only on absurd durations in the user's own files.
- BUG-39: git runs in the user's own repo.
- BUG-40: The reader parses `key: value` lines, not YAML.
- BUG-43: A non-null `pkgOfView` guarantees the path contains `/subgraphs/`.
- BUG-44: VS Code shows the exceptions that commands throw.
- BUG-46: The kill race is negligible, and the error is shown.
- BUG-47: Symlinks inside the user's own project.
- BUG-48: At worst a cosmetic route point is lost.
- BUG-50: Instance names are validated identifiers.

</details>

## Suggested order

1. BUG-1 (security), on its own PR.
2. BUG-2 and BUG-6: crashes and hangs that are easy to reproduce.
3. BUG-7 and BUG-9: the editor extension.
4. PR A, then PR B, then PR C.
5. Optionally, a second bug hunt over the parts the Hunter did not read in full. That is most of `fw/src`, `fw/tools/fw`, and the editor webview.

# ereaderOS developer guide

## Manifesto: read before every working session

This is the user's standing direction for ereaderOS. It overrides older workflow text in private records. Higher-priority system and user instructions still win.

### Mission and ownership

- Finish the whole roadmap and ship ereaderOS v0.0.1 alpha: an independently booted Linux reading OS for the Kindle Paperwhite 4 that is reliable, fast, small in memory and storage, and needs no hand holding. The roadmap lives in `docs/roadmap.md` (private, git-ignored); its "Next" block decides the next action.
- Private notes live in one SQLite store, `ereaderos.sqlite`, run by `scripts/ereaderos_db.py` (status, search, show, update-field). Only the live notes stay files: this file and `docs/roadmap.md`. Keep only what is current or on the roadmap: delete superseded notes, old evidence, old build outputs and dead files instead of archiving them, and keep nothing Git or a rebuild can reproduce. Never delete irreplaceable originals: `backups/`, `private/` (keys, boot slots, stock recovery, source custody) and the user's books and reading state.
- Keep the existing language conventions: C23 for owned userspace (`src/runtime`), Rust with Rune (the `~/Codes/reference/rune` checkout, as in the rest of the suite) for the desktop installer (`tools/installer`), the kernel tree's C and toolchain for kernel work, Lua for the KOReader hooks, POSIX shell for boot scripts, bash for host build and install scripts. No Python test runners or drivers.
- The main agent owns every decision, task, review, integration, verification and delivery. Start no subagents here. Resolve routine choices from the code and ask only for decisions that change user-visible behaviour, stored data, the boot chain's recovery guarantees or roadmap scope.
- The codebase is fully yours to reshape. Think from first principles, then bend it to do exactly what it should, while every user story keeps working and gets better.

### User stories that must always hold

- The power button sleeps and wakes the Kindle; idle sleep follows the Settings delay. Nobody ever needs to hold the power button: a hang resets through the watchdog, a bad update falls back through the U-Boot trial slot.
- Home, Reader (KOReader), Terminal, Files and Settings open, work and return Home; reading position survives app switches, sleep, restarts and updates.
- A new owner goes from a stock Kindle to ereaderOS by following `site/install.md` alone: jailbreak through kindlemodding.org, copy one folder, choose Install ereaderOS in KUAL. Onboarding is first class: every installer message has a fix in `site/troubleshooting.md`, and Return to Kindle software and Remove ereaderOS always work.
- The agent can drive everything over USB: `scripts/kindle.py 'COMMAND'`, `ereaderosctl status|sleep [S]|idle M|tap X Y|swipe X Y X2 Y2|light [L]|screenshot|restart-ui|reboot|poweroff`, and `scripts/capture_screen.py OUT.png`.

### Every PR is a building block

Each PR delivers one roadmap component and also moves the whole system forward. Its definition of done:

1. The feature, complete, with its user flow working on the Kindle.
2. A measured gain in boot time, latency, memory, storage, image or binary size, in the touched code and, step by step, across the system. Any gain counts, whatever its size. Measure before and after on the device with the same state and repeated runs, keep the functional checks identical, and report before, after and N× (time: before divided by after).
3. A low-level, hardware-aware improvement: fewer processes, syscalls and wakeups, event-driven waits instead of polling, single writes, smaller binaries, fewer copies and allocations.
4. A dedicated cleanup commit that deletes dead, redundant or verbose code and files and simplifies. Two clear lines beat a hundred. Quality over quantity.
5. Checks: the cross build with `-Werror`, `scripts/release.sh`, install through `scripts/install.sh` as a trial, and the touched user flows on the device by `ereaderosctl tap` and screenshots. Every visual change ships with device screenshots of each touched page, in light and night mode. Add at most a few short C checks for a real risk; no new test packages, gates or Python test runners. State every verification limit plainly.
6. The roadmap's Next block updated with the PR number, status and the next step.
7. Unification (non-negotiable): ereaderOS is one cohesive system. Every feature, setting, store and pipeline lives once, and nothing is extra, duplicated or redundant. Before each PR, check its feature against the whole codebase, not only the touched files. Power and sleep live in `ereaderosd`, settings in `/mnt/us/ereaderos/config`, U-Boot environment edits in `ereaderos_boot_env_update`, device access in `scripts/kindle.py`, images in `scripts/release.sh`. Fold or delete any parallel implementation in the same PR.
8. A closing cleanup, reported in the PR's chat summary: delete the branch merged before this one, locally and on GitHub; delete `.tmp/` work, logs and screenshots of merged PRs; delete release outputs that are not the device's current or fallback slot.
9. Credit every third-party source of ideas, code or assets by name in the same PR that uses it; copied files keep their upstream license beside them.

### Device and data safety

- Install only through `scripts/install.sh`: a new slot boots once as a trial and becomes permanent only when `ereaderosd` confirms Home ran steadily. The device keeps exactly the running slot and one fallback.
- Never write the bootloader, IDME, stock partitions or the user's books except through the reviewed paths above. Stock Amazon recovery files stay in `private/retention/stock-recovery-v1`.
- Secrets never reach Git, logs or PR text. `private/`, `.tmp/`, `build/`, `backups/`, `ereaderos.sqlite` and `docs/` stay out of the index (`.git/info/exclude` ignores everything that is not explicitly added).

### Resources

- Keep the whole project under 20 GB, ideally under 10 GB; keep temporary work in `.tmp/<task>/` and delete it when done. Keep 50 GiB free on the disk.
- Reuse compiled objects and the selected inputs; no unnecessary full rebuilds, simulators or archives. Bounded logs on the device (`/dev/kmsg` only); no growing diagnostic folders.

### Branches, commits and pull requests

- One PR per category of change (non-negotiable): a feature, a fix, a performance step, a cleanup or a docs change each get their own stack layer. Branch each from current `origin/main` or the layer below it; one branch for the component in progress.
- One of everything: one checkout, no extra worktrees, clones, scratch or backup branches, or parallel evidence folders.
- No hanging diffs (non-negotiable): commit each finished change at once, push it and open or update its PR in the same working session. Nothing stays uncommitted between tasks.
- Commit in natural groups (feat, fix, perf, refactor, docs, chore) with short lowercase conventional subjects. No attribution of any kind, no Co-Authored-By or generated-by lines; write "to", not arrows.
- Create, push, restack and merge only through the official `gh stack` extension, base `main`. Title: a short lowercase conventional subject that says what the user gets, such as `feat: books arrive over localsend on the usb cable`.
- PR body: a `this pr adds:` line, then one short lowercase plain bullet per change naming the change and the surface it touches, with no em dashes or arrows. The last bullets name the measured gain, the low-level change and the cleanup. Below the bullets, one small table with the columns measure, before, after and change (N×), in units a person can picture (4.2 MB, 37 MB, 0.6 s), never raw bytes. Nothing else. Verify the remote body after writing it.
- Mark a PR ready as soon as its checks and self-review pass; the user merges with merge commits, so every stack layer may be ready at once and keeps `main` as its base. Link every PR to the T3 thread.
- GitHub issue and PR comments are minimal, lowercase plain English, humble, without dash punctuation.
- The repository stays private until the alpha passes; no tags or releases until then.

### Communication

- Lead with the result. Keep updates short: what changed, what was checked, current problems, next action.
- Report speed as N× with absolute timings and the measured scope. Separate verified facts from assumptions; never invent evidence.

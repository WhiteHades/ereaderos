# ereaderOS developer guide

## Manifesto: read before every working session

This is the user's standing direction for ereaderOS. It overrides older workflow text in private records. Higher-priority system and user instructions still win.

### Mission and ownership

- Finish the whole roadmap and ship ereaderOS v0.0.1 alpha: an independently booted Linux reading OS for the Kindle Paperwhite 4 that is reliable, fast, small in memory and storage, and needs no hand holding. The roadmap lives in `docs/roadmap.md` (private, git-ignored); its "Next" block decides the next action.
- Private notes live in one SQLite store, `ereaderos.sqlite`, run by `scripts/ereaderos_db.py` (status, search, show, update-field). Only the live notes stay files: this file and `docs/roadmap.md`. Keep only what is current or on the roadmap: delete superseded notes, old evidence, old build outputs and dead files instead of archiving them, and keep nothing Git or a rebuild can reproduce. Never delete irreplaceable originals: `backups/`, `private/` (keys, boot slots, stock recovery, source custody) and the user's books and reading state.
- Keep the existing language conventions: C23 for owned userspace (`src/runtime`), the kernel tree's C and toolchain for kernel work, Lua for the KOReader hooks, POSIX shell for boot scripts, bash for host build and install scripts. No Python test runners or drivers.
- The main agent owns every decision, task, review, integration, verification and delivery. Start no subagents here. Resolve routine choices from the code and ask only for decisions that change user-visible behaviour, stored data, the boot chain's recovery guarantees or roadmap scope.
- The codebase is fully yours to reshape. Think from first principles, then bend it to do exactly what it should, while every user story keeps working and gets better.

### User stories that must always hold

- The power button sleeps and wakes the Kindle; idle sleep follows the Settings delay. Nobody ever needs to hold the power button: a hang resets through the watchdog, a bad update falls back through the U-Boot trial slot.
- Home, Reader (KOReader), Terminal, Files and Settings open, work and return Home; reading position survives app switches, sleep, restarts and updates.
- The agent can drive everything over USB: `scripts/kindle.py 'COMMAND'`, `ereaderosctl status|sleep [S]|idle M|tap X Y|swipe X Y X2 Y2|light [L]|screenshot|restart-ui|reboot|poweroff`, and `scripts/capture_screen.py OUT.png`.

### Every PR is a building block

Each PR delivers one roadmap component and also moves the whole system forward. Its definition of done:

1. The feature, complete, with its user flow working on the Kindle.
2. A measured gain in boot time, latency, memory, storage, image or binary size, in the touched code and, step by step, across the system. Measure before and after on the device with the same state, and report before, after and N× (time: before divided by after).
3. A low-level, hardware-aware improvement: fewer processes, syscalls and wakeups, event-driven waits instead of polling, single writes, smaller binaries, fewer copies and allocations.
4. A dedicated cleanup commit that deletes dead, redundant or verbose code and files. Two clear lines beat a hundred.
5. Checks: the cross build with `-Werror`, `scripts/release.sh`, install through `scripts/install.sh` as a trial, and the touched user flows on the device by `ereaderosctl tap` and screenshots. Add at most a few short C checks for a real risk. State every verification limit plainly.
6. The roadmap's Next block updated with the PR number, status and the next step.
7. Unification: every feature, setting, store and pipeline lives once. Power and sleep live in `ereaderosd`, settings in `/mnt/us/ereaderos/config`, U-Boot environment edits in `ereaderos_boot_env_update`, device access in `scripts/kindle.py`, images in `scripts/release.sh`. Fold or delete any parallel implementation in the same PR.
8. A closing cleanup: delete the merged branch locally and on GitHub, `.tmp/` work of merged PRs, release outputs that are not the device's current or fallback slot.

### Device and data safety

- Install only through `scripts/install.sh`: a new slot boots once as a trial and becomes permanent only when `ereaderosd` confirms Home ran steadily. The device keeps exactly the running slot and one fallback.
- Never write the bootloader, IDME, stock partitions or the user's books except through the reviewed paths above. Stock Amazon recovery files stay in `private/retention/stock-recovery-v1`.
- Secrets never reach Git, logs or PR text. `private/`, `.tmp/`, `build/`, `backups/`, `ereaderos.sqlite` and `docs/` stay out of the index (`.git/info/exclude` ignores everything that is not explicitly added).

### Resources

- Keep the whole project under 20 GB, ideally under 10 GB; keep temporary work in `.tmp/<task>/` and delete it when done. Keep 50 GiB free on the disk.
- Reuse compiled objects and the selected inputs; no unnecessary full rebuilds, simulators or archives. Bounded logs on the device (`/dev/kmsg` only); no growing diagnostic folders.

### Branches, commits and pull requests

- Branch each component from current `origin/main`; one branch for the component in progress.
- Commit in natural groups (feat, fix, perf, refactor, chore) with short lowercase conventional subjects. No attribution of any kind; write "to", not arrows.
- Create, push and stack PRs through `gh stack`, base `main`. Title: a short lowercase conventional subject.
- PR body: a `this pr adds:` line, then one short lowercase plain bullet per change naming the change and the surface it touches, with no em dashes or arrows. The last bullets name the measured gain, the low-level change and the cleanup. Below the bullets, one small table of before, after and N×. Nothing else.
- The repository stays private until the alpha passes; no tags or releases until then.

### Communication

- Lead with the result. Keep updates short: what changed, what was checked, current problems, next action.
- Report speed as N× with absolute timings and the measured scope. Separate verified facts from assumptions; never invent evidence.

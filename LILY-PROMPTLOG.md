# PROMPTLOG

Annotated episodes from my Claude Code sessions on The Green Thumb (Oct 22 to Dec 5, 2026). Transcripts are in `Transcript_History/Lily-TPD3-Transcripts/`.

---

## 2026-10-22 Episode 1, Revised plan: test-runner structure

**Prompt:**

> What is the advantage/disadvantages with check.h over having each test file wired in individually to Makefile + each file has a method to run their own full test suite?
>
> (follow-up) it seems then that per-file macros / a more individualized approach would work better?

**Claude Response:**

Claude first pointed out that these were not two alternatives: the Makefile already builds one binary per `tests/test_*.c`, each with its own `main()`, and `check.h` is only the shared reporting code. It listed the real costs of `check.h` (a crash ends the rest of that file's tests, no test names in the output, no shared setup) and its one big benefit (a single exit-code rule, so CI cannot go green while a file silently returns 0).

When I suggested per-file macros, Claude disagreed rather than agreeing: copying the macros into every file would not fix any of the listed downsides and would bring back the silent-pass risk. It offered four options through a question (keep as-is, per-test link lists, add test names to `check.h`, per-file macros). I picked per-test link lists, and Claude rewrote the plan file around a Makefile-only change where each test links only the `src/` files it needs, so one broken unrelated file such as a future `storage.c` cannot stop `test_light_sensor` from building.

**Judgement:**

Accepted after revision. My question assumed the individualized approach would fix the weaknesses of `check.h`, and Claude showed that the weaknesses came from running a file's tests in one process, not from the shared header. I kept the shared header and took the part of my idea that was real, which was isolating tests from each other's build breakage. I learned to ask what problem an alternative actually removes before choosing it. Claude's pushback made the plan smaller and safer than the one I was leaning toward.

---

## 2026-10-26 Episode 2, Rejected plan and modified proposal: Ownership Map

**Prompt:**

> the ownership map in DESIGN.md has one incorrect element which is that Lucas now owns Mechanism D and I own Mechanism E. I would like you to create a plan amendment to Sensor-Pipeline.md that completes the agenda items below and namely established the full data processing pipeline is complete on my side of the ownership map.
>
> (after I rejected the plan) First I want to see a proposal for the changes to the Ownership Map, given that my partner and I had agreed to the list. I would like to keep the current list in DESIGN.md as close to what we had, I proposed us swapping Mechanism D and E but I would prefer not to also swap Storage and Persistence/Recovery too given that I have done most of the work to set up those components thus far.

**Claude Response:**

Claude read both documents, then asked whether the Storage and Persistence bullets move to Lucas along with Mechanism D. I answered with the recommended option, "Move to Lucas". It wrote a 15-step plan in which my pipeline ended at `storage.sock` with a `storage_listen` stand-in. I rejected the plan at the approval step because it rested on a swap that Lucas and I had not agreed to.

After my correction Claude produced a diff-style proposal for the Ownership Map in which only the Mechanism D and Mechanism E bullets swap places, every other bullet keeps its wording and position, and it offered an optional one-line note explaining that I still implement the storage code that Lucas's Mechanism D claims rest on. It also said it would redo the pipeline amendment so the pipeline ends at the real storage process.

**Judgement:**

Rejected, then accepted in modified form. The mistake was mine as much as Claude's: I let a "Recommended" option decide an ownership question that Lucas and I had already settled differently, and the plan was built on it. Rejecting the plan at the approval gate cost one message, where finding this after fifteen steps of work would have cost much more. I learned to settle ownership decisions in my own words before asking for a plan, and to treat a recommended option as a suggestion rather than an answer.

---

## 2026-10-26 Episode 3, Partner review: Lucas's Mechanism D PR

**Prompt:**

> Read the new changes and evaluate against the DESIGN.md specifications for whether they either meet the specifications, partially meet it, or do not meet at all / contradict a specification. This again will be an adversarial review, focused on finding bugs or inconsistencies but also explicitly distinguishing the good from the bad. Do not modify or edit any code in this pass.
>
> (second pass) Now compare the branch changes against the Sensor-Pipeline.md with the same identification notes and the following additions; Sensor-Pipeline.md AND DESIGN.md are being contradicted, a proposed change is breaking the intended functionality in Sensor-Pipeline.md.

**Claude Response:**

Claude reviewed Lucas's `Menu-Mechanism-D` branch (14 files, about 1,300 added lines: the storage process, the offline log verifier, `storage_feed`, and `tools/storage_faults.sh`). It built the three new tools in a scratchpad and ran two SIGTERM fault rounds without editing any code. It found that the storage process now exists and works end to end, and then listed problems:

- The new `seq_resume` hand-off made DESIGN.md's own kill -9 row impossible. After a kill -9 the reply is the last seq on disk, so the hub would reuse the seqs of lost records, no hole would appear, and no GAP would be written.
- With `seq_resume`, `gt_hub_accept` cannot fill `seq` and the CRC until storage replies, which contradicts the hub design in Sensor-Pipeline.md and the "tolerate unavailable peers during startup" rule.
- `tools/storage_faults.sh` failed every round with an empty reply.

I asked for these to be collected in one file, and Claude wrote them up as `Pipeline-Findings.md`, which became our numbered list of findings (PF-01 and onward).

**Judgement:**

Accepted, and it set the agenda for the next day. I could not have found the seq problem by reading the diff, because each piece looked reasonable by itself. It only showed up when Claude checked the new code against what the two documents promised. The review was useful because I asked for the good and the bad to be separated and told it not to edit, so Lucas's work was judged on evidence and not patched under him. I learned that reviewing a partner's change means checking it against the written design, and that a review has to cover what the change breaks elsewhere, not just whether it works on its own.

---

## 2026-10-27 Episode 4, Design decision with pushback: PF-03 numbering rule

**Prompt:**

> Read Pipeline-Findings.md, and start with PF-03, the rule for how the hub numbers records after it reconnects to storage. It's a design decision rather than code.
>
> (follow-up) You noted at the end there that storage_feed acts as the hub towards storage. Should it then by that logic, be integrated into the hub?

**Claude Response:**

Claude decided PF-03 on paper: when the hub connects to storage, its next `seq` is the larger of its own next `seq` and storage's `seq_resume` reply plus one. A fresh hub starts from the reply, and a running hub keeps its counter, so records lost in a kill -9 leave a hole and storage writes a GAP. It said no storage code needed to change, because `gt_seq_check` already returns GAP for a jump. It rewrote four DESIGN.md rows and added a Decision to Sensor-Pipeline.md.

When I asked whether `storage_feed` should be merged into the hub, Claude said no. DESIGN.md lists it as test tooling (a load generator), it lets storage faults be tested without the hub in the loop, and putting test-only paths into a production process would weaken the Mechanism E split. It proposed instead one small pure function, `gt_next_seq`, shared by the feed and the hub's sender, with its own tests written first so the two copies cannot drift apart.

**Judgement:**

Accepted. I agreed with the shared-function idea and the reason for keeping the programs separate. My question was a good one because Claude's earlier sentence blurred "acts as the hub" with "is the hub". The answer turned "should they merge?" into "what should they share?", which is a smaller and safer change. I learned that when two programs need the same rule, the fix is shared tested logic rather than merged processes.

---

## 2026-12-02 Episode 5, Revised plan: folder refactor, then compile the library once

**Prompt:**

> For The Green Thumb project, I find that the include, src, and tests folders have gotten very long and can be inefficient to navigate. I would like to propose a refactorization that includes adding sub-folders within these three core primary parent folders, a possible set-up that I think could be helpful is to separate by: hub, light sensor, soil sensor, logs, storage, and supervisor. [...] If you would propose a different solution, advise why.
>
> (mid-refactor) I agree with compiling the library once strategy, I think this would be the most sufficient process to cut a ~30 second start up for multiple tests down to one. I would like you to take a pause in the refactoring and devise a plan to implement this speed up on these test cases affected.

**Claude Response:**

Claude's first plan kept my split but made two changes. It added a `common/` folder, because about a quarter of the files (`ipc*`, `listen_sock`, `heartbeat*`, `gt_log`, `log_record`, `i2c_bus`, `sensor_health`) are used by several processes, and it renamed "logs" to `verify/`, since `gt_log`, `log_record` and `log_verify` are three different things. The same folders would exist under `include/`, `src/` and `tests/`.

While moving the storage files, a test binary took 39.7 s to build even though the storage tests run in under 2 s, because the Makefile recompiled all 35 library `.c` files for every one of about 94 test binaries and programs. I agreed with fixing that first and told Claude to pause the move. Claude replaced the plan with a Makefile-only one: compile each library file once into `build/obj/` (mirroring the source folders so same-named files cannot collide), link every test against those objects, and use `-MMD -MP` so editing a header recompiles only the files that include it. It explained what an object file is, for Lucas.

**Judgement:**

Accepted after two revisions. The first revision was Claude improving my layout: `common/` fixed a real problem I had not seen, which was where shared files live. The second came from evidence: the 39.7 s timing showed the refactor would be painful to verify until builds were faster, so pausing it was the right order. I learned to measure before reorganizing, and to expect that a plan may need to change as soon as the work shows something the plan did not know. Both revisions are now in CLAUDE.md's Layout and Commands sections.

---

## 2026-12-03 Episode 6, Modified diff: shorten hub_server.c by cutting comments, not code

**Prompt:**

> src/hub/hub_server.c is marked by qlty.sh for having high complexity with a total of 71. [...] File length should be kept around 200 lines total (this is a rough preference). [...] Read hub_server.c. Then assess for broken clean code principles such as; file length, number of parameters, number of returns, unclear variable names [...]
>
> (after the split) Do not move any more code out. Instead, reduce the number and length of comments in hub_server.c.

**Claude Response:**

Claude proposed a five-step plan and carried it out: it moved logging into `hub_event_log.c` and the connection table into `hub_connections.c`, split `read_one_message` into three short functions, named the poll-list slots with an enum, and renamed unclear variables. `hub_server.c` went from 546 to 379 lines, and it reported that the file was still over my 200-line target mainly because about 40% of it was comments.

I told it to stop moving code and to cut comments instead. Claude trimmed the file header from 17 lines to 5, shortened function comments to one or two lines, kept loop-invariant comments only where the loop is not obvious, and dropped explanations of basic C types already explained elsewhere. The file went to 311 lines. To show nothing else changed, it stripped the comments from the old and new versions, compared them, found them identical, and re-ran the hub serve tests (7/7).

**Judgement:**

Modified. Claude's code split was sound, but another file would have made the hub harder for Lucas and me to follow, and the size problem was the comments. I redirected the work to the cheaper fix. Claude's strip-and-compare check is what let me accept the diff without rereading all 311 lines. I learned to say what I do not want changed as clearly as what I do, and to ask for a check that proves a diff only touched what it was supposed to touch. I also kept the loop-invariant comments, which CLAUDE.md requires.

---

## 2026-12-04 Episode 7, Debugging with hardware feedback: light-sensor fault injection on the Pi (L2)

**Prompt:**

> Read notes/SoakTargets.md and CLAUDE.md. Start by planning out each step needed to complete L2: Light-sensor reliability on the Pi.
>
> (my pasted Pi output) `heron-i@green-thumb:~ $ /home/heron-i/The-Green-Thumb/build/light_sensor /dev/i2c-1 /tmp/i2c-1/hub.sock` / `1796343982074738 INFO light light_start dev=/dev/i2c-1 hub_sock=/tmp/i2c-1/hub.sock`
>
> I pulled the red wire from the light_sensors connection to the breadboard. It is still reading in entries and no i2c_read_errors started.

**Claude Response:**

Claude planned a stand-in hub (`hub_listen`) in one terminal and the light process in another, with two fault pulls: SDA (expect a few `i2c_read_error` lines and no `sensor_offline`, readings continuing with no skipped numbers) and VCC (expect about 10 errors, then `sensor_offline`, then one retry every 5 s, then `sensor_reinit` and `sensor_online`).

The hardware output corrected the plan three times:

1. My pasted output showed the sensor had been started with `/tmp/i2c-1/hub.sock`, but the hub was listening on `/tmp/gt-l2/hub.sock`. Claude saw from the paste that the readings were being held and not delivered, and had me restart it with the right path.
2. SDA pull passed: 8 `i2c_read_error` lines for the 8 s it was out, no `sensor_offline`, and numbering resumed with nothing skipped. Claude noted that the 10-failure limit leaves little margin and asked for 3 to 5 s pulls next time.
3. Pulling the VCC lead did nothing: no errors at all. Claude diagnosed back-powering (the I2C pull-ups feed enough current through the chip's protection diodes to keep it alive), told me to put the lead back, and changed the test to unplugging the whole 4-pin connector at the sensor. That run matched the design: 10 errors, `sensor_offline` on the 10th, retries every 5 s, then `sensor_reinit` and `sensor_online` about 150 ms after the replug. It also flagged one stray `i2c_read_error` from before the unplug as something to watch in the soak, and wrote the back-powering note into the L2 row of SoakTargets.md.

**Judgement:**

Accepted. This was the only place in the project where the hardware, not the code or the plan, decided what was true. Claude's first VCC test would have "passed" nothing: with the lead out the sensor kept reading, and without my report of "still reading, no errors" I might have ticked the row. The unplug test also proved the part I most cared about, that the driver re-initializes a chip that has lost power. I learned that a fault test has to be checked for whether it actually produced the fault, and to paste the raw terminal output and not a summary, because the typo in the socket path was only visible there.

---

## 2026-12-05 Episode 8, Partner review: Lucas's C4 commits before the soak

**Prompt:**

> Lucas just finished all of the pre-soak requirements as specified in notes/SoakTargets.md. I would like you to review his last few commits from yesterday: 317408c, e8bce62, 810b8fa, 64c47c4, and 5967abd. Start with ONLY reviewing 317408c and then we will continue to review the others after. Read notes/SoakTargets.md and DESIGN.md to cross-reference with the implementation of each commit, ensuring that it either follows the intended design/step or it improves upon it. If there are any inconsistencies or poor implementations, say so.

**Claude Response:**

Claude built `origin/main` in a scratch worktree with `-Werror` and ran `test_sup_ready` (6/6) and `test_sup_log` (7/7); it did not run `child_faults.sh` itself. It found that 317408c merges one commit, e8bce62, which adds a `child_ready` supervisor event and the `tools/child_faults.sh` script. Its verdict was that the code is sound and in one place improves on the design, because DESIGN.md's "p99 < 2 s from kill to first heartbeat" target could not be measured before the supervisor logged a first heartbeat.

It also listed what did not hold up: C4 in SoakTargets.md asks for "no restart storm" but the script only has `kill` and `stop` modes, and DESIGN.md says the injector uses `CLOCK_MONOTONIC` while the script uses wall-clock microseconds. The wall-clock choice was justified, because it is the only clock that can be subtracted from log lines, so the document needed updating. At my request Claude marked C4 in SoakTargets.md as having all pre-soak elements complete but not fully complete, added `child_ready` to the supervisor row in DESIGN.md, and planned fixes for the silent failure in `check_data` (Fix B) and the script ignore (Fix A). Claude then implemented both fixes and moved on to a syntax check, a CRLF check (the script is edited on Windows but runs on Linux) and a `--local` campaign in WSL. I then had it continue through Lucas's remaining commits one at a time.

**Judgement:**

Accepted, with documents corrected rather than blame assigned. The most useful part was the distinction between "the code is wrong" and "the document is behind the code": the clock deviation was a good decision that DESIGN.md needed to record. I limited the first pass to one commit so the review stayed specific, and I decided what "done" meant for C4 myself instead of letting a passing script stand in for it. I learned that a partner's work is easiest to review fairly when the review is checked against a written target and each finding says whether to change the code or the document.

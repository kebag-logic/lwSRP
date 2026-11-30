<!-- SPDX-License-Identifier: Apache-2.0 -->
# Fuzz the receive path

The [fuzz directory](../fuzz/) holds [libFuzzer](https://llvm.org/docs/LibFuzzer.html) harnesses for every MRP receive path.
They run the library sources under [AddressSanitizer](https://clang.llvm.org/docs/AddressSanitizer.html) and [UndefinedBehaviorSanitizer](https://clang.llvm.org/docs/UndefinedBehaviorSanitizer.html).
A separate [build definition](../fuzz/CMakeLists.txt) keeps the library build and its unit target unchanged.
Their scope is [issue 24](https://github.com/kebag-logic/lwSRP/issues/24).
Read the [tester guide](tester.md) for the unit and scenario suites.

## Harnesses

| Harness | Entry point | What it reaches |
| --- | --- | --- |
| [MRPDU parser](../fuzz/fuzz_mrpdu.c) | [mrpdu_parse](../src/include/shish_lan/mrp_pdu.h) | VectorHeaders, FirstValues, packed events and LeaveAll, with MSRP, MVRP or MMRP decoding. |
| [MSRP](../fuzz/fuzz_msrp.c) | [mrp_rx](../src/include/shish_lan/mrp.h) | Talker, Listener and Domain registrations, with state machines, and propagation between ports except in the one-port end-station set. |
| [MVRP](../fuzz/fuzz_mvrp.c) | [mrp_rx](../src/include/shish_lan/mrp.h) | VID registrations, with state machines. |
| [MMRP](../fuzz/fuzz_mmrp.c) | [mrp_rx](../src/include/shish_lan/mrp.h) | Service and MAC registrations, without an AttributeListLength. |

The clauses are [IEEE 802.1Q-2018, clauses 10.8, 10.12, 11.2 and 35.2](https://standards.ieee.org/ieee/802.1Q/6844/).
[IEEE 802.1Q-2018, clause 10.12](https://standards.ieee.org/ieee/802.1Q/6844/) is MMRP's attribute encoding.
The parser harness takes one application octet, then the MRPDU.
The other three use the [stateful driver](../fuzz/mrp_driver.c).
Its input is a sequence of records, described in the [record header](../fuzz/fuzz_record.h).
A record is one operation octet, a two-octet length and that payload.
Records receive PDUs, tick timers, offer transmits, declare, withdraw, change port roles and fail allocations.
Each received PDU is copied into a buffer of exactly its length.

## Option sets

Each harness runs in three option sets, named by the [job script](../fuzz/run_job.sh).

| Option set | Options | Why |
| --- | --- | --- |
| default | Every option off. | The [IEEE 802.1Q-2018, Table 10-4](https://standards.ieee.org/ieee/802.1Q/6844/) profile that the first unit build tests. |
| milan-scale | LWSRP_MILAN and LWSRP_SCALE on. | The [Milan profile](tester.md#test-both-registrar-profiles) changes received Leave; the scale options change lookup, timers and transmit. |
| end-station | LWSRP_SCALE and the five end-station switches on, with one-port participants. | The [end-station build](tester.md#test-the-end-station-switches); LWSRP_LEAN_VALIDATE changes the parser itself. |

The first two are the option sets of [issue 24](https://github.com/kebag-logic/lwSRP/issues/24): both Registrar profiles, and both scale settings.
The end-station set adds the [switches](integrator.md#port-platform-services) that [pull request 22](https://github.com/kebag-logic/lwSRP/pull/22) added to the receive path.
Its stateful harnesses use one port, as [one-port propagation](integrator.md#one-port-propagation) assumes.

## Checks

The sanitizers report memory errors, undefined behaviour and leaks.
The harnesses also check these contracts from the [MRP interface](../src/include/shish_lan/mrp.h):

- A rejected PDU delivers no event and no LeaveAll.
- Every sent PDU fits its buffer and passes the library's own parser.
- A port that holds a refused PDU refuses receive and local declarations.
- Results are documented error codes, or the send port's own refusal.
- Indications name a configured port and carry values the decoder can produce.
- Destroying an application frees every allocation.

The [allocation port](../fuzz/fuzz_alloc.c) replaces the hosted one, counting allocations and failing a chosen one.

## Build and seed

Install [Clang](https://clang.llvm.org/) with its libFuzzer runtime, and [CMake](https://cmake.org/cmake/help/latest/).
The [job script](../fuzz/run_job.sh) also needs [Bash](https://www.gnu.org/software/bash/), [GNU coreutils](https://www.gnu.org/software/coreutils/) and [GNU diffutils](https://www.gnu.org/software/diffutils/).
It locks with [flock](https://man7.org/linux/man-pages/man1/flock.1.html) from util-linux.
The [capture importer](../fuzz/import_pcap.py) needs [Python](https://docs.python.org/3/) 3.
Set FUZZ_WORK to a writable scratch directory outside the checkout, one per checkout.
Run these commands from the repository root.

~~~sh
cmake -S fuzz -B "$FUZZ_WORK/build-default" -DCMAKE_C_COMPILER=clang
cmake --build "$FUZZ_WORK/build-default"
"$FUZZ_WORK/build-default/make_seeds" "$FUZZ_WORK/seeds"
~~~

The [build definition](../fuzz/CMakeLists.txt) accepts LWSRP_MILAN, LWSRP_SCALE and LWSRP_FUZZ_END_STATION.
It reads the scale definitions from the [library build](../CMakeLists.txt), so the two cannot drift.
Use one build directory per combination.
The [seed generator](../fuzz/make_seeds.c) keeps each distinct PDU that [mrp_transmit](../src/include/shish_lan/mrp.h) offers.
Its applications declare values, send Join and LeaveAll, then withdraw some values.
The [dictionary](../fuzz/mrpdu.dict) lists VectorHeaders, packed events and Message headers.

The [capture importer](../fuzz/import_pcap.py) adds MRPDUs from [classic pcap files](https://www.tcpdump.org/manpages/pcap-savefile.5.html), before or after any job.
It drops the Ethernet addresses and every C-tag and S-tag.
Each parser seed's name includes its application, so one PDU under two EtherTypes gives two seeds.
It refuses a file that is not a classic Ethernet capture, naming it, and reports and skips a truncated record.
It cuts an MRPDU longer than a record's 65535 octets, reports the cut once with its length, and finds repeats after the cut.
Imported PDUs keep their stream and address values, so keep them out of the repository.
The self-test option imports synthetic captures and compares the name and content of every seed written.
Its cases cover all four pcap magics, the link-type and file refusals, tags, other EtherTypes, repeats and truncations.

~~~sh
python3 fuzz/import_pcap.py --out "$FUZZ_WORK/seeds" capture.pcap
python3 fuzz/import_pcap.py --self-test
~~~

## Run a job

The [job script](../fuzz/run_job.sh) runs one restartable job: one libFuzzer process for a seed and a time.
Under a lock, each job rebuilds what changed and writes the generated seeds once per build of the seed generator.
It then adds every seed of its harness that the shared corpus lacks or holds with other content.
So generated and imported seeds reach the corpus in either order, and concurrent jobs are safe.
A seed that the generator regenerated with new content also replaces the corpus copy of the same name.
Each run appends to its log under FUZZ_WORK/logs, so a restart keeps the earlier log.
Each run names its artifacts SEED-START-PID-KIND-HASH: its seed, start time in Unix seconds and script process ID, then libFuzzer's kind and hash.
It classifies its exit by those alone.
A finding of another job on the same harness does not change it.
The script refuses a FUZZ_WORK inside the checkout.

~~~sh
FUZZ_WORK="$FUZZ_WORK" fuzz/run_job.sh msrp 7 1200 milan-scale
~~~

The [job list](../fuzz/fuzz-jobs.txt) gives one 20-minute line per harness and option set.
Replace the seed placeholder with a positive integer that no running job uses.

| Exit | Meaning | What to do |
| --- | --- | --- |
| 0 | The time ended without a finding. | Nothing. |
| 1 | A finding, with a crash, leak or OOM input. | Reproduce it as below. |
| 2 | A usage error, including a FUZZ_WORK inside the checkout through any symlinked path. | Fix the command. |
| 3 | A setup failure, or libFuzzer stopped without writing an input. | Read the job's standard error and log. |
| 4 | Only a timeout, with a timeout input. | Triage it as below. |
| 5 | A stop, as defined under [Stops](#stops), with no input from this run. | Restart the job if its time is still wanted. |

A slow-unit input is information, not a finding, and does not change the exit status.

### Stops

This is the whole contract for stopping a job:

- C1, restartable: a job that ends by itself, or is stopped as C4 and C5 describe, loses only its own time.
  This holds at any moment, and FUZZ_WORK stays usable by later and concurrent jobs.
- C2, order: a job's exit status is the first that applies.
  It is 0 if libFuzzer ended cleanly, 1 for a finding input and 4 for only a timeout input.
  Otherwise it is 5 for a stop, and 3 for anything else.
- C3, a stop: the script received SIGTERM or SIGINT before it exited, or libFuzzer reported an interruption (its status 72).
  Either is a stop only when this run wrote no input; with an input, C2 gives 1 or 4.
- C4, how to stop: send SIGTERM to the job script or to its process group.
  Then no build, seeding or libFuzzer process outlives the job.
- C5, SIGINT: it acts as SIGTERM where the shell delivers it.
  A job started with SIGINT ignored, as a non-interactive shell starts its background jobs, may not see it: use SIGTERM.
- C6, not covered: a signal sent only to a child process of the job is not specified.
  A SIGKILL, or a stop before the script has set its handler, ends the script with 128 plus the signal number.
  After a SIGKILL to the script, its running step may outlive it.
  A SIGKILL that reaches the build's own processes, or a host failure, can leave an unfinished program in the build directory.
  Later jobs then exit 3.
  Delete the job's FUZZ_WORK/build-BUILD (BUILD is its option set), and the next job rebuilds it.
  Without a writable standard error, a usage error or a stop exits 3.
- C7, timeout: under [timeout](https://www.gnu.org/software/coreutils/manual/html_node/timeout-invocation.html), the command exits with timeout's own status 124.
  The job log records a stop while libFuzzer runs; a stop during setup is reported on standard error only.
- C8, one FUZZ_WORK per checkout: this is an instruction, and the script does not check it.
  A build directory keeps building the source it was configured from, so a second checkout would fuzz the first one's code.

## Reproduce a finding

A finding keeps its input under FUZZ_WORK/artifacts, in the directory of its option set and harness.
The input's name starts with its run's name, which the run's header line in the log gives.
The job log names the sanitizer report or the broken check.
Run the harness binary with that input to reproduce it.
Shrink it with the minimize options, writing the result under FUZZ_WORK so that nothing lands in the checkout.

~~~sh
"$FUZZ_WORK/build-default/fuzz_msrp" "$FUZZ_WORK/artifacts/default-msrp/RUN-crash-HASH"
"$FUZZ_WORK/build-default/fuzz_msrp" -minimize_crash=1 -runs=100000 \
  -exact_artifact_path="$FUZZ_WORK/minimized-msrp" "$FUZZ_WORK/artifacts/default-msrp/RUN-crash-HASH"
~~~

Triage a timeout by replaying its input alone on an idle core, as in the first command.
If it executes within a second, host load caused the timeout, and the input is not a finding.
If the replay also stops on the timeout, the input is a hang: treat it as a finding.
Decode the records to recover the PDUs and events.
Replay them in a [unit test](../tests/unit/receive_test.c) that fails before the fix.

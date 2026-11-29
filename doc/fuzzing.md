<!-- SPDX-License-Identifier: Apache-2.0 -->
# Fuzz the receive path

The [fuzz directory](../fuzz/) holds [libFuzzer](https://llvm.org/docs/LibFuzzer.html) harnesses for every MRP receive path.
They run the library sources under AddressSanitizer and UndefinedBehaviorSanitizer.
A separate [build definition](../fuzz/CMakeLists.txt) keeps the library build and its unit target unchanged.
Read the [tester guide](tester.md) for the unit and scenario suites.

## Harnesses

| Harness | Entry point | What it reaches |
| --- | --- | --- |
| [MRPDU parser](../fuzz/fuzz_mrpdu.c) | [mrpdu_parse](../src/include/shish_lan/mrp_pdu.h) | VectorHeaders, FirstValues, packed events and LeaveAll, with MSRP, MVRP or MMRP decoding. |
| [MSRP](../fuzz/fuzz_msrp.c) | [mrp_rx](../src/include/shish_lan/mrp.h) | Talker, Listener and Domain registrations on three ports, with state machines and propagation. |
| [MVRP](../fuzz/fuzz_mvrp.c) | [mrp_rx](../src/include/shish_lan/mrp.h) | VID registrations on three ports, with state machines. |
| [MMRP](../fuzz/fuzz_mmrp.c) | [mrp_rx](../src/include/shish_lan/mrp.h) | Service and MAC registrations, without an AttributeListLength. |

The clauses are [IEEE 802.1Q-2018, clauses 10.8, 11.2 and 35.2](https://standards.ieee.org/ieee/802.1Q/6844/).
The parser harness takes one application octet, then the MRPDU.
The other three use the [stateful driver](../fuzz/mrp_driver.c).
Its input is a sequence of records, described in the [record header](../fuzz/fuzz_record.h).
A record is one operation octet, a two-octet length and that payload.
Records receive PDUs, tick timers, offer transmits, declare, withdraw, change port roles and fail allocations.
Each received PDU is copied into a buffer of exactly its length.

## Checks

The sanitizers report memory errors, undefined behaviour and leaks.
The harnesses also check these contracts from the [MRP interface](../src/include/shish_lan/mrp.h):

- A rejected PDU delivers no event and no LeaveAll.
- Every sent PDU fits its buffer and passes the library's own parser.
- A port that holds a refused PDU refuses receive.
- Results are documented error codes, or the send port's own refusal.
- Indications name a configured port and carry values the decoder can produce.
- Destroying an application frees every allocation.

The [allocation port](../fuzz/fuzz_alloc.c) replaces the hosted one, counting allocations and failing a chosen one.

## Build and seed

Install [Clang](https://clang.llvm.org/) with its libFuzzer runtime, and [CMake](https://cmake.org/cmake/help/latest/).
Set FUZZ_WORK to a writable scratch directory outside the checkout.
Run these commands from the repository root.

~~~sh
cmake -S fuzz -B "$FUZZ_WORK/build-default" -DCMAKE_C_COMPILER=clang
cmake --build "$FUZZ_WORK/build-default"
"$FUZZ_WORK/build-default/make_seeds" "$FUZZ_WORK/seeds"
~~~

The [build definition](../fuzz/CMakeLists.txt) accepts the library's LWSRP_MILAN and LWSRP_SCALE options.
Use one build directory per combination.
The [seed generator](../fuzz/make_seeds.c) keeps each distinct PDU that [mrp_transmit](../src/include/shish_lan/mrp.h) offers.
Its applications declare values, send Join and LeaveAll, then withdraw some values.
The [dictionary](../fuzz/mrpdu.dict) lists VectorHeaders, packed events and Message headers.

The [capture importer](../fuzz/import_pcap.py) adds MRPDUs from classic pcap files.
It drops the Ethernet header, VLAN tags and MAC addresses.
Imported PDUs keep their stream and address values, so keep them out of the repository.

~~~sh
python3 fuzz/import_pcap.py --out "$FUZZ_WORK/seeds" capture.pcap
~~~

## Run a job

The [job script](../fuzz/run_job.sh) runs one restartable job: one libFuzzer process for a seed and a time.
It builds and seeds FUZZ_WORK on first use, under a lock, so concurrent jobs are safe.
Jobs on one harness and build share a corpus, so a stopped job loses only its own time.

~~~sh
FUZZ_WORK="$FUZZ_WORK" fuzz/run_job.sh msrp 7 1200 milan-scale
~~~

The [job list](../fuzz/fuzz-jobs.txt) gives one 20-minute line per harness and build.
Replace the seed placeholder with a positive integer that no running job uses.
A job exits zero when its time ends without a finding.

## Reproduce a finding

A finding stops its job with a nonzero exit and keeps the input under FUZZ_WORK/artifacts.
The job log under FUZZ_WORK/logs names the sanitizer report or the broken check.
Run the harness binary with that input to reproduce it.
Add the minimize_crash option to shrink it before writing a test.

~~~sh
"$FUZZ_WORK/build-default/fuzz_msrp" "$FUZZ_WORK/artifacts/default-msrp/crash-HASH"
"$FUZZ_WORK/build-default/fuzz_msrp" -minimize_crash=1 -runs=100000 "$FUZZ_WORK/artifacts/default-msrp/crash-HASH"
~~~

Decode the records to recover the PDUs and events.
Replay them in a [unit test](../tests/unit/receive_test.c) that fails before the fix.

<!-- SPDX-License-Identifier: Apache-2.0 -->
# Changelog

## Unreleased

### Leave received in LV with the Milan option

With [milan_rapid_leave](src/include/shish_lan/mrp.h), a Leave received in LV now withdraws at once, as one received in IN does.
The [MAD](src/core/mrp_mad.c) stops the leave timer, enters MT and gives one Leave indication.
Before, a Leave soon after a LeaveAll or Re-declare! waited for that timer.
[Milan v1.2, clause 4.2.7.2.2](https://milanav.com/milan-faqs/) names only the IN cell.
Its purpose, no wait of one LeaveTime for an explicit withdrawal, covers LV too.
Received and transmitted LeaveAll and Re-declare! still start the leave timer.
A replaced registration in LV also leaves through the received Leave, still with one Leave before the Join.
Builds without the option keep [IEEE 802.1Q-2018, Table 10-4](https://standards.ieee.org/ieee/802.1Q/6844/).
The [profile tests](tests/unit/milan_test.c) and the [reversal runner](tests/check_reversals.py) cover both cells.

### MVRP value 0

A received VID 0 now registers the PVID of the receiving port, which the new `port_vid` callback of [mvrp_ctx](src/include/shish_lan/mvrp.h) gives.
This follows [IEEE 802.1Q-2018, clause 11.2.3.1.7](https://standards.ieee.org/ieee/802.1Q/6844/).
Before, a message with it was malformed.
Covered by the [receive tests](tests/unit/receive_test.c).

### Talker type changes in place

A received New now replaces an opposite Talker registration, as JoinIn and JoinMt do.
This follows [IEEE 802.1Q-2018, clause 35.2.6](https://standards.ieee.org/ieee/802.1Q/6844/).
Where the port does not declare the old type, the [MAD](src/core/mrp_mad.c) reuses its instance for the new type.
A host Join of the other Talker type changes an unregistered declaration in place, with no Leave of the old type.
The declaration's Applicant restarts, so the new type goes out at the next transmission.
A change of type then needs no second instance on the receiving port or on the host's declaring ports.
MAP propagation keeps one declaration per type, so a remaining talker of the other type stays declared.
When one PDU carries both Talker types for a StreamID, Talker Failed stands in either Message order.
Received Leave, In and Mt create no state for a value the port neither declares nor registers.
This follows note 11 of [IEEE 802.1Q-2018, Table 10-3](https://standards.ieee.org/ieee/802.1Q/6844/).
The [receive tests](tests/unit/receive_test.c) and [boundary tests](tests/unit/review_test.c) cover both rules.
The [reversal runner](tests/check_reversals.py) plants a regression of each new path.

### Receive-path fuzz harnesses

[Pull request 23](https://github.com/kebag-logic/lwSRP/pull/23) adds libFuzzer harnesses for [issue 24](https://github.com/kebag-logic/lwSRP/issues/24).
They cover the [MRPDU parser](src/core/mrp_pdu.c) and the MSRP, MVRP and MMRP receive paths, under AddressSanitizer and UndefinedBehaviorSanitizer.
They run in the default, milan-scale and end-station option sets, from a separate [build definition](fuzz/CMakeLists.txt).
The [job script](fuzz/run_job.sh), its [job list](fuzz/fuzz-jobs.txt) and the [capture importer](fuzz/import_pcap.py) support long campaigns on idle cores.
The [fuzzing guide](doc/fuzzing.md) describes how to build, run and reproduce.
No library source, test or root build file changes.

### Build options for an end station's MRP work

[Pull request 22](https://github.com/kebag-logic/lwSRP/pull/22) adds nine build options, each off by default.
They serve [milan-fpga issue 977](https://github.com/kebag-logic/milan-fpga/issues/977) and [issue 872](https://github.com/kebag-logic/milan-fpga/issues/872).
Both are part of [issue 665](https://github.com/kebag-logic/milan-fpga/issues/665).
Each option is a preprocessor switch whose default value is 0.
With every option at 0, the library's objects are byte-identical to the previous revision's at -O0, -O2 and -Os without debug information.
Build every translation unit with the same values.
The [integrator guide](doc/integrator.md#port-platform-services) states each option's cost and contract.

| Option | How it is set | When set |
| --- | --- | --- |
| [LWSRP_TIMER_SLOTS](src/ports/timer.h) | [LWSRP_SCALE](CMakeLists.txt) sets 64. | A tick visits only its wheel slot's timers, in the list walk's order. |
| [LWSRP_ATTR_KEY](src/include/shish_lan/mrp.h) | Set by the lookup buckets, so by LWSRP_SCALE. | Each attribute keeps its attr_key octet, compared before attr_cmp and attr_replaces. |
| [LWSRP_ATTR_BUCKETS](src/core/mrp_mad.c) | LWSRP_SCALE sets 16. | A lookup scans one bucket by key, each bucket in the list's order. |
| [LWSRP_TX_MERGE](src/core/mrp_mad.c) | LWSRP_SCALE sets 1. | Runs of encoded vectors are merged; a strictly descending Message is reversed in place. |
| [LWSRP_ONE_PORT_MAP](src/core/mrp_mad.c) | Defined directly for every source. | A one-port participant reserves no propagation target and calls no map_join or map_leave. |
| [LWSRP_LEAN_VALIDATE](src/core/mrp_pdu.c) | Defined directly for every source. | The parser's validation pass leaves the decoded value unzeroed. |
| [LWSRP_RAPID_REPLACE](src/core/mrp_mad.c) | Defined directly for every source. | A replaced registration that rLv! left MT takes no leave timer event. |
| [LWSRP_LEAN_COPY](src/core/mrp_mad.c) | Defined directly for every source. | Copies stop at what is used: a rewritten Registrar row, a value's stored length, octet stores. |
| [LWSRP_LEAN_TX](src/core/mrp_mad.c) | Defined directly for every source. | An Applicant that tx! leaves unchanged takes none, and empty AttributeType words are passed over. |

LWSRP_SCALE selects only the first four options; it does not select the end-station options.
No option changes a transmitted octet, an indication, an observation, a receive-filter call, or their order.
One exception is allowed: [one-port propagation](doc/integrator.md#one-port-propagation).
With LWSRP_ONE_PORT_MAP, a one-port participant never calls its propagation policy.
A refused reservation then no longer refuses the receive; the event is applied instead.
Three options narrow the [application callback contract](doc/integrator.md#application-callback-contract).
Under LWSRP_LEAN_VALIDATE, decode_attr's result must not depend on its output buffer's prior content.
Under LWSRP_TX_MERGE, encode_attr may run again for a moved vector, so it must depend on its type and value only.
The key and the buckets call attr_cmp and attr_replaces less often.
The [tester guide](doc/tester.md#differential-traces) lists the checks for each option.

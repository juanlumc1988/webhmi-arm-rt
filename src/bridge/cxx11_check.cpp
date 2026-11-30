// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Compiles the bridge's header-only templates as C++11, the standard the
// bridge is held to (docs/adr/0001). Templates are only checked when they are
// instantiated, and the tests that use them are built as C++17, so without this
// translation unit a C++14 or C++17 construct could creep in unnoticed. Every
// bridge header with a template gets an explicit instantiation here.

#include "webhmi/bridge/clock.h"            // IWYU pragma: keep
#include "webhmi/bridge/command_channel.h"  // IWYU pragma: keep
#include "webhmi/bridge/contract.h"
#include "webhmi/bridge/seqlock.h"
#include "webhmi/bridge/spsc_ring.h"
#include "webhmi/bridge/triple_buffer.h"

namespace webhmi {
namespace bridge {

template class SpscRing<TelemetryEvent>;
template class SpscRing<Command>;
template class Seqlock<Status>;
template class TripleBuffer<Setpoints>;

}  // namespace bridge
}  // namespace webhmi

// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <map>
#include <optional>
#include <vector>

#include "TGraph.h"

namespace naja::TG {

/// Numerical propagation over the graph's data DAG. One run is one explicit
/// timing context; callers must analyze unrelated clocks/transitions separately.
/// Values use one caller-chosen time unit consistently throughout the run.
/// No cell characterization, clock scheduling or capture constraints are inferred.
class TStaticTimingAnalysis {
  public:
    TStaticTimingAnalysis() = delete;

    struct Range {
      double min {0};
      double max {0};
    };
    struct Required {
      std::optional<double> setup; ///< Latest allowed arrival (upper bound).
      std::optional<double> hold;  ///< Earliest allowed arrival (lower bound).
    };
    struct Inputs {
      /// Explicit finite nonnegative min/max delays, including connectivity.
      /// Every enabled data edge requires an annotation, even if unreachable.
      std::map<TGraph::EdgeId, Range> delays;
      /// Finite ordered early/late arrivals at root nodes of the data DAG.
      /// Signed offsets are allowed. Unseeded roots remain unreachable.
      std::map<TGraph::NodeId, Range> arrivals;
      /// Finite signed endpoint bounds. Missing bounds mean unconstrained.
      std::map<TGraph::NodeId, Required> required;
    };
    enum class Execution { Serial, Parallel };
    struct NodeTiming {
      std::optional<Range> arrival;
      /// Min/max accumulated edge delays from any seeded startpoint, excluding
      /// its arrival offset. Extrema need not belong to the arrival-extreme paths.
      std::optional<Range> pathDelay;
      Required required;
      std::optional<double> setupSlack; ///< setup required - late arrival.
      std::optional<double> holdSlack;  ///< early arrival - hold required.
    };
    struct Result {
      /// Immutable-by-convention value snapshot indexed by NodeId. Dead slots
      /// are nullopt; live unreachable nodes still have a NodeTiming record.
      /// IDs describe the input graph at run time, not later edits/slot reuse.
      std::vector<std::optional<NodeTiming>> nodes;
    };

    /// State edges (including legacy incoming flop-Q arcs), disabled edges and
    /// data-disabled edges are excluded. DataOnly/ClockPass dependencies remain.
    /// Capture edges are not data edges. No latch transparency is invented.
    /// The graph and annotations must remain unchanged during execution.
    /// Each run validates current IDs; callers own annotation lifetime across edits.
    /// Throws invalid_argument for invalid annotations, missing data or a seeded
    /// node with incoming data; logic_error for a data cycle, overflow_error for
    /// non-finite arithmetic. Never mutates the graph or returns partial results.
    static Result run(const TGraph& graph, const Inputs& inputs,
      Execution execution = Execution::Serial);
};

}  // namespace naja::TG

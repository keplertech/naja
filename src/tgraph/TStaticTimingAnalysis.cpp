// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
// SPDX-License-Identifier: Apache-2.0

#include "TStaticTimingAnalysis.h"
#include "NajaPerf.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

#include <tbb/parallel_for.h>

namespace naja::TG {
namespace {

using Analysis = TStaticTimingAnalysis;
using Range = Analysis::Range;

bool isDataEdge(const TGraph& graph, const TEdge& edge) {
  return edge.isAlive() && !edge.isDisabled() && !edge.isDataDisabled() &&
    edge.getKind() != TEdge::Kind::State &&
    !graph.getNode(edge.getTarget())->isFlopDataOutput();
}

void checkRange(const Range& range, bool delay) {
  if (!std::isfinite(range.min) || !std::isfinite(range.max) ||
      range.min > range.max || (delay && range.min < 0)) {
    throw std::invalid_argument("TStaticTimingAnalysis: invalid min/max range");
  }
}

double finite(double value) {
  if (!std::isfinite(value)) {
    throw std::overflow_error("TStaticTimingAnalysis: non-finite timing result");
  }
  return value;
}

void merge(std::optional<Range>& target, const Range& candidate) {
  if (!target) target = candidate;
  else {
    target->min = std::min(target->min, candidate.min);
    target->max = std::max(target->max, candidate.max);
  }
}

void upperBound(std::optional<double>& target, double candidate) {
  if (!target || candidate < *target) target = candidate;
}

void lowerBound(std::optional<double>& target, double candidate) {
  if (!target || candidate > *target) target = candidate;
}

template<typename Function>
void visit(const std::vector<TGraph::NodeId>& level,
    Analysis::Execution execution, const Function& function) {
  if (execution == Analysis::Execution::Parallel) {
    tbb::parallel_for(size_t{0}, level.size(), [&](size_t i) { function(level[i]); });
  } else {
    for (auto node : level) function(node);
  }
}

}  // namespace

TStaticTimingAnalysis::Result TStaticTimingAnalysis::run(
    const TGraph& graph, const Inputs& inputs, Execution execution) {
  NajaPerf::Scope scope("TStaticTimingAnalysis::run");
  if (execution != Execution::Serial && execution != Execution::Parallel) {
    throw std::invalid_argument("TStaticTimingAnalysis: invalid execution policy");
  }
  const auto size = graph.getNodesStorage().size();
  std::vector<bool> enabled(graph.getEdgesStorage().size(), false);
  // Dense read-only delays avoid shared map access in the propagation loops.
  std::vector<Range> delays(enabled.size());
  std::vector<size_t> degree(size, 0);
  for (const auto& [id, delay] : inputs.delays) {
    if (!graph.isEdgeValid(id)) {
      throw std::invalid_argument("TStaticTimingAnalysis: delay on invalid edge");
    }
    checkRange(delay, true);
  }
  for (const auto& edge : graph.getEdgesStorage()) {
    if (!isDataEdge(graph, edge)) continue;
    const auto id = edge.getIndex();
    const auto delay = inputs.delays.find(id);
    if (delay == inputs.delays.end()) {
      throw std::invalid_argument("TStaticTimingAnalysis: missing delay on edge " + std::to_string(id));
    }
    enabled[id] = true;
    delays[id] = delay->second;
    ++degree[edge.getTarget()];
  }

  Result result;
  result.nodes.resize(size);
  std::vector<TGraph::NodeId> frontier;
  for (const auto& node : graph.getNodesStorage()) {
    if (!node.isAlive()) continue;
    result.nodes[node.getIndex()].emplace();
    if (!degree[node.getIndex()]) frontier.push_back(node.getIndex());
  }
  for (const auto& [id, arrival] : inputs.arrivals) {
    if (!graph.isNodeValid(id) || degree[id]) {
      throw std::invalid_argument("TStaticTimingAnalysis: arrival requires a live data root");
    }
    checkRange(arrival, false);
    result.nodes[id]->arrival = arrival;
    result.nodes[id]->pathDelay = Range{0, 0};
  }
  for (const auto& [id, required] : inputs.required) {
    if (!graph.isNodeValid(id) ||
        (required.setup && !std::isfinite(*required.setup)) ||
        (required.hold && !std::isfinite(*required.hold))) {
      throw std::invalid_argument("TStaticTimingAnalysis: invalid required time");
    }
    result.nodes[id]->required = required;
  }

  std::vector<std::vector<TGraph::NodeId>> levels;
  size_t visited = 0;
  while (!frontier.empty()) {
    std::sort(frontier.begin(), frontier.end());
    visited += frontier.size();
    levels.push_back(std::move(frontier));
    frontier.clear();
    for (auto id : levels.back()) {
      for (auto edgeId : graph.getNode(id)->getOutEdges()) {
        if (!enabled[edgeId]) continue;
        const auto target = graph.getEdge(edgeId)->getTarget();
        if (--degree[target] == 0) frontier.push_back(target);
      }
    }
  }
  if (visited != graph.getNodesCount()) {
    throw std::logic_error("TStaticTimingAnalysis: enabled data cycle; no edges were disabled");
  }

  for (const auto& level : levels) {
    visit(level, execution, [&](TGraph::NodeId id) {
      auto& node = *result.nodes[id];
      for (auto edgeId : graph.getNode(id)->getInEdges()) {
        if (!enabled[edgeId]) continue;
        const auto& source = *result.nodes[graph.getEdge(edgeId)->getSource()];
        if (!source.arrival) continue;
        const auto& delay = delays[edgeId];
        merge(node.arrival, {finite(source.arrival->min + delay.min),
          finite(source.arrival->max + delay.max)});
        merge(node.pathDelay, {finite(source.pathDelay->min + delay.min),
          finite(source.pathDelay->max + delay.max)});
      }
    });
  }
  for (auto level = levels.rbegin(); level != levels.rend(); ++level) {
    visit(*level, execution, [&](TGraph::NodeId id) {
      auto& node = *result.nodes[id];
      for (auto edgeId : graph.getNode(id)->getOutEdges()) {
        if (!enabled[edgeId]) continue;
        const auto& target = *result.nodes[graph.getEdge(edgeId)->getTarget()];
        const auto& delay = delays[edgeId];
        if (target.required.setup) {
          upperBound(node.required.setup, finite(*target.required.setup - delay.max));
        }
        if (target.required.hold) {
          lowerBound(node.required.hold, finite(*target.required.hold - delay.min));
        }
      }
      if (node.arrival) {
        if (node.required.setup) node.setupSlack = finite(*node.required.setup - node.arrival->max);
        if (node.required.hold) node.holdSlack = finite(node.arrival->min - *node.required.hold);
      }
    });
  }
  return result;
}

}  // namespace naja::TG

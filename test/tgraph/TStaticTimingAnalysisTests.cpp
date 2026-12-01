// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
// SPDX-License-Identifier: Apache-2.0

#include "TStaticTimingAnalysis.h"

#include <algorithm>
#include <functional>
#include <limits>
#include <numeric>
#include <random>
#include <stdexcept>

#include <gtest/gtest.h>
#include <tbb/global_control.h>

using namespace naja::TG;
using STA = TStaticTimingAnalysis;

namespace {

void expectRange(const std::optional<STA::Range>& range, double min, double max) {
  ASSERT_TRUE(range);
  EXPECT_DOUBLE_EQ(min, range->min);
  EXPECT_DOUBLE_EQ(max, range->max);
}

void expectSame(const STA::Result& first, const STA::Result& second) {
  ASSERT_EQ(first.nodes.size(), second.nodes.size());
  for (size_t i = 0; i < first.nodes.size(); ++i) {
    ASSERT_EQ(first.nodes[i].has_value(), second.nodes[i].has_value());
    if (!first.nodes[i]) continue;
    const auto& a = *first.nodes[i];
    const auto& b = *second.nodes[i];
    ASSERT_EQ(a.arrival.has_value(), b.arrival.has_value());
    if (a.arrival) expectRange(b.arrival, a.arrival->min, a.arrival->max);
    ASSERT_EQ(a.pathDelay.has_value(), b.pathDelay.has_value());
    if (a.pathDelay) expectRange(b.pathDelay, a.pathDelay->min, a.pathDelay->max);
    EXPECT_EQ(a.required.setup, b.required.setup);
    EXPECT_EQ(a.required.hold, b.required.hold);
    EXPECT_EQ(a.setupSlack, b.setupSlack);
    EXPECT_EQ(a.holdSlack, b.holdSlack);
  }
}

}  // namespace

TEST(TStaticTimingAnalysisTests, ChainAndIndependentBounds) {
  TGraph graph;
  auto a = graph.createNode(nullptr);
  auto b = graph.createNode(nullptr);
  auto c = graph.createNode(nullptr);
  auto ab = graph.createEdge(a, b, nullptr);
  auto bc = graph.createEdge(b, c, nullptr);
  STA::Inputs inputs;
  inputs.delays = {{ab, {1, 3}}, {bc, {2, 4}}};
  inputs.arrivals[a] = {-2, 1};
  inputs.required[c] = {10, 4};
  auto result = STA::run(graph, inputs);
  expectRange(result.nodes[c]->arrival, 1, 8);
  expectRange(result.nodes[c]->pathDelay, 3, 7);
  EXPECT_EQ(2, *result.nodes[c]->setupSlack);
  EXPECT_EQ(-3, *result.nodes[c]->holdSlack);
  EXPECT_EQ(6, *result.nodes[b]->required.setup);
  EXPECT_EQ(2, *result.nodes[b]->required.hold);
  EXPECT_EQ(3, *result.nodes[a]->required.setup);
  EXPECT_EQ(1, *result.nodes[a]->required.hold);
  EXPECT_EQ(2, *result.nodes[a]->setupSlack);
  EXPECT_EQ(-3, *result.nodes[a]->holdSlack);
}

TEST(TStaticTimingAnalysisTests, ReconvergenceAndMultipleEndpoints) {
  TGraph graph;
  for (int i = 0; i < 5; ++i) graph.createNode(nullptr);
  STA::Inputs inputs;
  inputs.delays[graph.createEdge(0, 1, nullptr)] = {1, 3};
  inputs.delays[graph.createEdge(1, 3, nullptr)] = {2, 4};
  inputs.delays[graph.createEdge(0, 2, nullptr)] = {2, 5};
  inputs.delays[graph.createEdge(2, 3, nullptr)] = {2, 4};
  inputs.delays[graph.createEdge(0, 4, nullptr)] = {1, 2};
  inputs.arrivals[0] = {0, 0};
  inputs.required[3] = {8, 5};
  inputs.required[4] = {6, 8};
  auto result = STA::run(graph, inputs);
  expectRange(result.nodes[3]->arrival, 3, 9);
  EXPECT_EQ(-1, *result.nodes[3]->setupSlack);
  EXPECT_EQ(-2, *result.nodes[3]->holdSlack);
  EXPECT_EQ(-1, *result.nodes[0]->required.setup);
  EXPECT_EQ(7, *result.nodes[0]->required.hold);
}

TEST(TStaticTimingAnalysisTests, SourceOffsetsDoNotBecomePathDelays) {
  TGraph graph;
  for (int i = 0; i < 3; ++i) graph.createNode(nullptr);
  STA::Inputs inputs;
  inputs.delays[graph.createEdge(0, 2, nullptr)] = {2, 4};
  inputs.delays[graph.createEdge(1, 2, nullptr)] = {7, 9};
  inputs.arrivals = {{0, {100, 101}}, {1, {-10, -8}}};
  inputs.required[2] = {105, -3};
  auto result = STA::run(graph, inputs);
  expectRange(result.nodes[2]->arrival, -3, 105);
  expectRange(result.nodes[2]->pathDelay, 2, 9);
  EXPECT_EQ(0, *result.nodes[2]->setupSlack);
  EXPECT_EQ(0, *result.nodes[2]->holdSlack);
}

TEST(TStaticTimingAnalysisTests, UnreachableUnconstrainedAndDeadSlots) {
  TGraph graph;
  for (int i = 0; i < 4; ++i) graph.createNode(nullptr);
  auto edge = graph.createEdge(0, 1, nullptr);
  auto removed = graph.createEdge(2, 0, nullptr);
  graph.removeEdge(removed);
  graph.removeNode(3);
  STA::Inputs inputs;
  inputs.delays[edge] = {0, 0};
  inputs.required[1] = {4, std::nullopt};
  inputs.arrivals[2] = {0, 0};
  auto result = STA::run(graph, inputs);
  EXPECT_FALSE(result.nodes[3]);
  EXPECT_FALSE(result.nodes[0]->arrival);
  EXPECT_FALSE(result.nodes[1]->setupSlack);
  EXPECT_EQ(4, *result.nodes[0]->required.setup);
  EXPECT_FALSE(result.nodes[2]->required.setup);
  EXPECT_FALSE(result.nodes[2]->setupSlack);
  EXPECT_FALSE(result.nodes[2]->holdSlack);
  expectRange(result.nodes[2]->pathDelay, 0, 0);
  EXPECT_TRUE(STA::run(TGraph{}, {}).nodes.empty());
}

TEST(TStaticTimingAnalysisTests, OneSidedConstraintsAndIntermediateBounds) {
  TGraph graph;
  for (size_t i = 0; i < 3; ++i) graph.createNode(nullptr);
  STA::Inputs inputs;
  inputs.delays[graph.createEdge(0, 1, nullptr)] = {1, 2};
  inputs.delays[graph.createEdge(1, 2, nullptr)] = {2, 3};
  inputs.arrivals[0] = {0, 0};
  inputs.required = {{1, {3, {}}}, {2, {10, {}}}};
  auto setup = STA::run(graph, inputs);
  EXPECT_EQ(3, *setup.nodes[1]->required.setup);
  EXPECT_EQ(1, *setup.nodes[0]->setupSlack);
  EXPECT_FALSE(setup.nodes[0]->holdSlack);
  inputs.required = {{1, {{}, 4}}, {2, {{}, 7}}};
  auto hold = STA::run(graph, inputs);
  EXPECT_EQ(5, *hold.nodes[1]->required.hold);
  EXPECT_EQ(-4, *hold.nodes[0]->holdSlack);
  EXPECT_FALSE(hold.nodes[0]->setupSlack);
}

TEST(TStaticTimingAnalysisTests, ParallelEdgesAndInsertionOrder) {
  std::mt19937 random(137);
  std::vector<STA::Range> delays = {{1, 8}, {2, 5}, {3, 6}};
  for (size_t trial = 0; trial < 24; ++trial) {
    std::shuffle(delays.begin(), delays.end(), random);
    TGraph graph;
    graph.createNode(nullptr);
    graph.createNode(nullptr);
    STA::Inputs inputs;
    for (auto delay : delays) inputs.delays[graph.createEdge(0, 1, nullptr)] = delay;
    inputs.arrivals[0] = {0, 0};
    inputs.required[1] = {9, 2};
    auto result = STA::run(graph, inputs, STA::Execution::Parallel);
    expectRange(result.nodes[1]->arrival, 1, 8);
    EXPECT_EQ(1, *result.nodes[0]->required.setup);
    EXPECT_EQ(1, *result.nodes[0]->required.hold);
  }
}

TEST(TStaticTimingAnalysisTests, DataViewsStateAndCaptureBoundaries) {
  TGraph graph;
  for (int i = 0; i < 8; ++i) graph.createNode(nullptr);
  auto disabled = graph.createEdge(0, 1, nullptr);
  graph.getEdge(disabled)->setDisabled(true);
  auto pruned = graph.createEdge(0, 2, nullptr);
  graph.getEdge(pruned)->setDataDisabled(true);
  auto state = graph.createEdge(0, 3, nullptr);
  graph.getEdge(state)->setKind(TEdge::Kind::State);
  graph.createEdge(0, 4, nullptr);
  graph.getNode(4)->setCellKind(TNode::CellKind::FlipFlop);
  graph.getNode(4)->setPinRole(TNode::PinRole::DataOutput);
  graph.createCaptureEdge(0, 5);
  auto dataOnly = graph.createEdge(0, 6, nullptr);
  graph.getEdge(dataOnly)->setKind(TEdge::Kind::DataOnly);
  auto clockPass = graph.createEdge(6, 7, nullptr);
  graph.getEdge(clockPass)->setKind(TEdge::Kind::ClockPass);
  STA::Inputs inputs;
  inputs.delays = {{dataOnly, {1, 2}}, {clockPass, {3, 5}}};
  inputs.arrivals[0] = {0, 0};
  inputs.required[7] = {10, 1};
  auto result = STA::run(graph, inputs);
  for (size_t id = 1; id <= 5; ++id) EXPECT_FALSE(result.nodes[id]->arrival);
  expectRange(result.nodes[7]->arrival, 4, 7);
  EXPECT_TRUE(graph.getEdge(disabled)->isDisabled());
  EXPECT_TRUE(graph.getEdge(pruned)->isDataDisabled());
  EXPECT_EQ(1u, graph.getCaptureEdgesCount());
}

TEST(TStaticTimingAnalysisTests, MissingDelaysAndInvalidIdentities) {
  TGraph graph;
  graph.createNode(nullptr);
  graph.createNode(nullptr);
  auto edge = graph.createEdge(0, 1, nullptr);
  STA::Inputs inputs;
  EXPECT_THROW(STA::run(graph, inputs), std::invalid_argument);
  inputs.delays[edge] = {0, 1};
  inputs.arrivals[1] = {0, 0};
  EXPECT_THROW(STA::run(graph, inputs), std::invalid_argument);
  inputs.arrivals.clear();
  inputs.arrivals[TGraph::kInvalidNode] = {0, 0};
  EXPECT_THROW(STA::run(graph, inputs), std::invalid_argument);
  inputs.arrivals.clear();
  inputs.required[TGraph::kInvalidNode] = {};
  EXPECT_THROW(STA::run(graph, inputs), std::invalid_argument);
  inputs.required.clear();
  graph.removeEdge(edge);
  EXPECT_THROW(STA::run(graph, inputs), std::invalid_argument);
  inputs.delays.clear();
  EXPECT_THROW(STA::run(graph, inputs, static_cast<STA::Execution>(-1)), std::invalid_argument);
}

TEST(TStaticTimingAnalysisTests, RejectsInvalidNumbersAndRanges) {
  TGraph graph;
  graph.createNode(nullptr);
  graph.createNode(nullptr);
  auto edge = graph.createEdge(0, 1, nullptr);
  const auto nan = std::numeric_limits<double>::quiet_NaN();
  const auto inf = std::numeric_limits<double>::infinity();
  STA::Inputs inputs;
  for (auto range : {STA::Range{-1, 2}, {2, 1}, {nan, 2}, {0, inf}}) {
    inputs.delays[edge] = range;
    EXPECT_THROW(STA::run(graph, inputs), std::invalid_argument);
  }
  inputs.delays[edge] = {0, 1};
  for (auto range : {STA::Range{1, -1}, {nan, 2}, {-inf, 1}}) {
    inputs.arrivals[0] = range;
    EXPECT_THROW(STA::run(graph, inputs), std::invalid_argument);
  }
  inputs.arrivals.clear();
  for (auto required : {STA::Required{nan, {}}, {inf, {}}, {{}, nan}, {{}, -inf}}) {
    inputs.required[1] = required;
    EXPECT_THROW(STA::run(graph, inputs), std::invalid_argument);
  }
}

TEST(TStaticTimingAnalysisTests, CyclesAreRejectedWithoutGraphMutation) {
  TGraph graph;
  graph.createNode(nullptr);
  graph.createNode(nullptr);
  auto forward = graph.createEdge(0, 1, nullptr);
  auto backward = graph.createEdge(1, 0, nullptr);
  STA::Inputs inputs;
  inputs.delays = {{forward, {1, 2}}, {backward, {1, 2}}};
  EXPECT_THROW(STA::run(graph, inputs), std::logic_error);
  EXPECT_THROW(STA::run(graph, inputs, STA::Execution::Parallel), std::logic_error);
  EXPECT_FALSE(graph.getEdge(forward)->isDisabled());
  EXPECT_FALSE(graph.getEdge(backward)->isDisabled());
  graph.getEdge(backward)->setDisabled(true);
  inputs.arrivals[0] = {0, 0};
  EXPECT_NO_THROW(STA::run(graph, inputs));
}

TEST(TStaticTimingAnalysisTests, OverflowIsAnErrorInEitherExecutionMode) {
  TGraph graph;
  graph.createNode(nullptr);
  graph.createNode(nullptr);
  auto edge = graph.createEdge(0, 1, nullptr);
  auto large = std::numeric_limits<double>::max();
  for (auto execution : {STA::Execution::Serial, STA::Execution::Parallel}) {
    STA::Inputs inputs;
    inputs.delays[edge] = {large, large};
    inputs.arrivals[0] = {large, large};
    EXPECT_THROW(STA::run(graph, inputs, execution), std::overflow_error);
    inputs.arrivals.clear();
    inputs.required[1] = {-large, {}};
    EXPECT_THROW(STA::run(graph, inputs, execution), std::overflow_error);
    inputs.required[1] = {{}, -large};
    EXPECT_THROW(STA::run(graph, inputs, execution), std::overflow_error);
    inputs.delays[edge] = {0, 0};
    inputs.arrivals[0] = {-large, -large};
    inputs.required[1] = {large, {}};
    EXPECT_THROW(STA::run(graph, inputs, execution), std::overflow_error);
    inputs.arrivals[0] = {large, large};
    inputs.required[1] = {{}, -large};
    EXPECT_THROW(STA::run(graph, inputs, execution), std::overflow_error);
  }
}

TEST(TStaticTimingAnalysisTests, FreshRunsAndSnapshotsAcrossSlotReuse) {
  TGraph graph;
  graph.createNode(nullptr);
  graph.createNode(nullptr);
  auto edge = graph.createEdge(0, 1, nullptr);
  STA::Inputs inputs;
  inputs.delays[edge] = {1, 2};
  inputs.arrivals[0] = {0, 0};
  inputs.required[1] = {4, 0};
  auto before = STA::run(graph, inputs);
  graph.removeNode(1);
  auto replacement = graph.createNode(nullptr);
  auto replacementEdge = graph.createEdge(0, replacement, nullptr);
  STA::Inputs fresh;
  fresh.arrivals[0] = {2, 3};
  fresh.delays[replacementEdge] = {5, 6};
  auto after = STA::run(graph, fresh);
  expectRange(before.nodes[1]->arrival, 1, 2);
  expectRange(after.nodes[replacement]->arrival, 7, 9);
  EXPECT_FALSE(after.nodes[replacement]->setupSlack);
}

TEST(TStaticTimingAnalysisTests, ExhaustivePathOracleAndParallelEquivalence) {
  // Enumerate all paths in small synthetic DAGs independently of levelized STA.
  std::mt19937 random(419);
  for (size_t trial = 0; trial < 24; ++trial) {
    TGraph graph;
    for (size_t i = 0; i < 8; ++i) graph.createNode(nullptr);
    STA::Inputs inputs;
    for (size_t u = 0; u < 7; ++u) {
      for (size_t v = std::max(size_t{2}, u + 1); v < 8; ++v) {
        if (random() % 3 == 0) continue;
        double min = random() % 4;
        inputs.delays[graph.createEdge(u, v, nullptr)] = {min, min + random() % 5};
      }
    }
    inputs.arrivals = {{0, {-3, 2}}, {1, {5, 7}}};
    inputs.required = {{6, {12, 4}}, {7, {15, 6}}};
    auto actual = STA::run(graph, inputs);
    std::vector<std::optional<STA::Range>> arrivals(8), pathDelays(8);
    auto mergeOracle = [](auto& value, double min, double max) {
      if (!value) value = STA::Range{min, max};
      else { value->min = std::min(value->min, min); value->max = std::max(value->max, max); }
    };
    for (const auto& [source, seed] : inputs.arrivals) {
      std::function<void(size_t, double, double)> walk = [&](size_t id, double min, double max) {
        mergeOracle(arrivals[id], seed.min + min, seed.max + max);
        mergeOracle(pathDelays[id], min, max);
        for (auto edgeId : graph.getNode(id)->getOutEdges()) {
          auto delay = inputs.delays.at(edgeId);
          walk(graph.getEdge(edgeId)->getTarget(), min + delay.min, max + delay.max);
        }
      };
      walk(source, 0, 0);
    }
    for (size_t id = 0; id < 8; ++id) {
      const auto& timing = *actual.nodes[id];
      ASSERT_EQ(arrivals[id].has_value(), timing.arrival.has_value());
      if (arrivals[id]) {
        expectRange(timing.arrival, arrivals[id]->min, arrivals[id]->max);
        expectRange(timing.pathDelay, pathDelays[id]->min, pathDelays[id]->max);
      }
      std::optional<double> setup, hold;
      std::function<void(size_t, double, double)> walk = [&](size_t target, double min, double max) {
        if (auto bound = inputs.required.find(target); bound != inputs.required.end()) {
          double s = *bound->second.setup - max, h = *bound->second.hold - min;
          if (!setup || s < *setup) setup = s;
          if (!hold || h > *hold) hold = h;
        }
        for (auto edgeId : graph.getNode(target)->getOutEdges()) {
          auto delay = inputs.delays.at(edgeId);
          walk(graph.getEdge(edgeId)->getTarget(), min + delay.min, max + delay.max);
        }
      };
      walk(id, 0, 0);
      EXPECT_EQ(setup, timing.required.setup);
      EXPECT_EQ(hold, timing.required.hold);
      if (setup && arrivals[id]) EXPECT_EQ(*setup - arrivals[id]->max, *timing.setupSlack);
      if (hold && arrivals[id]) EXPECT_EQ(arrivals[id]->min - *hold, *timing.holdSlack);
    }
    for (size_t threads : {1u, 2u, 4u}) {
      tbb::global_control limit(tbb::global_control::max_allowed_parallelism, threads);
      expectSame(actual, STA::run(graph, inputs, STA::Execution::Parallel));
    }
  }
}

TEST(TStaticTimingAnalysisTests, DeepGraphUsesIterativeTraversal) {
  TGraph graph;
  STA::Inputs inputs;
  const size_t count = 10000;
  for (size_t i = 0; i < count; ++i) {
    graph.createNode(nullptr);
    if (i) inputs.delays[graph.createEdge(i - 1, i, nullptr)] = {1, 2};
  }
  inputs.arrivals[0] = {0, 0};
  inputs.required[count - 1] = {2.0 * (count - 1), double(count - 1)};
  auto result = STA::run(graph, inputs);
  expectRange(result.nodes.back()->arrival, count - 1, 2.0 * (count - 1));
  EXPECT_EQ(0, *result.nodes[0]->setupSlack);
  EXPECT_EQ(0, *result.nodes[0]->holdSlack);
}

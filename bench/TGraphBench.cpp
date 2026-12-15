// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
// SPDX-License-Identifier: Apache-2.0

#include <benchmark/benchmark.h>
#include <tbb/global_control.h>

#include <stdexcept>
#include <string>
#include <vector>

#include "DNL.h"
#include "NLDB.h"
#include "NLDB0.h"
#include "NLLibrary.h"
#include "NLUniverse.h"
#include "SNLBusTerm.h"
#include "SNLBusTermBit.h"
#include "SNLDesign.h"
#include "SNLInstance.h"
#include "SNLInstTerm.h"
#include "SNLScalarNet.h"
#include "SNLScalarTerm.h"
#include "TClockPropagator.h"
#include "TConstantPropagator.h"
#include "TGraph.h"
#include "TLoopBreaker.h"
#include "TSNLGraphConstructor.h"
#include "TStaticTimingAnalysis.h"

using namespace naja::NL;
using namespace naja::TG;

namespace {
void require(bool condition) {
  if (!condition) throw std::runtime_error("Unexpected TGraph benchmark result");
}

// Independent closed-form expectations: a serial inverter chain or parallel
// inverters sharing one input. No file parsing or private designs are involved.
struct Circuit {
  Circuit(size_t size, bool fanout): size(size), fanout(fanout) {
    auto* universe = NLUniverse::create();
    auto* library = NLLibrary::create(NLDB::create(universe));
    auto* top = SNLDesign::create(library, NLName("top"));
    universe->setTopDesign(top);
    input = SNLScalarTerm::create(top, SNLTerm::Direction::Input, NLName("input"));
    auto* source = SNLScalarNet::create(top);
    input->setNet(source);
    auto* net = source;
    auto* model = NLDB0::getOrCreateNOutputScalarGate(NLDB0::GateType::Not, 1);
    for (size_t i = 0; i < size; ++i) {
      auto* instance = SNLInstance::create(top, model);
      instance->getInstTerm(NLDB0::getScalarGateSingleTerm(model))->setNet(fanout ? source : net);
      net = SNLScalarNet::create(top);
      instance->getInstTerm(NLDB0::getScalarGateNTerms(model)->getBit(0))->setNet(net);
      if (fanout || i + 1 == size) {
        auto* output = SNLScalarTerm::create(top, SNLTerm::Direction::Output);
        output->setNet(net);
        outputs.push_back(output);
      }
    }
  }
  ~Circuit() {
    naja::DNL::destroy();
    NLUniverse::get()->destroy();
  }
  Circuit(const Circuit&) = delete;
  Circuit& operator=(const Circuit&) = delete;

  size_t nodes() const { return fanout ? 3 * size + 1 : 2 * size + 2; }
  size_t edges() const { return fanout ? 3 * size : 2 * size + 1; }
  void validate(const TSNLGraphConstructor& constructor) const {
    require(constructor.getGraph().getNodesCount() == nodes());
    require(constructor.getGraph().getEdgesCount() == edges());
    require(constructor.getCoverageReport().empty());
    require(constructor.getConstructionStats().connectivityEdges == edges() - size);
    require(constructor.getGraph().getCaptureEdgesCount() == 0);
  }
  size_t size;
  bool fanout;
  SNLScalarTerm* input;
  std::vector<SNLScalarTerm*> outputs;
};

void counters(benchmark::State& state, size_t nodes, size_t edges) {
  state.SetItemsProcessed(state.iterations() * nodes);
  state.counters["nodes"] = static_cast<double>(nodes);
  state.counters["edges"] = static_cast<double>(edges);
}

void BM_TGraphConstruction(benchmark::State& state) {
  tbb::global_control serial(tbb::global_control::max_allowed_parallelism, 1);
  Circuit circuit(state.range(0), state.range(1));
  const bool cold = state.range(2);
  auto validate = [&] {
    TSNLGraphConstructor check;
    check.construct(*naja::DNL::get());
    circuit.validate(check);
  };
  validate();
  if (cold) naja::DNL::destroy();
  for (auto _: state) {
    {
      TSNLGraphConstructor constructor;
      constructor.construct(*naja::DNL::get());
      benchmark::DoNotOptimize(constructor.getGraph());
      benchmark::ClobberMemory();
    }
    if (cold) naja::DNL::destroy();
  }
  validate();
  counters(state, circuit.nodes(), circuit.edges());
}

void BM_TGraphConstantPropagation(benchmark::State& state) {
  tbb::global_control serial(tbb::global_control::max_allowed_parallelism, 1);
  Circuit circuit(state.range(0), state.range(1));
  TSNLGraphConstructor constructor;
  constructor.construct(*naja::DNL::get());
  circuit.validate(constructor);
  using Value = TConstantPropagator::Value;
  const auto root = constructor.getNode(SNLOccurrence(circuit.input));
  const std::vector<TConstantPropagator::Seed> seeds {{root, Value::Zero}};
  auto validate = [&](Value seed) {
    auto values = TConstantPropagator::run(constructor, {{root, seed}});
    const bool invert = circuit.fanout || circuit.size % 2;
    const auto expected = (seed == Value::One) != invert ? Value::One : Value::Zero;
    require(values.size() == circuit.nodes());
    require(values[root] == seed);
    for (auto* output: circuit.outputs)
      require(values[constructor.getNode(SNLOccurrence(output))] == expected);
  };
  validate(Value::One);
  for (auto _: state) {
    auto values = TConstantPropagator::run(constructor, seeds);
    benchmark::DoNotOptimize(values);
    benchmark::ClobberMemory();
  }
  validate(Value::Zero);
  counters(state, circuit.nodes(), circuit.edges());
}

struct DataGraph {
  DataGraph(size_t size, bool fanout): size(size), fanout(fanout) {
    for (size_t i = 0; i <= size; ++i) graph.createNode(nullptr);
    for (size_t i = 1; i <= size; ++i)
      graph.createEdge(fanout ? 0 : i - 1, i, nullptr);
  }
  size_t depth(size_t node) const { return fanout && node ? 1 : node; }
  std::vector<TGraph::NodeId> sinks() const {
    std::vector<TGraph::NodeId> result;
    for (size_t i = fanout ? 1 : size; i <= size; ++i) result.push_back(i);
    return result;
  }
  TGraph graph;
  size_t size;
  bool fanout;
};

void BM_TGraphClockPropagation(benchmark::State& state) {
  tbb::global_control serial(tbb::global_control::max_allowed_parallelism, 1);
  DataGraph fixture(state.range(0), state.range(1));
  auto& graph = fixture.graph;
  const auto clocks = static_cast<size_t>(state.range(2));
  for (size_t i = 0; i < clocks; ++i) graph.createClock("clock" + std::to_string(i), nullptr, 0);
  for (auto sink: fixture.sinks()) graph.createCaptureEdge(0, sink);
  auto validate = [&] {
    auto result = TClockPropagator::run(graph);
    require(result.unclockedFlopClockPins.empty());
    require(result.clockOrigins.size() == fixture.size + 1);
    for (const auto& origins: result.clockOrigins) require(origins.count() == clocks);
    for (const auto& edge: graph.getEdgesStorage()) {
      require(edge.getFromClocks().count() == clocks);
      require(edge.getToClocks().count() == clocks);
      require(!edge.hasClockCrossing());
    }
  };
  validate();
  for (auto _: state) {
    auto result = TClockPropagator::run(graph);
    benchmark::DoNotOptimize(result);
    benchmark::ClobberMemory();
  }
  validate();
  counters(state, graph.getNodesCount(), graph.getEdgesCount());
}

void BM_TGraphLoopBreaking(benchmark::State& state) {
  DataGraph fixture(state.range(0), state.range(1));
  auto& graph = fixture.graph;
  const bool cyclic = state.range(2);
  auto back = cyclic ? graph.createEdge(fixture.size, 0, nullptr) : TGraph::kInvalidEdge;
  auto validate = [&](size_t disabled) {
    require(disabled == static_cast<size_t>(cyclic));
    for (const auto& edge: graph.getEdgesStorage())
      require(edge.isDisabled() == (cyclic && edge.getIndex() == back));
  };
  validate(TLoopBreaker::run(graph));
  if (cyclic) graph.getEdge(back)->setDisabled(false);
  size_t disabled = 0;
  // One mutation per fresh fixture, including native repetitions/calibration.
  for (auto _: state) {
    disabled = TLoopBreaker::run(graph);
    benchmark::DoNotOptimize(disabled);
    benchmark::ClobberMemory();
  }
  validate(disabled);
  counters(state, graph.getNodesCount(), graph.getEdgesCount());
}

void BM_TGraphStaticTiming(benchmark::State& state) {
  tbb::global_control serial(tbb::global_control::max_allowed_parallelism, 1);
  DataGraph fixture(state.range(0), state.range(1));
  using STA = TStaticTimingAnalysis;
  const auto execution = state.range(2) ? STA::Execution::Parallel : STA::Execution::Serial;
  STA::Inputs inputs;
  inputs.arrivals[0] = {0, 0};
  for (const auto& edge: fixture.graph.getEdgesStorage()) inputs.delays[edge.getIndex()] = {1, 2};
  for (auto sink: fixture.sinks()) {
    const double depth = fixture.depth(sink);
    inputs.required[sink] = {2 * depth + 3, depth - 4};
  }
  auto validate = [&] {
    auto result = STA::run(fixture.graph, inputs, execution);
    require(result.nodes.size() == fixture.size + 1);
    for (size_t id = 0; id <= fixture.size; ++id) {
      const auto& timing = result.nodes[id];
      const double depth = fixture.depth(id);
      require(timing && timing->arrival && timing->pathDelay);
      require(timing->arrival->min == depth && timing->arrival->max == 2 * depth);
      require(timing->pathDelay->min == depth && timing->pathDelay->max == 2 * depth);
      require(timing->required.setup == 2 * depth + 3 && timing->required.hold == depth - 4);
      require(timing->setupSlack == 3 && timing->holdSlack == 4);
    }
  };
  validate();
  for (auto _: state) {
    auto result = STA::run(fixture.graph, inputs, execution);
    benchmark::DoNotOptimize(result);
    benchmark::ClobberMemory();
  }
  validate();
  counters(state, fixture.graph.getNodesCount(), fixture.graph.getEdgesCount());
}

template<typename Benchmark>
void arguments(Benchmark* benchmark, const std::string& extra = "") {
  for (int size: {63, 256, 1023}) {
    for (int fanout: {0, 1}) {
      if (extra.empty()) benchmark->Args({size, fanout});
      else if (extra == "clocks") {
        for (int clocks: {1, 128}) benchmark->Args({size, fanout, clocks});
      } else {
        for (int option: {0, 1}) benchmark->Args({size, fanout, option});
      }
    }
  }
  if (extra.empty()) benchmark->ArgNames({"size", "fanout"});
  else benchmark->ArgNames({"size", "fanout", extra});
}

BENCHMARK(BM_TGraphConstruction)->Apply([](auto* b) { arguments(b, "cold"); });
BENCHMARK(BM_TGraphConstantPropagation)->Apply([](auto* b) { arguments(b); });
BENCHMARK(BM_TGraphClockPropagation)->Apply([](auto* b) { arguments(b, "clocks"); });
BENCHMARK(BM_TGraphLoopBreaking)->Apply([](auto* b) { arguments(b, "cyclic"); })->Iterations(1);
BENCHMARK(BM_TGraphStaticTiming)->Apply([](auto* b) { arguments(b, "parallel"); });
}  // namespace

BENCHMARK_MAIN();

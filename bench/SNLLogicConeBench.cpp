// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
// SPDX-License-Identifier: Apache-2.0

#include <benchmark/benchmark.h>
#include <tbb/global_control.h>

#include <cstdlib>
#include <deque>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "DNL.h"
#include "LogicCone.h"
#include "NLDB.h"
#include "NLLibrary.h"
#include "NLUniverse.h"
#include "SNLBusTerm.h"
#include "SNLBusTermBit.h"
#include "SNLDesign.h"
#include "SNLDesignModeling.h"
#include "SNLInstance.h"
#include "SNLInstTerm.h"
#include "SNLPath.h"
#include "SNLScalarNet.h"
#include "SNLScalarTerm.h"

using namespace naja::NL;
using naja::NAJA_METRICS::LogicCone;

namespace {
using Kind = LogicCone::NodeKind;
using Direction = LogicCone::Direction;
using Edge = std::pair<size_t, size_t>;

struct Vertex {
  SNLOccurrence occurrence;
  Kind kind;
};
struct Source {
  SNLScalarNet* net;
  size_t vertex;
};

// Expected connectivity is retained independently of the DNL and cone queries.
struct Circuit {
  Circuit() {
    auto universe = NLUniverse::create();
    auto db = NLDB::create(universe);
    auto library = NLLibrary::create(db, NLName("designs"));
    auto primitives = NLLibrary::create(db, NLLibrary::Type::Primitives, NLName("primitives"));
    top = SNLDesign::create(library, NLName("top"));
    universe->setTopDesign(top);
    buffer = SNLDesign::create(primitives, SNLDesign::Type::Primitive, NLName("buffer"));
    input = SNLScalarTerm::create(buffer, SNLTerm::Direction::Input, NLName("input"));
    output = SNLScalarTerm::create(buffer, SNLTerm::Direction::Output, NLName("output"));
    SNLDesignModeling::addCombinatorialArcs({input}, {output});
    join = SNLDesign::create(primitives, SNLDesign::Type::Primitive, NLName("join"));
    left = SNLScalarTerm::create(join, SNLTerm::Direction::Input, NLName("left"));
    right = SNLScalarTerm::create(join, SNLTerm::Direction::Input, NLName("right"));
    result = SNLScalarTerm::create(join, SNLTerm::Direction::Output, NLName("result"));
    SNLDesignModeling::addCombinatorialArcs({left, right}, {result});
  }
  ~Circuit() {
    naja::DNL::destroy();
    NLUniverse::get()->destroy();
  }
  Circuit(const Circuit&) = delete;
  Circuit& operator=(const Circuit&) = delete;

  size_t add(SNLOccurrence occurrence, Kind kind) {
    vertices.push_back({occurrence, kind});
    return vertices.size() - 1;
  }
  std::vector<Source> inputs(size_t width, bool bus) {
    std::vector<Source> sources;
    start = bus ? static_cast<SNLTerm*>(SNLBusTerm::create(
      top, SNLTerm::Direction::Input, static_cast<int>(width) - 1, 0, NLName("source"))) :
      SNLScalarTerm::create(top, SNLTerm::Direction::Input, NLName("source"));
    for (auto bit: start->getBits()) {
      auto net = SNLScalarNet::create(top);
      bit->setNet(net);
      sources.push_back({net, add(SNLOccurrence(bit), Kind::Ports)});
    }
    return sources;
  }
  void outputs(const std::vector<Source>& sources, bool bus) {
    finish = bus ? static_cast<SNLTerm*>(SNLBusTerm::create(
      top, SNLTerm::Direction::Output, static_cast<int>(sources.size()) - 1, 0, NLName("sink"))) :
      SNLScalarTerm::create(top, SNLTerm::Direction::Output, NLName("sink"));
    size_t index = 0;
    for (auto bit: finish->getBits()) {
      const auto& source = sources[index++];
      bit->setNet(source.net);
      edges.emplace(source.vertex, add(SNLOccurrence(bit), Kind::Ports));
    }
  }
  Source append(Source source) {
    auto instance = SNLInstance::create(top, buffer);
    instance->getInstTerm(input)->setNet(source.net);
    auto net = SNLScalarNet::create(top);
    instance->getInstTerm(output)->setNet(net);
    auto vertex = add(SNLOccurrence(instance), Kind::Internal);
    edges.emplace(source.vertex, vertex);
    return {net, vertex};
  }
  Source merge(Source a, Source b) {
    auto instance = SNLInstance::create(top, join);
    instance->getInstTerm(left)->setNet(a.net);
    instance->getInstTerm(right)->setNet(b.net);
    auto net = SNLScalarNet::create(top);
    instance->getInstTerm(result)->setNet(net);
    auto vertex = add(SNLOccurrence(instance), Kind::Internal);
    edges.emplace(a.vertex, vertex);
    edges.emplace(b.vertex, vertex);
    return {net, vertex};
  }

  SNLDesign* top;
  SNLDesign* buffer;
  SNLDesign* join;
  SNLScalarTerm *input, *output, *left, *right, *result;
  SNLTerm *start = nullptr, *finish = nullptr;
  std::vector<Vertex> vertices;
  std::set<Edge> edges;
};

enum class Shape { Chain, Reconvergent, Fanout, HierarchyBus, SequentialBus };

void populate(Circuit& circuit, Shape shape, size_t size) {
  const bool busInput = shape == Shape::HierarchyBus or shape == Shape::SequentialBus;
  auto sources = circuit.inputs(busInput ? size : 1, busInput);
  if (shape == Shape::Chain or shape == Shape::Reconvergent) {
    auto source = sources.front();
    for (size_t stage = 0; stage < size; ++stage) {
      if (shape == Shape::Chain) {
        source = circuit.append(source);
      } else {
        auto a = circuit.append(source);
        auto b = circuit.append(source);
        source = circuit.merge(a, b);
      }
    }
    circuit.outputs({source}, false);
  } else if (shape == Shape::Fanout) {
    std::vector<Source> outputs;
    for (size_t lane = 0; lane < size; ++lane) {
      outputs.push_back(circuit.append(sources.front()));
    }
    circuit.outputs(outputs, true);
  } else if (shape == Shape::HierarchyBus) {
    auto block = SNLDesign::create(circuit.top->getLibrary(), NLName("block"));
    auto input = SNLScalarTerm::create(block, SNLTerm::Direction::Input, NLName("input"));
    auto output = SNLScalarTerm::create(block, SNLTerm::Direction::Output, NLName("output"));
    auto net = SNLScalarNet::create(block);
    input->setNet(net);
    std::vector<SNLInstance*> leaves;
    for (size_t stage = 0; stage < 4; ++stage) {
      auto leaf = SNLInstance::create(block, circuit.buffer);
      leaf->getInstTerm(circuit.input)->setNet(net);
      net = SNLScalarNet::create(block);
      leaf->getInstTerm(circuit.output)->setNet(net);
      leaves.push_back(leaf);
    }
    output->setNet(net);
    std::vector<Source> outputs;
    for (const auto& source: sources) {
      auto instance = SNLInstance::create(circuit.top, block);
      instance->getInstTerm(input)->setNet(source.net);
      auto result = SNLScalarNet::create(circuit.top);
      instance->getInstTerm(output)->setNet(result);
      auto previous = source.vertex;
      for (auto leaf: leaves) {
        auto vertex = circuit.add(SNLOccurrence(SNLPath(instance), leaf), Kind::Internal);
        circuit.edges.emplace(previous, vertex);
        previous = vertex;
      }
      outputs.push_back({result, previous});
    }
    circuit.outputs(outputs, true);
  } else {
    auto flop = SNLDesign::create(circuit.buffer->getLibrary(),
      SNLDesign::Type::Primitive, NLName("flop"));
    auto clock = SNLScalarTerm::create(flop, SNLTerm::Direction::Input, NLName("clock"));
    auto data = SNLScalarTerm::create(flop, SNLTerm::Direction::Input, NLName("data"));
    auto output = SNLScalarTerm::create(flop, SNLTerm::Direction::Output, NLName("output"));
    SNLDesignModeling::addInputsToClockArcs({data}, clock);
    SNLDesignModeling::addClockToOutputsArcs(clock, {output});
    std::vector<Source> outputs;
    for (const auto& source: sources) {
      auto instance = SNLInstance::create(circuit.top, flop);
      instance->getInstTerm(data)->setNet(source.net);
      auto net = SNLScalarNet::create(circuit.top);
      instance->getInstTerm(output)->setNet(net);
      auto vertex = circuit.add(SNLOccurrence(instance), Kind::Flop);
      circuit.edges.emplace(source.vertex, vertex);
      outputs.push_back({net, vertex});
    }
    circuit.outputs(outputs, true);
  }
}

struct ExpectedCone {
  ExpectedCone(const Circuit& circuit, Direction direction) {
    auto term = direction == Direction::FanIn ? circuit.finish : circuit.start;
    start = SNLOccurrence(term);
    for (size_t i = 0; i < circuit.vertices.size(); ++i) {
      index.emplace(circuit.vertices[i].occurrence, i);
    }
    const bool bus = dynamic_cast<SNLBusTerm*>(term);
    root = bus ? circuit.vertices.size() : index.at(start);
    if (bus) index.emplace(start, root);
    kinds.emplace(root, Kind::Root);
    std::deque<size_t> queue;
    for (auto bit: term->getBits()) {
      auto id = index.at(SNLOccurrence(bit));
      kinds[id] = Kind::Root;
      queue.push_back(id);
      if (bus) edges.emplace(root, id);
    }
    std::vector<std::vector<size_t>> adjacent(circuit.vertices.size());
    for (auto [from, to]: circuit.edges) {
      if (direction == Direction::FanIn) std::swap(from, to);
      adjacent[from].push_back(to);
    }
    while (not queue.empty()) {
      auto id = queue.front();
      queue.pop_front();
      if (kinds.at(id) == Kind::Ports or kinds.at(id) == Kind::Flop) continue;
      for (auto child: adjacent[id]) {
        edges.emplace(id, child);
        if (kinds.emplace(child, circuit.vertices[child].kind).second) {
          queue.push_back(child);
        }
      }
    }
    for (auto [id, kind]: kinds) {
      if (kind == Kind::Ports or kind == Kind::Flop) leaves.insert(id);
    }
  }

  void validate(const LogicCone& cone) const {
    std::map<size_t, Kind> actualKinds;
    std::set<Edge> actualEdges;
    std::set<Edge> actualReverseEdges;
    std::set<size_t> actualLeaves;
    const auto& nodes = cone.getNodes();
    for (const auto& node: nodes) {
      auto id = index.at(node.occurrence);
      if (not actualKinds.emplace(id, node.kind).second) {
        throw std::runtime_error("Duplicate LogicCone occurrence");
      }
      for (auto child: node.next) {
        if (not actualEdges.emplace(id, index.at(nodes.at(child).occurrence)).second) {
          throw std::runtime_error("Duplicate LogicCone edge");
        }
      }
      for (auto parent: node.prev) {
        if (not actualReverseEdges.emplace(index.at(nodes.at(parent).occurrence), id).second) {
          throw std::runtime_error("Duplicate LogicCone reverse edge");
        }
      }
    }
    for (auto leaf: cone.getLeaves()) actualLeaves.insert(index.at(nodes.at(leaf).occurrence));
    if (index.at(nodes.at(cone.getRoot()).occurrence) != root or
        actualKinds != kinds or actualEdges != edges or actualReverseEdges != edges or
        actualLeaves != leaves or actualLeaves.size() != cone.getLeaves().size()) {
      throw std::runtime_error("Unexpected LogicCone topology, kinds, or frontier");
    }
  }

  SNLOccurrence start;
  size_t root;
  std::map<SNLOccurrence, size_t> index;
  std::map<size_t, Kind> kinds;
  std::set<Edge> edges;
  std::set<size_t> leaves;
};

void measure(benchmark::State& state, Shape shape) {
  const auto size = static_cast<size_t>(state.range(0));
  const auto direction = state.range(1) ? Direction::FanOut : Direction::FanIn;
  const bool cold = state.range(2);
  // Stabilize modeled CPU work; parallel scaling is a separate measurement.
  const auto configured = std::getenv("NAJA_LOGIC_CONE_THREADS");
  const auto threads = configured ? std::stoul(configured) : 1;
  if (threads == 0 or threads > 64) throw std::runtime_error("Invalid LogicCone thread limit");
  tbb::global_control parallelism(tbb::global_control::max_allowed_parallelism, threads);
  Circuit circuit;
  populate(circuit, shape, size);
  ExpectedCone expected(circuit, direction);
  {
    LogicCone check(expected.start, direction);
    expected.validate(check);
  }
  if (cold) naja::DNL::destroy();
  for (auto _: state) {
    {
      LogicCone cone(expected.start, direction);
      benchmark::DoNotOptimize(cone);
    }
    if (cold) naja::DNL::destroy();
  }
  // Check again after repeated queries, including DNL rebuilds in cold cases.
  expected.validate(LogicCone(expected.start, direction));
  state.SetItemsProcessed(state.iterations() * expected.kinds.size());
  state.counters["threads"] = static_cast<double>(threads);
  state.counters["nodes"] = static_cast<double>(expected.kinds.size());
  state.counters["edges"] = static_cast<double>(expected.edges.size());
}

template<typename Benchmark>
void arguments(Benchmark* benchmark, int first) {
  for (int size: {first, first * 4, first * 16}) {
    for (int direction: {0, 1}) {
      for (int cold: {0, 1}) benchmark->Args({size, direction, cold});
    }
  }
  benchmark->ArgNames({"size", "fanout", "cold"});
}

void BM_LogicConeChain(benchmark::State& state) { measure(state, Shape::Chain); }
void BM_LogicConeReconvergent(benchmark::State& state) { measure(state, Shape::Reconvergent); }
void BM_LogicConeFanout(benchmark::State& state) { measure(state, Shape::Fanout); }
void BM_LogicConeHierarchyBus(benchmark::State& state) { measure(state, Shape::HierarchyBus); }
void BM_LogicConeSequentialBus(benchmark::State& state) { measure(state, Shape::SequentialBus); }
BENCHMARK(BM_LogicConeChain)->Apply([](auto* b) { arguments(b, 64); });
BENCHMARK(BM_LogicConeReconvergent)->Apply([](auto* b) { arguments(b, 16); });
BENCHMARK(BM_LogicConeFanout)->Apply([](auto* b) { arguments(b, 16); });
BENCHMARK(BM_LogicConeHierarchyBus)->Apply([](auto* b) { arguments(b, 8); });
BENCHMARK(BM_LogicConeSequentialBus)->Apply([](auto* b) { arguments(b, 16); });
}  // namespace

BENCHMARK_MAIN();

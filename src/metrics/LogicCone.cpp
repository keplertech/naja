// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "LogicCone.h"

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <utility>

#include <boost/container/small_vector.hpp>

#include <tbb/blocked_range.h>
#include <tbb/concurrent_hash_map.h>
#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>

#include "DNL.h"
#include "NLException.h"
#include "NLUniverse.h"
#include "SNLBusTerm.h"
#include "SNLBitTerm.h"
#include "SNLBitNet.h"
#include "SNLDesign.h"
#include "SNLDesignModeling.h"
#include "SNLInstance.h"
#include "SNLInstTerm.h"
#include "SNLPath.h"
#include "SNLTerm.h"
#include "SNLUtils.h"

namespace {

using namespace naja::DNL;
using namespace naja::NL;
using naja::NAJA_METRICS::LogicCone;

using PublicNode = LogicCone::Node;
using NodeID = LogicCone::NodeID;
using NodeKind = LogicCone::NodeKind;
using Direction = LogicCone::Direction;

bool designContains(const SNLDesign* root, const SNLDesign* target) {
  if (not root or not target) {
    return false;
  }
  std::vector<const SNLDesign*> stack {root};
  std::set<const SNLDesign*> visited;
  while (not stack.empty()) {
    auto design = stack.back();
    stack.pop_back();
    if (design == target) {
      return true;
    }
    if (not visited.insert(design).second) {
      continue;
    }
    for (auto instance : design->getInstances()) {
      stack.push_back(instance->getModel());
    }
  }
  return false;
}

DNLID getLocalTopID(
    DNLFull& dnl,
    const SNLOccurrence& occurrence) {
  auto localTopID = dnl.getDNLInstanceIDForDesign(occurrence.getDesign());
  // LCOV_EXCL_START
  if (localTopID == DNLID_MAX) {
    throw NLException("LogicCone start design is not present in the current DNL");
  }
  // LCOV_EXCL_STOP
  return localTopID;
}

enum class NodeKeyKind { BusRoot, Terminal };

struct NodeKey {
  NodeKeyKind kind {NodeKeyKind::Terminal};
  DNLID id {DNLID_MAX};

  bool operator==(const NodeKey& rhs) const = default;

  bool operator<(const NodeKey& rhs) const {
    if (kind != rhs.kind) {
      return kind < rhs.kind;
    }
    return id < rhs.id;
  }
};

struct Node {
  NodeKey key {};
  NodeKind kind {NodeKind::Internal};
  std::vector<NodeID> next {};
  std::vector<NodeID> prev {};
  bool expanded {false};
};

struct ConeData {
  static constexpr size_t InlineNodes = 2;
  boost::container::small_vector<Node, InlineNodes> nodes {};
  NodeID root {0};
  std::vector<NodeID> leaves {};
  bool recordLeaves {true};
  std::map<NodeKey, NodeID> indexOf {};

  static bool isLeaf(NodeKind kind) {
    return kind == NodeKind::Flop or
      kind == NodeKind::Ports or
      kind == NodeKind::Blackbox;
  }

  void eraseLeaf(NodeID id) {
    leaves.erase(std::remove(leaves.begin(), leaves.end(), id), leaves.end());
  }

  std::optional<NodeID> find(NodeKey key) const {
    // Most sequential per-bit cones contain only a root and a frontier pin.
    // Use their inline nodes as the index until a larger cone needs the map.
    if (nodes.size() <= InlineNodes) {
      for (NodeID id = 0; id < nodes.size(); ++id) {
        if (nodes[id].key == key) return id;
      }
    } else {
      auto found = indexOf.find(key);
      if (found != indexOf.end()) return found->second;
    }
    return std::nullopt;
  }

  NodeID getOrCreate(
    NodeKey key,
    NodeKind kind) {
    auto found = find(key);
    if (found) {
      auto id = *found;
      if (kind == NodeKind::Root and nodes[id].kind != NodeKind::Root) {
        if (recordLeaves and isLeaf(nodes[id].kind)) {
          eraseLeaf(id);
        }
        nodes[id].kind = NodeKind::Root;
      }
      return id;
    }

    // LCOV_EXCL_START
    if (nodes.size() >= std::numeric_limits<NodeID>::max()) {
      throw NLException("LogicCone node count exceeds NodeID capacity");
    }
    // LCOV_EXCL_STOP
    auto id = static_cast<NodeID>(nodes.size());
    nodes.push_back(Node {key, kind, {}, {}});
    if (nodes.size() == InlineNodes + 1) {
      for (NodeID i = 0; i < nodes.size(); ++i) {
        indexOf.emplace(nodes[i].key, i);
      }
    } else if (nodes.size() > InlineNodes) {
      indexOf.emplace(key, id);
    }
    if (recordLeaves and isLeaf(kind)) {
      leaves.push_back(id);
    }
    return id;
  }

  bool wouldCreateCycle(NodeID parentID, NodeID childID) const {
    if (parentID == childID) {
      return true;
    }
    // A cycle needs both a path out of the child and a path into the parent.
    if (nodes[childID].next.empty() or nodes[parentID].prev.empty()) {
      return false;
    }
    std::vector<NodeID> stack {childID};
    std::set<NodeID> visited;
    while (not stack.empty()) {
      auto current = stack.back();
      stack.pop_back();
      if (current == parentID) {
        return true;
      }
      if (not visited.insert(current).second) {
        continue; // LCOV_EXCL_LINE defensive guard for repeated graph visits
      }
      const auto& next = nodes[current].next;
      stack.insert(stack.end(), next.begin(), next.end());
    }
    return false;
  }

  void addEdge(NodeID parentID, NodeID childID) {
    auto& next = nodes[parentID].next;
    if (std::find(next.begin(), next.end(), childID) != next.end()) {
      return;
    }
    if (wouldCreateCycle(parentID, childID)) {
      return;
    }
    next.push_back(childID);
    nodes[childID].prev.push_back(parentID);
  }
};

struct NetKeyHash {
  static size_t hash(const std::pair<DNLID, SNLBitNet*>& key) {
    return std::hash<DNLID>{}(key.first) ^ (std::hash<SNLBitNet*>{}(key.second) << 1);
  }
  static bool equal(
      const std::pair<DNLID, SNLBitNet*>& a,
      const std::pair<DNLID, SNLBitNet*>& b) {
    return a == b;
  }
};
using NetTerminals = tbb::concurrent_hash_map<
    std::pair<DNLID, SNLBitNet*>, std::vector<DNLID>, NetKeyHash>;

struct LogicConeExtractor {
  LogicConeExtractor(
    DNLFull& dnl,
    Direction direction,
    DNLID localTopID,
    ConeData& data,
    NetTerminals& netTerminals):
    dnl_(dnl),
    direction_(direction),
    localTopID_(localTopID),
    data_(data),
    netTerminals_(netTerminals)
  {}

  NodeID extract(const SNLOccurrence& start) {
    // LCOV_EXCL_START
    if (not start.isValid() or
        (not start.getBitTerm() and not start.getInstTerm())) {
      throw NLException(
        "LogicCone start must be a valid single-bit "
        "SNLNetComponent occurrence");
    }
    // LCOV_EXCL_STOP

    auto startTerminal = findTerminal(start);
    // LCOV_EXCL_START
    if (not startTerminal) {
      throw NLException("LogicCone start is not present in the current DNL");
    }
    // LCOV_EXCL_STOP

    data_.nodes.reserve(2);
    auto root = data_.getOrCreate(
        {NodeKeyKind::Terminal, startTerminal->getID()},
        NodeKind::Root);
    data_.root = root;
    queue_.clear();
    addTerminal(root, *startTerminal);

    size_t cursor = 0;
    while (cursor < queue_.size()) {
      auto [parentID, terminalID] = queue_[cursor++];
      extractNet(parentID, terminalID);
    }
    return root;
  }

  private:
    const DNLInstanceFull& localTop() const {
      return dnl_.getDNLInstanceFromID(localTopID_);
    }

    bool isUnderLocalTop(const DNLInstanceFull& instance) const {
      return instance.isUnder(localTop());
    }

    bool isLocalPort(const DNLTerminalFull& terminal) const {
      if (localTopID_ == dnl_.getTop().getID()) {
        return terminal.isTopPort();
      }
      return terminal.getDNLInstance().getID() == localTopID_;
    }

    bool isBoundaryPortForDirection(const DNLTerminalFull& terminal) const {
      if (not isLocalPort(terminal)) {
        return false;
      }
      const auto portDirection =
        direction_ == Direction::FanIn ?
          SNLTerm::Direction::Input :
          SNLTerm::Direction::Output;
      return terminal.getSnlBitTerm()->getDirection() == portDirection;
    }

    const DNLInstanceFull* findInstance(const SNLPath& path) const {
      auto instance = &localTop();
      for (auto snlInstance: path.getInstances()) {
        auto& child = instance->getChildInstance(snlInstance);
        // LCOV_EXCL_START
        if (child.isNull()) {
          return nullptr;
        }
        // LCOV_EXCL_STOP
        instance = &child;
      }
      return instance;
    }

    const DNLTerminalFull* findTerminal(
      const SNLOccurrence& occurrence) const {
      if (auto bitTerm = occurrence.getBitTerm()) {
        auto instance = findInstance(occurrence.getPath());
        // LCOV_EXCL_START
        if (not instance) {
          return nullptr;
        }
        // LCOV_EXCL_STOP
        auto& terminal = instance->getTerminalFromBitTerm(bitTerm);
        // LCOV_EXCL_START
        if (terminal.isNull()) {
          return nullptr;
        }
        // LCOV_EXCL_STOP
        // LCOV_EXCL_START
        if (not isUnderLocalTop(terminal.getDNLInstance())) {
          return nullptr;
        }
        // LCOV_EXCL_STOP
        return &terminal;
      }

      auto instTerm = occurrence.getInstTerm();
      // LCOV_EXCL_START
      if (not instTerm) {
        return nullptr;
      }
      // LCOV_EXCL_STOP
      auto parent = findInstance(occurrence.getPath());
      // LCOV_EXCL_START
      if (not parent) {
        return nullptr;
      }
      // LCOV_EXCL_STOP
      auto& instance = parent->getChildInstance(instTerm->getInstance());
      // LCOV_EXCL_START
      if (instance.isNull()) {
        return nullptr;
      }
      // LCOV_EXCL_STOP
      auto& terminal = instance.getTerminal(instTerm);
      // LCOV_EXCL_START
      if (terminal.isNull()) {
        return nullptr;
      }
      // LCOV_EXCL_STOP
      // LCOV_EXCL_START
      if (not isUnderLocalTop(terminal.getDNLInstance())) {
        return nullptr;
      }
      // LCOV_EXCL_STOP
      return &terminal;
    }

    NodeKind getNodeKind(const DNLTerminalFull& terminal, bool combinatorial) const {
      auto term = terminal.getSnlTerm();
      auto model = term->getInstance()->getModel();
      if (not SNLDesignModeling::hasModeling(model)) {
        return NodeKind::Blackbox;
      }
      if (combinatorial) {
        return NodeKind::Internal;
      }
      auto relatedClocks = direction_ == Direction::FanIn ?
        SNLDesignModeling::getOutputRelatedClocks(term) :
        SNLDesignModeling::getInputRelatedClocks(term);
      auto clockRelated = direction_ == Direction::FanIn ?
        SNLDesignModeling::getClockRelatedInputs(term) :
        SNLDesignModeling::getClockRelatedOutputs(term);
      if (not relatedClocks.empty() or not clockRelated.empty()) {
        return NodeKind::Flop;
      }
      return NodeKind::Internal;
    }

    bool entersInstance(const DNLTerminalFull& terminal) const {
      auto direction = terminal.getSnlBitTerm()->getDirection();
      return direction == (direction_ == Direction::FanIn ?
          SNLTerm::Direction::Output : SNLTerm::Direction::Input);
    }

    void addTerminal(NodeID parentID, const DNLTerminalFull& terminal) {
      const bool localPort = isLocalPort(terminal);
      const bool boundary = localPort and isBoundaryPortForDirection(terminal);
      const bool leafEntry = not localPort and
        terminal.getDNLInstance().getSNLModel()->isLeaf() and entersInstance(terminal);
      // Return prvalues directly: NajaCollection is non-movable, and MSVC
      // attempts a move when these alternatives use nested conditionals.
      auto crossed = [&]() -> naja::NajaCollection<SNLInstTerm*> {
        if (leafEntry and
            SNLDesignModeling::hasModeling(terminal.getSnlTerm()->getInstance()->getModel())) {
          if (direction_ == Direction::FanIn) {
            return SNLDesignModeling::getCombinatorialInputs(terminal.getSnlTerm());
          }
          return SNLDesignModeling::getCombinatorialOutputs(terminal.getSnlTerm());
        }
        return {};
      }();
      auto kind = boundary ? NodeKind::Ports :
        (leafEntry ? getNodeKind(terminal, not crossed.empty()) : NodeKind::Internal);
      auto childID = data_.getOrCreate({NodeKeyKind::Terminal, terminal.getID()}, kind);
      data_.addEdge(parentID, childID);
      if (std::exchange(data_.nodes[childID].expanded, true) or boundary) {
        return;
      }
      if (leafEntry) {
        if (kind != NodeKind::Internal) return;
        for (auto nextInstTerm : crossed) {
          const auto& nextTerminal = terminal.getDNLInstance().getTerminal(nextInstTerm);
          if (not nextTerminal.isNull()) addTerminal(childID, nextTerminal);
        }
      } else {
        queue_.emplace_back(childID, terminal.getID());
      }
    }

    void extractNet(NodeID parentID, DNLID terminalID) {
      const auto& terminal = dnl_.getDNLTerminalFromID(terminalID);
      // A hierarchy pin aliases its model port. Walk exactly one side of that
      // binding, retaining the pin instead of jumping through a flattened iso.
      const bool inside = isLocalPort(terminal) or
        (not terminal.getDNLInstance().getSNLModel()->isLeaf() and entersInstance(terminal));
      auto net = inside ? terminal.getSnlBitTerm()->getNet() : terminal.getSnlTerm()->getNet();
      if (not net) return;
      const auto& context = inside ? terminal.getDNLInstance() : terminal.getDNLInstance().getParentInstance();
      auto components = net->getComponents();
      auto scan = [&](auto visit) {
        const auto pinDirection = direction_ == Direction::FanIn ?
          SNLTerm::Direction::Output : SNLTerm::Direction::Input;
        const auto portDirection = direction_ == Direction::FanIn ?
          SNLTerm::Direction::Input : SNLTerm::Direction::Output;
        // Preserve the instance-pin-before-port order of the filtered views.
        for (auto component : components) {
          auto instTerm = dynamic_cast<SNLInstTerm*>(component);
          if (not instTerm or instTerm->getDirection() != pinDirection) continue;
          const auto& child = context.getChildInstance(instTerm->getInstance());
          if (not child.isNull() and isUnderLocalTop(child)) {
            const auto& next = child.getTerminal(instTerm);
            if (not next.isNull()) visit(next.getID());
          }
        }
        for (auto component : components) {
          auto bitTerm = dynamic_cast<SNLBitTerm*>(component);
          if (not bitTerm or bitTerm->getDirection() != portDirection) continue;
          const auto& next = context.getTerminalFromBitTerm(bitTerm);
          if (not next.isNull()) visit(next.getID());
        }
      };
      // Point-to-point nets are cheaper to scan than to cache.
      if (components.size() <= 2) {
        scan([&](DNLID next) { addTerminal(parentID, dnl_.getDNLTerminalFromID(next)); });
        return;
      }
      auto key = std::make_pair(context.getID(), net);
      NetTerminals::accessor it;
      if (netTerminals_.insert(it, key)) {
        scan([&](DNLID next) { it->second.push_back(next); });
      }
      // Entries are never erased, and endpoints are immutable after publication.
      // Release the lock before traversing another net.
      const auto* endpoints = &it->second;
      it.release();
      for (auto next : *endpoints) addTerminal(parentID, dnl_.getDNLTerminalFromID(next));
    }

    DNLFull& dnl_;
    Direction direction_;
    DNLID localTopID_;
    ConeData& data_;
    // Lookup only; endpoint order follows the net's stable SNL collections.
    NetTerminals& netTerminals_;
    boost::container::small_vector<std::pair<NodeID, DNLID>, 2> queue_;
};

std::vector<SNLOccurrence> getBusBitOccurrences(
    const SNLOccurrence& busOccurrence,
    SNLBusTerm* bus) {
  std::vector<SNLOccurrence> bits;
  bits.reserve(static_cast<size_t>(bus->getWidth()));
  auto path = busOccurrence.getPath();
  for (auto bit : bus->getBits()) {
    bits.emplace_back(path, bit);
  }
  return bits;
}

void mergeConeData(
    ConeData& merged,
    const ConeData& local,
    NodeID busRoot,
    std::vector<NodeID>& remap) {
  // LCOV_EXCL_START
  if (local.nodes.empty()) {
    return;
  }
  // LCOV_EXCL_STOP

  remap.resize(local.nodes.size());
  for (size_t i = 0; i < local.nodes.size(); ++i) {
    remap[i] = merged.getOrCreate(
        local.nodes[i].key,
        local.nodes[i].kind);
  }
  for (size_t i = 0; i < local.nodes.size(); ++i) {
    for (auto next : local.nodes[i].next) {
      merged.addEdge(remap[i], remap[next]);
    }
  }
  merged.addEdge(busRoot, remap[local.root]);
}

SNLPath getRelativePath(DNLFull& dnl, DNLID localTopID, DNLID targetID) {
  SNLPath path;
  if (targetID == localTopID or targetID == DNLID_MAX) {
    return path;
  }

  std::vector<SNLInstance*> instances;
  auto currentID = targetID;
  while (currentID != localTopID) {
    const auto& current = dnl.getDNLInstanceFromID(currentID);
    // LCOV_EXCL_START
    if (current.isNull() or current.isTop()) {
      return SNLPath();
    }
    // LCOV_EXCL_STOP
    instances.push_back(current.getSNLInstance());
    currentID = current.getParentID();
  }

  std::reverse(instances.begin(), instances.end());
  for (auto instance : instances) {
    path = SNLPath(path, instance);
  }
  return path;
}

SNLOccurrence resolveOccurrence(
    DNLFull& dnl,
    const Node& node,
    const SNLOccurrence& startOccurrence,
    DNLID localTopID,
    bool hasBusRoot) {
  if (node.key.kind == NodeKeyKind::BusRoot) {
    return startOccurrence;
  }
  if (not hasBusRoot and node.kind == NodeKind::Root) {
    return startOccurrence;
  }
  if (node.key.kind == NodeKeyKind::Terminal) {
    const auto& terminal = dnl.getDNLTerminalFromID(node.key.id);
    // LCOV_EXCL_START
    if (terminal.isNull()) {
      return SNLOccurrence();
    }
    // LCOV_EXCL_STOP
    if (node.kind == NodeKind::Internal or node.kind == NodeKind::Flop or
        node.kind == NodeKind::Blackbox) {
      return SNLOccurrence(
          getRelativePath(dnl, localTopID, terminal.getDNLInstance().getParentID()),
          terminal.getSnlTerm());
    }
    return SNLOccurrence(
        getRelativePath(dnl, localTopID, terminal.getDNLInstance().getID()),
        terminal.getSnlBitTerm());
  }
  // LCOV_EXCL_START
  return SNLOccurrence();
  // LCOV_EXCL_STOP
}

std::vector<PublicNode> buildPublicNodes(
    DNLFull& dnl,
    ConeData& data,
    const SNLOccurrence& startOccurrence,
    DNLID localTopID) {
  std::vector<PublicNode> nodes;
  nodes.reserve(data.nodes.size());
  auto hasBusRoot =
      data.root < data.nodes.size() and
      data.nodes[data.root].key.kind == NodeKeyKind::BusRoot;
  for (auto& node : data.nodes) {
    nodes.push_back(PublicNode {
        resolveOccurrence(
            dnl, node, startOccurrence, localTopID, hasBusRoot),
        node.kind,
        std::move(node.next),
        std::move(node.prev)});
  }
  return nodes;
}

ConeData extractSingleBitCone(
    DNLFull& dnl,
    Direction direction,
    DNLID localTopID,
    const SNLOccurrence& start) {
  ConeData data;
  NetTerminals netTerminals;
  LogicConeExtractor extractor(dnl, direction, localTopID, data, netTerminals);
  extractor.extract(start);
  return data;
}

ConeData extractBusCone(
    DNLFull& dnl,
    Direction direction,
    DNLID localTopID,
    const SNLOccurrence& busOccurrence,
    SNLBusTerm* bus) {
  auto bitOccurrences = getBusBitOccurrences(busOccurrence, bus);
  // LCOV_EXCL_START
  if (bitOccurrences.empty()) {
    throw NLException("LogicCone bus start has no bits");
  }
  // LCOV_EXCL_STOP

  SNLUtils::prepareForConcurrentAccess(dnl.getTopDesign());
  // Keep extraction independent and merge in declaration order, regardless of
  // worker scheduling, so public node IDs and adjacency order are reproducible.
  std::vector<ConeData> bitCones(bitOccurrences.size());
  // Share endpoint discovery across bus bits. The context ID distinguishes
  // separate occurrences of the same hierarchical model and its nets.
  NetTerminals netTerminals;

  auto extractRange = [&](size_t begin, size_t end) {
    for (size_t i = begin; i < end; ++i) {
      auto& local = bitCones[i];
      // The merge reconstructs the final frontier in declaration order.
      local.recordLeaves = false;
      LogicConeExtractor extractor(dnl, direction, localTopID, local, netTerminals);
      extractor.extract(bitOccurrences[i]);
    }
  };

  if (not std::getenv("NON_MT")) {
    tbb::task_arena arena(tbb::task_arena::automatic);
    arena.execute([&]() {
      tbb::parallel_for(
          tbb::blocked_range<size_t>(0, bitOccurrences.size()),
          [&](const tbb::blocked_range<size_t>& range) {
            extractRange(range.begin(), range.end());
          });
    });
  } else {
    extractRange(0, bitOccurrences.size());
  }

  ConeData merged;
  merged.root = merged.getOrCreate(
      {NodeKeyKind::BusRoot, DNLID_MAX},
      NodeKind::Root);
  std::vector<NodeID> remap;
  for (const auto& local : bitCones) {
    mergeConeData(merged, local, merged.root, remap);
  }
  return merged;
}

}  // namespace

namespace naja::NAJA_METRICS {

LogicCone::LogicCone(
  const naja::NL::SNLOccurrence& start,
  Direction direction):
  direction_(direction) {
  auto top = start.getDesign();
  if (not top or not naja::NL::NLUniverse::get()) {
    throw naja::NL::NLException(
      "LogicCone requires an occurrence in an existing NLUniverse");
  }
  auto universe = naja::NL::NLUniverse::get();
  auto currentTop = universe->getTopDesign();
  if (currentTop != top and not designContains(currentTop, top)) {
    universe->setTopDesign(top);
  }
  auto dnl = naja::DNL::get();
  auto localTopID = getLocalTopID(*dnl, start);
  auto data = [&]() {
    if (auto bus = dynamic_cast<naja::NL::SNLBusTerm*>(start.getObject())) {
      return extractBusCone(*dnl, direction_, localTopID, start, bus);
    }
    return extractSingleBitCone(*dnl, direction_, localTopID, start);
  }();
  nodes_ = buildPublicNodes(*dnl, data, start, localTopID);
  root_ = data.root;
  leaves_ = std::move(data.leaves);
}

}  // namespace naja::NAJA_METRICS

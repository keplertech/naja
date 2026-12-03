// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "gtest/gtest.h"

#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "NajaLog.h"
#include "NLUniverse.h"
#include "SNLScalarTerm.h"
#include "SNLDesignModeling.h"
#include "SNLLibertyConstructor.h"

using namespace naja::NL;

#ifndef SNL_LIBERTY_BENCHMARKS
#define SNL_LIBERTY_BENCHMARKS "Undefined"
#endif

namespace {

using Expression = SNLDesignModeling::BooleanExpression;
using Values = std::map<std::string, bool>;

bool evaluate(const Expression& expression,
              Expression::NodeID id,
              const Values& inputs,
              bool state) {
  const auto& node = expression.nodes.at(id);
  switch (node.operation) {
    case Expression::Operator::Constant: return node.constant;
    case Expression::Operator::Term:
      return inputs.at(node.term->getName().getString());
    case Expression::Operator::State:
      EXPECT_EQ(0u, node.state);
      return state;
    case Expression::Operator::Not:
      return !evaluate(expression, node.operands.at(0), inputs, state);
    case Expression::Operator::And: {
      bool value = true;
      for (auto operand : node.operands) {
        value = evaluate(expression, operand, inputs, state) && value;
      }
      return value;
    }
    case Expression::Operator::Or: {
      bool value = false;
      for (auto operand : node.operands) {
        value = evaluate(expression, operand, inputs, state) || value;
      }
      return value;
    }
    case Expression::Operator::Xor: {
      bool value = false;
      for (auto operand : node.operands) {
        value = evaluate(expression, operand, inputs, state) != value;
      }
      return value;
    }
  }
  return false;
}

bool evaluate(const Expression& expression, const Values& inputs, bool state = false) {
  EXPECT_TRUE(expression.isValid());
  return evaluate(expression, expression.root, inputs, state);
}

// Calls `check` for every assignment of `names`.
void forAllAssignments(const std::vector<std::string>& names,
                       const std::function<void(const Values&)>& check) {
  for (size_t bits = 0; bits < (size_t{1} << names.size()); ++bits) {
    Values values;
    for (size_t i = 0; i < names.size(); ++i) {
      values[names[i]] = (bits >> i) & 1;
    }
    check(values);
  }
}

// The next state of a latch model: data when enabled, otherwise held.
bool latchNext(const SNLDesignModeling::SequentialModel& model,
               const Values& inputs, bool state) {
  return evaluate(model.clockedOn, inputs, state)
      ? evaluate(model.states.at(0).nextState, inputs, state)
      : state;
}

const Expression* outputFunction(const SNLDesignModeling::SequentialModel& model,
                                 const std::string& pin) {
  for (const auto& output : model.outputs) {
    if (output.term->getName().getString() == pin) {
      return &output.function;
    }
  }
  return nullptr;
}

}  // namespace

class SNLLibertyConstructorStatetableTest: public ::testing::Test {
  protected:
    void SetUp() override {
      NLUniverse* universe = NLUniverse::create();
      auto db = NLDB::create(universe);
      library_ = NLLibrary::create(db, NLLibrary::Type::Primitives, NLName("MYLIB"));
      SNLLibertyConstructor constructor(library_);
      testing::internal::CaptureStdout();
      constructor.construct(std::filesystem::path(SNL_LIBERTY_BENCHMARKS) /
          "benchmarks" / "tests" / "statetable_latch.lib");
      naja::log::get()->flush();
      diagnostics_ = testing::internal::GetCapturedStdout();
    }
    void TearDown() override {
      if (NLUniverse::get()) {
        NLUniverse::get()->destroy();
      }
    }

    const SNLDesignModeling::SequentialModel* model(const std::string& cell) {
      auto* design = library_->getSNLDesign(NLName(cell));
      EXPECT_NE(nullptr, design);
      if (design == nullptr || !SNLDesignModeling::hasSequentialModel(design)) {
        return nullptr;
      }
      return &SNLDesignModeling::getSequentialModel(design);
    }

    // The cell has no model and its warning gives `reason`.
    void expectUnmodeled(const std::string& cell, const std::string& reason) {
      EXPECT_EQ(nullptr, model(cell)) << cell;
      const auto warning = diagnostics_.find("cell " + cell + " ");
      ASSERT_NE(std::string::npos, warning) << cell;
      const auto end = diagnostics_.find('\n', warning);
      EXPECT_NE(std::string::npos,
                diagnostics_.substr(warning, end - warning).find(reason))
          << diagnostics_.substr(warning, end - warning);
    }

    NLLibrary*  library_;
    std::string diagnostics_;
};

TEST_F(SNLLibertyConstructorStatetableTest, testClockGate) {
  EXPECT_EQ(std::string::npos, diagnostics_.find("cell CLOCK_GATE_AND "));
  const auto* gate = model("CLOCK_GATE_AND");
  ASSERT_NE(nullptr, gate);
  EXPECT_EQ(SNLDesignModeling::SequentialModel::Kind::Latch, gate->kind);
  ASSERT_EQ(1u, gate->states.size());
  ASSERT_EQ(1u, gate->outputs.size());
  const auto* gck = outputFunction(*gate, "GCK");
  ASSERT_NE(nullptr, gck);
  forAllAssignments({"CK", "E", "SE"}, [&](const Values& in) {
    // Open while the clock is low, sampling E or SE.
    EXPECT_EQ(!in.at("CK"), evaluate(gate->clockedOn, in));
    for (bool state : {false, true}) {
      EXPECT_EQ(in.at("CK") ? state : (in.at("E") || in.at("SE")),
                latchNext(*gate, in, state));
      EXPECT_EQ(in.at("CK") && state, evaluate(*gck, in, state));
    }
  });
  // The data input does not read the clock: CK only gates the latch.
  for (const auto& node : gate->states[0].nextState.nodes) {
    if (node.operation == Expression::Operator::Term) {
      EXPECT_NE("CK", node.term->getName().getString());
    }
  }

  auto* design = library_->getSNLDesign(NLName("CLOCK_GATE_AND"));
  auto* ck = design->getScalarTerm(NLName("CK"));
  auto* e = design->getScalarTerm(NLName("E"));
  auto* se = design->getScalarTerm(NLName("SE"));
  auto* gckTerm = design->getScalarTerm(NLName("GCK"));
  EXPECT_TRUE(SNLDesignModeling::isClock(ck));
  for (auto* input : {e, se}) {
    const auto clocks = SNLDesignModeling::getInputRelatedClocks(input);
    ASSERT_EQ(1u, clocks.size());
    EXPECT_EQ(ck, *clocks.begin());
  }
  const auto outputClocks = SNLDesignModeling::getOutputRelatedClocks(gckTerm);
  ASSERT_EQ(1u, outputClocks.size());
  EXPECT_EQ(ck, *outputClocks.begin());
  // The declared combinational arc from the clock is kept.
  const auto combinational = SNLDesignModeling::getCombinatorialInputs(gckTerm);
  ASSERT_EQ(1u, combinational.size());
  EXPECT_EQ(ck, *combinational.begin());
}

TEST_F(SNLLibertyConstructorStatetableTest, testLatchWithClear) {
  // Concise and fully expanded forms of the same latch.
  for (const std::string cell : {"LATCH_CLEAR", "LATCH_CLEAR_EXPANDED"}) {
    EXPECT_EQ(std::string::npos, diagnostics_.find("cell " + cell + " "));
    const auto* latch = model(cell);
    ASSERT_NE(nullptr, latch) << cell;
    EXPECT_EQ(SNLDesignModeling::SequentialModel::Kind::Latch, latch->kind);
    const auto* q = outputFunction(*latch, "Q");
    ASSERT_NE(nullptr, q);
    forAllAssignments({"G", "CD", "D"}, [&](const Values& in) {
      for (bool state : {false, true}) {
        const bool expected = !in.at("CD") ? false
            : in.at("G") ? in.at("D")
            : state;
        EXPECT_EQ(expected, latchNext(*latch, in, state)) << cell;
        EXPECT_EQ(state, evaluate(*q, in, state));
      }
    });
  }
  const auto* latch = model("LATCH_CLEAR");
  ASSERT_NE(nullptr, latch);
  ASSERT_EQ(2u, latch->outputs.size());
  const auto* qn = outputFunction(*latch, "QN");
  ASSERT_NE(nullptr, qn);
  for (bool state : {false, true}) {
    EXPECT_EQ(!state, evaluate(*qn, {{"G", false}, {"CD", true}, {"D", false}}, state));
  }
}

TEST_F(SNLLibertyConstructorStatetableTest, testRowPriority) {
  const auto* latch = model("SET_RESET_PRIORITY");
  ASSERT_NE(nullptr, latch);
  forAllAssignments({"S", "R"}, [&](const Values& in) {
    for (bool state : {false, true}) {
      // Set wins over reset; S=R=L holds.
      const bool expected = in.at("S") ? true : in.at("R") ? false : state;
      EXPECT_EQ(expected, latchNext(*latch, in, state));
    }
  });
}

TEST_F(SNLLibertyConstructorStatetableTest, testUnmodeledTables) {
  expectUnmodeled("EDGE_TABLE", "edge-sensitive statetables");
  expectUnmodeled("UNDEFINED_COMBINATION", "does not define the next value");
  expectUnmodeled("UNKNOWN_NEXT", "unknown (X) next internal values");
  expectUnmodeled("LEVEL_TOGGLE", "inverts its internal node");
  expectUnmodeled("TWO_NODES", "more than one internal node");
  expectUnmodeled("THREE_STATE_OUTPUT", "three-state outputs");
  // Unmodeled cells keep their terms and stay loadable.
  auto* edge = library_->getSNLDesign(NLName("EDGE_TABLE"));
  ASSERT_NE(nullptr, edge);
  EXPECT_EQ(3u, edge->getScalarTerms().size());
}

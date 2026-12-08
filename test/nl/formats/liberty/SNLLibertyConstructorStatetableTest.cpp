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

// The next state of a latch model: clear and preset first, then data when
// enabled, otherwise held.
bool latchNext(const SNLDesignModeling::SequentialModel& model,
               const Values& inputs, bool state) {
  using Value = SNLDesignModeling::SequentialState::ClearPresetValue;
  const auto& latch = model.states.at(0);
  const bool clear = latch.clear && evaluate(*latch.clear, inputs, state);
  const bool preset = latch.preset && evaluate(*latch.preset, inputs, state);
  if (clear && preset) {
    EXPECT_TRUE(latch.clearPresetValue == Value::Zero ||
                latch.clearPresetValue == Value::One);
    return latch.clearPresetValue == Value::One;
  }
  if (clear || preset) {
    return preset;
  }
  return evaluate(model.clockedOn, inputs, state)
      ? evaluate(latch.nextState, inputs, state)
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
      // CD is the clear of the state; the enable and data do not read it.
      EXPECT_EQ(in.at("G"), evaluate(latch->clockedOn, in)) << cell;
      ASSERT_TRUE(latch->states[0].clear.has_value()) << cell;
      EXPECT_EQ(!in.at("CD"), evaluate(*latch->states[0].clear, in)) << cell;
      EXPECT_FALSE(latch->states[0].preset.has_value()) << cell;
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

TEST_F(SNLLibertyConstructorStatetableTest, testLatchWithClearAndPreset) {
  using Value = SNLDesignModeling::SequentialState::ClearPresetValue;
  // Active-low clear and preset; the first cell clears and the second presets
  // when both are active.
  for (const std::string cell : {"LATCH_CLEAR_PRESET", "LATCH_PRESET_CLEAR"}) {
    const bool clearWins = cell == "LATCH_CLEAR_PRESET";
    const auto* latch = model(cell);
    ASSERT_NE(nullptr, latch) << cell;
    const auto& state = latch->states.at(0);
    ASSERT_TRUE(state.clear.has_value()) << cell;
    ASSERT_TRUE(state.preset.has_value()) << cell;
    EXPECT_EQ(clearWins ? Value::Zero : Value::One, state.clearPresetValue) << cell;
    forAllAssignments({"G", "D", "CD", "SD"}, [&](const Values& in) {
      EXPECT_EQ(in.at("G"), evaluate(latch->clockedOn, in)) << cell;
      EXPECT_EQ(!in.at("CD"), evaluate(*state.clear, in)) << cell;
      EXPECT_EQ(!in.at("SD"), evaluate(*state.preset, in)) << cell;
      for (bool current : {false, true}) {
        const bool expected =
            !in.at("CD") && !in.at("SD") ? !clearWins
            : !in.at("CD") ? false
            : !in.at("SD") ? true
            : in.at("G") ? in.at("D")
            : current;
        EXPECT_EQ(expected, latchNext(*latch, in, current)) << cell;
      }
    });
    auto* design = library_->getSNLDesign(NLName(cell));
    EXPECT_TRUE(SNLDesignModeling::isClock(design->getScalarTerm(NLName("G"))));
    EXPECT_FALSE(SNLDesignModeling::isClock(design->getScalarTerm(NLName("CD"))));
    EXPECT_FALSE(SNLDesignModeling::isClock(design->getScalarTerm(NLName("SD"))));
  }
}

TEST_F(SNLLibertyConstructorStatetableTest, testInterleavedClearsAndPreset) {
  // R1 clears over S, which presets over R2. One clear, one preset and one
  // value for both cannot say that, so R2 stays in the enable and data.
  const auto* latch = model("CLEAR_PRESET_CLEAR");
  ASSERT_NE(nullptr, latch);
  const auto& state = latch->states.at(0);
  ASSERT_TRUE(state.clear.has_value());
  ASSERT_TRUE(state.preset.has_value());
  forAllAssignments({"G", "D", "R1", "S", "R2"}, [&](const Values& in) {
    EXPECT_EQ(in.at("R1"), evaluate(*state.clear, in));
    EXPECT_EQ(in.at("S"), evaluate(*state.preset, in));
    for (bool current : {false, true}) {
      const bool expected = in.at("R1") ? false
          : in.at("S") ? true
          : in.at("R2") ? false
          : in.at("G") ? in.at("D")
          : current;
      EXPECT_EQ(expected, latchNext(*latch, in, current));
    }
  });
}

TEST_F(SNLLibertyConstructorStatetableTest, testRowPriority) {
  const auto* latch = model("SET_RESET_PRIORITY");
  ASSERT_NE(nullptr, latch);
  // Nothing but the set and the reset enables this latch: both stay in the
  // enable and the state has no clear or preset.
  EXPECT_FALSE(latch->states.at(0).clear.has_value());
  EXPECT_FALSE(latch->states.at(0).preset.has_value());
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

TEST_F(SNLLibertyConstructorStatetableTest, testStatetablePinNamespace) {
  // The node and output pin share a name; the pin must retain its inversion.
  const auto* inverted = model("COLLISION");
  ASSERT_NE(nullptr, inverted);
  const auto* q = outputFunction(*inverted, "Q");
  ASSERT_NE(nullptr, q);
  forAllAssignments({"G", "D"}, [&](const Values& in) {
    for (bool state : {false, true}) {
      EXPECT_EQ(!state, evaluate(*q, in, state));
    }
  });

  // A state_function refers to real pins. The primary input A must not be
  // shadowed by the unrelated statetable node with the same name.
  const auto* feedthrough = model("INPUT_COLLISION");
  ASSERT_NE(nullptr, feedthrough);
  const auto* f = outputFunction(*feedthrough, "F");
  ASSERT_NE(nullptr, f);
  forAllAssignments({"G", "D", "A"}, [&](const Values& in) {
    for (bool state : {false, true}) {
      EXPECT_EQ(in.at("A"), evaluate(*f, in, state));
    }
  });
}

TEST_F(SNLLibertyConstructorStatetableTest, testStatetableClearIsNotClock) {
  // Reuse the active-low clear latch already in statetable_latch.lib.
  auto* design = library_->getSNLDesign(NLName("LATCH_CLEAR"));
  ASSERT_NE(nullptr, design);
  auto* gate = design->getScalarTerm(NLName("G"));
  auto* clear = design->getScalarTerm(NLName("CD"));
  auto* q = design->getScalarTerm(NLName("Q"));
  ASSERT_NE(nullptr, gate);
  ASSERT_NE(nullptr, clear);
  ASSERT_NE(nullptr, q);
  ASSERT_NE(nullptr, model("LATCH_CLEAR"));

  EXPECT_TRUE(SNLDesignModeling::isClock(gate));
  EXPECT_FALSE(SNLDesignModeling::isClock(clear));
  for (auto* clock : SNLDesignModeling::getOutputRelatedClocks(q)) {
    EXPECT_NE(clear, clock);
  }
}

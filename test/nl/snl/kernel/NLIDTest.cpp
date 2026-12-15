// SPDX-FileCopyrightText: 2023 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "gtest/gtest.h"

#include <array>
#include <limits>
#include <unordered_map>

#include "NLID.h"
using namespace naja::NL;

TEST(NLIDTest, testSize) {
  EXPECT_EQ(1, sizeof(NLID::Type));
  EXPECT_EQ(1, sizeof(NLID::DBID));
  EXPECT_EQ(2, sizeof(NLID::LibraryID));
  EXPECT_EQ(4, sizeof(NLID::DesignID));
  EXPECT_EQ(4, sizeof(NLID::DesignObjectID));
  EXPECT_EQ(4, sizeof(NLID::Bit)); 
  EXPECT_EQ(1+1+2+4+4+4+4 /*20*/, sizeof(NLID));
}

TEST(NLIDTest, testComparisons) {
  EXPECT_LT(NLID(0), NLID(1));
  EXPECT_NE(NLID(0), NLID(1));
  EXPECT_LE(NLID(0), NLID(1));
  EXPECT_EQ(NLID(0), NLID(NLID::Type::DB, 0, 0, 0, 0, 0, 0));
  EXPECT_GT(NLID(1), NLID(NLID::Type::DB, 0, 0, 0, 0, 0, 0));
  EXPECT_GE(NLID(1), NLID(NLID::Type::DB, 0, 0, 0, 0, 0, 0));
}

TEST(NLIDTest, testHashEquality) {
  const std::hash<NLID> hash;
  const NLID design(1, 2, 3);
  const NLID explicitDesign(NLID::Type::Design, 1, 2, 3, 0, 0, 0);
  ASSERT_EQ(design, explicitDesign);
  EXPECT_EQ(hash(design), hash(explicitDesign));
  EXPECT_EQ(design.hash(), hash(design));
  static_assert(noexcept(hash(design)));

  std::unordered_map<NLID, int> values;
  values.emplace(design, 42);
  EXPECT_FALSE(values.emplace(explicitDesign, 99).second);
  EXPECT_EQ(1, values.size());
  EXPECT_EQ(42, values.at(explicitDesign));
}

TEST(NLIDTest, testHashUsesEveryIdentityField) {
  const NLID base(NLID::Type::TermBit, 1, 2, 3, 4, 5, -6);
  const std::array<NLID, 9> variants {{
    {NLID::Type::NetBit, 1, 2, 3, 4, 5, -6},
    {NLID::Type::TermBit, 2, 2, 3, 4, 5, -6},
    {NLID::Type::TermBit, 1, 3, 3, 4, 5, -6},
    {NLID::Type::TermBit, 1, 2, 4, 4, 5, -6},
    {NLID::Type::TermBit, 1, 2, 3, 5, 5, -6},
    {NLID::Type::TermBit, 1, 2, 3, 4, 6, -6},
    {NLID::Type::TermBit, 1, 2, 3, 4, 5, 6},
    {NLID::Type::TermBit, 1, 2, 3, 4, 5, std::numeric_limits<NLID::Bit>::min()},
    {NLID::Type::TermBit, 1, 2, 3, 4, 5, std::numeric_limits<NLID::Bit>::max()},
  }};
  std::unordered_map<NLID, int> values {{base, 0}};
  int value = 1;
  for (const auto& id : variants) {
    EXPECT_NE(base, id);
    EXPECT_NE(std::hash<NLID>{}(base), std::hash<NLID>{}(id));
    EXPECT_TRUE(values.emplace(id, value++).second);
  }
  EXPECT_EQ(variants.size() + 1, values.size());
  value = 1;
  for (const auto& id : variants) {
    EXPECT_EQ(value++, values.at(id));
  }
  EXPECT_EQ(0, values.at(base));
}

TEST(NLIDTest, testDesignReference) {
  NLID::DesignReference designReference(1, 1, 3);
  EXPECT_EQ(1, designReference.dbID_);
  EXPECT_EQ(1, designReference.libraryID_);
  EXPECT_EQ(3, designReference.designID_);
  EXPECT_EQ(NLID::DBDesignReference(1, 3), designReference.getDBDesignReference());
}

TEST(NLIDTest, testBitNetReference) {
  NLID::BitNetReference scalarNetReference(2, 2, 3, 4);
  EXPECT_FALSE(scalarNetReference.isBusBit_);
  EXPECT_EQ(2, scalarNetReference.dbID_);
  EXPECT_EQ(2, scalarNetReference.libraryID_);
  EXPECT_EQ(3, scalarNetReference.designID_);
  EXPECT_EQ(4, scalarNetReference.designObjectID_);
  EXPECT_EQ(0, scalarNetReference.bit_);
  EXPECT_EQ(NLID::DesignReference(2, 2, 3), scalarNetReference.getDesignReference());
}

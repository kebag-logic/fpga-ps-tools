// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
//
// test_store_layout.cpp: a build whose store has another shape than the port. The
// store's nvm_klj2.c is linked from the shape with OTHER_BYTES in a container.

#include <gtest/gtest.h>

#include <string>

#define _Static_assert static_assert
extern "C" {
#include "store_layout.h"
}
#undef _Static_assert

namespace {

TEST(StoreLayoutTest, AnotherShapeIsRefusedByName) {
    saved_state_layout layout{};
    const char* why = store_layout(&layout);
    ASSERT_NE(why, nullptr);
    EXPECT_EQ(std::string(why), "saved state: the store saves " + std::to_string(OTHER_BYTES) +
                                    " bytes, the port was built for " + std::to_string(CONTAINER_BYTES));
}

}  // namespace

#include <nexus/version.hpp>

#include <gtest/gtest.h>

TEST(Version, MatchesProjectVersion) {
    EXPECT_STREQ(EXPECTED_VERSION, nexus::version());
}

#include <gtest/gtest.h>
#include "hello.pb.h"

TEST(EnvCheck, ProtobufRoundTrip) {
    envcheck::Ping out;
    out.set_seq(7);
    out.mutable_pos()->set_y(-3.25f);

    envcheck::Ping in;
    ASSERT_TRUE(in.ParseFromString(out.SerializeAsString()));
    EXPECT_EQ(in.seq(), 7u);
    EXPECT_FLOAT_EQ(in.pos().y(), -3.25f);
}

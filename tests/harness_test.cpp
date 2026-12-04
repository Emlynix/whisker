// Checks the harness and util.hpp themselves.
#include "test.hpp"
#include "util.hpp"

TEST_CASE("util_integers_behave_like_rust") {
    CHECK_EQ(util::saturating_sub<uint8_t>(3, 5), 0);
    CHECK_EQ(util::saturating_add<uint8_t>(250, 10), 255);
    CHECK_EQ(util::to_int<uint8_t>(300.7f), 255);
    CHECK_EQ(util::to_int<int32_t>(-1.9f), -1);
    CHECK(!util::checked_mul<uint32_t>(0x10000, 0x10000));
}

TEST_CASE("util_strings_behave_like_rust") {
    CHECK_EQ(util::trim("  a b\r\n"), "a b");
    CHECK_EQ(util::split("a,,b", ',').size(), 3u);
    CHECK_EQ(utf8::count("Slovenčina"), 10u);
    CHECK_EQ(utf8::encode(utf8::chars("日本語 ≈")), "日本語 ≈");
    CHECK_EQ(util::format("%.2f km", 1.275), "1.27 km");
}

TEST_CASE("channel_delivers_in_order") {
    util::Channel<int> ch;
    ch.send(1);
    ch.send(2);
    CHECK_EQ(*ch.recv(), 1);
    CHECK_EQ(*ch.try_recv(), 2);
    CHECK(!ch.try_recv());
    CHECK(ch.recv_timeout(std::chrono::milliseconds(1)).error() == util::RecvError::Timeout);

    // Closing delivers what is queued, then reports the disconnect.
    ch.send(3);
    ch.close();
    CHECK(!ch.send(4));
    CHECK_EQ(*ch.recv(), 3);
    CHECK(!ch.recv());
    CHECK(ch.recv_timeout(std::chrono::milliseconds(1)).error() == util::RecvError::Disconnected);
}

// Environment smoke test: Asio fixed-rate timer + Protobuf round trip.
#include <asio.hpp>
#include <chrono>
#include <functional>
#include <iostream>
#include "hello.pb.h"

int main() {
    // 1) Protobuf serialize / parse
    envcheck::Ping out;
    out.set_seq(42);
    out.mutable_pos()->set_x(1.5f);
    out.set_name("bot");
    std::string bytes = out.SerializeAsString();

    envcheck::Ping in;
    if (!in.ParseFromString(bytes) || in.seq() != 42 || in.name() != "bot") {
        std::cerr << "[FAIL] protobuf round trip\n";
        return 1;
    }
    std::cout << "[OK] protobuf round trip, " << bytes.size() << " bytes\n";

    // 2) Asio 20Hz timer, drift-free (expires_at += 50ms)
    asio::io_context io;
    asio::steady_timer timer(io);
    const auto tick = std::chrono::milliseconds(50);
    const auto start = std::chrono::steady_clock::now();
    auto next = start;
    int ticks = 0;

    std::function<void(const asio::error_code&)> on_tick = [&](const asio::error_code& ec) {
        if (ec) return;
        if (++ticks == 5) return;
        next += tick;
        timer.expires_at(next);
        timer.async_wait(on_tick);
    };
    next += tick;
    timer.expires_at(next);
    timer.async_wait(on_tick);
    io.run();

    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - start).count();
    std::cout << "[OK] asio timer: " << ticks << " ticks in " << ms << " ms (expect ~250)\n";

    google::protobuf::ShutdownProtobufLibrary();
    return 0;
}

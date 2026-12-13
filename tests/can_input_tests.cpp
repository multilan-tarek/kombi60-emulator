#include "can_input.h"

#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {

struct Delivery {
    uint32_t unit;
    cluster::CanFrame frame;
    uint64_t cycle;
};

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <class Error, class Action> void require_throws(Action action, const char *message) {
    bool raised = false;
    try {
        action();
    } catch (const Error &) {
        raised = true;
    }
    require(raised, message);
}

bool same_frame(const cluster::CanFrame &left, const cluster::CanFrame &right) {
    return left.identifier == right.identifier && left.length == right.length && left.extended == right.extended &&
           left.remote == right.remote && left.data == right.data;
}

bool same_repeat(const cluster::CanRepeat &left, const cluster::CanRepeat &right) {
    return left.enabled == right.enabled && same_frame(left.frame, right.frame) && left.interval == right.interval &&
           left.next_cycle == right.next_cycle && left.emitted == right.emitted && left.skipped == right.skipped;
}

void test_due_deadlines_and_channels() {
    cluster::CanInput input;
    std::vector<Delivery> deliveries;
    const auto receive = [&deliveries](uint32_t unit, const cluster::CanFrame &frame, uint64_t cycle) {
        deliveries.push_back({unit, frame, cycle});
    };
    input.advance(0, receive);
    require(deliveries.empty(), "Both virtual sources must be disabled initially");
    cluster::CanFrame frame{0x123, 3, false, false, {0x12, 0x34, 0x56}};
    const auto expected = frame;
    const cluster::CanFrame remote{0x1FFFFFFF, 8, true, true, {}};
    input.set(0, frame, 1000, 100);
    input.set(1, remote, 2000, 100);
    frame.data[0] = 0;
    require(deliveries.empty(), "Arming must not deliver before advance is called");
    input.advance(99, receive);
    require(deliveries.empty(), "A source must wait for its first deadline");
    input.advance(100, receive);
    require(deliveries.size() == 2 && deliveries[0].unit == 0 && deliveries[1].unit == 1 &&
                deliveries[0].cycle == 100 && deliveries[1].cycle == 100 && same_frame(deliveries[0].frame, expected) &&
                same_frame(deliveries[1].frame, remote),
            "Immediate deadlines must preserve copied standard and extended remote frames on independent channels");
    input.advance(100, receive);
    input.advance(1099, receive);
    require(deliveries.size() == 2, "An unchanged or early clock must not deliver another packet");
    input.advance(1100, receive);
    require(deliveries.size() == 3 && deliveries.back().unit == 0 && deliveries.back().cycle == 1100,
            "The next packet must use the fixed deadline");
    input.advance(2100, receive);
    require(deliveries.size() == 5 && deliveries[3].unit == 0 && deliveries[4].unit == 1 &&
                deliveries[3].cycle == 2100 && deliveries[4].cycle == 2100 && input.repeats[0].emitted == 3 &&
                input.repeats[1].emitted == 2 && input.repeats[0].skipped == 0 && input.repeats[1].skipped == 0,
            "Normal advances must preserve independent periods without coalescing");
}

void test_stop_pause_and_rearm() {
    cluster::CanInput input;
    uint64_t delivered = 0;
    const auto receive = [&delivered](uint32_t, const cluster::CanFrame &, uint64_t) { ++delivered; };
    const cluster::CanFrame frame{0x321, 0, false, true, {}};
    input.set(0, frame, 1000, 7);
    require(delivered == 0, "Paused execution must not emit merely because a source was armed");
    input.advance(7, receive);
    input.advance(7, receive);
    require(delivered == 1, "A paused emulated clock must not advance a repeat schedule");
    input.stop(0);
    const auto stopped = input.repeats[0];
    input.advance(10000, receive);
    require(delivered == 1 && same_repeat(input.repeats[0], stopped), "Disabled sources must preserve diagnostics");
    input.set(0, frame, 2000, 10000);
    input.advance(10000, receive);
    require(delivered == 2 && input.repeats[0].emitted == 2 && input.repeats[0].next_cycle == 12000,
            "Rearming must replace the deadline while preserving lifetime counters");
}

void test_warm_and_cold_reset() {
    cluster::CanInput input;
    std::vector<Delivery> deliveries;
    const auto receive = [&deliveries](uint32_t unit, const cluster::CanFrame &frame, uint64_t cycle) {
        deliveries.push_back({unit, frame, cycle});
    };
    input.set(0, {0x123, 1, false, false, {0xAB}}, 1000, 100);
    input.advance(100, receive);
    input.advance(3600, receive);
    const auto before = input.repeats;
    input.reset(false, 3600);
    require(same_repeat(input.repeats[0], before[0]) && same_repeat(input.repeats[1], before[1]),
            "Software MCU reset must preserve both external sources and their exact deadlines");
    input.advance(4099, receive);
    require(deliveries.size() == 2, "Warm reset must not rearm an immediate packet");
    input.advance(4100, receive);
    require(deliveries.size() == 3 && deliveries.back().cycle == 4100 && input.repeats[0].emitted == 3 &&
                input.repeats[0].skipped == 2,
            "The previous external schedule and counters must continue after warm reset");
    input.reset(true, 4200);
    input.advance(10000, receive);
    for (const auto &repeat: input.repeats) {
        require(!repeat.enabled && repeat.interval == 0 && repeat.next_cycle == 4200 && repeat.emitted == 0 &&
                    repeat.skipped == 0,
                "Power-on reset must clear and disable every source");
    }
    require(deliveries.size() == 3, "Cold reset must not deliver retained frames");
}

void test_validation_preserves_schedule() {
    cluster::CanInput input;
    const cluster::CanFrame valid{0x7FF, 8, false, true, {}};
    input.set(0, valid, cluster::CanInput::min_interval, 50);
    input.set(1, {0x1FFFFFFF, 0, true, false, {}}, cluster::CanInput::max_interval, 75);
    const auto before = input.repeats;
    const auto unchanged = [&input, &before]() {
        return same_repeat(input.repeats[0], before[0]) && same_repeat(input.repeats[1], before[1]);
    };
    require_throws<std::out_of_range>([&input, &valid]() { input.set(2, valid, 1000, 0); },
                                      "An invalid controller must be rejected");
    require(unchanged(), "An invalid controller must preserve every schedule");
    require_throws<std::out_of_range>([&input]() { input.stop(2); }, "Stop must reject an invalid controller");
    require(unchanged(), "An invalid stop must preserve every schedule");
    for (const auto frame:
         {cluster::CanFrame{0x800, 0, false, false, {}}, cluster::CanFrame{0x20000000, 0, true, false, {}},
          cluster::CanFrame{0, 9, false, true, {}}}) {
        require_throws<std::invalid_argument>([&input, &frame]() { input.set(0, frame, 1000, 0); },
                                              "Identifier and DLC validation must match the CAN controller");
        require(unchanged(), "Invalid frames must not replace the previous source");
    }
    for (const uint64_t interval:
         {uint64_t{0}, cluster::CanInput::min_interval - 1, cluster::CanInput::max_interval + 1}) {
        require_throws<std::invalid_argument>([&input, &valid, interval]() { input.set(0, valid, interval, 0); },
                                              "Intervals outside the supported CPU-cycle bounds must be rejected");
        require(unchanged(), "Invalid intervals must not replace the previous source");
    }
}

void test_late_advance_and_coalescing() {
    cluster::CanInput input;
    std::vector<Delivery> deliveries;
    const auto receive = [&deliveries](uint32_t unit, const cluster::CanFrame &frame, uint64_t cycle) {
        deliveries.push_back({unit, frame, cycle});
    };
    input.set(0, {}, 1000, 100);
    input.set(1, {}, 1500, 200);
    input.advance(3550, receive);
    require(deliveries.size() == 2 && deliveries[0].cycle == 3100 && deliveries[1].cycle == 3200 &&
                input.repeats[0].emitted == 1 && input.repeats[0].skipped == 3 && input.repeats[0].next_cycle == 4100 &&
                input.repeats[1].skipped == 2 && input.repeats[1].next_cycle == 4700,
            "A late advance must deliver only the latest due occurrence for each controller");
    input.stop(1);
    input.advance(3550, receive);
    input.advance(8100, receive);
    require(deliveries.size() == 3 && deliveries.back().cycle == 8100 && input.repeats[0].emitted == 2 &&
                input.repeats[0].skipped == 7 && input.repeats[0].next_cycle == 9100,
            "Coalescing must retain the original fixed period and count every skipped occurrence");
}

void test_u64_boundary_and_saturation() {
    const uint64_t maximum = std::numeric_limits<uint64_t>::max();
    cluster::CanInput input;
    std::vector<Delivery> deliveries;
    const auto receive = [&deliveries](uint32_t unit, const cluster::CanFrame &frame, uint64_t cycle) {
        deliveries.push_back({unit, frame, cycle});
    };
    input.set(0, {}, 1000, maximum - 2500);
    input.advance(maximum, receive);
    require(deliveries.size() == 1 && deliveries.back().cycle == maximum - 500 && input.repeats[0].skipped == 2 &&
                !input.repeats[0].enabled && input.repeats[0].next_cycle == maximum,
            "Deadline overflow must disable the source without creating an off-period final packet");
    input.advance(maximum, receive);
    require(deliveries.size() == 1, "A saturated deadline must not emit repeatedly");
    input.set(1, {}, 1000, maximum - 2000);
    input.advance(maximum - 1000, receive);
    require(input.repeats[1].enabled && input.repeats[1].next_cycle == maximum,
            "An exactly representable maximum deadline must remain enabled");
    input.advance(maximum, receive);
    input.advance(maximum, receive);
    require(deliveries.size() == 3 && deliveries.back().cycle == maximum && !input.repeats[1].enabled &&
                input.repeats[1].emitted == 2 && input.repeats[1].skipped == 1,
            "The maximum cycle must be delivered once if it is an actual fixed deadline");
    input.reset();
    input.set(0, {}, 1000, maximum);
    input.advance(maximum, receive);
    input.advance(maximum, receive);
    require(deliveries.size() == 4 && deliveries.back().cycle == maximum && input.repeats[0].emitted == 1 &&
                !input.repeats[0].enabled,
            "Arming at the maximum cycle must allow the initial immediate packet exactly once");
    input.reset();
    const auto previous_deliveries = deliveries.size();
    input.set(0, {}, 1000, 0);
    input.advance(maximum, receive);
    require(deliveries.size() == previous_deliveries + 1 && deliveries.back().cycle == maximum - maximum % 1000 &&
                input.repeats[0].emitted == 1 && input.repeats[0].skipped == maximum / 1000 &&
                !input.repeats[0].enabled,
            "Advancing across the entire cycle range must coalesce into one packet without a catch-up loop");
    input.reset();
    input.repeats[0].emitted = maximum;
    input.repeats[0].skipped = maximum - 1;
    input.set(0, {}, 1000, 0);
    input.advance(5000, receive);
    require(input.repeats[0].emitted == maximum && input.repeats[0].skipped == maximum,
            "Diagnostic counters must saturate instead of wrapping");
}

void test_receiver_failure() {
    cluster::CanInput input;
    input.set(0, {}, 1000, 0);
    const auto before = input.repeats[0];
    require_throws<std::runtime_error>(
        [&input]() {
            input.advance(3000, [](uint32_t, const cluster::CanFrame &, uint64_t) {
                throw std::runtime_error("Receiver failed");
            });
        },
        "A receiver error must propagate to the caller");
    require(same_repeat(input.repeats[0], before), "Failed delivery must not advance or count a packet");
    input.advance(3000, [](uint32_t, const cluster::CanFrame &, uint64_t) {});
    require(input.repeats[0].emitted == 1 && input.repeats[0].skipped == 3 && input.repeats[0].next_cycle == 4000,
            "A successful retry must account for the original due occurrences");
}

void test_independent_sources_and_counters() {
    cluster::CanInput input;
    std::vector<Delivery> deliveries;
    auto receive = [&deliveries](uint32_t unit, const cluster::CanFrame &frame, uint64_t cycle) {
        deliveries.push_back({unit, frame, cycle});
        return cluster::CanStatus::RECEIVED;
    };
    const cluster::CanFrame first{0x5C0, 8, false, false, {0x40, 42, 0, 0x29}};
    auto second = first;
    second.data[1] = 81;
    input.set_source(1, 0, first, 1000, 0, 100, false);
    input.set_source(1, 1, second, 1000, 0, 600, true);
    input.advance_sources(99, receive);
    require(deliveries.empty(), "Independent sources wait for staggered deadlines");
    input.advance_sources(100, receive);
    input.advance_sources(599, receive);
    require(deliveries.size() == 1 && deliveries[0].cycle == 100 && deliveries[0].frame.data[1] == 42,
            "The second shared-mailbox input must not arrive in the first input's burst");
    input.advance_sources(600,
                          [](uint32_t, const cluster::CanFrame &, uint64_t) { return cluster::CanStatus::HALTED; });
    require(input.sources[1][1].repeat.enabled && input.sources[1][1].accepted == 0,
            "One-shot input must retry when the controller is halted");
    input.advance_sources(1600, receive);
    require(!input.sources[1][1].repeat.enabled && input.sources[1][1].accepted == 1 &&
                input.sources[1][0].repeat.enabled,
            "Accepted one-shot input stops independently of periodic sources");
    input.stop_source(1, 0);
    const cluster::CanFrame fuel{0x1D0, 6, false, false, {138, 138, 0x2E, 201, 0xFE, 0xFF}};
    input.set_source(1, 10, fuel, 1000, 2000, 100, false);
    input.set_counter(1, 10, 0, 4, 0xFFFF, 2, 65535);
    input.set_counter(1, 10, 1, 2, 0x0F, 1, 15);
    input.advance_sources(2100, receive);
    auto &active = input.sources[1][10];
    require(active.repeat.frame.data[4] == 1 && active.repeat.frame.data[5] == 0 && active.repeat.frame.data[2] == 0x20,
            "Injection rolls modulo65535 while alive rolls modulo15 without changing engine bits");
    const auto deadline = active.repeat.next_cycle;
    auto changed = fuel;
    changed.data[0] = 100;
    changed.data[2] = 0x10;
    input.set_source(1, 10, changed, 1000, 2150, 700, false);
    require(active.repeat.next_cycle == deadline && active.repeat.frame.data[4] == 1 &&
                active.repeat.frame.data[2] == 0x10,
            "Parameter updates preserve deadlines and rolling values but replace unrelated metadata");
    const auto before = active;
    require_throws<std::invalid_argument>([&input]() { input.set_counter(1, 10, 0, 5, 0xFFFF, 2, 65535); },
                                          "Counter fields must fit inside the payload");
    require_throws<std::invalid_argument>([&input]() { input.set_counter(1, 10, 0, 4, 0xFFFF, 65535, 65535); },
                                          "Counter increments must fit the non-sentinel modulus");
    require_throws<std::out_of_range>([&input, &fuel]() { input.set_source(1, 16, fuel, 1000, 0, 0, false); },
                                      "Source indices are bounded");
    require(same_repeat(active.repeat, before.repeat), "Invalid source configuration preserves the current source");
    input.reset(false, 2200);
    require(same_repeat(active.repeat, before.repeat), "Software reset retains external signal counters and phase");
    require_throws<std::runtime_error>(
        [&input]() {
            input.advance_sources(5000, [](uint32_t, const cluster::CanFrame &, uint64_t) -> cluster::CanStatus {
                throw std::runtime_error("receiver failure");
            });
        },
        "Source receive exceptions propagate");
    require(same_repeat(active.repeat, before.repeat), "A failed receiver does not consume counters or deadlines");
    input.advance_sources(5000, receive);
    require(active.repeat.frame.data[4] == 3 && active.repeat.emitted == 2 && active.repeat.skipped == 1,
            "Late source updates coalesce while adding one quantity per actual emission");
    input.reset(true, 6000);
    require(!input.sources[1][10].repeat.enabled && input.sources[1][10].counters[0].mask == 0,
            "Power-on reset disables all additional sources and clears their counters");
}

void test_fractional_distance_counter() {
    cluster::CanInput input;
    const cluster::CanFrame frame{0x1A6, 8, false, false, {}};
    input.set_source(1, 13, frame, 1000, 0, 0, false);
    input.set_counter_fraction(1, 13, 0, 0, 0xFFFF, 600 * 23587, 360000, 65536);
    input.set_counter(1, 13, 1, 6, 0x0FFF, 200, 4096);
    const auto receive = [](uint32_t, const cluster::CanFrame &, uint64_t) { return cluster::CanStatus::RECEIVED; };
    for (uint64_t emission = 1; emission <= 10000; ++emission) {
        input.advance_sources((emission - 1) * 1000, receive);
        const auto &active = input.sources[1][13];
        const auto &data = active.repeat.frame.data;
        const uint32_t distance = data[0] | (static_cast<uint32_t>(data[1]) << 8);
        const uint32_t timestamp = data[6] | (static_cast<uint32_t>(data[7]) << 8);
        require(distance == (emission * 600 * 23587 / 360000) % 65536 && timestamp == emission * 200 % 4096,
                "Fractional distance and rolling time stay coherent across long runs and wraps");
    }
    auto &active = input.sources[1][13];
    const auto remainder = active.counters[0].remainder;
    const auto before = active.repeat;
    input.set_source(1, 13, frame, 1000, 10000000, 0, false);
    input.set_counter_fraction(1, 13, 0, 0, 0xFFFF, 1200 * 23587, 360000, 65536);
    input.reset(false, 10000000);
    require(active.counters[0].remainder == remainder && same_repeat(active.repeat, before),
            "Editing speed and software reset retain pulse fractions, counters and deadlines");
    require_throws<std::invalid_argument>([&input]() { input.set_counter_fraction(1, 13, 0, 0, 0xFFFF, 1, 0, 65536); },
                                          "A fractional counter cannot divide by zero");
    require_throws<std::invalid_argument>([&input]() { input.set_counter_fraction(1, 13, 0, 0, 0xFF, 512, 2, 256); },
                                          "A fractional increment must fit its modulus");
    require_throws<std::runtime_error>(
        [&input]() {
            input.advance_sources(10000000, [](uint32_t, const cluster::CanFrame &, uint64_t) -> cluster::CanStatus {
                throw std::runtime_error("receiver failure");
            });
        },
        "Failed fractional delivery must propagate");
    require(active.counters[0].remainder == remainder && same_repeat(active.repeat, before),
            "Failed receive preserves the fractional distance for a retry");
    input.advance_sources(10000000, receive);
    const uint64_t expected = 10000ULL * 600 * 23587 / 360000 + (remainder + 1200ULL * 23587) / 360000;
    require((active.repeat.frame.data[0] | (static_cast<uint32_t>(active.repeat.frame.data[1]) << 8)) ==
                expected % 65536,
            "The next packet applies the new speed without discarding the old fractional pulse");
    input.reset(true);
    require(input.sources[1][13].counters[0].remainder == 0, "Power-on reset clears fractional history");
}

} // namespace

int main() {
    try {
        test_due_deadlines_and_channels();
        test_stop_pause_and_rearm();
        test_warm_and_cold_reset();
        test_validation_preserves_schedule();
        test_late_advance_and_coalescing();
        test_u64_boundary_and_saturation();
        test_receiver_failure();
        test_independent_sources_and_counters();
        test_fractional_distance_counter();
        std::cout << "Virtual CAN repeat scheduling, validation, reset and overflow checks passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

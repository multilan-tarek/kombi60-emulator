#include "buttons.h"
#include "memory.h"

#include <iostream>
#include <stdexcept>

namespace {

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void test_ike_pin_and_latch() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    memory.strict_io = false;
    require((memory.peek(2) & 0x20) != 0, "Released IKE input must be pulled high");
    memory.write_byte(2, 0xA5);
    memory.write_byte(0x12, 0xDF);
    memory.buttons.set_button(0, true, memory.elapsed_cycles);
    require(memory.peek(2) == 0x85 && memory.read_byte(2) == 0x85 && memory.read_byte_rmw(2) == 0xA5,
            "Held IKE must pull only input P2.5 low; RMW must retain the output latch");
    require(memory.elapsed_cycles == 0 && !memory.buttons.can_active,
            "Setting or inspecting a local switch must not execute the CPU or start CAN input");
    memory.write_byte(0x12, 0xFF);
    require(memory.peek(2) == 0xA5, "DDR output ownership must override the external switch");
    memory.reset(false);
    require(memory.buttons.pressed[0] && (memory.peek(2) & 0x20) == 0,
            "A held external switch must survive an MCU reset");
    memory.reset();
    require(memory.buttons.pressed[0] && (memory.peek(2) & 0x20) == 0,
            "A cold MCU reset must not release a physically held switch");
    memory.buttons.set_button(0, false, memory.elapsed_cycles);
    require((memory.peek(2) & 0x20) != 0, "Releasing IKE must restore its external pull-up");
}

void test_stalk_source_edges_and_release() {
    cluster::ButtonInputs buttons;
    require(!buttons.advance(100), "No stalk input may be injected before user interaction");
    buttons.set_button(1, true, 123);
    require(!buttons.advance(122), "A button frame must not precede its emulated deadline");
    auto frame = buttons.advance(123);
    require(frame && frame->identifier == 0x1EE && frame->length == 1 && !frame->extended && !frame->remote &&
                frame->data[0] == 0x40,
            "BC must enter the verified CAN1 1EE bit6 path");
    buttons.acknowledge(cluster::CanStatus::RECEIVED);
    require(!buttons.advance(50122), "A held switch must respect the lab source interval");
    frame = buttons.advance(175123);
    require(frame && frame->data[0] == 0x40 && buttons.coalesced == 2,
            "Late CPU batches must coalesce source deadlines without changing held state");
    buttons.set_button(2, true, 180000);
    frame = buttons.advance(180000);
    require(frame && frame->data[0] == 0xC0, "BC and CHECK must remain independently holdable");
    buttons.set_button(1, false, 190000);
    frame = buttons.advance(190000);
    require(frame && frame->data[0] == 0x80, "Releasing BC must preserve a held CHECK switch");
    buttons.set_button(2, false, 200000);
    frame = buttons.advance(200000);
    require(frame && frame->data[0] == 0, "The final release must send a neutral frame");
    buttons.acknowledge(cluster::CanStatus::HALTED);
    require(buttons.can_active, "An unaccepted neutral frame must remain pending");
    frame = buttons.advance(250000);
    require(frame && frame->data[0] == 0, "Neutral must retry while the controller is unavailable");
    buttons.acknowledge(cluster::CanStatus::RECEIVED);
    require(!buttons.can_active && !buttons.advance(1000000),
            "One accepted neutral frame must stop the source until another interaction");
    buttons.set_button(1, true, 1000000);
    buttons.reset(true, 0);
    require(buttons.pressed[1] && buttons.can_active && buttons.deadline == 0 && buttons.emitted == 0,
            "A held stalk switch must persist while power-on resets the source timeline");
}

} // namespace

int main() {
    try {
        test_ike_pin_and_latch();
        test_stalk_source_edges_and_release();
        std::cout << "Button inputs: external pin, latch ownership, CAN edges, timing and reset passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

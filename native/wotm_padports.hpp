// ABOUTME: Seats 9 to 30 read their pad through the game's input library by borrowing its port 7 around one loadPadInputs call:
// ABOUTME: the per-port words the read path keeps, saved and put back. Pure (guest RAM in, guest RAM out); tested in native/tests.
#pragma once

#include <cstdint>
#include <cstring>

#include "wotm_guestmem.hpp"

namespace wotm::padports
{
// The input library keeps its state per library port (0 to 7, = pad port + 2 x slot) in fixed tables with room for 8 ports
// (docs/investigacoes/2026-12-06/humans-past-8/README.md, section 2). loadPadInputs reads the pad data and the latch (which
// inputGetInput also writes); inputUpdate advances the key-repeat counter and threshold of ports 0 to 7 each frame.
constexpr uint32_t kPadData = 0x779D00u;      // 32 bytes a port: what scePadRead wrote
constexpr uint32_t kRepeatAfter = 0x779EC0u;  // word a port: key-repeat threshold
constexpr uint32_t kRepeatCount = 0x779EE0u;  // word a port: key-repeat counter
constexpr uint32_t kLatch = 0x779F00u;        // word a port: one-shot latch
constexpr uint32_t kPort = 7u, kPadPort = 1u, kPadSlot = 3u;   // the borrowed library port, and its scePadRead port and slot

// a pad seat (from 0) reads the library port of its number; past port 7 it borrows port 7
inline bool borrows(int seat) { return seat >= 8; }

// A seat's own words of the library, kept between its borrowings
struct Seat
{
    uint32_t latch = 0, count = 0, after = 300;
    static Seat fresh() { return Seat{}; }   // as inputSetInputMode(0) leaves a port
};

inline uint32_t rd32(const uint8_t *ram, uint32_t a) { uint32_t v; std::memcpy(&v, ram + a, 4); return v; }

// Port 7's words while a seat past 8 has it: begin puts the seat's in (the caller then writes the seat's pad data and calls
// loadPadInputs(pad, 7)), end keeps what the call left for the seat and puts port 7's back, byte for byte
struct Borrow
{
    uint8_t pad[32] = {};
    Seat port;

    void begin(uint8_t *ram, const Seat &seat)
    {
        std::memcpy(pad, ram + kPadData + 32u * kPort, 32);
        port.latch = rd32(ram, kLatch + 4u * kPort);
        port.count = rd32(ram, kRepeatCount + 4u * kPort);
        port.after = rd32(ram, kRepeatAfter + 4u * kPort);
        put(ram, seat);
    }
    void end(uint8_t *ram, Seat &seat)
    {
        seat.latch = rd32(ram, kLatch + 4u * kPort);
        seat.count = rd32(ram, kRepeatCount + 4u * kPort);
        seat.after = rd32(ram, kRepeatAfter + 4u * kPort);
        guestmem::copy(ram, kPadData + 32u * kPort, pad, 32);
        put(ram, port);
    }

private:
    static void put(uint8_t *ram, const Seat &s)
    {
        guestmem::put<uint32_t>(ram, kLatch + 4u * kPort, s.latch);
        guestmem::put<uint32_t>(ram, kRepeatCount + 4u * kPort, s.count);
        guestmem::put<uint32_t>(ram, kRepeatAfter + 4u * kPort, s.after);
    }
};
}

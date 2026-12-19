#pragma once
#include "si.hpp"
#include <cstdint>
#include <span>

namespace n64 {
struct Host {
    virtual ~Host() = default;
    virtual bool poll(Serial&) = 0;
    virtual void frame(std::span<const uint8_t>, unsigned, unsigned, uint64_t) = 0;
    // After presentation starts, fields without a scanout still consume time.
    virtual void blank_field(uint64_t) {}
    virtual void audio(std::span<const uint8_t>, unsigned) = 0;
    // Whether frame() needs each field's pixels as it is scanned out.
    virtual bool wants_pixels() const { return true; }
};
}

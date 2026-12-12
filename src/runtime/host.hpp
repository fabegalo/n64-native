#pragma once
#include "si.hpp"
#include <cstdint>
#include <span>

namespace n64 {
struct Host {
    virtual ~Host() = default;
    virtual bool poll(Serial&) = 0;
    virtual void frame(std::span<const uint8_t>, unsigned, unsigned, uint64_t) = 0;
    virtual void audio(std::span<const uint8_t>, unsigned) = 0;
};
}

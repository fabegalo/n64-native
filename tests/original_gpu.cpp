#include "memory.hpp"
#include "original_gpu.hpp"
#ifdef N64_CHECKPOINT
#include "rdp_journal.hpp"
#endif
#include <iostream>
#include <stdexcept>
#include <string>

int main() {
    try {
        n64::Memory machine;
        for (unsigned i = 0; i < machine.ram.size(); ++i)
            machine.guest_byte(i) = uint8_t(i*37 + i/257);
        machine.guest_byte(0xfff) = 0x53;
        machine.guest_byte(machine.ram_size) = 0xa7;
        auto expected = machine.snapshot(0, machine.memory_size);
#ifdef N64_CHECKPOINT
        n64::RdpJournal journal;
        n64::RdpJournal::recording = &journal;
#endif
        n64::OriginalGpu gpu(machine);
#ifdef N64_CHECKPOINT
        n64::RdpJournal::recording = nullptr;
#endif
        constexpr uint32_t fill[]{
            0x3f10013f, 0x1000,                           // 320-wide RGBA16
            0x2d000000, (320 << 14) | (240 << 2),
            0x2f300000, 0,                                // fill cycle
            0x37000000, 0xf80107c1,                       // red, green
            0x36000000 | (319 << 14) | (239 << 2), 0,
            0x29000000, 0
        };
        std::vector<uint8_t> observed(machine.ram_size);
        // Split state updates across reused CPU command storage. The RDP
        // must own them before submission returns, even without a fence.
        for (unsigned op : {0x26u, 0x27u, 0x28u}) {
            uint32_t sync[]{op << 24, 0};
            gpu.submit(sync);
        }
        for (unsigned i = 0; i < 8; i += 2) {
            uint32_t state[]{fill[i], fill[i+1]};
            gpu.submit(state);
            state[0] = state[1] = 0;
        }
        if (!machine.matches_bytes(0, expected.data(), expected.size()))
            throw std::runtime_error("State command modified memory");
        gpu.submit(std::span(fill).subspan(8, 2), [](void* opaque, uint32_t at) {
            auto& mask = *static_cast<std::vector<uint8_t>*>(opaque);
            if (at >= mask.size() || mask[at]) throw std::runtime_error("Invalid changed-byte callback");
            mask[at] = 1;
        }, &observed);
#ifdef N64_CHECKPOINT
        journal.pack(); // Keep the draw and its FullSync in different chunks.
#endif
        gpu.submit(std::span(fill).last(2));
        for (unsigned i = 0; i < machine.ram_size; ++i)
            if (observed[i] != uint8_t(machine.guest_byte(i) != expected[i]))
                throw std::runtime_error("Incomplete RDRAM change tracking at " + std::to_string(i));
        const uint8_t pattern[]{0xf8, 0x01, 0x07, 0xc1};
        for (unsigned i = 0; i < 320 * 240 * 2; ++i)
            if (machine.guest_byte(0x1000 + i) != pattern[i % 4])
                throw std::runtime_error("RDP fill or byte order mismatch at " + std::to_string(i));
        for (unsigned i = 0; i < 320 * 240 * 2; ++i) expected[0x1000+i] = pattern[i%4];
        if (!machine.matches_bytes(0, expected.data(), expected.size()))
            throw std::runtime_error("RDP write beyond target");
        unsigned width = 0, height = 0;
        std::array<uint32_t, 14> vi{0x302, 0x1000, 320, 2, 0, 0, 525, 3093, 0,
                                    0x006c02ec, 0x002501ff, 0, 512, 1024};
        for (unsigned pass = 0; pass < 2; ++pass) {
            if (pass) {
                // Make a CPU-side change between two VI scans.
                for (unsigned i = 0; i < 320 * 240 * 2; i += 2) {
                    machine.guest_byte(0x1000 + i) = 0;
                    machine.guest_byte(0x1001 + i) = 0x3f;
                }
            }
#ifdef N64_CHECKPOINT
            journal.pack();
#endif
            const std::vector<uint8_t> previous(machine.ram.begin(), machine.ram.end());
            auto frame = gpu.scanout(vi, width, height);
            if (!std::equal(machine.ram.begin(), machine.ram.end(), previous.begin()))
                throw std::runtime_error("VI changed RDRAM byte order");
            if (!width || !height || frame.size() != width * height * 4)
                throw std::runtime_error("Missing VI readback");
            auto pixel = frame.data() + 4 * ((height / 2) * width + width / 2);
            std::cout << width << "x" << height << " center RGB "
                      << +pixel[0] << " " << +pixel[1] << " " << +pixel[2] << '\n';
            if (pass ? (pixel[2] < 248 || pixel[0] || pixel[1])
                     : (pixel[2] || pixel[0] + pixel[1] < 248))
                throw std::runtime_error("Unexpected VI pixel");
        }
#ifdef N64_CHECKPOINT
        journal.pack();
        if (journal.chunks.size() != 4) throw std::runtime_error("Missing journal chunks");
        auto truncated = journal.chunks.back();
        truncated.resize(truncated.size()/2);
        n64::Memory restored;
        n64::OriginalGpu fresh(restored);
        if (!journal.replay(restored, fresh)) throw std::runtime_error("Missing replay batches");
        bool rejected = false;
        try { journal.unpack(truncated); }
        catch (const std::runtime_error&) { rejected = true; }
        if (!rejected) throw std::runtime_error("Accepted truncated journal");
#endif
        std::cout << "Verified 76800 RDP pixels and two VI scans\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}

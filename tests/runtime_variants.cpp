#include "machine.hpp"
#include <chrono>

int main() {
    try {
        n64::Machine machine;
        machine.app_started = 1;
        constexpr uint32_t base = 0x80020000, length = 135616;
        std::fill_n(machine.flags.begin() + 0x20000, length, uint8_t(n64::Machine::present));
        std::fill_n(machine.ram.begin() + 0x20000, length, uint8_t(0));
        n64::Sha256 hash;
        hash.update(machine.ram.subspan(0x20000, length));
        const auto identity = hash.finish();
        machine.variants.push_back({base, length, identity});
        const auto start = std::chrono::steady_clock::now();
        for (unsigned i = 0; i < 10000; ++i)
            if (machine.select_variant(base) != 1) throw std::runtime_error("Overlay selection failed");
        const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
        bool rejected = false;
        try { machine.check_store(0x20004); }
        catch (const n64::Halt& e) { rejected = std::string_view(e.reason) == "write to executing overlay"; }
        if (!rejected) throw std::runtime_error("Executing overlay was writable");
        machine.select_variant(0x80000400);
        machine.check_store(0x20004);
        machine.ram[0x20004] = 1;
        rejected = false;
        try { machine.select_variant(base); }
        catch (const n64::Halt& e) { rejected = std::string_view(e.reason) == "unresolved native target"; }
        if (!rejected) throw std::runtime_error("Changed overlay was accepted");
        machine.select_variant(0x80000400);
        machine.check_store(0x20004);
        machine.ram[0x20004] = 0;
        if (machine.select_variant(base) != 1) throw std::runtime_error("Restored overlay was rejected");
        machine.count_write = 0xfffffff0;
        machine.count_epoch = (1ull << 32) - 8;
        machine.retired = machine.count_epoch + 64;
        if (machine.read_cp0(9) != 16) throw std::runtime_error("CP0 Count failed across session rollover");
        std::cout << "Verified overlay identity, writes, restoration; 10000 selections " << elapsed << "s\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}

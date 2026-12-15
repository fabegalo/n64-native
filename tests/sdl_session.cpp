#include "sdl_session.hpp"
#include <array>
#include <iostream>
#include <string_view>
#ifdef N64_ORIGINAL_GPU
#include "memory.hpp"

static_assert(n64::frame_deadline(0, 100, 10) == 110);
static_assert(n64::frame_deadline(110, 108, 10) == 120);
static_assert(n64::frame_deadline(110, 119, 10) == 120);
static_assert(n64::frame_deadline(110, 150, 10) == 120);
static_assert(n64::frame_deadline(110, 710, 10) == 120);
static_assert(n64::frame_deadline(110, 711, 10) == 721);
static_assert(n64::frame_deadline(110, 100, 0) == 0);

static void present() {
    n64::SdlSession session(true, true);
    n64::Memory memory;
    for (unsigned i = 0; i < memory.ram_size; ++i) memory.ram[i] = uint8_t(i*37+i/257);
    const std::vector<uint8_t> expected(memory.ram.begin(), memory.ram.end());
    n64::OriginalGpu gpu(memory, &session);
    std::array<uint32_t, 14> vi{0x302, 0x1000, 320, 2, 0, 0, 525, 3093, 0,
                                0x006c02ec, 0x002501ff, 0, 512, 1024};
    int count = 0;
    auto** windows = SDL_GetWindows(&count);
    auto* window = count == 1 ? windows[0] : nullptr;
    SDL_free(windows);
    if (!window) throw std::runtime_error("Missing Vulkan window");
    for (auto width : {960, 1280, 640, 640}) {
        if (!SDL_SetWindowSize(window, width, 720) || !SDL_SyncWindow(window))
            throw std::runtime_error(SDL_GetError());
        unsigned w, h;
        auto pixels = gpu.scanout(vi, w, h);
        if (!pixels.empty() || w != 640 || h != 240 ||
            !std::equal(memory.ram.begin(), memory.ram.end(), expected.begin()))
            throw std::runtime_error("Invalid direct VI presentation");
        session.frame(pixels, w, h, 0);
    }
    std::cout << "Verified Vulkan VI presentation, resize and RDRAM ownership\n";
}
#endif

int main(int argc, char** argv) {
    try {
        SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
#ifdef N64_ORIGINAL_GPU
        if (argc == 2 && std::string_view(argv[1]) == "--vulkan") {
            present();
            return 0;
        }
#endif
        if (argc != 1) return 2;
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
        n64::SdlSession session(true);
        n64::Serial serial;
        serial.ports[0].buttons = 0xffff;
        if (!session.poll(serial) || serial.ports[0].buttons)
            throw std::runtime_error("Hidden session retained input");
        serial.reading = true;
        serial.remaining = 1;
        serial.ports[0].buttons = 0xffff;
        if (!session.poll(serial) || serial.ports[0].buttons)
            throw std::runtime_error("SI read reused a stale input sample");
        serial.remaining = 0;
        std::array<uint8_t, 16> frame{255, 0, 0, 255, 0, 255, 0, 255,
                                      0, 0, 255, 255, 255, 255, 255, 255};
        session.frame(frame, 2, 2, 0);
        bool rejected = false;
        try { session.frame(frame, 4, 4, 0); }
        catch (const std::runtime_error&) { rejected = true; }
        if (!rejected) throw std::runtime_error("Accepted incomplete frame");
        const std::array<uint8_t, 4> pair{0x12, 0x34, 0xfe, 0xdc};
        for (unsigned i = 0; i < 1024; ++i) session.audio(pair, 32000);
        session.audio(pair, 44100);
        SDL_Event quit{};
        quit.type = SDL_EVENT_QUIT;
        if (!SDL_PushEvent(&quit) || session.poll(serial))
            throw std::runtime_error("Quit did not close session");
        std::cout << "SDL dummy video, audio, focus and close verified\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}

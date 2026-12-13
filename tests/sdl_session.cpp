#include "sdl_session.hpp"
#include <array>
#include <iostream>

int main() {
    try {
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
        SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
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

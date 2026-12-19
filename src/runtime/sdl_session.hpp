#pragma once
#include "host.hpp"
#include "original_gpu.hpp"
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <algorithm>
#include <array>
#include <stdexcept>
#include <string>

namespace n64 {
// Preserve the VI cadence through bursts of expensive fields: later fields
// catch up without waiting. Draw-heavy CZLE scenes accumulated over 200 ms
// above the period while averaging under it. After a pause longer than 60
// fields, rebase the deadline instead of replaying an unbounded backlog.
constexpr uint64_t frame_deadline(uint64_t previous, uint64_t now, uint64_t period) {
    if (!period) return 0;
    if (!previous || (now > previous && now-previous > 60*period)) return now+period;
    return previous+period;
}

class SdlSession final : public Host, public VulkanWindow {
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    SDL_Texture* texture = nullptr;
    SDL_AudioStream* stream = nullptr;
    SDL_Gamepad* pad = nullptr;
    unsigned width = 0, height = 0, frequency = 0;
    // At 32 kHz, feed 8 ms of stereo PCM at a time. After an underrun,
    // refilling a full queue in 32 ms bursts can block two VI fields.
    std::array<uint8_t, 256 * 4> pcm{};
    unsigned used = 0;
    bool closed = false;
    bool vulkan = false;
    uint64_t next_frame = 0, next_pump = 0;

    static void check(bool ok) {
        if (!ok) throw std::runtime_error(std::string("SDL: ") + SDL_GetError());
    }
    void events() {
        SDL_Event event;
        while (SDL_PollEvent(&event))
            if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
                closed = true;
    }
    void release() {
        if (pad) SDL_CloseGamepad(pad);
        if (stream) SDL_DestroyAudioStream(stream);
        if (texture) SDL_DestroyTexture(texture);
        if (renderer) SDL_DestroyRenderer(renderer);
        if (window) SDL_DestroyWindow(window);
        SDL_Quit();
    }
    void flush() {
        if (used) {
            check(SDL_PutAudioStreamData(stream, pcm.data(), int(used)));
            used = 0;
        }
    }
public:
    explicit SdlSession(bool hidden = false, bool direct = false) {
        try {
            check(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD));
            const auto title = "n64-native | Z A | X B | Space Z | Enter Start | arrows stick";
            const SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | (hidden ? SDL_WINDOW_HIDDEN : 0);
            // A video driver without Vulkan presents read-back pixels instead.
            if (direct && (window = SDL_CreateWindow(title, 960, 720, flags | SDL_WINDOW_VULKAN))) {
                vulkan = true;
                return;
            }
            window = SDL_CreateWindow(title, 960, 720, flags);
            check(window != nullptr);
            renderer = SDL_CreateRenderer(window, nullptr);
            check(renderer != nullptr);
            check(SDL_SetRenderLogicalPresentation(renderer, 4, 3, SDL_LOGICAL_PRESENTATION_LETTERBOX));
        } catch (...) { release(); throw; }
    }
    ~SdlSession() override { release(); }
    // Whether the window accepts a Vulkan surface for direct VI presentation.
    bool presents_vulkan() const { return vulkan; }
    SdlSession(const SdlSession&) = delete;
    SdlSession& operator=(const SdlSession&) = delete;

    const char* const* extensions(uint32_t& count) override {
        auto* names = SDL_Vulkan_GetInstanceExtensions(&count);
        check(names != nullptr);
        return names;
    }
    VkSurfaceKHR create_surface(VkInstance instance) override {
        VkSurfaceKHR surface{};
        check(SDL_Vulkan_CreateSurface(window, instance, nullptr, &surface));
        return surface;
    }
    void drawable_size(unsigned& w, unsigned& h) override {
        int x, y;
        check(SDL_GetWindowSizeInPixels(window, &x, &y));
        w = unsigned(x);
        h = unsigned(y);
    }

    bool poll(Serial& serial) override {
        // Every Joybus reply with a controller packet spans a host poll.
        // Always sample during SI reads. Outside those transfers, bound
        // OS event pumping while still handling already queued events.
        const auto now = SDL_GetTicksNS();
        if (!(serial.reading && serial.remaining) && now < next_pump &&
            !SDL_HasEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST))
            return !closed;
        next_pump = now + 1'000'000;
        events();
        if (pad && !SDL_GamepadConnected(pad)) {
            SDL_CloseGamepad(pad);
            pad = nullptr;
        }
        if (!pad) {
            int count = 0;
            auto* ids = SDL_GetGamepads(&count);
            if (ids && count) pad = SDL_OpenGamepad(ids[0]);
            SDL_free(ids);
        }
        auto& port = serial.ports[0];
        port = {true};
        if (!(SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS)) return !closed;
        const bool* keys = SDL_GetKeyboardState(nullptr);
        const auto press = [&](bool held, uint16_t bit) { if (held) port.buttons |= bit; };
        press(keys[SDL_SCANCODE_Z], 0x8000);
        press(keys[SDL_SCANCODE_X], 0x4000);
        press(keys[SDL_SCANCODE_SPACE], 0x2000);
        press(keys[SDL_SCANCODE_RETURN], 0x1000);
        press(keys[SDL_SCANCODE_W], 0x0800);
        press(keys[SDL_SCANCODE_S], 0x0400);
        press(keys[SDL_SCANCODE_A], 0x0200);
        press(keys[SDL_SCANCODE_D], 0x0100);
        press(keys[SDL_SCANCODE_Q], 0x0020);
        press(keys[SDL_SCANCODE_E], 0x0010);
        press(keys[SDL_SCANCODE_I], 0x0008);
        press(keys[SDL_SCANCODE_K], 0x0004);
        press(keys[SDL_SCANCODE_J], 0x0002);
        press(keys[SDL_SCANCODE_L], 0x0001);
        port.x = int8_t(80 * (int(keys[SDL_SCANCODE_RIGHT]) - int(keys[SDL_SCANCODE_LEFT])));
        port.y = int8_t(80 * (int(keys[SDL_SCANCODE_UP]) - int(keys[SDL_SCANCODE_DOWN])));
        if (pad) {
            press(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_SOUTH), 0x8000);
            press(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_WEST), 0x4000);
            press(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 16000, 0x2000);
            press(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START), 0x1000);
            press(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_UP), 0x0800);
            press(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN), 0x0400);
            press(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_LEFT), 0x0200);
            press(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT), 0x0100);
            press(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER), 0x0020);
            press(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER), 0x0010);
            const int cx = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX);
            const int cy = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY);
            press(cy < -16000, 8); press(cy > 16000, 4);
            press(cx < -16000, 2); press(cx > 16000, 1);
            const auto stick = [](int value) {
                return std::abs(value) < 8000 ? 0 : std::clamp(value * 80 / 32767, -80, 80);
            };
            if (!port.x) port.x = int8_t(stick(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX)));
            if (!port.y) port.y = int8_t(-stick(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY)));
        }
        return !closed;
    }

    void upload(std::span<const uint8_t> rgba, unsigned w, unsigned h) {
        if (!w || !h || w > 4096 || h > 4096 || rgba.size() != size_t(w)*h*4)
            throw std::runtime_error("Invalid host frame");
        if (w != width || h != height) {
            if (texture) SDL_DestroyTexture(texture);
            texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING,
                                         int(w), int(h));
            check(texture != nullptr);
            width = w; height = h;
        }
        check(SDL_UpdateTexture(texture, nullptr, rgba.data(), int(w*4)));
        check(SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255));
        check(SDL_RenderClear(renderer));
        check(SDL_RenderTexture(renderer, texture, nullptr, nullptr));
        check(SDL_RenderPresent(renderer));
    }

    bool wants_pixels() const override { return renderer != nullptr; }

    void frame(std::span<const uint8_t> rgba, unsigned w, unsigned h, uint64_t period) override {
        if (renderer) upload(rgba, w, h);
        else if (!rgba.empty() || !w || !h) throw std::runtime_error("Invalid Vulkan frame");
        pace(period);
    }

    void blank_field(uint64_t period) override { pace(period); }

private:
    void pace(uint64_t period) {
        // Advance a single deadline for visible and blank VI fields.
        const auto now = SDL_GetTicksNS();
        if (next_frame > now) SDL_DelayPrecise(next_frame-now);
        next_frame = frame_deadline(next_frame, now, period);
    }

public:
    void audio(std::span<const uint8_t> pair, unsigned hz) override {
        if (pair.size() != 4 || !hz) throw std::runtime_error("Invalid host audio");
        if (!stream || frequency != hz) {
            flush();
            const SDL_AudioSpec spec{SDL_AUDIO_S16BE, 2, int(hz)};
            if (!stream) {
                stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
                check(stream != nullptr);
                check(SDL_ResumeAudioStreamDevice(stream));
            } else check(SDL_SetAudioStreamFormat(stream, &spec, nullptr));
            frequency = hz;
        }
        std::copy(pair.begin(), pair.end(), pcm.begin()+used);
        used += 4;
        if (used == pcm.size()) {
            flush();
            // Backpressure bounds host memory and preserves every queued sample.
            for (;;) {
                const auto queued = SDL_GetAudioStreamQueued(stream);
                check(queued >= 0);
                if (queued <= int(frequency) || closed) break;
                events();
                SDL_Delay(1);
            }
        }
    }
};
}

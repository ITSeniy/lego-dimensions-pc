#pragma once

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>
#else
#include <SDL3/SDL.h>
#include <atomic>
#include <chrono>
#include <thread>
#endif

#include <cstddef>
#include <filesystem>
#include <string_view>

#include "../hle/trophy_sounds.h"

#ifdef _MSC_VER
#pragma comment(lib, "winmm.lib")
#endif

namespace trophy_sound {

#ifndef _WIN32
namespace detail {

inline std::atomic<uint64_t>& PlayGen() {
    static std::atomic<uint64_t> s_gen{0};
    return s_gen;
}

inline bool PlaySdlWavSpec(const SDL_AudioSpec& spec, Uint8* buf, Uint32 len) {
    if (!buf || len == 0) {
        if (buf) SDL_free(buf);
        return false;
    }
    if (!(SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO)) {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            SDL_free(buf);
            return false;
        }
    }
    SDL_AudioStream* stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (!stream) {
        SDL_free(buf);
        return false;
    }
    const uint64_t gen = PlayGen().fetch_add(1, std::memory_order_acq_rel) + 1;
    if (!SDL_PutAudioStreamData(stream, buf, static_cast<int>(len))) {
        SDL_DestroyAudioStream(stream);
        SDL_free(buf);
        return false;
    }
    SDL_FlushAudioStream(stream);
    SDL_ResumeAudioStreamDevice(stream);
    SDL_free(buf);

    std::thread([stream, gen]() {
        while (PlayGen().load(std::memory_order_acquire) == gen) {
            if (SDL_GetAudioStreamQueued(stream) <= 0) {
                // Give PipeWire/PulseAudio a brief moment to drain the final hardware period.
                std::this_thread::sleep_for(std::chrono::milliseconds(80));
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        SDL_DestroyAudioStream(stream);
    }).detach();
    return true;
}

} // namespace detail
#endif

inline void Stop() {
#ifdef _WIN32
    PlaySoundW(nullptr, nullptr, 0);
#else
    detail::PlayGen().fetch_add(1, std::memory_order_acq_rel);
#endif
}

inline bool PlayWavFile(const std::filesystem::path& path) {
#ifdef _WIN32
    return PlaySoundW(path.c_str(), nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT) != FALSE;
#else
    SDL_AudioSpec spec{};
    Uint8* buf = nullptr;
    Uint32 len = 0;
    if (!SDL_LoadWAV(path.string().c_str(), &spec, &buf, &len)) {
        return false;
    }
    return detail::PlaySdlWavSpec(spec, buf, len);
#endif
}

inline bool PlayWavMemory(const void* data, size_t size) {
    if (!data || size == 0) return false;
#ifdef _WIN32
    (void)size;
    return PlaySoundW(reinterpret_cast<LPCWSTR>(data), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT) != FALSE;
#else
    SDL_IOStream* io = SDL_IOFromConstMem(data, size);
    if (!io) return false;
    SDL_AudioSpec spec{};
    Uint8* buf = nullptr;
    Uint32 len = 0;
    if (!SDL_LoadWAV_IO(io, true, &spec, &buf, &len)) {
        return false;
    }
    return detail::PlaySdlWavSpec(spec, buf, len);
#endif
}

inline bool EqualsAsciiNoCaseW(std::wstring_view a, std::wstring_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        wchar_t ca = a[i];
        wchar_t cb = b[i];
        if (ca >= L'A' && ca <= L'Z') ca += (L'a' - L'A');
        if (cb >= L'A' && cb <= L'Z') cb += (L'a' - L'A');
        if (ca != cb) return false;
    }
    return true;
}

// Interrompe qualquer efeito em curso e toca (de forma assincrona) o WAV correspondente, ou retorna false se desligado.
inline bool PlayW(std::wstring_view sound_type, const std::filesystem::path& root_path) {
    Stop();
    if (EqualsAsciiNoCaseW(sound_type, L"off") ||
        EqualsAsciiNoCaseW(sound_type, L"desligado") ||
        EqualsAsciiNoCaseW(sound_type, L"none")) {
        return false;
    }

    if (!root_path.empty()) {
        const auto custom_wav = root_path / "assets" / "custom_trophy" / "trophy.wav";
        std::error_code ec;
        if (std::filesystem::exists(custom_wav, ec)) {
            return PlayWavFile(custom_wav);
        }
    }

    const unsigned char* wav = kTrophySoundPlaystation;
    size_t wav_len = kTrophySoundPlaystation_len;
    if (EqualsAsciiNoCaseW(sound_type, L"xbox")) {
        wav = kTrophySoundXbox;
        wav_len = kTrophySoundXbox_len;
    } else if (EqualsAsciiNoCaseW(sound_type, L"steam")) {
        wav = kTrophySoundSteam;
        wav_len = kTrophySoundSteam_len;
    }
    return PlayWavMemory(wav, wav_len);
}

inline bool PlayA(std::string_view sound_type, const std::filesystem::path& root_path) {
    std::wstring wide(sound_type.begin(), sound_type.end());
    return PlayW(wide, root_path);
}

} // namespace trophy_sound

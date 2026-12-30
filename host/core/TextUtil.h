#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

inline std::string Narrow(std::wstring_view text)
{
    if (text.empty())
    {
        return {};
    }
    const int size = ::WideCharToMultiByte(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<size_t>(std::max(size, 0)), '\0');
    if (size > 0)
    {
        ::WideCharToMultiByte(
            CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size, nullptr, nullptr);
    }
    return result;
}

inline std::wstring Widen(std::string_view text)
{
    if (text.empty())
    {
        return {};
    }
    const int size = ::MultiByteToWideChar(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring result(static_cast<size_t>(std::max(size, 0)), L'\0');
    if (size > 0)
    {
        ::MultiByteToWideChar(
            CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size);
    }
    return result;
}

inline std::string ToUtf8(const std::wstring& value)
{
    return Narrow(value);
}

struct DisplaySize
{
    uint32_t width{};
    uint32_t height{};
};

inline DisplaySize FitDisplaySize(int32_t width, int32_t height)
{
    constexpr uint32_t minimum = 64;
    // Match crosvm Windows 4K UHD WinDisplayMode limits (3840x2160) and gfxstream 8-pixel width alignment.
    constexpr uint32_t maximumWidth = 3840;
    constexpr uint32_t maximumHeight = 2160;
    width = std::max<int32_t>(width, static_cast<int32_t>(minimum));
    height = std::max<int32_t>(height, static_cast<int32_t>(minimum));
    const double scale = std::min({
        1.0,
        static_cast<double>(maximumWidth) / width,
        static_cast<double>(maximumHeight) / height});
    auto alignedWidth = static_cast<uint32_t>(
        std::floor(static_cast<double>(width) * scale / 8.0) * 8.0);
    auto alignedHeight = static_cast<uint32_t>(
        std::floor(static_cast<double>(height) * scale / 2.0) * 2.0);
    alignedWidth = std::clamp(alignedWidth, minimum, maximumWidth);
    alignedHeight = std::clamp(alignedHeight, minimum, maximumHeight);
    return DisplaySize{alignedWidth, alignedHeight};
}

inline uint64_t QueryQpcUs()
{
    static const LARGE_INTEGER freq = [] {
        LARGE_INTEGER f{};
        ::QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER now{};
    ::QueryPerformanceCounter(&now);
    return static_cast<uint64_t>((now.QuadPart * 1000000LL) / (freq.QuadPart ? freq.QuadPart : 1));
}
